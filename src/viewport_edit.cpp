#include "viewport_edit.hpp"
#include "viewport_camera.hpp"
#include "node_names.hpp"
#include "rotation.hpp"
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
    if (dx == 0 && dy == 0) return identityMatrix;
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

namespace {
MeshPoint pointIn(const Matrix& transform, const MeshPoint& point) {
    MeshPoint result;
    for (int i = 0; i < 3; ++i)
        result[i] = transform[12+i] + transform[i]*point[0] + transform[4+i]*point[1] + transform[8+i]*point[2];
    return result;
}

bool insideGrid(const EditorGrid& grid, const MeshPoint& p) {
    const auto& layout = grid.layout();
    return !layout.halfWidth || (std::abs(p[0]-grid.center[0]) <= layout.halfWidth &&
                                 std::abs(p[2]-grid.center[2]) <= layout.halfDepth);
}
} // namespace

std::optional<MeshPoint> gridHit(const EditorGrid& grid, const Camera& camera, Viewport view, float x, float y) {
    auto ray = previewRay(camera,2*(x-view.x)/view.width-1,2*(y-view.y)/view.height-1);
    if (!ray) return {};
    const auto& [a,b] = *ray;
    if (std::abs(b[1]-a[1]) < 1e-6f) return {};
    const float t = (grid.center[1]-a[1]) / (b[1]-a[1]);
    MeshPoint point{a[0]+t*(b[0]-a[0]),grid.center[1],a[2]+t*(b[2]-a[2])};
    if (!projectMeshPoint(point,compose(camera.projection,camera.view),view)) return {};
    return point;
}

Matrix selectionPivot(const std::vector<int>& nodes, const std::vector<Matrix>& world) {
    if (nodes.empty()) throw std::runtime_error("Select a node to transform");
    Matrix pivot = identityMatrix;
    for (int i = 12; i < 15; ++i) {
        double sum = 0;
        for (int node : nodes) sum += world.at(node)[i];
        pivot[i] = float(sum / nodes.size());
    }
    return pivot;
}

Matrix selectionOffset(char mode, char axis, float amount) {
    if (!std::isfinite(amount) || (mode == 's' && amount <= 0))
        throw std::runtime_error("Scale must be positive and transform values must be finite");
    AnimationKey offset;
    if (mode == 'm') offset.translate[axis ? axis-'x' : 0] = amount;
    else if (mode == 'r') offset.rotate[axis ? axis-'x' : 2] = amount;
    else if (axis) offset.scale[axis-'x'] = amount;
    else offset.scale.fill(amount);
    return animationMatrix(offset);
}

SelectionTransform::SelectionTransform(const Scene& scene, const std::vector<int>& nodes, int frame)
    : moving(scene.objects.size()), playhead(frame) {
    const auto world = scene.worldPoses(frame);
    pivot = selectionPivot(nodes,world);
    for (int node : nodes) moving.at(node) = true;
    // Parents precede children. A selected descendant inherits the edit once,
    // even if there are unselected nodes between it and a selected ancestor.
    for (size_t i = 0; i < moving.size(); ++i) {
        const auto& node = scene.objects[i];
        if (node.parent >= 0 && moving[node.parent]) {
            moving[i] = true;
        } else if (moving[i]) {
            const auto& parent = node.parent < 0 ? identityMatrix : world[node.parent];
            if (!parentViewBasis(parent).determinant)
                throw std::runtime_error("Cannot transform " + node.name + " under a singular parent");
            roots.push_back({i,parent,inverseAffine(parent),node.poses});
        }
    }
}

void SelectionTransform::restore(std::vector<Object>& objects) const {
    for (const auto& root : roots) objects[root.index].poses = root.poses;
}

bool SelectionTransform::changed(const Scene& scene) const {
    for (const auto& root : roots)
        if (scene.objects[root.index].poses != root.poses) return true;
    return false;
}

