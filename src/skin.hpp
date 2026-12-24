#pragma once

#include "scene.hpp"

struct SkinWeight {
    size_t bone;
    float weight;
};

struct SkinClip {
    std::string name;
    double fps;
    int samples;
    std::vector<Matrix> transforms;
};

// A child node supplies a mesh-local delta to a set of deform bones.
struct SkinControl {
    std::string node;
    Matrix inverseBind;
    std::vector<size_t> bones;
};

struct BindBone {
    std::string name;
    int parent = -1;
    std::array<float,3> pivot{};
    int mode = 0; // Automatic, separate, or merge with parent.
};
struct Skin {
    std::vector<BindBone> skeleton;
    bool autoRagdoll = false;
    std::vector<SkinControl> controls;
    size_t bones = 0;
    std::map<unsigned, std::vector<SkinWeight>> weights;
    std::vector<SkinClip> clips;
};

struct SkinPoseOverride {
    size_t node;
    std::vector<Matrix> palette;
    std::optional<Matrix> releaseWorld;
};

const SkinClip& checkedSkinClip(const Object& object, size_t index);
void readSkins(Scene& scene, std::istream& in);
void writeSkins(const Scene& scene, std::ostream& out);
std::vector<Matrix> skinPalette(const Object& object, int frame, double fps, const SkinPlacement* preview = nullptr);
void applySkinControls(const Scene& scene, size_t mesh, const std::vector<Matrix>& world,
                       std::vector<Matrix>& palette);
void deformSkin(const Skin& skin, const std::vector<Matrix>& palette, std::vector<Vertex>& vertices);
