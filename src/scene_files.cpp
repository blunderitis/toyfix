#include "project_archive.hpp"
#include "project_input.hpp"
#include "material_files.hpp"
#include "scene_files.hpp"
#include "record_set.hpp"
#include "interactive_scene.hpp"
#include "app_control.hpp"
#include "renderer.hpp"

#include "file_lock.hpp"
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "../third_party/miniz/miniz.h"

#include <algorithm>
#include <array>
#include <set>
#include <fstream>
#include <functional>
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
        try { renderer.assign(*it, projectAsset(file.parent_path(), fs::u8path(path))); }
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

fs::path pendingScene(const fs::path& path, const std::string& id) {
    return fs::path(path) += "." + id + ".pending";
}

bool localScene(const fs::path& path) {
#ifdef __ANDROID__
    if (isAndroidDocument(path)) return false;
#endif
    return !path.empty();
}

bool companionSuffix(const std::string& suffix) {
    if (suffix == ".inter") return true;
    for (auto language : {ProjectLanguage::legacy,ProjectLanguage::yaml,ProjectLanguage::scheme})
        for (auto kind : {"images","mat","shaders","animation"})
            if (projectFile({},kind,language) == suffix) return true;
    return false;
}

// Only roll back a companion if it still matches what this save wrote.
// An external editor may have changed it before ToyFix reopened the scene.
mz_ulong fileChecksum(const fs::path& path) {
    std::ifstream input(path,std::ios::binary);
    std::array<unsigned char,16384> buffer;
    mz_ulong crc = MZ_CRC32_INIT;
    while (input.read(reinterpret_cast<char*>(buffer.data()),buffer.size()) || input.gcount())
        crc = mz_crc32(crc,buffer.data(),input.gcount());
    if (!input.eof() || input.bad()) throw std::runtime_error("Cannot verify " + path.u8string());
    return crc;
}

// A plain project spans several renames. The main scene is always installed
// last, so its pending file distinguishes an interrupted save from a complete
// save interrupted during cleanup. Never read arbitrary paths from the journal.
class SaveJournal {
    fs::path scene, marker, lockPath;
    FileLock lock;

    static fs::path lockFile(fs::path marker) {
        marker += ".lock";
        const auto status = fs::symlink_status(marker);
        if (fs::exists(status) && (!fs::is_regular_file(status) || fs::file_size(marker) != 0))
            throw std::runtime_error("Cannot use project lock file: " + marker.u8string());
        return marker;
    }
public:
    explicit SaveJournal(const fs::path& path)
        : scene(path), marker(fs::path(path) += ".saving"),
          lockPath(lockFile(marker)), lock(lockPath) {
        if (!lock.acquired()) throw std::runtime_error("Cannot lock project for saving: " + scene.u8string());
    }

#ifndef _WIN32
    ~SaveJournal() {
        std::error_code ec;
        fs::remove(lockPath,ec);
    }
#endif

    void begin(const std::string& id, const std::vector<BundleFile>& files) {
        const auto temporary = fs::path(files.back().staged) += ".tmp";
        std::ofstream out;
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out.open(temporary);
        out << "TOYFIX_SAVE 1 " << id << '\n';
        for (const auto& file : files) {
            if (file.destination == scene) continue;
            const auto suffix = file.destination.u8string().substr(scene.u8string().size());
            if (!companionSuffix(suffix)) throw std::runtime_error("Unexpected project file " + suffix);
            out << suffix << ' ' << file.hadOriginal << ' ' << fileChecksum(file.staged) << '\n';
        }
        out.close();
        fs::rename(temporary,marker);
    }

    void finish() {
        std::error_code ec;
        fs::remove(marker,ec);
    }

