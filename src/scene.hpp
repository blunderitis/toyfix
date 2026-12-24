#pragma once

#include "body_settings.hpp"
#include "material.hpp"
#include "project_language.hpp"
#include "project_settings.hpp"

#include <array>
#include <filesystem>
#include <iosfwd>
#include <memory>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using RecordSet = std::optional<std::set<std::string>>; // Absent means automatic.

struct Vertex {
    float position[3];
    float normal[3];
    float uv[2];
    unsigned point = 0;
};

struct GlBuffer;

struct Batch {
    fs::path texturePath;
    std::array<float, 3> color;
    std::vector<Vertex> vertices; // Face corners, with independent UVs and normals.
    std::vector<unsigned char> faceSizes; // Empty means every face is a triangle.
    size_t drawCount = 0;

    template<class Fn>
    void eachFace(Fn fn) const {
        if (faceSizes.empty()) {
            for (size_t i = 0; i < vertices.size(); i += 3) fn(i, 3);
        } else {
            size_t offset = 0;
            for (int size : faceSizes) {
                fn(offset, size);
                offset += size;
            }
        }
    }
    unsigned texture = 0;
    std::shared_ptr<GlBuffer> gpuVertices;
    std::shared_ptr<const std::vector<Vertex>> skinVertices;
};

