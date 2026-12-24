#include "project_archive.hpp"
#include "scene_files.hpp"
#include "app_control.hpp"
#include "image_data.hpp"
#include "shader_source.hpp"

#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace {
enum class Kind { file, image, shader, preset };

template<class Map>
void mapAssets(std::vector<Object>& objects, Materials* materials, ImageCatalog* images, Map map) {
    if (images)
        for (auto& [id,image] : *images) map(image,Kind::image);
    for (auto& object : objects) {
        map(object.shaderPath,Kind::shader);
        for (auto& batch : object.batches) map(batch.texturePath,Kind::image);
    }
    if (materials) {
        for (auto& [name,material] : *materials) {
            map(material.presetPath,Kind::preset);
            map(material.presetShader,Kind::shader);
            map(material.shaderPath,Kind::shader);
            material.absolutePresetPath = material.absoluteShaderPath = false;
        }
    }
}

// Allocate a single portable name per source, even when two different
// directories contain e.g. diffuse.png or a shader is used by several looks.
class Assets {
    fs::path directory, existingAssets;
    std::map<std::pair<fs::path,Kind>,fs::path> targets;

    void copyPreset(const fs::path& source, const fs::path& destination) {
        std::istringstream input(readProjectRecords(source,"TOYFIX_MATERIAL 1"));
        std::ostringstream output;
        std::string line;
        while (std::getline(input,line)) {
            std::istringstream row(line);
            std::string key, value;
            if (row >> key && key == "shader" && row >> std::quoted(value) && !value.empty()) {
                auto path = copy(projectAsset(source.parent_path(), fs::u8path(value)),Kind::shader);
                output << "shader " << std::quoted(path.filename().generic_u8string()) << '\n';
            } else output << line << '\n';
        }
        writeProjectRecords(destination,output.str());
    }

    fs::path copy(const fs::path& path, Kind kind) {
        if (path.empty()) return {};
        const auto source = fs::absolute(path).lexically_normal();
        auto [entry, added] = targets.try_emplace(std::make_pair(source,kind));
        if (!added) return entry->second;
        if (!projectExists(source) || !source.has_filename())
            throw std::runtime_error("Missing project asset " + source.u8string());
        fs::create_directories(directory);
        auto& target = entry->second;
        // Preserve internal names across saves. Never recycle an asset that
        // could still be referenced by an undo entry in this editor.
        if (source.parent_path() == existingAssets) {
            target = directory / source.filename();
        } else {
            auto id = targets.size();
            do {
                target = directory / fs::u8path(std::to_string(id++) + "-" + source.filename().u8string());
            } while (fs::exists(target) || (!existingAssets.empty() && fs::exists(existingAssets / target.filename())));
        }
        if (kind == Kind::preset) copyPreset(source,target);
        else if (kind == Kind::shader)
            copyShaderSource(source,target,[&](const fs::path& image) { return copy(image,Kind::image); });
        else copyProjectFile(source,target);
        if (kind == Kind::image) {
            try { decodeImage(target); }
            catch (const std::runtime_error&) {
                throw std::runtime_error("Cannot decode project image: " + source.u8string());
            }
        }
        return target;
    }

public:
    explicit Assets(const fs::path& folder, const fs::path& existing = {})
        : directory(folder / "assets"), existingAssets(existing) {}

    AssetRelocation write(Scene& scene, const fs::path& source, const fs::path& output, bool writeRecording) {
        AssetRelocation relocation;
        auto map = [&](fs::path& path, Kind kind) {
            if (path.empty()) return;
            auto staged = copy(path,kind);
            if (!existingAssets.empty()) {
                auto cached = existingAssets / staged.filename();
                if (cached != path) relocation.paths.emplace(path,std::move(cached));
            }
            path = std::move(staged);
        };
        map(scene.settings.projectText,Kind::file);
        map(scene.settings.postprocessShader,Kind::shader);
        mapAssets(scene.objects,&scene.materials,&scene.images,map);
        auto shader = [&](const fs::path& path) { return copy(path,Kind::shader); };
        saveSceneBundle(scene,output,scene.animationTracks(),true,writeRecording,source,shader);
        return relocation;
    }
};

struct StagingFolder {
    fs::path root;
    explicit StagingFolder(const fs::path& parent) : root(parent / (".toyfix-" + newWindowId())) {
        if (!fs::create_directory(root)) throw std::runtime_error("Cannot create project staging folder");
    }
    ~StagingFolder() {
        std::error_code ignored;
        if (!root.empty()) fs::remove_all(root,ignored);
    }
};
}

void AssetRelocation::apply(fs::path& path) const {
    auto it = paths.find(path);
    if (it != paths.end()) path = it->second;
}

void AssetRelocation::apply(std::vector<Object>& objects, Materials* materials, ImageCatalog* images) const {
    mapAssets(objects,materials,images,[&](fs::path& path, Kind) { apply(path); });
}

AssetRelocation stageProject(Scene snapshot, const fs::path& source, const fs::path& output, bool writeRecording,
                             const fs::path& existingAssets) {
    auto moved = Assets(output.parent_path(),existingAssets).write(snapshot,source,output,writeRecording);
    Scene::load(output);
    return moved;
}

fs::path collectProject(Scene snapshot, const fs::path& source, const fs::path& parent,
                        const fs::path& name, bool writeRecording) {
    if (!fs::is_directory(parent)) throw std::runtime_error("Choose an existing folder");
    auto stem = name.stem();
    if (stem.empty() || stem == "." || stem == "..") stem = "Project";
    auto destination = parent / stem;
    for (int n = 2; projectExists(destination) || fs::is_symlink(destination); ++n)
        destination = parent / fs::u8path(stem.u8string() + "-" + std::to_string(n));
    StagingFolder staging(parent);
    const auto output = staging.root / name;
    stageProject(std::move(snapshot),source,output,writeRecording);
#ifdef __ANDROID__
    // A document provider cannot atomically rename a local tree. Publish the
    // scene last so a reader cannot open it before its companions arrive.
    if (isAndroidDocument(parent)) {
        try {
            for (const auto& file : fs::recursive_directory_iterator(staging.root))
                if (file.is_regular_file() && file.path() != output)
                    writeAndroidDocument(destination / file.path().lexically_relative(staging.root),file.path());
            writeAndroidDocument(destination / name,output);
        } catch (...) {
            removeAndroidDocument(destination);
            throw;
        }
        return destination / name;
    }
#endif
    fs::rename(staging.root,destination);
    staging.root.clear();
    return destination / name;
}