void SelectionTransform::apply(Scene& scene, Matrix offset, bool step) {
    // Arrow keys accumulate. Pointer motion is absolute from the drag start.
    const auto delta = compose(offset,steps);
    if (delta == identityMatrix) {
        restore(scene.objects);
        if (step) steps = delta;
        return;
    }
    const bool moveOnly = std::equal(delta.begin(),delta.begin()+12,identityMatrix.begin());
    const auto aroundPivot = compose(pivot,compose(delta,inverseAffine(pivot)));
    try {
        for (const auto& root : roots) {
            auto& poses = scene.objects[root.index].poses;
            poses = root.poses;
            if (poses.empty()) poses.push_back(identityMatrix);
            if (moveOnly) {
                // Transform a direction without rounding the original basis or
                // losing small moves to cancellation at a distant pivot.
                for (int i = 0; i < 3; ++i) {
                    float distance = 0;
                    for (int j = 0; j < 3; ++j) distance += root.inverse[4*j+i]*delta[12+j];
                    for (auto& pose : poses) pose[12+i] += distance;
                }
            } else {
                const auto local = compose(root.inverse,compose(aroundPivot,root.parent));
                for (auto& pose : poses) pose = compose(local,pose);
            }
            for (const auto& pose : poses)
                if (!std::all_of(pose.begin(),pose.end(),[](float v){ return std::isfinite(v); }))
                    throw std::runtime_error("Transform exceeds the numeric range");
        }
        const auto world = scene.worldPoses(playhead);
        for (size_t i = 0; i < world.size(); ++i) {
            if (!moving[i]) continue;
            if (!std::all_of(world[i].begin(),world[i].end(),[](float v){ return std::isfinite(v); }))
                throw std::runtime_error("Transform exceeds the numeric range");
            if (scene.objects[i].isCamera()) inverseAffine(world[i]);
        }
    } catch (...) {
        restore(scene.objects);
        throw;
    }
    if (step) steps = delta;
}

void MoveSnapDrag::begin(const Scene& scene, size_t edited, const std::vector<Matrix>& world,
                         const MeshSelection* selection, bool pose, const Camera& cam,
                         Viewport viewport, float x, float y, char lockedAxis, int frame,
                         const SelectionTransform* group) {
    view = viewport;
    camera = cam;
    grid = scene.settings.grid;
    vertexAnchor.reset();
    origin.reset();
    marker.reset();
    axis.reset();
    targets.clear();

    // Offsets are in parent space, mesh space, or the pose key's base space.
    const auto& node = scene.objects[edited];
    const auto& base = node.basePose(frame);
    basis = selection ? world[edited] : group || node.parent < 0 ? identityMatrix : world[node.parent];
    if (group) origin = MeshPoint{group->pivot[12],group->pivot[13],group->pivot[14]};
    if (pose) basis = compose(basis,base);
    if (!parentViewBasis(basis).determinant) return;
    inverse = inverseAffine(basis);
    clip = compose(compose(camera.projection,camera.view),basis);
    if (lockedAxis) {
        const int col = 4*(lockedAxis-'x');
        const auto& axes = selection || pose || group ? identityMatrix : base;
        MeshPoint direction{axes[col],axes[col+1],axes[col+2]};
        float length = std::hypot(direction[0],direction[1],direction[2]);
        if (!(length > 0)) return;
        for (auto& v : direction) v /= length;
        axis = direction;
    }

    std::vector<bool> subtree(scene.objects.size());
    float best = std::numeric_limits<float>::infinity();
    for (size_t object = 0; object < scene.objects.size(); ++object) {
        const int parent = scene.objects[object].parent;
        subtree[object] = group ? group->moving[object] : object == edited || (parent >= 0 && subtree[parent]);
        const auto local = compose(inverse,world[object]);
        const MeshPoint center{local[12],local[13],local[14]};
        if (object == edited && !selection && !group) origin = center;
        if (grid.origins && !subtree[object])
            if (auto screen = projectMeshPoint(center,clip,view)) targets.push_back({center,*screen,false});

        if (!grid.vertices && (!selection || object != edited)) continue;
        for (const auto& [id, vertex] : meshPoints(scene.objects[object])) {
            const bool moving = selection ? object == edited && selection->count(id) : subtree[object];
            if (!moving && !grid.vertices) continue;
            const auto point = pointIn(local,vertex);
            const auto screen = projectMeshPoint(point,clip,view);
            if (!screen) continue;
            if (moving) {
                const float distance = std::hypot(screen->x-x,screen->y-y);
                if (distance < best) { best = distance; vertexAnchor = point; }
            } else targets.push_back({point,*screen,true});
        }
    }
    if (selection) origin = vertexAnchor;
    if (!vertexAnchor) vertexAnchor = origin;
}