using Matrix = std::array<float, 16>;
inline constexpr Matrix identityMatrix{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
Matrix compose(const Matrix& parent, const Matrix& local);
Matrix axisRotation(int axis, float degrees);
Matrix inverseAffine(const Matrix& matrix);

enum class KeyInterpolation { linear, smooth, hold };

struct AnimationKey {
    int frame = 0;
    std::array<float, 3> translate{};
    std::array<float, 3> rotate{};
    std::array<float, 3> scale{1, 1, 1};
    KeyInterpolation interpolation = KeyInterpolation::linear;

    bool operator==(const AnimationKey& other) const {
        return std::tie(frame, translate, rotate, scale, interpolation) ==
               std::tie(other.frame, other.translate, other.rotate, other.scale, other.interpolation);
    }
};

struct AnimationClip {
    unsigned channels = 0; // Translation, rotation, scale bits as authored.
    std::vector<AnimationKey> keys;
    bool smooth = false;
    bool fromCurrent = false;
    bool loop = false;
    std::string owner; // Stable sidecar name of the authoring node.
    bool operator==(const AnimationClip& b) const { return owner==b.owner && channels==b.channels && keys==b.keys && smooth==b.smooth && fromCurrent==b.fromCurrent && loop==b.loop; }
};

AnimationKey sampleAnimation(const std::vector<AnimationKey>& keys, double time,
                             bool smooth = false, const AnimationKey* first = nullptr);
AnimationKey samplePoseClip(const AnimationClip& clip,int frame,double fps);
Matrix animationMatrix(const AnimationKey& key);

enum class LightKind { point, directional, spot, area };

struct Light {
    LightKind kind = LightKind::point;
    std::array<float, 3> color{1, 1, 1};
    float intensity = 1;
    float spotDegrees = 45;
    std::array<float, 2> areaSize{1, 1};
};

inline constexpr int maxSceneLights = 8;



struct Skin;

struct SkinPlacement {
    size_t clip = 0;
    int firstFrame = 0, lastFrame = 0;
    int firstSample = 0, lastSample = 0;
    bool loop = false;
};

struct TapClip { int target; std::string clip; };
struct ReleaseCue { int frame = -1; std::string contact; };

struct NodeTracking {
    int lookAt = -1;
    int follow = -1;
    std::array<float, 3> followOrigin{}; // Target's world position at bind time.
    bool active() const { return lookAt >= 0 || follow >= 0; }
};

struct Object {
    std::string name;
    std::vector<Batch> batches;
    fs::path shaderPath;
    std::shared_ptr<ShaderEffect> shader;
    int parent = -1;
    std::vector<Matrix> poses;

    // Preserve name-based bindings in external animation and interaction files.
    std::string sidecarName;
    const std::string& bindingName() const { return sidecarName.empty() ? name : sidecarName; }
    bool matchesSidecarName(const std::string& key) const {
        return name == key || sidecarName == key;
    }

    std::vector<AnimationKey> animation;
    std::string material;
    std::shared_ptr<const Skin> skin;
    std::optional<SkinPlacement> skinPlacement;
    std::optional<Light> light;
    std::vector<Matrix> cameraProjections;
    std::optional<TapClip> tap;
    std::optional<ReleaseCue> release;
    NodeTracking tracking;
    bool spline = false;
    std::optional<BodySettings> physics;
    bool isCamera() const { return !cameraProjections.empty(); }
    const Matrix& projectionAt(int frame) const {
        return cameraProjections.at(cameraProjections.size() == 1 ? 0 : frame);
    }
    std::optional<bool> smoothShading; // Unset keeps the authored normals.

    const Matrix& basePose(int frame) const {
        return poses.empty() ? identityMatrix : poses.at(poses.size() == 1 ? 0 : frame);
    }
    void validateParent(size_t index) const;
    Matrix localPose(int frame) const;
};

struct Camera {
    Matrix view;
    Matrix projection;
};

struct ViewFocus {
    std::string node;
    std::array<float, 3> point; // Fixed world-space orbit pivot.
    float radius;
    bool framed;

    bool operator==(const ViewFocus& rhs) const {
        return std::tie(node, point, radius, framed) ==
               std::tie(rhs.node, rhs.point, rhs.radius, rhs.framed);
    }
};

struct Navigation {
    float x = 0, y = 0, zoom = 1;
    float yaw = 0, pitch = 0;
    std::optional<ViewFocus> focus;
    std::optional<Matrix> viewOrientation;

    bool operator==(const Navigation& rhs) const {
        return std::tie(x, y, zoom, yaw, pitch, focus, viewOrientation) ==
               std::tie(rhs.x, rhs.y, rhs.zoom, rhs.yaw, rhs.pitch, rhs.focus, rhs.viewOrientation);
    }
};

struct EditorState {
    int frame = 0;
    Navigation navigation;
    std::string selection;
    bool group = false;

    bool operator==(const EditorState& rhs) const {
        return std::tie(frame, navigation, selection, group) ==
               std::tie(rhs.frame, rhs.navigation, rhs.selection, rhs.group);
    }
};

struct RenderRange {
    int first = 0, last = 0;
    bool operator==(const RenderRange& rhs) const { return first == rhs.first && last == rhs.last; }
};

struct RecordedClip {
    std::map<std::string, std::vector<Matrix>> tracks;
    std::map<std::string,RecordedMaterialDriver> drivers;
    size_t propertyRowCount() const {
        size_t rows = 0;
        for (const auto& entry : drivers)
            rows += entry.second.values.empty() ? 1 : entry.second.values.begin()->second.size();
        return rows;
    }
};

struct ClipPlacement {
    std::string clip, node; // A recorded clip carries its own track targets.
    int start = 0;
};

struct Sequence {
    std::map<std::string,MaterialClip> materialClips;
    std::map<std::string, std::shared_ptr<const RecordedClip>> takes;
    std::vector<ClipPlacement> placements;
};

struct Scene {
    static constexpr int maxMovieDimension = 16384;
    ProjectLanguage language = ProjectLanguage::legacy;
    int width, height, start, end;
    double fps;
    std::vector<Object> objects;
    std::vector<Camera> cameras;
    EditorState editor;
    std::map<std::string, AnimationClip> clips;
    Sequence sequence;
    RecordSet recordSet;
    std::string inspectionCamera; // Editor only. Empty selects free viewport navigation.
    bool hasClip(const std::string& name) const {
        return clips.count(name) || sequence.takes.count(name) || sequence.materialClips.count(name);
    }
    int cameraNode(const std::string& name) const;
    int inspectionCameraNode() const { return cameraNode(inspectionCamera); }
    std::string inspectionCameraLabel() const;
    std::optional<ClipPlacement> previewClip; // Editor audition, in local frames.
    int clipDuration(const ClipPlacement& placement) const;
    void validateSequence(const fs::path& source = {}) const;
    // Return the previous clip times for undo.
    decltype(clips) setFrameRate(double rate);
    void syncSequenceMaterials();
    // Winning placements in translation, rotation, scale order. Null means
    // the underlying node supplies that channel.
    using PoseSources = std::array<const ClipPlacement*,3>;
    Matrix sequencePose(const Object& node, int frame, PoseSources* sources = nullptr) const;
    const ClipPlacement* controllingTake(const Object& node, int frame, char mode) const;
    int previewBaseNode = -1; // Read-only editor preview of one node without placements.
    void readSequence(std::istream& in);
    void writeSequence(std::ostream& out) const;
    ProjectSettings settings;
    ImageCatalog images;
    Materials materials;
    ColorPalette palette{};
    std::map<int, std::string> cameraCuts;
    RenderRange renderRange;

    const std::string& renderCameraName(int frame) const;
    Camera renderCamera(int frame, const std::vector<Matrix>& world) const;
    MaterialTracks materialTracks() const;
    size_t materialUseCount(const std::string& name) const;
    void loadStage(std::istream& in, const fs::path& path);
    void writeStage(std::ostream& out) const;
    // A pose being edited in the viewport before it is keyed.
    std::optional<std::pair<int, AnimationKey>> previewKey;

    using AnimationTracks = std::map<std::string, std::vector<AnimationKey>>;
    AnimationTracks animationTracks() const;
    void saveAnimation(const fs::path& path, const AnimationTracks& tracks) const;

    static void collectImages(ImageCatalog& catalog,const Object& object);
    static Scene load(const fs::path& path);
    void save(const fs::path& path) const;
    std::vector<int> poseOrder(const std::map<size_t, size_t>& interactiveLookAt = {}) const;
    std::vector<Matrix> worldPoses(int frame, const std::vector<Matrix>* localOffsets = nullptr) const;
    float time(int frameIndex) const { return static_cast<float>(frameIndex / fps); }
};