    void recover() {
        auto status = fs::symlink_status(marker);
        if (!fs::exists(status)) return;
        const std::runtime_error invalid("Cannot recover interrupted save: " + marker.u8string());
        if (!fs::is_regular_file(status)) throw invalid;
        std::ifstream in(marker);
        std::string magic, id, suffix;
        int version;
        if (!(in >> magic >> version >> id) || magic != "TOYFIX_SAVE" || version != 1 || !validWindowId(id))
            throw invalid;
        auto pending = pendingScene(scene,id);
        const auto pendingStatus = fs::symlink_status(pending);
        const bool rollback = fs::exists(pendingStatus);
        if (rollback && !fs::is_regular_file(pendingStatus)) throw invalid;
        std::vector<BundleFile> files;
        std::set<std::string> seen;
        while (in >> std::ws && in.peek() != EOF) {
            bool existed;
            mz_ulong checksum;
            if (!(in >> suffix >> existed >> checksum) || !companionSuffix(suffix)) throw invalid;
            if (!seen.insert(suffix).second) throw invalid;
            auto staged = fs::path(pending) += suffix;
            BundleFile file{fs::path(scene) += suffix,staged,fs::path(staged) += ".backup",existed};
            // A second interruption can leave an already restored file with
            // its backup consumed or its new contents moved back to staging.
            file.installed = rollback && !fs::exists(staged) && (!existed || fs::exists(file.backup));
            if (file.installed) {
                if (existed && !fs::is_regular_file(fs::symlink_status(file.backup))) throw invalid;
                if (!fs::is_regular_file(fs::symlink_status(file.destination)) || fileChecksum(file.destination) != checksum)
                    throw std::runtime_error("Cannot recover automatically. File changed after save: " +
                                             file.destination.u8string());
            }
            files.push_back(std::move(file));
        }
        if (in.bad() || files.empty()) throw invalid;
        in.close();
        for (const auto& file : files) {
            if (!file.installed) continue;
            if (file.hadOriginal) fs::rename(file.backup,file.destination);
            else fs::rename(file.destination,file.staged);
        }
        fs::remove(marker);
        for (const auto& file : files) {
            fs::remove(file.staged);
            fs::remove(file.backup);
        }
        fs::remove(pending);
        fs::remove(fs::path(pending) += ".backup");
    }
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

    void publish(const std::function<void()>& commit = {}, const std::string& id = {}) {
        std::optional<SaveJournal> journal;
        if (!id.empty() && localScene(files.back().destination)) {
            journal.emplace(files.back().destination);
            journal->recover();
        }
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
        const bool journaled = journal && files.size() > 1;
        if (journaled) journal->begin(id,files);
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
            if (commit) commit();
            if (journaled) journal->finish();
        } catch (const std::exception& error) {
            if (journaled) {
                // Leave staging and backups intact if recovery itself fails.
                files.clear();
                journal->recover();
                throw;
            }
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

void recoverSceneBundle(const fs::path& scene) {
    if (localScene(scene) && fs::exists(fs::symlink_status(fs::path(scene) += ".saving")))
        SaveJournal(scene).recover();
}

void publishArchive(const fs::path& staged, const fs::path& destination,
                    const fs::path& stage, const fs::path& active) {
    // Update the working files as part of the same transaction. If the
    // document cannot be replaced, Interactive must see the previous script.
    BundleSave bundle;
    fs::create_directories(active / "assets");
    for (const auto& file : fs::recursive_directory_iterator(stage)) {
        if (!file.is_regular_file()) continue;
        const auto target = active / file.path().lexically_relative(stage);
        if (target.parent_path() != active && fs::exists(target)) continue;
        bundle.add(target,file.path());
    }
#ifdef __ANDROID__
    if (isAndroidDocument(destination)) {
        // Providers may truncate before reporting failure. Use the same
        // backup and recovery path as unpacked projects.
        bundle.add(destination,staged);
        bundle.publish();
        return;
    }
#endif
    const auto status = fs::symlink_status(destination);
    if (fs::exists(status) && !fs::is_regular_file(status))
        throw std::runtime_error("Cannot replace non-file " + destination.u8string());
    bundle.publish([&]{ fs::rename(staged,destination); });
}

void saveSceneBundle(Scene& scene, const fs::path& path,
                     const Scene::AnimationTracks& tracks, bool writeAnimation, bool writeRecording,
                     const fs::path& copyFrom, const AssetCopy& copyShader) {
#ifdef __ANDROID__
    if (isAndroidDocument(path)) fs::create_directories(path.parent_path());
#endif
    const auto id = newWindowId();
    auto staged = pendingScene(path,id);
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
    bundle.publish({},copyFrom.empty() ? id : std::string{});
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