MeshPoint MoveSnapDrag::snap(MeshPoint offset, float x, float y) {
    marker.reset();
    if (!origin) return offset;
    auto moved = [&](MeshPoint point) {
        for (int i=0;i<3;++i) point[i] += offset[i];
        return point;
    };
    const auto center = projectMeshPoint(moved(*origin),clip,view);
    const auto vertex = projectMeshPoint(moved(*vertexAnchor),clip,view);
    constexpr float snapRadius = 14, cursorPreference = 3;
    float best = snapRadius;
    MeshPoint result = offset;
    auto consider = [&](const Target& target, const char* label) {
        const auto& anchor = target.vertex ? *vertexAnchor : *origin;
        const auto& screen = target.vertex ? vertex : center;
        MeshPoint candidate;
        for (int i=0;i<3;++i) candidate[i] = target.point[i]-anchor[i];
        if (axis) {
            const float along = dot(candidate,*axis);
            for (int i=0;i<3;++i)
                if (std::abs(candidate[i]-along*(*axis)[i]) > .00001f) return;
        }
        float distance = std::hypot(target.screen.x-x,target.screen.y-y);
        if (screen) distance = std::min(distance,cursorPreference +
            std::hypot(target.screen.x-screen->x,target.screen.y-screen->y));
        if (distance < best || (marker && distance == best && target.screen.depth < marker->depth)) {
            marker = target.screen;
            result = candidate;
            best = distance;
            kind = label;
        }
    };
    for (const auto& target : targets) consider(target,target.vertex ? "vertex" : "origin");
    if (!grid.visible || !grid.intersections) return result;

    // Generate nearby intersections only. The infinite grid never becomes a point cloud.
    auto nearest = [&](float value,int i) {
        return grid.center[i] + EditorGrid::spacing * std::round((value-grid.center[i])/EditorGrid::spacing);
    };
    auto candidate = [&](const MeshPoint& world) {
        if (!insideGrid(grid,world)) return;
        const auto local = pointIn(inverse,world);
        if (auto screen = projectMeshPoint(local,clip,view)) consider({local,*screen,false},"grid");
    };
    if (axis) {
        // Snap along the locked axis, preserving height and the other coordinates.
        const auto p = pointIn(basis,moved(*origin));
        if (!insideGrid(grid,p)) return result;
        MeshPoint dir{};
        for (int i=0;i<3;++i)
            for (int j=0;j<3;++j) dir[i] += basis[4*j+i]*(*axis)[j];
        int major = 0;
        for (int i=1;i<3;++i) if (std::abs(dir[i]) > std::abs(dir[major])) major = i;
        if (dir[major] != 0) {
            const float travel = (nearest(p[major],major)-p[major])/dir[major];
            auto hit = p;
            for (int i=0;i<3;++i) hit[i] += travel*dir[i];
            candidate(hit);
        }
    } else {
        auto intersection = [&](float sx,float sy) {
            const auto hit = gridHit(grid,camera,view,sx,sy);
            if (!hit || !insideGrid(grid,*hit)) return;
            candidate({nearest((*hit)[0],0),grid.center[1],nearest((*hit)[2],2)});
        };
        intersection(x,y);
        if (center) intersection(center->x,center->y);
    }
    return result;
}

