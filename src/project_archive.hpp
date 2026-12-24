#pragma once

#include <filesystem>
#include <memory>

// Resolve a serialized reference relative to the file containing it.
// Only loose projects can share assets outside their project folder.
std::filesystem::path projectAsset(const std::filesystem::path& directory,
                                   const std::filesystem::path& reference);

struct Scene;
struct AssetRelocation;

// The editor exposes the document path to the user. Scene readers, scripts and
// assets use the working path for as long as this project is open.
class ProjectFiles {
    struct Workspace;
    std::shared_ptr<Workspace> workspace;
    std::filesystem::path source;

public:
    explicit ProjectFiles(const std::filesystem::path& document);
    const std::filesystem::path& scenePath() const { return source; }
    bool packed() const { return bool(workspace); }
    static void writeDraft(Scene snapshot, const std::filesystem::path& source,
                           const std::filesystem::path& destination, bool writeRecording);
    AssetRelocation savePacked(Scene& scene, const std::filesystem::path& destination, bool writeRecording);
};
