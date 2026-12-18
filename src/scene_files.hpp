#pragma once

#include "scene.hpp"
#include "physics_engine.hpp"

class Renderer;

fs::path assignmentsPath(const fs::path& scene, ProjectLanguage language);
void loadAssignments(Renderer& renderer, const fs::path& file, bool strict);
void recoverSceneBundle(const fs::path& scene);
void saveSceneBundle(Scene& scene, const fs::path& path,
                     const Scene::AnimationTracks& tracks, bool writeAnimation, bool writeRecording = false,
                     const fs::path& copyFrom = {}, const AssetCopy& copyShader = {});

// Only paths that actually changed are remapped. Undo may also hold assets
// that are no longer in the scene and must remain available at their old paths.
struct AssetRelocation {
    std::map<fs::path,fs::path> paths;
    void apply(std::vector<Object>& objects, Materials* materials, ImageCatalog* images) const;
    void apply(fs::path& path) const;
};
AssetRelocation stageProject(Scene snapshot, const fs::path& source, const fs::path& output, bool writeRecording,
                             const fs::path& existingAssets = {});
void publishArchive(const fs::path& staged, const fs::path& destination,
                    const fs::path& stage, const fs::path& active);
fs::path collectProject(Scene snapshot, const fs::path& source, const fs::path& parent,
                        const fs::path& name, bool writeRecording);
struct ToyFixConfig {
    std::optional<PhysicsEngine> physicsEngine;

    static ToyFixConfig load(const fs::path& directory);
};