NodeTransform nodeTransform(const Scene& scene, int index, int frame) {
    const auto& node = scene.objects.at(index);
    NodeTransform result;
    Scene::PoseSources sources;
    auto local = scene.sequencePose(node, frame, &sources);
    if (node.tracking.active() || (scene.previewKey && scene.previewKey->first == index)) {
        // Tracking is evaluated in world space, after the movie channels.
        const auto world = scene.worldPoses(frame);
        local = node.parent < 0 ? world[index] : compose(inverseAffine(world[node.parent]),world[index]);
        result.readOnly = node.tracking.active() ? "Tracking controls this node. See Object > Behavior." :
                                                  "Finish editing the pose first.";
    } else if (node.poses.size() > 1 || !node.animation.empty()) {
        result.readOnly = "This node has sampled or keyed motion. Edit its animation.";
    }
    for (auto source : sources) {
        if (!source || !result.readOnly.empty()) continue;
        result.readOnly = source->clip + " controls this pose. Inspect animation with O, I.";
    }

    auto& pose = result.values;
    std::copy_n(local.begin()+12, 3, pose.translate.begin());
    MeshPoint axes[3]{};
    for (int i = 0; i < 3; ++i) {
        const auto col = local.data()+4*i;
        pose.scale[i] = std::hypot(col[0],col[1],col[2]);
        if (pose.scale[i] > 0)
            for (int j = 0; j < 3; ++j) axes[i][j] = col[j]/pose.scale[i];
    }
    // Never flatten a reflected, singular or sheared import into a TRS pose.
    constexpr float orthogonalTolerance = 1.e-5f;
    result.hasRotation = dot(axes[0],cross(axes[1],axes[2])) > 0;
    for (int i = 0; i < 3; ++i)
        if (std::abs(dot(axes[i],axes[(i+1)%3])) > orthogonalTolerance) result.hasRotation = false;
    if (result.hasRotation) {
        pose.rotate = rotationDegrees(axes[0],axes[1],axes[2]);
        for (auto& angle : pose.rotate) if (angle == 0) angle = 0; // Avoid displaying negative zero.
    } else if (result.readOnly.empty()) {
        result.readOnly = "This transform has shear, reflection or a zero axis.";
    }

    // Local geometry bounds are independent of the pivot and parent scale.
    MeshPoint low{}, high{};
    bool first = true;
    for (const auto& batch : node.batches)
        for (const auto& v : batch.vertices) {
            for (int i = 0; i < 3; ++i) {
                low[i] = first ? v.position[i] : std::min(low[i],v.position[i]);
                high[i] = first ? v.position[i] : std::max(high[i],v.position[i]);
            }
            first = false;
        }
    if (!first) result.meshSize = MeshPoint{high[0]-low[0], high[1]-low[1], high[2]-low[2]};
    return result;
}

std::optional<MeshPoint> NodeTransform::scaledSize(const MeshPoint& scale) const {
    auto size = meshSize;
    if (size)
        for (int i = 0; i < 3; ++i) (*size)[i] *= scale[i];
    return size;
}

Matrix NodeTransform::updated(const Matrix& base, const AnimationKey& next) const {
    if (!readOnly.empty()) throw std::runtime_error(readOnly);
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(next.translate[i]) || !std::isfinite(next.rotate[i]) ||
            !std::isfinite(next.scale[i]) || next.scale[i] <= 0)
            throw std::runtime_error("Use finite values and positive scale factors");

    if (auto size = scaledSize(next.scale))
        for (auto extent : *size)
            if (!std::isfinite(extent)) throw std::runtime_error("Mesh size exceeds the numeric range");

    // Preserve the original basis when only moving or resizing the object.
    if (values.rotate != next.rotate) return animationMatrix(next);
    auto pose = base;
    for (int i = 0; i < 3; ++i) {
        pose[12+i] = next.translate[i];
        if (values.scale[i] != next.scale[i])
            for (int j = 0; j < 3; ++j) pose[4*i+j] = (base[4*i+j] / values.scale[i]) * next.scale[i];
    }
    return pose;
}

