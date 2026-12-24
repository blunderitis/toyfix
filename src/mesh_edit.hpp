#pragma once

#include "scene.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>

using MeshPoint = std::array<float, 3>;
using MeshSelection = std::set<unsigned>;

inline MeshPoint faceNormal(const Batch& batch, size_t offset, int size) {
    MeshPoint normal{};
    for (int i = 0; i < size; ++i) {
        const auto& a = batch.vertices[offset + i].position;
        const auto& b = batch.vertices[offset + (i + 1) % size].position;
        for (int k = 0; k < 3; ++k) {
            const int u = (k + 1) % 3, v = (k + 2) % 3;
            normal[k] += a[u] * b[v] - a[v] * b[u];
        }
    }
    return normal;
}

struct NormalContribution {
    MeshPoint direction;
    float angle;
};
using NormalContributions = std::map<unsigned, std::vector<NormalContribution>>;

inline NormalContributions averagedNormals(const Object& object) {
    NormalContributions result;
    for (const auto& batch : object.batches) {
        batch.eachFace([&](size_t first, int count) {
            auto normal = faceNormal(batch, first, count);
            const float length = std::hypot(normal[0], normal[1], normal[2]);
            if (!(length > 0) || !std::isfinite(length)) return;
            for (auto& component : normal) component /= length;
            for (int i = 0; i < count; ++i) {
                const auto& center = batch.vertices[first + i];
                const auto& prev = batch.vertices[first + (i + count - 1) % count];
                const auto& next = batch.vertices[first + (i + 1) % count];
                MeshPoint a{}, b{}, cross{};
                for (int axis = 0; axis < 3; ++axis) {
                    a[axis] = prev.position[axis] - center.position[axis];
                    b[axis] = next.position[axis] - center.position[axis];
                }
                float dot = 0;
                for (int axis = 0; axis < 3; ++axis) {
                    const int u = (axis + 1) % 3, v = (axis + 2) % 3;
                    cross[axis] = b[u] * a[v] - b[v] * a[u];
                    dot += a[axis] * b[axis];
                }
                float angle = std::atan2(std::hypot(cross[0], cross[1], cross[2]), dot);
                if (cross[0]*normal[0] + cross[1]*normal[1] + cross[2]*normal[2] < 0)
                    angle = 6.28318531f - angle;
                if (angle > 0 && std::isfinite(angle))
                    result[center.point].push_back({normal, angle});
            }
        });
    }
    return result;
}

inline MeshPoint smoothCorner(unsigned point, const MeshPoint& face, const NormalContributions& normals) {
    const auto it = normals.find(point);
    if (it == normals.end()) return face;
    const float length = std::hypot(face[0], face[1], face[2]);
    if (!(length > 0) || !std::isfinite(length)) return face;
    MeshPoint sum{};
    for (const auto& contribution : it->second) {
        const auto& normal = contribution.direction;
        const float dot = face[0]*normal[0] + face[1]*normal[1] + face[2]*normal[2];
        // Keep creases of 60 degrees or sharper out of this corner's normal.
        if (dot <= .5f * length) continue;
        for (int axis = 0; axis < 3; ++axis)
            sum[axis] += normal[axis] * contribution.angle;
    }
    return sum;
}

inline void setRenderNormal(Vertex& vertex, const MeshPoint& normal) {
    const float length = std::hypot(normal[0], normal[1], normal[2]);
    if (length > 0 && std::isfinite(length))
        for (int axis = 0; axis < 3; ++axis) vertex.normal[axis] = normal[axis] / length;
}

inline std::vector<Vertex> triangulate(const Batch& batch,
                                       std::optional<bool> smoothing = std::nullopt,
                                       const NormalContributions& smooth = {}) {
    std::vector<Vertex> triangles;
    triangles.reserve(batch.vertices.size());
    batch.eachFace([&](size_t offset, int size) {
        std::array<Vertex, 4> v;
        std::copy_n(batch.vertices.begin() + offset, size, v.begin());
        if (smoothing.has_value()) {
            const auto flat = faceNormal(batch, offset, size);
            for (int i = 0; i < size; ++i)
                setRenderNormal(v[i], *smoothing ? smoothCorner(v[i].point, flat, smooth) : flat);
        }
        if (size == 3) {
            triangles.insert(triangles.end(), v.begin(), v.begin() + 3);
            return;
        }
        const auto n = faceNormal(batch, offset, size);
        auto facing = [&](int a, int b, int c) {
            float dot = 0;
            for (int k = 0; k < 3; ++k) {
                const int u = (k + 1) % 3, w = (k + 2) % 3;
                dot += n[k] * ((v[b].position[u] - v[a].position[u]) * (v[c].position[w] - v[a].position[w]) -
                               (v[b].position[w] - v[a].position[w]) * (v[c].position[u] - v[a].position[u]));
            }
            return dot;
        };
        // Choose the interior diagonal for a concave quad.
        if ((facing(0, 1, 2) <= 0 || facing(0, 2, 3) <= 0) &&
            facing(0, 1, 3) > 0 && facing(1, 2, 3) > 0)
            triangles.insert(triangles.end(), {v[0], v[1], v[3], v[1], v[2], v[3]});
        else
            triangles.insert(triangles.end(), {v[0], v[1], v[2], v[0], v[2], v[3]});
    });
    return triangles;
}

