#include "project_archive.hpp"
#include "app_control.hpp"
#include "project_input.hpp"
#include "scene_files.hpp"

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "../third_party/miniz/miniz.h"

#include <SDL3/SDL.h>
#include <array>
#include <cstring>
#include <mutex>
#include <set>
#include <stdexcept>

namespace {
// Sidecar and shader readers can run later on a recovery worker. Keep the
// boundary alive for as long as any owner still uses the extracted files.
std::mutex rootsMutex;
std::set<fs::path> packedRoots;

bool inside(const fs::path& root, const fs::path& path) {
    auto relative = path.lexically_relative(root);
    return !relative.empty() && *relative.begin() != "..";
}

constexpr char entryPoint[] = "scene.toyfix";
// Bound disk use before extracting any entries, including on mobile.
constexpr mz_uint maxEntries = 65535;
constexpr mz_uint64 maxExpandedBytes = 4ull * 1024 * 1024 * 1024;

struct Zip {
    mz_zip_archive handle{};
    Zip() = default;
    Zip(const Zip&) = delete;
    Zip& operator=(const Zip&) = delete;
    ~Zip() { if (handle.m_pState) mz_zip_end(&handle); }
    void require(mz_bool ok, const std::string& action) {
        if (!ok) throw std::runtime_error(action + ": " + mz_zip_get_error_string(mz_zip_get_last_error(&handle)));
    }
};

fs::path memberPath(const std::string& name) {
    // Treat member names as portable relative paths even when running on Unix.
    if (name.empty() || name.front() == '/' || name.find_first_of("\\:") != std::string::npos ||
        name.find("//") != std::string::npos)
        throw std::runtime_error("Invalid ToyFix archive path");
    auto path = fs::u8path(name);
    for (const auto& part : path) {
        if (part.empty()) continue; // trailing slash on a directory
        const auto text = part.u8string();
        if (text == "." || text == ".." || text.back() == '.' || text.back() == ' ' || text.find_first_of("<>\"|?*") != std::string::npos)
            throw std::runtime_error("Invalid ToyFix archive path: " + name);
        auto stem = text.substr(0,text.find('.'));
        for (auto& ch : stem) ch = char(SDL_toupper(static_cast<unsigned char>(ch)));
        if (stem == "NUL" || stem == "CON" || stem == "PRN" || stem == "AUX" ||
            (stem.size() == 4 && (stem.substr(0,3) == "COM" || stem.substr(0,3) == "LPT") && SDL_isdigit(stem[3])))
            throw std::runtime_error("Reserved archive filename: " + name);
    }
    return path;
}

void extract(const fs::path& document, const fs::path& folder) {
    Zip zip;
    auto* reader = &zip.handle;
    zip.require(mz_zip_reader_init_file(reader,document.u8string().c_str(),0),"Cannot open ToyFix archive");
    const auto count = mz_zip_reader_get_num_files(reader);
    if (count > maxEntries) throw std::runtime_error("Too many files in ToyFix archive");
    mz_uint64 remaining = maxExpandedBytes;
    for (mz_uint i=0; i<count; ++i) {
        mz_zip_archive_file_stat stat{};
        zip.require(mz_zip_reader_file_stat(reader,i,&stat),"Cannot read ToyFix archive entry");
        if (mz_zip_reader_get_filename(reader,i,nullptr,0) != std::strlen(stat.m_filename)+1 ||
            (stat.m_external_attr >> 16 & 0170000) == 0120000 || !stat.m_is_supported)
            throw std::runtime_error("Unsupported ToyFix archive entry");
        const auto output = folder / memberPath(stat.m_filename);
        if (stat.m_is_directory) continue;
        if (stat.m_uncomp_size > remaining) throw std::runtime_error("ToyFix archive exceeds the extraction limit");
        remaining -= stat.m_uncomp_size;
        fs::create_directories(output.parent_path());
        if (fs::exists(output)) throw std::runtime_error("Duplicate ToyFix archive entry: " + std::string(stat.m_filename));
        zip.require(mz_zip_reader_extract_to_file(reader,i,output.u8string().c_str(),0),
                    "Cannot extract " + std::string(stat.m_filename));
    }
    if (!fs::is_regular_file(folder / entryPoint)) throw std::runtime_error("ToyFix archive is missing scene.toyfix");
}

void compressProject(const fs::path& folder, const fs::path& output) {
    Zip zip;
    auto* writer = &zip.handle;
    zip.require(mz_zip_writer_init_file(writer,output.u8string().c_str(),0),"Cannot create ToyFix archive");
    mz_uint64 remaining = maxExpandedBytes;
    mz_uint count = 0;
    for (const auto& item : fs::recursive_directory_iterator(folder)) {
        if (!item.is_regular_file()) continue;
        const auto name = item.path().lexically_relative(folder).generic_u8string();
        memberPath(name);
        const auto size = item.file_size();
        if (++count > maxEntries || size > remaining || name.size() >= MZ_ZIP_MAX_ARCHIVE_FILENAME_SIZE)
            throw std::runtime_error("Project exceeds ZIP limits. Use Collect unpacked to save a folder.");
        remaining -= size;
        zip.require(mz_zip_writer_add_file(writer,name.c_str(),item.path().u8string().c_str(),nullptr,0,MZ_BEST_SPEED),
                    "Cannot pack " + name);
    }
    zip.require(mz_zip_writer_finalize_archive(writer),"Cannot finish ToyFix archive");
    zip.require(mz_zip_writer_end(writer),"Cannot close ToyFix archive");
}
} // namespace

