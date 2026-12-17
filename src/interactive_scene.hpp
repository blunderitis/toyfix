#pragma once

#include "scene.hpp"
#include "interactive_physics.hpp"

#include <cmath>
#include <fstream>
#include <locale>
#include <sstream>
#include <map>
#include <set>
#include <stdexcept>

struct InteractiveSpec {
    static constexpr size_t maxColliders = 128;
    struct Channel {
        std::string target, initial;
        std::vector<std::pair<std::string, fs::path>> looks;
    };
    struct Click {
        std::string cycle, play, target;
        int step = 0;
    };

    struct MaterialDriver {
        std::string hinge, clip;
        std::optional<std::array<float, 2>> angles;
        std::optional<std::array<int, 2>> frames;
    };

    std::map<std::string, MaterialDriver> materialDrivers;
    HingeMaterialDriver resolveMaterialDriver(const Scene& scene, const std::string& material) const;
    std::string describeMaterialDriver(const Scene& scene, const std::string& material) const;
    struct Rule { std::string when, condition, actions; };
    std::map<std::string, std::string> inputs, state;
    std::vector<std::pair<std::string, Rule>> rules;
    RecordSet recordNodes;
    std::map<std::string,std::set<std::string>> playTargets() const;
    struct Settle {
        std::string play, aimAt;
        int blendMs = 0, durationMs = 0;
        std::optional<int> waitMs;
    };
    std::map<std::string, std::string> starts, contacts;
    std::map<std::string, Settle> settles;
    std::map<std::string, std::string> lookAt;
    std::map<std::string, Channel> channels;
    std::map<std::string, PhysicsCollider> physics;
    bool explicitPhysicsEngine = false;
    double physicsSpeed = 1.0;
    PhysicsEngine physicsEngine = PhysicsEngine::qu3e;
    PhysicsEngine effectiveEngine(std::optional<PhysicsEngine> overrideEngine, bool generatedRagdoll) const {
        return overrideEngine.value_or(generatedRagdoll && physics.empty() ? PhysicsEngine::bullet3 : physicsEngine);
    }
    std::map<std::string, Click> clicks, releases;

    std::vector<std::pair<size_t,size_t>> orderedLookAt(const Scene& scene) const;
    const PhysicsCollider* colliderFor(const Object& node) const;
    std::set<size_t> addBodies(InteractivePhysics& simulation, const Scene& scene, int frame) const;
    void applySceneEdits(const Scene& scene);

    // The scene sidecar uses a deliberately small YAML schema of block
    // mappings and plain scalars. Mapping order defines the channel order.
    static InteractiveSpec load(const fs::path& path, std::map<size_t, fs::path>* lookLines = nullptr);
};