bool applyMeshTransform(Scene& scene, int index, int frame, TransformPart part, MeshPoint origin) {
    auto& node = scene.objects.at(index);
    if (node.batches.empty() || node.skin)
        throw std::runtime_error("Apply Transform needs a mesh without skinning");
    const auto current = nodeTransform(scene,index,frame);
    if (!current.readOnly.empty()) throw std::runtime_error(current.readOnly);
    const auto base = node.poses.empty() ? identityMatrix : node.poses.front();
    auto retained = base;
    auto baked = identityMatrix;
    // retained * baked == base. Work on the basis directly to avoid an
    // Euler round trip and cancellation between large translations.
    const auto& scale = current.values.scale;
    const bool location = part == TransformPart::location || part == TransformPart::all || part == TransformPart::origin;
    if (part == TransformPart::origin) {
        // Move the pivot by a local vector and subtract that same vector
        // from the mesh and direct children. Keep the original basis exact.
        const auto position = pointIn(base,origin);
        for (int i = 0; i < 3; ++i) {
            if (!std::isfinite(position[i])) throw std::runtime_error("Origin exceeds the numeric range");
            retained[12+i] = position[i];
            baked[12+i] = -origin[i];
        }
    } else if (part == TransformPart::location) {
        const auto inverse = inverseAffine(base);
        std::fill_n(retained.begin()+12,3,0.f);
        for (int i = 0; i < 3; ++i) baked[12+i] = -inverse[12+i];
    } else if (part == TransformPart::scale) {
        for (int axis = 0; axis < 3; ++axis) {
            baked[5*axis] = scale[axis];
            for (int row = 0; row < 3; ++row) retained[4*axis+row] /= scale[axis];
        }
    } else {
        baked = base;
        retained = identityMatrix;
        if (!location) {
            std::copy_n(base.begin()+12,3,retained.begin()+12);
            std::fill_n(baked.begin()+12,3,0.f);
        }
        if (part == TransformPart::rotation) {
            // With nonuniform scale, the mesh needs S^-1 * R * S.
            for (int row = 0; row < 3; ++row) {
                retained[5*row] = scale[row];
                for (int col = 0; col < 3; ++col) baked[4*col+row] /= scale[row];
            }
        }
    }
    if (retained == base) return false;

    // A clip or take can replace channels later, even if the playhead is
    // currently before its first frame. Never silently change that motion.
    auto checkMotion = [&](const Object& object) {
        for (const auto& p : scene.sequence.placements)
            if (!scene.sequence.materialClips.count(p.clip) && object.matchesSidecarName(p.node))
                throw std::runtime_error("Remove the transform clip on " + object.name + " before applying transforms");
        for (const auto& [name,take] : scene.sequence.takes)
            if (take->tracks.count(object.bindingName()))
                throw std::runtime_error("Take " + name + " uses the original transform of " + object.name);
    };
    checkMotion(node);
    // Change the local coordinates of direct children once. This preserves
    // the whole subtree, including sampled child poses.
    for (auto& child : scene.objects) {
        if (location && (child.tracking.lookAt == index || child.tracking.follow == index))
            throw std::runtime_error("Clear tracking on " + child.name + " before moving its target's origin");
        if (child.parent != index) continue;
        checkMotion(child);
        if (child.poses.empty()) child.poses.push_back(identityMatrix);
        for (auto& pose : child.poses) {
            pose = compose(baked,pose);
            for (float v : pose)
                if (!std::isfinite(v)) throw std::runtime_error("Child transform exceeds the numeric range");
        }
    }

    const auto inverse = inverseAffine(baked);
    for (auto& batch : node.batches) {
        for (auto& v : batch.vertices) {
            MeshPoint position{}, normal{};
            for (int i = 0; i < 3; ++i) {
                position[i] = baked[12+i];
                for (int j = 0; j < 3; ++j) {
                    position[i] += baked[4*j+i] * v.position[j];
                    // Normals use the inverse transpose under nonuniform scale.
                    normal[i] += inverse[4*i+j] * v.normal[j];
                }
                if (!std::isfinite(position[i]) || !std::isfinite(normal[i]))
                    throw std::runtime_error("Mesh transform exceeds the numeric range");
            }
            std::copy(position.begin(),position.end(),v.position);
            if (part != TransformPart::origin) setRenderNormal(v,normal);
        }
    }
    node.poses.assign(1,retained);
    return true;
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
    if (scene.objects.at(node).parent < 0) throw std::runtime_error("This object is already at the root");
    setParentAtFrame(scene,node,-1,frame);
}

