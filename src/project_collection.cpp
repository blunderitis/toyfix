#include "scene_files.hpp"
#include "app_control.hpp"
#include "project_input.hpp"
#include "shader_source.hpp"

#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace {
// Allocate a single portable name per source, even when two different
// directories contain e.g. diffuse.png or a shader is used by several looks.
class Assets {
    fs::path directory;
    enum class Kind { file, shader, preset };
    std::map<std::pair<fs::path,Kind>,fs::path> targets;

    void copyPreset(const fs::path& source, const fs::path& destination) {
        std::istringstream input(readProjectRecords(source,"TOYFIX_MATERIAL 1"));
        std::ostringstream output;
        std::string line;
        while (std::getline(input,line)) {
            std::istringstream row(line);
            std::string key, value;
            if (row >> key && key == "shader" && row >> std::quoted(value) && !value.empty()) {
                auto path = copy(source.parent_path() / fs::u8path(value),Kind::shader);
                output << "shader " << std::quoted(path.filename().generic_u8string()) << '\n';
            } else output << line << '\n';
        }
        writeProjectRecords(destination,output.str());
    }

    fs::path copy(const fs::path& path, Kind kind = Kind::file) {
        if (path.empty()) return {};
        const auto source = fs::absolute(path).lexically_normal();
        auto [entry, added] = targets.try_emplace(std::make_pair(source,kind));
        if (!added) return entry->second;
        if (!projectExists(source) || !source.has_filename())
            throw std::runtime_error("Missing project asset " + source.u8string());
        fs::create_directories(directory);
        auto& target = entry->second;
        target = directory / fs::u8path(std::to_string(targets.size()) + "-" + source.filename().u8string());
        if (kind == Kind::preset) copyPreset(source,target);
        else if (kind == Kind::shader)
            copyShaderSource(source,target,[&](const fs::path& image) { return copy(image); });
        else copyProjectFile(source,target);
        return target;
    }

public:
    explicit Assets(const fs::path& folder) : directory(folder / "assets") {}

    void write(Scene& scene, const fs::path& source, const fs::path& output, bool writeRecording) {
        auto shader = [&](const fs::path& path) { return copy(path,Kind::shader); };
        scene.settings.projectText = copy(scene.settings.projectText);
        scene.settings.postprocessShader = shader(scene.settings.postprocessShader);
        for (auto& [id,image] : scene.images) image = copy(image);
        for (auto& object : scene.objects) {
            object.shaderPath = shader(object.shaderPath);
            for (auto& batch : object.batches) batch.texturePath = copy(batch.texturePath);
        }
        for (auto& [name,material] : scene.materials) {
            material.presetPath = copy(material.presetPath,Kind::preset);
            material.presetShader = shader(material.presetShader);
            material.shaderPath = shader(material.shaderPath);
            material.absolutePresetPath = material.absoluteShaderPath = false;
        }
        saveSceneBundle(scene,output,scene.animationTracks(),true,writeRecording,source,shader);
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
    Assets(staging.root).write(snapshot,source,output,writeRecording);
    Scene::load(output);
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
