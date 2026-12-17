#pragma once

#include "scene.hpp"
#include "physics_engine.hpp"

class Renderer;

fs::path assignmentsPath(const fs::path& scene, ProjectLanguage language);
void loadAssignments(Renderer& renderer, const fs::path& file, bool strict);
void saveSceneBundle(Scene& scene, const fs::path& path,
                     const Scene::AnimationTracks& tracks, bool writeAnimation, bool writeRecording = false,
                     const fs::path& copyFrom = {}, const AssetCopy& copyShader = {});
fs::path collectProject(Scene snapshot, const fs::path& source, const fs::path& parent,
                        const fs::path& name, bool writeRecording);
struct ToyFixConfig {
    std::optional<PhysicsEngine> physicsEngine;

    static ToyFixConfig load(const fs::path& directory);
};
