#include "viewport_camera.hpp"
#include "skin.hpp"
#include "spline.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace {
using Point = std::array<float, 3>;

Point transformPoint(const Matrix& matrix, const Point& point) {
    Point output{};
    for (int row = 0; row < 3; ++row) {
        output[row] = matrix[12 + row];
        for (int col = 0; col < 3; ++col)
            output[row] += matrix[col * 4 + row] * point[col];
    }
    return output;
}

Matrix translation(const Point& point) {
    Matrix result = identityMatrix;
    std::copy(point.begin(), point.end(), result.begin() + 12);
    return result;
}

struct Bounds {
    static constexpr float limit = std::numeric_limits<float>::infinity();
    Point low{limit, limit, limit};
    Point high{-limit, -limit, -limit};

    void add(const Point& point) {
        for (int i = 0; i < 3; ++i) {
            low[i] = std::min(low[i], point[i]);
            high[i] = std::max(high[i], point[i]);
        }
    }

    bool valid() const { return low[0] <= high[0]; }

    Point center() const {
        return {(low[0] + high[0]) * 0.5f, (low[1] + high[1]) * 0.5f,
                (low[2] + high[2]) * 0.5f};
    }

    float radius(const Point& center) const {
        Point extent;
        for (int i = 0; i < 3; ++i)
            extent[i] = std::max(std::abs(low[i] - center[i]), std::abs(high[i] - center[i]));
        return std::max(0.0001f, std::hypot(extent[0], extent[1], extent[2]));
    }
};

template<class Visit>
void visitWorldGeometry(const Scene& scene, size_t node, const std::vector<Matrix>& world, int frame,
                        Visit visit) {
    const auto& object = scene.objects[node];
    if (object.spline) {
        const auto path = splinePath(scene, static_cast<int>(node), world);
        if (path.empty()) visit(transformPoint(world[node], Point{}));
        for (const auto& point : path) visit(point);
    } else if (isSplinePoint(scene, static_cast<int>(node))) {
        visit(transformPoint(world[node], Point{}));
    }
    auto vertexPoint = [&](const Vertex& vertex) {
        const Point point{vertex.position[0], vertex.position[1], vertex.position[2]};
        visit(transformPoint(world[node], point));
    };
    std::vector<Matrix> palette;
    if (object.skin) {
        palette = skinPalette(object, frame, scene.fps);
        applySkinControls(scene, node, world, palette);
    }
    for (const auto& batch : object.batches) {
        if (object.skin) {
            auto vertices = batch.vertices;
            deformSkin(*object.skin, palette, vertices);
            for (const auto& vertex : vertices) vertexPoint(vertex);
        } else {
            for (const auto& vertex : batch.vertices) vertexPoint(vertex);
        }
    }
}

Camera navigationBase(const Scene& scene, int frame, const std::vector<Matrix>* poses = nullptr) {
    const int node = scene.inspectionCameraNode();
    if (node < 0) return scene.cameras.at(frame);
    const Matrix world = poses ? poses->at(node) : scene.worldPoses(frame).at(node);
    return {inverseAffine(world), scene.objects[node].projectionAt(frame)};
}

Camera applyNavigation(Camera camera, const Navigation& nav, float aspectRatio);

constexpr float orthoFocusDepth = 4;
constexpr float orthoCoverage = .85f;
float perspectiveFocusDepth(float narrow) {
    return 1.15f * std::hypot(1.0f,narrow);
}

}

