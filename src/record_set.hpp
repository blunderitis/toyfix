#pragma once
#include "scene.hpp"
#include "physics_engine.hpp"

struct InteractiveSpec;
struct RecordCandidates {
    std::map<std::string,std::string> reasons;
    std::string ragdoll, hint;
    std::set<std::string> resolve(const RecordSet& choice) const;
};
RecordCandidates recordCandidates(const Scene&, const fs::path&, const InteractiveSpec&, std::optional<PhysicsEngine>);
void writeInteractiveSidecar(const fs::path& original, const fs::path& staged, const RecordSet* changedSet,
                             const AssetCopy& copyShader = {});
