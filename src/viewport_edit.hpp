#pragma once

#include "renderer.hpp"

struct ScreenAxisDrag {
    float x = 0, y = 0, perspective = 0;

    float amount(float dx, float dy) const;
};

struct ProjectedPoint { float x, y, depth; };

std::optional<ProjectedPoint> projectMeshPoint(const MeshPoint& point, const Matrix& clip, Viewport view);

struct VertexSnapDrag {
    std::optional<ProjectedPoint> marker;

    void begin(const Scene& scene, size_t edited, const std::vector<Matrix>& world,
               const MeshSelection* selection, const Matrix& worldToClip,
               Viewport viewport, float x, float y, char lockedAxis, int frame);

    MeshPoint snap(MeshPoint offset, float x, float y);

private:
    struct Target { MeshPoint point; ProjectedPoint screen; };
    Matrix clip;
    Viewport view;
    std::optional<MeshPoint> anchor;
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
void clearParentAtFrame(Scene& scene, int node, int frame);
Object duplicateMesh(const Scene& scene, int node, int frame, const BodySettings* body);
void rotateAroundPivot(Matrix& pose, const Matrix& offset);
void transformNode(Scene& scene, const std::string& name, char mode, char axis, float amount,
                   bool localRotation = true);