bool focusView(const Scene& scene, int frame, int node, bool frameTarget, Navigation& nav,
               bool preserveScale, const std::vector<std::pair<int, bool>>* selection, float aspect) {
    const auto world = scene.worldPoses(frame);
    ViewFocus target{};
    target.framed = frameTarget;
    if (node >= 0 || (selection && !selection->empty())) {
        Bounds origins;
        auto addOrigin = [&](int index) {
            const auto& pose = world[index];
            const Point origin{pose[12], pose[13], pose[14]};
            origins.add(origin);
            for (int axis = 0; axis < 3; ++axis) target.point[axis] += origin[axis];
            for (int col = 0; col < 3; ++col)
                target.radius = std::max(target.radius, std::hypot(pose[4*col], pose[4*col+1], pose[4*col+2]));
        };
        if (node >= 0) {
            target.node = scene.objects[node].name;
            addOrigin(node);
        } else {
            for (const auto& entry : *selection) addOrigin(entry.first);
            for (auto& coordinate : target.point) coordinate /= static_cast<float>(selection->size());
        }
        target.radius = std::max(target.radius, origins.radius(target.point));
    } else {
        Bounds bounds;
        for (size_t i = 0; i < world.size(); ++i)
            visitWorldGeometry(scene, i, world, frame, [&](const Point& point) { bounds.add(point); });
        if (!bounds.valid()) return false;
        target.point = bounds.center();
        target.radius = bounds.radius(target.point);
    }
    const auto apparentScale = [&](const Camera& camera) {
        const auto eye = transformPoint(camera.view, target.point);
        const auto& p = camera.projection;
        const float w = p[3] * eye[0] + p[7] * eye[1] + p[11] * eye[2] + p[15];
        return w > 0 ? std::abs(p[5]) / w : 0.0f;
    };
    const float oldScale = frameTarget && preserveScale ?
        apparentScale(applyNavigation(navigationBase(scene, frame), nav, aspect > 0 ? float(scene.width)/scene.height/aspect : 1)) : 0;
    nav.focus = target;
    if (frameTarget) {
        nav.x = nav.y = 0;
        nav.zoom = 1;
        if (oldScale > 0 && std::isfinite(oldScale)) {
            const float framedScale = apparentScale(applyNavigation(navigationBase(scene, frame), nav, aspect > 0 ? float(scene.width)/scene.height/aspect : 1));
            if (framedScale > 0 && std::isfinite(framedScale))
                nav.zoom = std::clamp(oldScale / framedScale, minPreviewZoom, maxPreviewZoom);
        }
    }
    return true;
}

ViewFocus vertexFocus(const Scene& scene, int frame, int node, const Point& local,
                      Navigation& nav, float aspect) {
    const auto world = scene.worldPoses(frame);
    ViewFocus focus{"",transformPoint(world.at(node),local),1,true};
    // An inspected camera already stores the view in its pose. Its orbit
    // center is editor-only state, so choosing it must never move the camera.
    if (scene.inspectionCameraNode() >= 0) return focus;
    const auto camera = previewCamera(scene,frame,nav,aspect,&world);
    const auto eye = transformPoint(camera.view,focus.point);
    const auto& p = camera.projection;
    const float depth = -eye[2];
    if (!(depth > 0)) throw std::runtime_error("Choose a pivot in front of the viewport");
    // Invert the framed branch of applyNavigation. Keep the existing angles
    // and reproduce both the pivot's off-center projection and its eye depth.
    const auto& lens = scene.cameras.at(frame).projection;
    const float ratio = aspect > 0 ? float(scene.width)/scene.height/aspect : 1;
    const float narrow = std::max(std::abs(lens[0]*ratio),std::abs(lens[5]));
    auto next = nav;
    if (p[15] == 1) {
        focus.radius = depth / orthoFocusDepth;
        next.zoom = std::abs(p[5]/lens[5]) * focus.radius * narrow / orthoCoverage;
        next.x = p[0]*eye[0] + p[12];
        next.y = p[5]*eye[1] + p[13];
    } else {
        focus.radius = depth * nav.zoom / perspectiveFocusDepth(narrow);
        next.x = p[0]*eye[0]/depth - p[8];
        next.y = p[5]*eye[1]/depth - p[9];
    }
    if (!std::isfinite(next.x) || !std::isfinite(next.y) || !(next.zoom > 0) || !std::isfinite(next.zoom) ||
        !(focus.radius > 0) || !std::isfinite(focus.radius))
        throw std::runtime_error("Vertex is outside the viewport's numeric range");
    next.focus = focus;
    nav = next;
    return focus;
}

