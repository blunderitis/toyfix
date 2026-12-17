#include "viewport_edit.hpp"
#include "node_names.hpp"
#include "spline.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace {

MeshPoint cross(const MeshPoint& a, const MeshPoint& b) {
    return {a[1]*b[2] - a[2]*b[1], a[2]*b[0] - a[0]*b[2], a[0]*b[1] - a[1]*b[0]};
}

float dot(const MeshPoint& a, const MeshPoint& b) {
    return a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
}

Matrix axisOffset(MeshPoint axis, float cosine, float sine) {
    const float length = std::hypot(axis[0], axis[1], axis[2]);
    if (length == 0) throw std::runtime_error("Rotation axis has zero length");
    const float x = axis[0]/length, y = axis[1]/length, z = axis[2]/length;
    const float c = cosine, t = 1 - c;
    return {c+x*x*t, y*x*t+z*sine, z*x*t-y*sine, 0,
            x*y*t-z*sine, c+y*y*t, z*y*t+x*sine, 0,
            x*z*t+y*sine, y*z*t-x*sine, c+z*z*t, 0,
            0, 0, 0, 1};
}

struct ParentViewBasis {
    MeshPoint rowX, rowY, rowZ;
    float determinant;
};

ParentViewBasis parentViewBasis(const Matrix& parentView) {
    const MeshPoint a{parentView[0], parentView[1], parentView[2]};
    const MeshPoint b{parentView[4], parentView[5], parentView[6]};
    const MeshPoint c{parentView[8], parentView[9], parentView[10]};
    const auto cofactor = cross(b, c);
    return {cofactor, cross(c, a), cross(a, b), dot(a, cofactor)};
}

} // namespace

Matrix trackballOffset(const Matrix& parentView, float dx, float dy) {
    const auto [rowX, rowY, rowZ, determinant] = parentViewBasis(parentView);
    if (!std::isfinite(determinant) || determinant == 0)
        throw std::runtime_error("Cannot rotate under a singular parent transform");
    const float sign = determinant < 0 ? -1.0f : 1.0f;
    const MeshPoint eyeAxis{-dy * sign, dx * sign, 0};
    const float radians = std::hypot(dx, dy) * .008726646f;
    return axisOffset({dot(rowX, eyeAxis), dot(rowY, eyeAxis),
                       dot(rowZ, eyeAxis)}, std::cos(radians), std::sin(radians));
}

MeshPoint viewPlaneMove(const Matrix& parentView, const Matrix& projection, float clipW,
                         float screenX, float screenY) {
    const float projectionDet = projection[0] * projection[5] - projection[4] * projection[1];
    if (!(clipW > 0) || projectionDet == 0)
        throw std::runtime_error("Cannot move a node from this view");
    const MeshPoint eye{
        clipW * (projection[5] * screenX - projection[4] * screenY) / projectionDet,
        clipW * (projection[0] * screenY - projection[1] * screenX) / projectionDet,
        0
    };
    const auto [rowX, rowY, rowZ, determinant] = parentViewBasis(parentView);
    if (!std::isfinite(determinant) || determinant == 0)
        throw std::runtime_error("Cannot move under a singular parent transform");
    const MeshPoint offset{dot(rowX, eye) / determinant,
                            dot(rowY, eye) / determinant,
                            dot(rowZ, eye) / determinant};
    if (!std::all_of(offset.begin(), offset.end(), [](float value) { return std::isfinite(value); }))
        throw std::runtime_error("Move exceeds the scene's numeric range");
    return offset;
}

float ScreenAxisDrag::amount(float dx, float dy) const {
    const float lengthSquared = x * x + y * y;
    if (lengthSquared == 0)
        throw std::runtime_error("Local axis points toward the view; orbit to move it");
    float along = (dx * x + dy * y) / lengthSquared;
    if (along * perspective > .95f) along = .95f / perspective;
    return along / (1 - along * perspective);
}

