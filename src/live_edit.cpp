#include "live_edit.hpp"
#include "app_control.hpp"
#include "spline.hpp"

#include <GLES3/gl3.h>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace live {
namespace {
std::ostringstream output() {
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream.precision(std::numeric_limits<float>::max_digits10);
    return stream;
}
void vectorJson(std::ostream& out, const MeshPoint& xyz) {
    out << '[' << xyz[0] << ',' << xyz[1] << ',' << xyz[2] << ']';
}
}

std::string meshData(const Object& mesh, bool uvs) {
    if (mesh.batches.empty()) throw std::runtime_error("Expected a mesh");
    auto out = output();
    out << "{\"name\":" << jsonString(mesh.name);
    if (!uvs) {
        out << ",\"smooth\":" << (mesh.smoothShading.value_or(false) ? "true" : "false")
            << ",\"vertices\":[";
        bool comma = false;
        for (const auto& [id,p] : meshPoints(mesh)) {
            if (std::exchange(comma,true)) out << ',';
            out << "{\"id\":" << id << ",\"position\":";
            vectorJson(out,p);
            out << '}';
        }
        out << ']';
    }
    out << ",\"batches\":[";
    bool comma = false;
    for (const auto& batch : mesh.batches) {
        if (std::exchange(comma,true)) out << ',';
        if (uvs) {
            out << "{\"corners\":[";
            for (size_t i = 0; i < batch.vertices.size(); ++i) {
                if (i) out << ',';
                const auto& v = batch.vertices[i];
                out << "{\"id\":" << v.point << ",\"uv\":[" << v.uv[0] << ',' << v.uv[1] << "]}";
            }
        } else {
            out << "{\"faces\":[";
            batch.eachFace([&](size_t first,int count) {
                if (first) out << ',';
                out << '[';
                for (int i = 0; i < count; ++i) {
                    if (i) out << ',';
                    out << batch.vertices[first+i].point;
                }
                out << ']';
            });
        }
        out << "]}";
    }
    return out.str() + "]}";
}

int splinePoint(const Scene& scene, int root, int index) {
    for (int i = root+1; i < int(scene.objects.size()); ++i)
        if (scene.objects[i].parent == root && isSplinePoint(scene,i) && index-- == 0) return i;
    throw std::runtime_error("Unknown spline point");
}

std::string splineData(const Scene& scene, int root, int frame) {
    if (!scene.objects.at(root).spline) throw std::runtime_error("Expected a spline");
    auto out = output();
    out << "{\"points\":[";
    bool comma = false;
    for (int i = root+1; i < int(scene.objects.size()); ++i) {
        const auto& child = scene.objects[i];
        if (child.parent != root || !isSplinePoint(scene,i)) continue;
        if (std::exchange(comma,true)) out << ',';
        const auto pose = scene.sequencePose(child,frame);
        out << "{\"name\":" << jsonString(child.name) << ",\"position\":";
        vectorJson(out,{pose[12],pose[13],pose[14]});
        out << '}';
    }
    return out.str() + "]}";
}

std::string takeData(const Scene& scene, const std::string& name, int sample) {
    auto it = scene.sequence.takes.find(name);
    if (it == scene.sequence.takes.end() || !it->second) throw std::runtime_error("Unknown take");
    const auto& take = *it->second;
    if (take.tracks.empty()) throw std::runtime_error("Empty take");
    const int count = int(take.tracks.begin()->second.size());
    if (sample < -1 || sample >= count) throw std::runtime_error("Sample outside take");
    auto out = output();
    out << "{\"name\":" << jsonString(name) << ",\"samples\":" << count << ",\"nodes\":[";
    bool comma = false;
    for (const auto& node : scene.objects) {
        const auto track = take.tracks.find(node.bindingName());
        if (track == take.tracks.end()) continue;
        if (std::exchange(comma,true)) out << ',';
        out << "{\"name\":" << jsonString(node.name);
        if (sample >= 0) {
            const auto& matrix = track->second.at(sample);
            out << ",\"matrix\":[";
            for (size_t i = 0; i < matrix.size(); ++i) {
                if (i) out << ',';
                out << matrix[i];
            }
            out << ']';
        }
        out << '}';
    }
    out << "],\"materials\":[";
    comma = false;
    for (const auto& entry : take.drivers) {
        if (std::exchange(comma,true)) out << ',';
        out << jsonString(entry.first);
    }
    return out.str() + "]}";
}