bool frameSceneExtents(const Scene& scene, int frame, Navigation& nav,
                       int width, int height, int bottomInset) {
    if (width <= 0 || height <= bottomInset) return false;
    const float aspect = static_cast<float>(width) / height;
    const auto world = scene.worldPoses(frame);
    std::vector<Point> points;
    Bounds worldBounds;
    for (size_t i = 0; i < scene.objects.size(); ++i) {
        visitWorldGeometry(scene, i, world, frame, [&](const Point& point) {
            worldBounds.add(point);
            points.push_back(point);
        });
    }
    if (!worldBounds.valid()) return false;
    auto next = nav;
    const auto pivot = worldBounds.center();
    next.focus = ViewFocus{"", pivot, worldBounds.radius(pivot), true};
    next.x = next.y = 0;

    // A physical pan moves close vertices farther on screen than distant
    // ones. Intersect the pan ranges that keep every vertex inside the frame.
    constexpr float padding = .94f;
    const float usableHeight = 1.0f - static_cast<float>(bottomInset) / height;
    const float centerY = 1.0f - usableHeight;
    const Camera base = navigationBase(scene, frame);
    struct Pan { float x, y; };
    auto fit = [&](float zoom, Pan& pan) {
        next.zoom = zoom;
        const auto camera = applyNavigation(base, next, float(scene.width)/scene.height/aspect);
        const auto clip = compose(camera.projection, camera.view);
        const bool perspective = camera.projection[15] != 1;
        const float minimumW = perspective ? std::max(.000001f, next.focus->radius * .001f) : 0;
        const float pivotW = perspective ? -transformPoint(camera.view,pivot)[2] : 1;
        if (pivotW <= minimumW) return false;
        Pan low{-Bounds::limit,-Bounds::limit}, high{Bounds::limit,Bounds::limit};
        for (const auto& point : points) {
            const float w = clip[3] * point[0] + clip[7] * point[1] + clip[11] * point[2] + clip[15];
            if (w <= minimumW) return false;
            const auto projected = transformPoint(clip,point);
            low.x = std::max(low.x, -padding*w - projected[0]);
            high.x = std::min(high.x, padding*w - projected[0]);
            low.y = std::max(low.y, (centerY - padding*usableHeight)*w - projected[1]);
            high.y = std::min(high.y, (centerY + padding*usableHeight)*w - projected[1]);
            if (low.x > high.x || low.y > high.y) return false;
        }
        pan = {(low.x + high.x) / (2*pivotW), (low.y + high.y) / (2*pivotW)};
        return true;
    };

    float low = minPreviewZoom, high = maxPreviewZoom;
    Pan fitted;
    if (!fit(low, fitted)) return false;
    for (int i = 0; i < 24; ++i) {
        const float zoom = std::sqrt(low * high);
        Pan trial;
        if (fit(zoom, trial)) {
            low = zoom;
            fitted = trial;
        } else {
            high = zoom;
        }
    }
    next.zoom = low;
    next.x = fitted.x;
    next.y = fitted.y;
    // A wide scene can fit the screen in X/Y only after every vertex has
    // passed the far plane. Keep the last view and the authored lens intact.
    const auto camera = applyNavigation(base, next, float(scene.width) / scene.height / aspect);
    const auto clip = compose(camera.projection, camera.view);
    bool beyondNear = false, beforeFar = false;
    for (const auto& point : points) {
        const float z = transformPoint(clip, point)[2];
        const float w = clip[3] * point[0] + clip[7] * point[1] + clip[11] * point[2] + clip[15];
        beyondNear |= z >= -w;
        beforeFar |= z <= w;
        if (beyondNear && beforeFar) break;
    }
    if (!beyondNear || !beforeFar)
        throw std::runtime_error("Scene outside camera depth range | Select a part and press F to focus");
    nav = std::move(next);
    return true;
}

bool orbitView(const Scene& scene, int frame, float yaw, float pitch, Navigation& nav) {
    if (!nav.focus && !focusView(scene, frame, -1, false, nav)) return false;
    nav.yaw = std::remainder(nav.yaw + yaw, 360.0f);
    if (pitch != 0) {
        const auto view = nav.viewOrientation.value_or(navigationBase(scene, frame).view);
        constexpr float degreesPerRadian = 57.2957795f;
        const float elevation = std::atan2(view[6], std::hypot(view[2], view[10])) * degreesPerRadian;
        nav.pitch = std::clamp(elevation + nav.pitch + pitch, -89.5f, 89.5f) - elevation;
    }
    return true;
}

