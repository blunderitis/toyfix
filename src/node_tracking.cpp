#include "scene.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace {
using Vector = std::array<float, 3>;

Vector column(const Matrix& m, int i) { return {m[4*i], m[4*i+1], m[4*i+2]}; }
Vector cross(const Vector& a, const Vector& b) {
    return {a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]};
}
float dot(const Vector& a, const Vector& b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }
bool normalize(Vector& v) {
    const float length = std::hypot(v[0], v[1], v[2]);
    if (length < 1e-6f) return false;
    for (auto& component : v) component /= length;
    return true;
}

void aimAt(Matrix& world, const Matrix& target, bool negativeZ) {
    Vector z{};
    for (int i = 0; i < 3; ++i)
        z[i] = (target[12+i] - world[12+i]) * (negativeZ ? -1.f : 1.f);
    auto oldZ = column(world, 2);
    auto oldX = cross(column(world, 1), oldZ);
    if (!normalize(z) || !normalize(oldZ) || !normalize(oldX)) return;
    auto x = cross({0, 1, 0}, z);
    if (!normalize(x)) {
        // At a vertical pole use a fixed reference: scrubbing is independent of playback history.
        x = cross({0, 0, 1}, z);
        normalize(x);
    }
    const auto oldY = cross(oldZ, oldX), y = cross(z, x);
    // Rotate the basis as a unit to preserve scale, reflection and inherited shear.
    for (int axis = 0; axis < 3; ++axis) {
        const auto v = column(world, axis);
        const float u = dot(oldX, v), h = dot(oldY, v), f = dot(oldZ, v);
        for (int i = 0; i < 3; ++i) world[4*axis+i] = x[i]*u + y[i]*h + z[i]*f;
    }
}
}

// A target may occur later in the file. Visit parents and targets before their followers.
// Use an explicit stack so deeply nested scenes do not consume the C++ call stack.
std::vector<int> Scene::poseOrder(const std::map<size_t, size_t>& interactiveLookAt) const {
    std::vector<int> order;
    order.reserve(objects.size());
    enum class Visit { waiting, visiting, finished };
    std::vector<Visit> state(objects.size(), Visit::waiting);
    struct Task { int node; bool afterDependencies; };
    std::vector<Task> pending;
    for (int root = 0; root < int(objects.size()); ++root) {
        if (state[root] == Visit::finished) continue;
        pending.push_back({root, false});
        while (!pending.empty()) {
            const auto [node, afterDependencies] = pending.back();
            pending.pop_back();
            if (afterDependencies) {
                state[node] = Visit::finished;
                order.push_back(node);
                continue;
            }
            if (node >= int(objects.size())) throw std::runtime_error("Unknown tracking target");
            if (state[node] == Visit::finished) continue;
            if (state[node] == Visit::visiting) throw std::runtime_error("Tracking cycle at " + objects[node].name);
            state[node] = Visit::visiting;
            pending.push_back({node, true});
            const auto& o = objects[node];
            auto aim = o.tracking.lookAt;
            if (auto it = interactiveLookAt.find(node); it != interactiveLookAt.end()) aim = int(it->second);
            for (int dependency : {o.parent, o.tracking.follow, aim})
                if (dependency >= 0) pending.push_back({dependency, false});
        }
    }
    return order;
}

std::vector<Matrix> Scene::worldPoses(int frame, const std::vector<Matrix>* localOffsets) const {
    if (localOffsets && localOffsets->size() != objects.size())
        throw std::runtime_error("Pose offsets do not match the scene");
    std::vector<Matrix> world(objects.size());
    auto evaluate = [&](int i) {
        const auto& o = objects[i];
        o.validateParent(i);
        auto local = sequencePose(o, frame);
        if (previewKey && previewKey->first == i && previewKey->second.frame == frame) {
            const auto& base = o.basePose(frame);
            local = compose(base, animationMatrix(previewKey->second));
        }
        if (localOffsets) local = compose(local, (*localOffsets)[i]);
        auto& m = world[i];
        m = o.parent < 0 ? local : compose(world[o.parent], local);
        const auto& tracking = o.tracking;
        if (tracking.follow >= 0) {
            const auto& target = world[tracking.follow];
            for (int axis = 0; axis < 3; ++axis)
                m[12+axis] += target[12+axis] - tracking.followOrigin[axis];
        }
        if (tracking.lookAt >= 0)
            aimAt(m, world[tracking.lookAt], o.isCamera() || o.light.has_value());
    };
    if (std::any_of(objects.begin(), objects.end(), [](const Object& o){ return o.tracking.active(); })) {
        for (int i : poseOrder()) evaluate(i);
    } else {
        for (int i = 0; i < int(objects.size()); ++i) evaluate(i);
    }
    return world;
}