ScreenAxisDrag projectMoveAxis(const Matrix& parentView, const Matrix& projection,
                               const Matrix& basePose, const Matrix& clipPose,
                               char axis, float ndcX, float ndcY) {
    const int column = 4 * (axis - 'x');
    const MeshPoint local{basePose[column], basePose[column + 1], basePose[column + 2]};
    const float length = std::hypot(local[0], local[1], local[2]);
    const float w = clipPose[15];
    if (!(length > 0) || !(w > 0) || !(ndcX > 0) || !(ndcY > 0)) return {};
    MeshPoint eye{};
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col)
            eye[row] += parentView[4 * col + row] * (local[col] / length);
    std::array<float, 4> direction{};
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 3; ++col)
            direction[row] += projection[4 * col + row] * eye[col];

    // Project the axis derivative at the node origin, accounting for zoom and depth.
    const float x = (direction[0] - clipPose[12] / w * direction[3]) / (w * ndcX);
    const float y = (direction[1] - clipPose[13] / w * direction[3]) / (w * ndcY);
    const float reference = std::hypot(eye[0], eye[1], eye[2]) / w *
                            std::max(std::abs(projection[0] / ndcX),
                                     std::abs(projection[5] / ndcY));
    if (!std::isfinite(x) || !std::isfinite(y) || !(std::hypot(x, y) > .015f * reference))
        return {};
    return {x, y, direction[3] / w};
}

std::optional<ProjectedPoint> projectMeshPoint(const MeshPoint& point, const Matrix& clip, Viewport view) {
    std::array<float, 4> p{};
    for (int row = 0; row < 4; ++row) {
        p[row] = clip[12 + row];
        for (int col = 0; col < 3; ++col) p[row] += clip[col * 4 + row] * point[col];
    }
    const float w = p[3];
    if (!(w > 0) || std::abs(p[0]) >= w || std::abs(p[1]) >= w || std::abs(p[2]) > w)
        return std::nullopt;
    return ProjectedPoint{view.x + (p[0] / w + 1) * view.width * .5f,
                          view.y + (p[1] / w + 1) * view.height * .5f, (p[2] / w + 1) * .5f};
}