int setParentAtFrame(Scene& scene, int node, int parent, int frame) {
    if (parent < -1) throw std::runtime_error("Invalid parent");
    const auto world = scene.worldPoses(frame);
    if (isSplinePoint(scene,node)) throw std::runtime_error("A point belongs to its spline");
    if (parent >= 0 && scene.objects.at(parent).spline)
        throw std::runtime_error("Use Add spline point to extend a spline");
    for (int i = parent; i >= 0; i = scene.objects.at(i).parent)
        if (i == node) throw std::runtime_error("Parenting would create a cycle");
    const auto before = world.at(node);
    const int old = scene.objects.at(node).parent;
    if (parent == old) return node;
    // Freeze the two parents' relative transform at the playhead. Keep
    // the child's own animation, samples and tracking live.
    Matrix offset = old < 0 ? identityMatrix : world.at(old);
    if (parent >= 0) offset = compose(inverseAffine(world.at(parent)),offset);
    auto next = scene.objects;
    auto& child = next[node];
    if (child.poses.empty()) child.poses.push_back(identityMatrix);
    for (auto& pose : child.poses) pose = compose(offset,pose);
    child.parent = parent;
    // The file format and the fast world-pose path require parents first.
    // Move the entire subtree as a stable group and remap index-based links.
    if (parent > node) {
        std::vector<bool> moving(next.size());
        for (size_t i = 0; i < next.size(); ++i)
            moving[i] = int(i) == node || (next[i].parent >= 0 && moving[next[i].parent]);
        std::vector<int> remap(next.size());
        std::vector<Object> ordered;
        ordered.reserve(next.size());
        for (bool group : {false,true})
            for (size_t i = 0; i < next.size(); ++i) if (moving[i] == group) {
                remap[i] = int(ordered.size());
                ordered.push_back(std::move(next[i]));
            }
        for (auto& o : ordered) {
            for (int* link : {&o.parent,&o.tracking.lookAt,&o.tracking.follow})
                if (*link >= 0) *link = remap.at(*link);
            if (o.tap) o.tap->target = remap.at(o.tap->target);
        }
        node = remap[node];
        next.swap(ordered);
    }
    scene.objects.swap(next);
    try {
        const auto after = scene.worldPoses(frame).at(node);
        constexpr float relativePoseTolerance = 1e-4f;
        for (size_t i = 0; i < after.size(); ++i)
            if (!std::isfinite(after[i]) ||
                std::abs(after[i]-before[i]) > relativePoseTolerance * std::max(1.f,std::abs(before[i])))
                throw std::runtime_error("A timeline override prevents keeping this pose. Change the parent outside the take.");
    } catch (...) {
        scene.objects.swap(next);
        throw;
    }
    return node;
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