fs::path projectAsset(const fs::path& directory, const fs::path& reference) {
    if (reference.u8string().find('\0') != std::string::npos)
        throw std::runtime_error("Invalid asset path");
    const auto target = (directory / reference).lexically_normal();
    std::lock_guard lock(rootsMutex);
    if (packedRoots.empty() || directory.empty()) return target;
    const auto base = fs::absolute(directory).lexically_normal();
    for (const auto& root : packedRoots) {
        if (inside(root, base) &&
            (reference.has_root_path() || !inside(root, (base / reference).lexically_normal())))
            throw std::runtime_error("Asset outside packed project: " + reference.u8string());
    }
    return target;
}

struct ProjectFiles::Workspace {
    fs::path root, assetRoot;
    Workspace() {
#ifdef __ANDROID__
        const char* storage = SDL_GetAndroidCachePath();
        if (!storage) throw std::runtime_error("Cannot access private project storage");
        const auto parent = fs::path(storage);
#else
        const auto parent = fs::temp_directory_path();
#endif
        root = parent / ("toyfix-" + newWindowId());
        if (!fs::create_directory(root)) throw std::runtime_error("Cannot create ToyFix working folder");
        try {
#ifndef _WIN32
            fs::permissions(root,fs::perms::owner_all);
#endif
            assetRoot = fs::absolute(root / "project").lexically_normal();
            std::lock_guard lock(rootsMutex);
            packedRoots.insert(assetRoot);
        } catch (...) {
            std::error_code ignored;
            fs::remove_all(root, ignored);
            throw;
        }
    }
    ~Workspace() {
        {
            std::lock_guard lock(rootsMutex);
            packedRoots.erase(assetRoot);
        }
        std::error_code ignored;
        fs::remove_all(root,ignored);
    }
};

ProjectFiles::ProjectFiles(const fs::path& document) : source(document) {
    recoverSceneBundle(document);
    {
        ProjectInput input(document,std::ios::binary);
        std::array<char,2> signature{};
        if (!input.read(signature.data(),signature.size()) || signature[0]!='P' || signature[1]!='K') return;
    }
    workspace = std::make_shared<Workspace>();
    auto archive = document;
#ifdef __ANDROID__
    if (isAndroidDocument(document)) {
        archive = workspace->root / "input.zip";
        copyProjectFile(document,archive);
    }
#endif
    const auto folder = workspace->root / "project";
    extract(archive,folder);
    source = folder / entryPoint;
#ifdef __ANDROID__
    if (archive != document) fs::remove(archive);
#endif
}

namespace {
// Both explicit saves and recovery publish only a complete, verified ZIP.
struct PendingArchive {
    fs::path stage, pending;
    PendingArchive(const fs::path& root, const fs::path& destination)
        : stage(root / newWindowId()),
          pending(destination.parent_path() / (".toyfix-" + newWindowId() + ".tmp")) {
#ifdef __ANDROID__
        if (isAndroidDocument(destination)) pending = root.parent_path() / pending.filename();
#endif
        if (!fs::create_directory(stage)) throw std::runtime_error("Cannot stage ToyFix project");
    }

    ~PendingArchive() {
        std::error_code ec;
        fs::remove_all(stage,ec);
        fs::remove(pending,ec);
    }

    AssetRelocation write(Scene snapshot, const fs::path& source, bool writeRecording, const fs::path& assets = {}) {
        auto moved = stageProject(std::move(snapshot),source,stage / entryPoint,writeRecording,assets);
        compressProject(stage,pending);
        Zip zip;
        zip.require(mz_zip_reader_init_file(&zip.handle,pending.u8string().c_str(),0),"Cannot reopen staged archive");
        zip.require(mz_zip_validate_archive(&zip.handle,0),"Cannot verify staged archive");
        return moved;
    }
};
}

void ProjectFiles::writeDraft(Scene snapshot, const fs::path& source, const fs::path& destination, bool writeRecording) {
    PendingArchive archive(destination.parent_path(),destination);
    archive.write(std::move(snapshot),source,writeRecording);
    fs::rename(archive.pending,destination);
}

AssetRelocation ProjectFiles::savePacked(Scene& scene, const fs::path& destination, bool writeRecording) {
    auto cache = workspace ? workspace : std::make_shared<Workspace>();
    const auto active = cache->root / "project";
    PendingArchive archive(cache->root,destination);
    auto moved = archive.write(scene,source,writeRecording,active / "assets");
    auto next = active / entryPoint;
    publishArchive(archive.pending,destination,archive.stage,active);
    workspace = std::move(cache);
    source = std::move(next);
    if (!moved.paths.empty()) {
        moved.apply(scene.settings.projectText);
        moved.apply(scene.settings.postprocessShader);
        moved.apply(scene.objects,&scene.materials,&scene.images);
    }
    return moved;
}