inline std::map<unsigned, MeshPoint> meshPoints(const Object& object) {
    std::map<unsigned, MeshPoint> points;
    for (const auto& batch : object.batches)
        for (const auto& v : batch.vertices)
            points.try_emplace(v.point, MeshPoint{v.position[0], v.position[1], v.position[2]});
    return points;
}

inline MeshPoint meshSelectionCenter(const Object& object, const MeshSelection& selection) {
    MeshPoint center{};
    size_t count = 0;
    for (const auto& [id, point] : meshPoints(object)) {
        if (!selection.count(id)) continue;
        for (int i = 0; i < 3; ++i) center[i] += point[i];
        ++count;
    }
    if (count != selection.size()) throw std::runtime_error("Unknown vertex ID");
    if (!count) throw std::runtime_error("Select vertices first");
    for (float& component : center) component /= count;
    return center;
}

// Update every corner of an ID together, including both sides of UV seams.
template<class Edit>
bool updateMeshPoints(Object& object, const MeshSelection& selection, Edit edit) {
    bool moved = false;
    for (auto& batch : object.batches)
        for (auto& v : batch.vertices) {
            if (!selection.count(v.point)) continue;
            const MeshPoint point = edit(v.point, MeshPoint{v.position[0],v.position[1],v.position[2]});
            for (int i = 0; i < 3; ++i) {
                if (!std::isfinite(point[i]))
                    throw std::runtime_error("Vertex transform exceeds the scene's numeric range");
                moved |= v.position[i] != point[i];
                v.position[i] = point[i];
            }
        }

    if (!moved) return false;

    // Preserve corner splits: normals only share a sum when their vertex ID
    // and original corner normal match.
    using NormalKey = std::pair<unsigned, MeshPoint>;
    std::map<NormalKey, MeshPoint> sums;
    std::set<NormalKey> changed;
    auto normalKey = [](const Vertex& v) {
        return NormalKey{v.point, {v.normal[0], v.normal[1], v.normal[2]}};
    };
    for (const auto& batch : object.batches) {
        batch.eachFace([&](size_t first, int count) {
            const auto n = faceNormal(batch, first, count);
            bool affected = false;
            for (int i = 0; i < count; ++i)
                affected |= selection.count(batch.vertices[first + i].point) != 0;
            for (int i = 0; i < count; ++i) {
                const auto key = normalKey(batch.vertices[first + i]);
                auto& sum = sums[key];
                for (int k = 0; k < 3; ++k) sum[k] += n[k];
                if (affected) changed.insert(key);
            }
        });
    }
    for (auto& batch : object.batches)
        for (auto& v : batch.vertices) {
            const auto key = normalKey(v);
            if (!changed.count(key)) continue;
            const auto& n = sums.at(key);
            const float length = std::hypot(n[0], n[1], n[2]);
            if (length > 0 && std::isfinite(length))
                for (int i = 0; i < 3; ++i) v.normal[i] = n[i] / length;
        }
    return true;
}

inline bool editMeshPoints(Object& object, const MeshSelection& selection, const MeshPoint& offset,
                           char scaleAxis = 0, float factor = 1) {
    if (!(factor > 0) || !std::isfinite(factor))
        throw std::runtime_error("Scale must be positive and finite");
    const auto center = factor == 1 ? MeshPoint{} : meshSelectionCenter(object, selection);
    return updateMeshPoints(object,selection,[&](unsigned, MeshPoint p) {
        for (int i = 0; i < 3; ++i) {
            if (factor != 1 && (!scaleAxis || scaleAxis - 'x' == i))
                p[i] = center[i] + (p[i] - center[i]) * factor;
            p[i] += offset[i];
        }
        return p;
    });
}
