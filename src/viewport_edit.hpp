#pragma once

#include "renderer.hpp"

struct ScreenAxisDrag {
    float x = 0, y = 0, perspective = 0;

    float amount(float dx, float dy) const;
};

struct ProjectedPoint { float x, y, depth; };

std::optional<ProjectedPoint> projectMeshPoint(const MeshPoint& point, const Matrix& clip, Viewport view);

std::optional<MeshPoint> gridHit(const EditorGrid& grid, const Camera& camera, Viewport view, float x, float y);

Matrix selectionPivot(const std::vector<int>& nodes, const std::vector<Matrix>& world);
Matrix selectionOffset(char mode, char axis, float amount);

struct SelectionTransform {
    SelectionTransform(const Scene& scene, const std::vector<int>& nodes, int frame);
    void apply(Scene& scene, Matrix offset, bool step = false);
    void restore(std::vector<Object>& objects) const;
    bool changed(const Scene& scene) const;

    Matrix pivot;
    std::vector<bool> moving;
private:
    struct Root {
        size_t index;
        Matrix parent, inverse;
        std::vector<Matrix> poses;
    };
    std::vector<Root> roots;
    Matrix steps = identityMatrix;
    int playhead;
};

struct MoveSnapDrag {
    const char* kind = nullptr;
    std::optional<ProjectedPoint> marker;

    void begin(const Scene& scene, size_t edited, const std::vector<Matrix>& world,
               const MeshSelection* selection, bool pose, const Camera& camera,
               Viewport viewport, float x, float y, char lockedAxis, int frame,
               const SelectionTransform* group = nullptr);

    MeshPoint snap(MeshPoint offset, float x, float y);

private:
    struct Target { MeshPoint point; ProjectedPoint screen; bool vertex; };
    Matrix basis, inverse, clip;
    Camera camera;
    EditorGrid grid;
    Viewport view;
    std::optional<MeshPoint> vertexAnchor, origin;
    std::optional<MeshPoint> axis;
    std::vector<Target> targets;
};

Matrix trackballOffset(const Matrix& parentView, float dx, float dy);
MeshPoint viewPlaneMove(const Matrix& parentView, const Matrix& projection, float clipW,
                         float screenX, float screenY);
ScreenAxisDrag projectMoveAxis(const Matrix& parentView, const Matrix& projection,
                               const Matrix& basePose, const Matrix& clipPose,
                               char axis, float ndcX, float ndcY);
std::optional<unsigned> pickMeshPoint(const Object& object, const Matrix& clip,
                                      Viewport view, int x, int y, float scaleX, float scaleY);
int setParentAtFrame(Scene& scene, int node, int parent, int frame);
void clearParentAtFrame(Scene& scene, int node, int frame);
Object duplicateMesh(const Scene& scene, int node, int frame, const BodySettings* body);
struct NodeTransform {
    AnimationKey values;
    std::optional<MeshPoint> meshSize;
    bool hasRotation = false;
    std::string readOnly;
    std::optional<MeshPoint> scaledSize(const MeshPoint& scale) const;
    Matrix updated(const Matrix& base, const AnimationKey& next) const;
};

NodeTransform nodeTransform(const Scene& scene, int index, int frame);
enum class TransformPart { scale, rotation, rotationScale, location, all, origin };
// The caller owns undo, rollback and the GPU upload.
bool applyMeshTransform(Scene& scene, int index, int frame, TransformPart part, MeshPoint origin = {});
void rotateAroundPivot(Matrix& pose, const Matrix& offset);
void transformNode(Scene& scene, const std::string& name, char mode, char axis, float amount,
                   bool localRotation = true);
