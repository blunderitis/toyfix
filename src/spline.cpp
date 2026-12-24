#include "spline.hpp"
#include "rotation.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace {
using P = SplinePoint;
P sub(P a, P b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
float dot(P a, P b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
P cross(P a, P b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
P unit(P a) {
    float n = std::sqrt(dot(a, a));
    if (!(n > 1.e-7f))
        throw std::runtime_error("Spline or target has a degenerate axis");
    for (auto &x : a)
        x /= n;
    return a;
}
P column(const Matrix &m, int n) { return {m[4 * n], m[4 * n + 1], m[4 * n + 2]}; }
P direction(const Matrix &m, P v) {
    P out{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            out[r] += m[4 * c + r] * v[c];
    return out;
}
struct Rail {
    std::vector<P> points;
    std::vector<double> distance;
    explicit Rail(std::vector<P> path) : points(std::move(path)) {
        if (points.size() < 2)
            throw std::runtime_error("A spline needs two distinct control points");
        distance.push_back(0);
        for (size_t i = 1; i < points.size(); ++i) {
            auto d = sub(points[i], points[i - 1]);
            distance.push_back(distance.back() + std::sqrt(dot(d, d)));
        }
        if (!(distance.back() > 1.e-6))
            throw std::runtime_error("Spline has zero length");
    }
    P at(double fraction) const {
        double d = std::clamp(fraction, 0., 1.) * distance.back();
        auto i = std::clamp<size_t>(std::upper_bound(distance.begin(), distance.end(), d) - distance.begin(),
                                    1, points.size() - 1);
        auto p = points[i - 1];
        double span = distance[i] - distance[i - 1];
        for (int k = 0; k < 3; ++k)
            p[k] += float((span ? (d - distance[i - 1]) / span : 0) * (points[i][k] - p[k]));
        return p;
    }
};
} // namespace

bool isSplinePoint(const Scene &scene, int node) {
    const auto &o = scene.objects.at(node);
    o.validateParent(node);
    return o.parent >= 0 && scene.objects[o.parent].spline && !o.spline && !o.isCamera() && !o.light &&
           o.batches.empty();
}

std::vector<SplinePoint> splinePath(const Scene &scene, int spline, const std::vector<Matrix> &world) {
    std::vector<P> points, path;
    for (size_t i = 0; i < world.size(); ++i)
        if (scene.objects[i].parent == spline && isSplinePoint(scene, int(i))) {
            auto p = column(world[i], 3);
            if (points.empty() || p != points.back())
                points.push_back(p);
        }
    if (points.size() < 2)
        return points;
    path.push_back(points.front());
    for (size_t i = 1; i < points.size(); ++i) {
        const P &a = points[i > 1 ? i - 2 : 0], &b = points[i - 1], &c = points[i],
                &d = points[std::min(i + 1, points.size() - 1)];
        for (int j = 1; j <= 48; ++j) {
            float t = j / 48.f;
            P p;
            for (int k = 0; k < 3; ++k)
                p[k] = b[k] + .5f * t *
                                  ((c[k] - a[k]) + t * ((2 * a[k] - 5 * b[k] + 4 * c[k] - d[k]) +
                                                        t * (-a[k] + 3 * b[k] - 3 * c[k] + d[k])));
            path.push_back(p);
        }
    }
    return path;
}

SplineBake sampleSplineBake(const Scene &scene, int spline, int target, RenderRange range, bool location,
                            bool rotation) {
    if (!location && !rotation)
        throw std::runtime_error("Choose Track location or Track rotation");
    if (range.first < 0 || range.last <= range.first || range.last > scene.end - scene.start)
        throw std::runtime_error("Bake end must follow start inside the movie range");
    if (scene.fps > 1000)
        throw std::runtime_error("Pose clips support up to 1000 distinct frames per second");
    for (int i = spline; i >= 0; i = scene.objects[i].parent) {
        scene.objects.at(i).validateParent(i);
        if (i == target)
            throw std::runtime_error("Target cannot parent its own spline");
    }
    if (isSplinePoint(scene, target) && scene.objects[target].parent == spline)
        throw std::runtime_error("Target cannot be a control point of the same spline");
    const auto &node = scene.objects.at(target);
    SplineBake bake;
    bake.clip.owner = node.bindingName();
    bake.clip.channels = (location ? 1 : 0) | (rotation ? 2 : 0);
    P up{}, previousAngles{};
    for (int frame = range.first; frame <= range.last; ++frame) {
        auto world = scene.worldPoses(frame);
        Rail rail(splinePath(scene, spline, world));
        const double t = double(frame - range.first) / (range.last - range.first);
        const Matrix &parent = node.parent < 0 ? identityMatrix : world[node.parent];
        const Matrix &base =
            node.basePose(frame);
        auto inverse = inverseAffine(compose(parent, base));
        AnimationKey key;
        key.frame = int(std::lround((frame - range.first) * 1000. / scene.fps));
        if (location) {
            key.translate = direction(inverse, rail.at(t));
            for (int i = 0; i < 3; ++i)
                key.translate[i] += inverse[12 + i];
        }
        if (rotation) {
            // Local -Z follows the tangent. Carry the initial up vector along the path.
            P z = unit(sub(rail.at(t - .0001), rail.at(t + .0001)));
            if (frame == range.first)
                up = unit(column(world[target], 1));
            P x = cross(up, z);
            if (dot(x, x) < 1.e-8f)
                x = cross(std::abs(z[1]) < .9f ? P{0, 1, 0} : P{1, 0, 0}, z);
            up = unit(cross(z, unit(x)));
            P lz = unit(direction(inverse, z)), lx = unit(cross(direction(inverse, up), lz)),
              ly = cross(lz, lx);
            key.rotate = rotationDegrees(lx, ly, lz);
            // Both Euler triples give the same orientation. Keep the one nearest the previous key.
            P alternate{key.rotate[0] + 180.f, 180.f - key.rotate[1], key.rotate[2] + 180.f};
            auto unwrap = [&](P& angles) {
                for (int i = 0; i < 3; ++i)
                    angles[i] = previousAngles[i] + std::remainder(angles[i] - previousAngles[i], 360.f);
                auto delta = sub(angles, previousAngles);
                return dot(delta, delta);
            };
            auto distance = unwrap(key.rotate);
            if (unwrap(alternate) < distance)
                key.rotate = alternate;
            previousAngles = key.rotate;
        }
        auto original = scene.sequencePose(node, frame), desired = original;
        auto sampled = compose(base, animationMatrix(key));
        if (location)
            std::copy_n(sampled.begin() + 12, 3, desired.begin() + 12);
        if (rotation)
            for (int c = 0; c < 3; ++c) {
                auto axis = unit(column(sampled, c)), old = column(original, c);
                for (int r = 0; r < 3; ++r)
                    desired[4 * c + r] = axis[r] * std::sqrt(dot(old, old));
            }
        bake.previewOffsets.push_back(compose(inverseAffine(original), desired));
        bake.clip.keys.push_back(key);
    }
    return bake;
}