std::optional<unsigned> pickMeshPoint(const Object& object, const Matrix& clip,
                                      Viewport view, int x, int y, float scaleX, float scaleY) {
    std::optional<unsigned> picked;
    constexpr float pickRadius = 14;
    float best = pickRadius * pickRadius;
    float bestDepth = 1;
    for (const auto& [id, point] : meshPoints(object)) {
        const auto pos = projectMeshPoint(point, clip, view);
        if (!pos) continue;
        const float dx = (pos->x - (x + .5f)) / scaleX;
        const float dy = (pos->y - (y + .5f)) / scaleY;
        const float distance = dx * dx + dy * dy;
        if (!(distance < best || (picked && distance == best && pos->depth < bestDepth))) continue;
        // A corner can lie on a pixel boundary. Sample its immediate
        // neighborhood so rasterization on an adjoining face cannot mask it.
        const int cx = static_cast<int>(pos->x), cy = static_cast<int>(pos->y);
        const int left = std::max(view.x, cx - 1), bottom = std::max(view.y, cy - 1);
        const int right = std::min(view.x + view.width - 1, cx + 1);
        const int top = std::min(view.y + view.height - 1, cy + 1);
        const int sampleWidth = right - left + 1, sampleHeight = top - bottom + 1;
        std::array<unsigned char, 9 * 4> pixels{};
        glReadPixels(left, bottom, sampleWidth, sampleHeight, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        unsigned deepest = 0;
        for (int j = 0; j < sampleWidth * sampleHeight; ++j) {
            const auto* p = pixels.data() + j * 4;
            deepest = std::max(deepest, unsigned(p[0] << 16 | p[1] << 8 | p[2]));
        }
        if (pos->depth > deepest / 16777215.f + .00002f) continue;
        best = distance;
        bestDepth = pos->depth;
        picked = id;
    }
    return picked;
}

void VertexSnapDrag::begin(const Scene& scene, size_t edited, const std::vector<Matrix>& world,
           const MeshSelection* selection, const Matrix& worldToClip,
           Viewport viewport, float x, float y, char lockedAxis, int frame) {
    view = viewport;
    anchor.reset();
    marker.reset();
    axis.reset();
    targets.clear();

    const auto& editedNode = scene.objects[edited];
    const Matrix& basis = selection ? world[edited] :
        editedNode.parent < 0 ? identityMatrix : world[editedNode.parent];
    clip = compose(worldToClip, basis);
    const auto [rowX, rowY, rowZ, determinant] = parentViewBasis(basis);
    const MeshPoint rows[]{rowX, rowY, rowZ};
    if (!std::isfinite(determinant) || determinant == 0) return;
    if (lockedAxis) {
        const int col = lockedAxis - 'x';
        const auto& base = selection || editedNode.poses.empty() ? identityMatrix :
            editedNode.poses[editedNode.poses.size() == 1 ? 0 : frame];
        MeshPoint direction{base[4 * col], base[4 * col + 1], base[4 * col + 2]};
        const auto length = std::hypot(direction[0], direction[1], direction[2]);
        if (!(length > 0)) return;
        for (auto& v : direction) v /= length;
        axis = direction;
    }

    std::vector<bool> subtree(scene.objects.size());
    float best = std::numeric_limits<float>::infinity();
    for (size_t object = 0; object < scene.objects.size(); ++object) {
        const auto parent = scene.objects[object].parent;
        subtree[object] = object == edited || (parent >= 0 && subtree[parent]);
        const auto& transform = world[object];
        for (const auto& [id, vertex] : meshPoints(scene.objects[object])) {
            const bool moving = selection ? object == edited && selection->count(id) : subtree[object];
            MeshPoint point = vertex;
            if (!selection || object != edited) {
                MeshPoint relative{};
                for (int i = 0; i < 3; ++i) {
                    relative[i] = transform[12 + i] - basis[12 + i];
                    for (int j = 0; j < 3; ++j) relative[i] += transform[4 * j + i] * vertex[j];
                }
                for (int i = 0; i < 3; ++i) point[i] = dot(rows[i], relative) / determinant;
            }
            const auto screen = projectMeshPoint(point, clip, view);
            if (!screen) continue;
            if (moving) {
                const float distance = std::hypot(screen->x - x, screen->y - y);
                if (distance < best) {
                    best = distance;
                    anchor = point;
                }
            } else {
                targets.push_back({point, *screen});
            }
        }
    }
}

MeshPoint VertexSnapDrag::snap(MeshPoint offset, float x, float y) {
    marker.reset();
    if (!anchor) return offset;
    MeshPoint moved = *anchor;
    for (int i = 0; i < 3; ++i) moved[i] += offset[i];
    const auto screen = projectMeshPoint(moved, clip, view);
    const Target* closest = nullptr;
    MeshPoint closestOffset{};
    float best = 14;
    for (const auto& target : targets) {
        MeshPoint candidate{};
        for (int i = 0; i < 3; ++i) candidate[i] = target.point[i] - (*anchor)[i];
        if (axis) {
            const float along = dot(candidate, *axis);
            bool aligned = true;
            for (int i = 0; i < 3; ++i)
                if (std::abs(candidate[i] - along * (*axis)[i]) > .00001f) aligned = false;
            if (!aligned) continue;
        }
        const float cursorDistance = std::hypot(target.screen.x - x, target.screen.y - y);
        const float anchorDistance = screen ? std::hypot(target.screen.x - screen->x,
                                                         target.screen.y - screen->y) :
                                               std::numeric_limits<float>::infinity();
        const float distance = std::min(cursorDistance, anchorDistance + 3);
        if (distance < best ||
            (closest && distance == best && target.screen.depth < closest->screen.depth)) {
            closest = &target;
            closestOffset = candidate;
            best = distance;
        }
    }
    if (!closest) return offset;
    marker = closest->screen;
    return closestOffset;
}

void rotateAroundPivot(Matrix& pose, const Matrix& offset) {
    const auto original = pose;
    pose = compose(offset, original);
    std::copy(original.begin() + 12, original.end(), pose.begin() + 12);
}

void transformNode(Scene& scene, const std::string& name, char mode, char axis, float amount,
                   bool localRotation) {
    if (!std::isfinite(amount) || (mode == 's' && amount <= 0))
        throw std::runtime_error("Scale must be positive and transform values must be finite");
    const auto node = std::find_if(scene.objects.begin(), scene.objects.end(),
        [&](const Object& object) { return object.name == name; });
    if (node == scene.objects.end()) throw std::runtime_error("Unknown node: " + name);
    auto poses = node->poses;
    if (poses.empty()) poses.push_back(identityMatrix);
    if (mode == 'r') {
        if (!axis) axis = 'z';
        const auto rotation = axisRotation(axis - 'x', std::remainder(amount, 360.0f));
        for (auto& pose : poses) {
            auto offset = rotation;
            if (localRotation) {
                const int column = 4 * (axis - 'x');
                const int a = (axis - 'x' + 1) % 3;
                const int b = (axis - 'x' + 2) % 3;
                offset = axisOffset({pose[column], pose[column + 1], pose[column + 2]},
                                    rotation[4 * a + a], rotation[4 * a + b]);
            }
            rotateAroundPivot(pose, offset);
        }
    } else {
        const int column = axis ? (axis - 'x') * 4 : 0;
        for (auto& pose : poses) {
            if (mode == 's') {
                for (int col = 0; col < 12; col += 4) {
                    if (axis && col != column) continue;
                    for (int i = 0; i < 3; ++i) pose[col + i] *= amount;
                }
            } else {
                const float length = std::hypot(pose[column], pose[column + 1], pose[column + 2]);
                if (length == 0) throw std::runtime_error("Local move axis has zero length");
                for (int i = 0; i < 3; ++i) pose[12 + i] += amount * (pose[column + i] / length);
            }
            if (!std::all_of(pose.begin(), pose.end(), [](float n) { return std::isfinite(n); }))
                throw std::runtime_error("Transform exceeds the scene's numeric range");
        }
    }
    node->poses.swap(poses);
}

void clearParentAtFrame(Scene& scene, int node, int frame) {
    auto& child = scene.objects.at(node);
    if (child.parent < 0) throw std::runtime_error("This object is already at the root");
    if (isSplinePoint(scene,node)) throw std::runtime_error("A point belongs to its spline");
    // Freeze the parent's contribution at the playhead. Keep the child's own
    // animation, samples and tracking live instead of baking a new track.
    const auto world = scene.worldPoses(frame);
    const auto& parent = world.at(child.parent);
    auto poses = child.poses;
    if (poses.empty()) poses.push_back(identityMatrix);
    for (auto& pose : poses) pose = compose(parent,pose);
    const auto previous = std::exchange(child.parent,-1);
    poses.swap(child.poses);
    try {
        const auto after = scene.worldPoses(frame).at(node);
        constexpr float relativePoseTolerance = 1e-4f;
        for (size_t i = 0; i < after.size(); ++i)
            if (!std::isfinite(after[i]) ||
                std::abs(after[i]-world[node][i]) > relativePoseTolerance * std::max(1.f,std::abs(world[node][i])))
                throw std::runtime_error("A timeline override prevents keeping this pose. Clear the parent outside the take.");
    } catch (...) {
        child.parent = previous;
        poses.swap(child.poses);
        throw;
    }
}

Object duplicateMesh(const Scene& scene, int node, int frame, const BodySettings* body) {
    const auto& source = scene.objects.at(node);
    if (source.batches.empty()) throw std::runtime_error("Select a mesh to duplicate");
    if (scene.objects.size() >= 0xffffff) throw std::runtime_error("Scene node limit reached");
    Object copy;
    auto stem = importedNodeName(source.name);
    const auto suffix = stem.find_last_not_of("0123456789");
    if (suffix != std::string::npos && suffix > 0 && stem[suffix]=='_' && suffix+1 < stem.size())
        stem.resize(suffix);
    for (int n=2; ; ++n) {
        copy.name = stem + "_" + std::to_string(n);
        if (std::none_of(scene.objects.begin(),scene.objects.end(),
            [&](const Object& o){ return o.matchesSidecarName(copy.name); })) break;
    }
    // Copy the visible pose, not the source's named animation and event bindings.
    const auto world = scene.worldPoses(frame);
    copy.parent = source.parent;
    copy.poses = {copy.parent < 0 ? world[node] : compose(inverseAffine(world[copy.parent]),world[node])};
    copy.batches = source.batches;
    copy.smoothShading = source.smoothShading;
    copy.skin = source.skin;
    copy.skinPlacement = source.skinPlacement;
    copy.material = source.material;
    copy.shaderPath = source.shaderPath;
    copy.shader = source.shader;
    if (body) copy.physics = *body;
    return copy;
}
