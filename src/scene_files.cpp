#include "project_input.hpp"
#include "material_files.hpp"
#include "scene_files.hpp"
#include "record_set.hpp"
#include "interactive_scene.hpp"
#include "app_control.hpp"
#include "renderer.hpp"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

fs::path assignmentsPath(const fs::path& scene, ProjectLanguage language) { return projectFile(scene,"shaders",language); }

namespace {
void saveAssignments(const Scene& scene, const fs::path& file) {
    std::ostringstream out;
    bool records=scene.language!=ProjectLanguage::legacy;
    if(records) out<<"TOYFIX_ASSIGNMENTS 1\n";
    for (const auto& object : scene.objects) {
        if (object.shaderPath.empty()) continue;
        auto relative = object.shaderPath.lexically_relative(file.parent_path());
        if(records) out<<"assign ";
        out << std::quoted(object.name) << ' '
            << std::quoted((relative.empty() ? object.shaderPath : relative).generic_u8string()) << '\n';
    }
    writeProjectRecords(file,out.str());
}

} // namespace

void loadAssignments(Renderer& renderer, const fs::path& file, bool strict) {
    if (!projectExists(file)) return;
    bool records=renderer.scene.language!=ProjectLanguage::legacy;
    std::istringstream in(readProjectRecords(file,"TOYFIX_ASSIGNMENTS 1"));
    std::string tag;
    if(records) std::getline(in,tag);
    std::string name, path;
    while (in >> std::ws && in.peek() != EOF) {
        if(records && (!(in>>tag) || tag!="assign")) throw std::runtime_error("Expected shader assignment");
        if (!(in >> std::quoted(name) >> std::quoted(path)))
            throw std::runtime_error("Malformed shader assignments: " + file.u8string());
        auto& objects = renderer.scene.objects;
        auto it = std::find_if(objects.begin(), objects.end(),
                               [&](const Object& object) { return object.name == name; });
        if (it == objects.end() || !it->material.empty()) continue;
        try { renderer.assign(*it, (file.parent_path() / fs::u8path(path)).lexically_normal()); }
        catch (const std::exception& error) {
            if (strict) throw;
            std::cerr << path << ": " << error.what() << '\n';
        }
    }
}


namespace {
struct BundleFile {
    fs::path destination, staged, backup;
    bool hadOriginal = false;
    bool installed = false;
    bool keepBackup = false;
    bool removeOnly = false;
};

class BundleSave {
    std::vector<BundleFile> files;
public:
    void add(fs::path destination, fs::path staged, bool removeOnly = false) {
        auto backup = staged;
        backup += ".backup";
        files.push_back({std::move(destination), std::move(staged), std::move(backup), false, false, false, removeOnly});
    }

    ~BundleSave() {
        for (const auto& file : files) {
            std::error_code ignored;
            fs::remove(file.staged, ignored);
            auto temporary = file.staged;
            temporary += ".tmp";
            fs::remove(temporary, ignored);
            if (!file.keepBackup) fs::remove(file.backup, ignored);
        }
    }