namespace {
Camera applyNavigation(Camera camera, const Navigation& nav, float aspectRatio) {
    for (int col = 0; col < 4; ++col) camera.projection[4 * col] *= aspectRatio;
    auto& projection = camera.projection;
    const bool ortho = projection[15] == 1;
    const bool framed = nav.focus && nav.focus->framed;
    if (nav.focus && nav.viewOrientation) camera.view = *nav.viewOrientation;
    const Point pivot = nav.focus ? nav.focus->point : Point{};
    auto target = transformPoint(camera.view,pivot);
    const float narrow = std::max(std::abs(projection[0]),std::abs(projection[5]));
    if (ortho) {
        // Orthographic object size is independent of camera distance.
        float scale = nav.zoom;
        if (framed) {
            target = {0, 0, -orthoFocusDepth * nav.focus->radius};
            projection[12] = projection[13] = 0;
            scale *= orthoCoverage / (nav.focus->radius * narrow);
        }
        auto framing = translation({nav.x,nav.y,0});
        framing[0] = framing[5] = scale;
        projection = compose(framing,projection);
    } else {
        // Dolly along the optical axis. Pan is in normalized screen units
        // at the pivot depth, including any correction for a shifted lens.
        if (framed)
            target = {0, 0, -nav.focus->radius * perspectiveFocusDepth(narrow)};
        const float distance = target[2] < 0 ? -target[2] : 1.0f;
        const float depth = distance / nav.zoom;
        target[2] = target[2] < 0 ? -depth : target[2] + (distance - depth);
        target[0] += (nav.x + (framed ? projection[8] : 0)) * depth / projection[0];
        target[1] += (nav.y + (framed ? projection[9] : 0)) * depth / projection[5];
    }
    if (nav.focus) {
        // Turntable yaw uses world up. Pitch uses the right axis of the yawed view.
        const auto center = translation({-pivot[0], -pivot[1], -pivot[2]});
        auto orientation = camera.view;
        orientation[12] = orientation[13] = orientation[14] = 0;
        const auto yawed = compose(orientation, axisRotation(1, nav.yaw));
        const auto tilted = compose(axisRotation(0, nav.pitch), yawed);
        camera.view = compose(translation(target), compose(tilted, center));
    } else {
        std::copy(target.begin(),target.end(),camera.view.begin()+12);
    }
    return camera;
}

} // namespace

Camera previewCamera(const Scene& scene, int frame, const Navigation& nav, float aspect,
                     const std::vector<Matrix>* poses) {
    return applyNavigation(navigationBase(scene, frame, poses),
                           scene.inspectionCameraNode() < 0 ? nav : Navigation{},
                           aspect > 0 ? float(scene.width)/scene.height/aspect : 1);
}

void applyCameraNavigation(Scene& scene, int frame, int index, const Navigation& nav, float aspect) {
    auto& node = scene.objects.at(index);
    const auto world = scene.worldPoses(frame);
    const Camera base{inverseAffine(world[index]), node.projectionAt(frame)};
    const float ratio = aspect > 0 ? float(scene.width)/scene.height/aspect : 1;
    auto result = applyNavigation(base, nav, ratio);
    const bool ortho = base.projection[15] == 1;
    if (ortho && (nav.x || nav.y) && nav.zoom == 1 && !nav.yaw && !nav.pitch &&
        !nav.viewOrientation && !(nav.focus && nav.focus->framed)) {
        const Point pan{nav.x / (ratio * base.projection[0]), nav.y / base.projection[5], 0};
        result.view = compose(translation(pan),base.view);
    }
    if (result.view != base.view) {
        const auto parent = node.parent < 0 ? identityMatrix : world[node.parent];
        const auto delta = compose(inverseAffine(parent),
            compose(inverseAffine(result.view), compose(base.view, parent)));
        if (node.poses.empty()) node.poses.push_back(identityMatrix);
        for (auto& pose : node.poses) pose = compose(delta, pose);
    }
    if (!ortho || (nav.zoom == 1 && !(nav.focus && nav.focus->framed))) return;
    for (auto& projection : node.cameraProjections) {
        auto lens = applyNavigation({base.view, projection}, nav, ratio).projection;
        for (int col = 0; col < 4; ++col) lens[col*4] /= ratio;
        projection = lens;
    }
}

std::optional<std::pair<std::array<float, 3>, std::array<float, 3>>> previewRay(
    const Camera& camera, float ndcX, float ndcY) {
    const auto& p = camera.projection;
    const float a = p[0] - ndcX * p[3], b = p[4] - ndcX * p[7];
    const float c = p[1] - ndcY * p[3], d = p[5] - ndcY * p[7];
    const float det = a * d - b * c;
    if (std::abs(det) < 1e-8f) return std::nullopt;
    const auto inverseView = inverseAffine(camera.view);
    auto point = [&](float depth) {
        const float w = p[11] * depth + p[15];
        const float x = ndcX * w - p[8] * depth - p[12];
        const float y = ndcY * w - p[9] * depth - p[13];
        return transformPoint(inverseView, {(d * x - b * y) / det, (a * y - c * x) / det, depth});
    };
    return std::make_pair(point(-.01f), point(-1000.0f));
}