std::string poseKeys(const Scene& scene, const std::string& clip) {
    if (!scene.clips.count(clip)) throw std::runtime_error("Unknown transform clip");
    const auto& data = scene.clips.at(clip);
    auto out = output();
    out << "{\"clip\":" << jsonString(clip) << ",\"channels\":" << data.channels << ",\"keys\":[";
    bool comma = false;
    for (const auto& key : data.keys) {
        if (std::exchange(comma,true)) out << ',';
        out << "{\"frame\":" << std::lround(key.frame * scene.fps / 1000)
            << ",\"ms\":" << key.frame << ",\"translate\":";
        vectorJson(out,key.translate);
        out << ",\"rotate\":";
        vectorJson(out,key.rotate);
        out << ",\"scale\":";
        vectorJson(out,key.scale);
        out << ",\"interpolation\":\"" << (key.interpolation == KeyInterpolation::hold ? "hold" :
            data.smooth || key.interpolation == KeyInterpolation::smooth ? "smooth" : "linear") << "\"}";
    }
    return out.str() + "]}";
}

int keyIndex(const Scene& scene, const std::string& clip, int frame) {
    if (!scene.clips.count(clip)) throw std::runtime_error("Unknown transform clip");
    const auto& keys = scene.clips.at(clip).keys;
    int index = -1;
    for (size_t i = 0; i < keys.size(); ++i) {
        if (std::lround(keys[i].frame * scene.fps / 1000) != frame) continue;
        if (index >= 0) throw std::runtime_error("Multiple keys at this frame");
        index = int(i);
    }
    if (index < 0) throw std::runtime_error("No key at this local frame");
    return index;
}

MeshPoint readPoint(std::istream& input) {
    MeshPoint p;
    for (auto& x : p)
        if (!(input >> x) || !std::isfinite(x)) throw std::runtime_error("Expected finite XYZ values");
    return p;
}

bool editVertices(Object& mesh, std::istream& input, const std::vector<unsigned>& ids,
                  const MeshSelection& selection, bool absolute) {
    const auto center = meshSelectionCenter(mesh,selection);
    if (absolute) {
        std::map<unsigned,MeshPoint> points;
        for (auto id : ids) points.emplace(id,readPoint(input));
        return updateMeshPoints(mesh,selection,[&](unsigned id, MeshPoint){ return points.at(id); });
    }
    AnimationKey transform;
    transform.translate = readPoint(input);
    transform.rotate = readPoint(input);
    transform.scale = readPoint(input);
    for (float x : transform.scale) if (x <= 0) throw std::runtime_error("Scale must be positive");
    const auto matrix = animationMatrix(transform);
    return updateMeshPoints(mesh,selection,[&](unsigned,MeshPoint p) {
        MeshPoint result = center;
        for (int i = 0; i < 3; ++i) {
            result[i] += matrix[12+i];
            for (int j = 0; j < 3; ++j) result[i] += matrix[4*j+i]*(p[j]-center[j]);
        }
        return result;
    });
}

// The client encodes the bottom-up RGBA buffer. Keep binary data out of
// the JSON mailbox and restrict scratch writes to this window's directory.
std::string capture(const fs::path& mailbox, const std::string& id, int x, int y, int width, int height) {
    if (!validWindowId(id) || width < 1 || height < 1) throw std::runtime_error("Invalid capture request");
    std::vector<unsigned char> pixels(size_t(width)*height*4);
    glReadPixels(x,y,width,height,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
    if (glGetError() != GL_NO_ERROR) throw std::runtime_error("OpenGL frame capture failed");
    std::ofstream file(mailbox / (id+".rgba"),std::ios::binary);
    file.write(reinterpret_cast<const char*>(pixels.data()),pixels.size());
    file.close();
    if (!file) throw std::runtime_error("Could not write captured pixels");
    return "{\"width\":" + std::to_string(width) + ",\"height\":" + std::to_string(height) + "}";
}
}