    void publish() {
        // Back up every original before making the first replacement. The
        // staged paths are siblings so each replacement stays on one volume.
        for (auto& file : files) {
#ifdef __ANDROID__
            if (isAndroidDocument(file.destination)) {
                file.hadOriginal = projectExists(file.destination);
                if (file.hadOriginal) copyProjectFile(file.destination,file.backup);
                continue;
            }
#endif
            const auto status = fs::symlink_status(file.destination);
            file.hadOriginal = fs::exists(status);
            if (!file.hadOriginal) continue;
            if (!fs::is_regular_file(status))
                throw std::runtime_error("Cannot replace non-file " + file.destination.u8string());
            fs::copy_file(file.destination, file.backup);
        }
        try {
            for (auto& file : files) {
#ifdef __ANDROID__
                if (isAndroidDocument(file.destination)) {
                    // A provider can fail after truncating its output stream.
                    file.installed = true;
                    if (file.removeOnly) removeAndroidDocument(file.destination);
                    else writeAndroidDocument(file.destination,file.staged);
                    continue;
                }
#endif
                if (file.removeOnly) fs::remove(file.destination);
                else fs::rename(file.staged, file.destination);
                file.installed = true;
            }
        } catch (const std::exception& error) {
            std::string recovery;
            for (auto it = files.rbegin(); it != files.rend(); ++it) {
                if (!it->installed) continue;
                std::error_code failure;
#ifdef __ANDROID__
                if (isAndroidDocument(it->destination)) {
                    try {
                        if (it->hadOriginal) writeAndroidDocument(it->destination,it->backup);
                        else removeAndroidDocument(it->destination);
                    } catch (const std::exception& e) {
                        it->keepBackup = it->hadOriginal;
                        recovery += "\n"+std::string(e.what());
                        if (it->keepBackup) recovery += "\nOriginal saved at "+it->backup.u8string();
                    }
                    continue;
                }
#endif
                if (it->hadOriginal) fs::rename(it->backup, it->destination, failure);
                else fs::remove(it->destination, failure);
                if (failure) {
                    it->keepBackup = it->hadOriginal;
                    recovery += "\nCould not restore " + it->destination.u8string() + ": " + failure.message();
                    if (it->keepBackup) recovery += "\nOriginal saved at " + it->backup.u8string();
                }
            }
            throw std::runtime_error(std::string(error.what()) + recovery);
        }
    }
};

#ifdef __ANDROID__
// Imported pixels live in local storage until the user saves. Both the scene
// and its image catalog must then reference the copy in the granted folder.
class ImportedTexturePaths {
    std::vector<std::pair<fs::path*, fs::path>> changes;
    bool applied = false;
public:
    void stage(Scene& scene, const fs::path& project, const fs::path& staged, BundleSave& bundle) {
        if (!isAndroidDocument(project)) return;
        const auto assetRoot = project.parent_path() / "fbx-assets";
        const auto folder = assetRoot / newWindowId();
        std::map<fs::path, fs::path> targets;
        for (auto& [id, source] : scene.images) {
            const auto root = source.parent_path().parent_path();
            if (root.filename() != "fbx-assets" || source.extension() != ".ppm") continue;
            // A regular file under a virtual document path is a local import,
            // even when it happens to sit beneath the destination's grant.
            if (root == assetRoot && !fs::is_regular_file(source)) continue;
            const auto target = folder / (std::to_string(id) + ".ppm");
            const auto temp = fs::path(staged) += ".image-" + std::to_string(id);
            if (projectExists(target)) throw std::runtime_error("Imported texture destination already exists");
            bundle.add(target, temp);
            copyProjectFile(source, temp);
            targets.emplace(source, target);
            changes.emplace_back(&source, target);
        }
        for (auto& node : scene.objects)
            for (auto& batch : node.batches) {
                auto it = targets.find(batch.texturePath);
                if (it != targets.end()) changes.emplace_back(&batch.texturePath, it->second);
            }
        for (auto& [path, replacement] : changes) path->swap(replacement);
        applied = true;
    }
    void commit() { applied = false; }
    ~ImportedTexturePaths() {
        if (applied)
            for (auto& [path, original] : changes) path->swap(original);
    }
};
#endif

} // namespace

