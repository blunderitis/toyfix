#include "project_archive.hpp"
#include "material_files.hpp"
#include "scene.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <istream>
#include <iterator>
#include <ostream>
#include <stdexcept>
#include <string_view>

namespace {
template<class T>
void read(std::istream& in, T&& value) {
    if (!(in >> value)) throw std::runtime_error("Malformed stage data");
}

float number(std::istream& in) {
    float value;
    read(in, value);
    if (!std::isfinite(value)) throw std::runtime_error("Non-finite stage value");
    return value;
}
}

Matrix inverseAffine(const Matrix& m) {
    const std::array<float, 3> a{m[0], m[1], m[2]}, b{m[4], m[5], m[6]}, c{m[8], m[9], m[10]};
    auto cross = [](const auto& u, const auto& v) {
        return std::array<float, 3>{u[1]*v[2]-u[2]*v[1], u[2]*v[0]-u[0]*v[2],
                                    u[0]*v[1]-u[1]*v[0]};
    };
    const auto x = cross(b, c), y = cross(c, a), z = cross(a, b);
    const float det = a[0]*x[0] + a[1]*x[1] + a[2]*x[2];
    if (!std::isfinite(det) || det == 0) throw std::runtime_error("Camera transform is singular");
    Matrix inverse = identityMatrix;
    for (int col = 0; col < 3; ++col) {
        inverse[col*4] = x[col] / det;
        inverse[col*4+1] = y[col] / det;
        inverse[col*4+2] = z[col] / det;
    }
    for (int row = 0; row < 3; ++row)
        inverse[12+row] = -(inverse[row]*m[12] + inverse[4+row]*m[13] + inverse[8+row]*m[14]);
    return inverse;
}

MaterialTracks Scene::materialTracks() const {
    MaterialTracks result;
    for (const auto& [name, material] : materials)
        if (!material.keys.empty()) result.emplace(name, material.keys);
    return result;
}

size_t Scene::materialUseCount(const std::string& name) const {
    return std::count_if(objects.begin(), objects.end(),
                         [&](const Object& node) { return node.material == name; });
}

int Scene::cameraNode(const std::string& name) const {
    if (name.empty()) return -1;
    for (size_t i = 0; i < objects.size(); ++i)
        if (objects[i].isCamera() && objects[i].matchesSidecarName(name))
            return static_cast<int>(i);
    return -1;
}

std::string Scene::inspectionCameraLabel() const {
    const int node = inspectionCameraNode();
    return node < 0 ? "<viewport>" : objects[node].name;
}

const std::string& Scene::renderCameraName(int frame) const {
    const auto after = cameraCuts.upper_bound(frame);
    if (after != cameraCuts.begin()) return std::prev(after)->second;
    const auto first = std::find_if(objects.begin(), objects.end(), [](const Object& node) { return node.isCamera(); });
    static const std::string none;
    return first == objects.end() ? none : first->name;
}

Camera Scene::renderCamera(int frame, const std::vector<Matrix>& world) const {
    const auto& name = renderCameraName(frame);
    const int index = cameraNode(name);
    if (index < 0) throw std::runtime_error("Add a camera to render the movie");
    return {inverseAffine(world.at(index)), objects[index].projectionAt(frame)};
}

void Scene::loadStage(std::istream& in, const fs::path& path) {
    int version, count;
    read(in, version);
    if (version != 1) throw std::runtime_error("Unknown stage version");
    read(in, count);
    if (count < 0 || count > 1000000) throw std::runtime_error("Invalid material count");
    for (int k = 0; k < count; ++k) {
        std::string name, shader;
        int properties;
        read(in, std::quoted(name));
        read(in, std::quoted(shader));
        read(in, properties);
        if (name.empty() || properties < 0 || properties > 1024 ||
            !materials.try_emplace(name).second) throw std::runtime_error("Invalid material");
        auto& material = materials.at(name);
        if (!shader.empty()) material.shaderPath = projectAsset(path.parent_path(), fs::u8path(shader));
        for (int i = 0; i < properties; ++i) {
            std::string uniform;
            MaterialValue value;
            read(in, std::quoted(uniform));
            read(in, value.components);
            if (uniform.empty() || value.components < 1 || value.components > 4)
                throw std::runtime_error("Invalid material property");
            for (int c = 0; c < value.components; ++c) value.values[c] = number(in);
            if (!material.properties.emplace(uniform, value).second)
                throw std::runtime_error("Duplicate material property");
        }
    }
    loadProjectMaterials(materials, projectFile(path,"mat",language));
    read(in, count);
    if (count < 0 || static_cast<size_t>(count) > objects.size()) throw std::runtime_error("Invalid stage node count");
    int lights = 0;
    for (int k = 0; k < count; ++k) {
        size_t index;
        char kind;
        read(in, index);
        read(in, kind);
        if (index >= objects.size()) throw std::runtime_error("Invalid stage node");
        auto& object = objects[index];
        if (!object.material.empty() || object.light || object.isCamera())
            throw std::runtime_error("Duplicate stage node");
        if (kind == 'm') {
            read(in, std::quoted(object.material));
            if (!materials.count(object.material))
                requireCompanion(path, language, "mat", "material '" + object.material + "'");
            if (object.batches.empty() || !materials.count(object.material))
                throw std::runtime_error("Invalid material assignment");
        } else if ((kind == 'c' || kind == 'p') && object.batches.empty()) {
            object.cameraProjections.resize(kind == 'p' ? cameras.size() : 1);
            for (auto& projection : object.cameraProjections)
                for (auto& value : projection) value = number(in);
        } else if (kind == 'l' && object.batches.empty()) {
            int type;
            read(in, type);
            if (type < 0 || type > 3 || ++lights > maxSceneLights)
                throw std::runtime_error("Invalid light type or too many lights");
            auto& light = object.light.emplace();
            light.kind = static_cast<LightKind>(type);
            for (auto& value : light.color) value = number(in);
            light.intensity = number(in);
            light.spotDegrees = number(in);
            for (auto& value : light.areaSize) value = number(in);
            if (light.intensity < 0 || light.spotDegrees <= 0 || light.spotDegrees >= 180 ||
                light.areaSize[0] <= 0 || light.areaSize[1] <= 0)
                throw std::runtime_error("Invalid light parameters");
        } else throw std::runtime_error("Invalid stage node type");
    }
    read(in, count);
    if (count < 0 || static_cast<size_t>(count) > cameras.size()) throw std::runtime_error("Invalid camera cut count");
    for (int i = 0; i < count; ++i) {
        int frame;
        std::string camera;
        read(in, frame);
        read(in, std::quoted(camera));
        if (frame < start || frame > end ||
            !cameraCuts.emplace(frame - start, camera).second) throw std::runtime_error("Invalid camera cut");
    }
}

void Scene::writeStage(std::ostream& out) const {
    const auto count = std::count_if(objects.begin(), objects.end(),
        [](const Object& node) { return !node.material.empty() || node.light || node.isCamera(); });
    if (materials.empty() && !count && cameraCuts.empty()) return;
    out << "STAGE 1\n0\n";
    out << count << '\n';
    for (size_t i = 0; i < objects.size(); ++i) {
        const auto& node = objects[i];
        if (!node.material.empty()) out << i << " m " << std::quoted(node.material) << '\n';
        else if (node.isCamera()) {
            out << i << (node.cameraProjections.size() == 1 ? " c" : " p");
            for (const auto& projection : node.cameraProjections)
                for (float value : projection) out << ' ' << value;
            out << '\n';
        } else if (node.light) {
            const auto& light = *node.light;
            out << i << " l " << static_cast<int>(light.kind);
            for (float value : light.color) out << ' ' << value;
            out << ' ' << light.intensity << ' ' << light.spotDegrees << ' '
                << light.areaSize[0] << ' ' << light.areaSize[1] << '\n';
        }
    }
    out << cameraCuts.size() << '\n';
    for (const auto& [frame, camera] : cameraCuts)
        out << start + frame << ' ' << std::quoted(camera) << '\n';
}