void saveSceneBundle(Scene& scene, const fs::path& path,
                     const Scene::AnimationTracks& tracks, bool writeAnimation, bool writeRecording,
                     const fs::path& copyFrom, const AssetCopy& copyShader) {
#ifdef __ANDROID__
    if (isAndroidDocument(path)) fs::create_directories(path.parent_path());
#endif
    auto staged = path;
    staged += "." + newWindowId() + ".pending";
    BundleSave bundle;
#ifdef __ANDROID__
    ImportedTexturePaths textures;
    textures.stage(scene, path, staged, bundle);
#endif
    const auto catalog = projectFile(path,"images",scene.language);
    if (!scene.images.empty() || projectExists(catalog)) {
        const auto temp = projectFile(staged,"images",scene.language);
        bundle.add(catalog,temp);
        writeProjectImages(scene.images,temp);
    }
    const auto manifest = projectFile(path,"mat",scene.language);
    if (!scene.materials.empty() || projectExists(manifest)) {
        const auto temp = projectFile(staged,"mat",scene.language);
        bundle.add(manifest, temp);
        writeProjectMaterials(scene.materials, temp);
    }
    const auto assignments = assignmentsPath(path,scene.language);
    const bool writeAssignments = projectExists(assignments) ||
        std::any_of(scene.objects.begin(), scene.objects.end(),
                    [](const Object& node) { return !node.shaderPath.empty(); });
    if (writeAssignments) bundle.add(assignments, assignmentsPath(staged,scene.language));
    if (writeAnimation) bundle.add(projectFile(path,"animation",scene.language), projectFile(staged,"animation",scene.language));
    const auto source = copyFrom.empty() ? path : copyFrom;
    if (scene.language!=ProjectLanguage::legacy && !copyFrom.empty()) {
        auto script=projectFile(source,"inter",scene.language);
        auto temp=projectFile(staged,"inter",scene.language);
        auto dest=projectFile(path,"inter",scene.language);
        if(projectExists(script)) { bundle.add(dest,temp); copyProjectFile(script,temp); }
        else if(projectExists(dest)) bundle.add(dest,temp,true);
    }
    for (const std::string suffix : {".inter", ".ragdoll", ".scm"}) {
        if(scene.language!=ProjectLanguage::legacy) continue;
        const bool interactive = suffix == ".inter";
        if (copyFrom.empty() && !(interactive && writeRecording)) continue;
        const auto original = fs::path(source) += suffix;
        const auto destination = fs::path(path) += suffix;
        const auto temp = fs::path(staged) += suffix;
        if (projectExists(original) || (interactive && writeRecording)) {
            bundle.add(destination, temp);
            if (interactive) {
                writeInteractiveSidecar(original, temp, writeRecording ? &scene.recordSet : nullptr, copyShader);
                const auto result = InteractiveSpec::load(temp);
                if (writeRecording && result.recordNodes != scene.recordSet)
                    throw std::runtime_error("Cannot serialize the recording set");
            } else copyProjectFile(original, temp);
        } else if (projectExists(destination)) bundle.add(destination, temp, true);
    }
    bundle.add(path, staged);
    scene.save(staged);
    if (writeAssignments) saveAssignments(scene, assignmentsPath(staged,scene.language));
    if (writeAnimation) scene.saveAnimation(staged, tracks);
    bundle.publish();
#ifdef __ANDROID__
    textures.commit();
#endif
}

namespace {
std::string_view trimConfig(std::string_view value) {
    const auto start = value.find_first_not_of(" \t\r");
    if (start == std::string_view::npos) return {};
    return value.substr(start, value.find_last_not_of(" \t\r") - start + 1);
}

}

ToyFixConfig ToyFixConfig::load(const fs::path& directory) {
    ToyFixConfig config;
    std::ifstream input(directory / "ToyFix.cfg");
    std::string line;
    bool firstLine = true;
    while (std::getline(input, line)) {
        std::string_view entry(line);
        if (firstLine && entry.substr(0, 3) == "\xef\xbb\xbf") entry.remove_prefix(3);
        firstLine = false;
        const auto equals = entry.find('=');
        if (equals == std::string_view::npos) continue;
        const auto key = trimConfig(entry.substr(0, equals));
        auto value = trimConfig(entry.substr(equals + 1));
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
            value = value.substr(1, value.size() - 2);
        if (key == "physics_engine") {
            config.physicsEngine = parsePhysicsEngine(value);
        }
    }
    return config;
}
