#include "skin.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <istream>
#include <ostream>
#include <stdexcept>

namespace {
template<class T>
void read(std::istream& in, T&& value) {
    if (!(in >> value)) throw std::runtime_error("Invalid character data");
}
}

void readSkins(Scene& scene, std::istream& in) {
    int version, count;
    read(in, version);
    read(in, count);
    if ((version < 1 || version > 4) || count < 0 || static_cast<size_t>(count) > scene.objects.size())
        throw std::runtime_error("Invalid character section");
    for (int i = 0; i < count; ++i) {
        size_t node, points, clips;
        auto skin = std::make_shared<Skin>();
        read(in, node);
        read(in, skin->bones);
        read(in, points);
        read(in, clips);
        if (node >= scene.objects.size() || scene.objects[node].skin || scene.objects[node].batches.empty() ||
            !skin->bones || skin->bones > 512 || points > 1000000 || !clips || clips > 128)
            throw std::runtime_error("Invalid character mesh, bone, or clip count");

        for (size_t j = 0; j < points; ++j) {
            unsigned point;
            size_t weightCount;
            read(in, point);
            read(in, weightCount);
            if (!weightCount || weightCount > skin->bones || skin->weights.count(point))
                throw std::runtime_error("Invalid character vertex weights");
            auto& weights = skin->weights[point];
            double sum = 0;
            for (size_t k = 0; k < weightCount; ++k) {
                SkinWeight weight;
                read(in, weight.bone);
                read(in, weight.weight);
                if (weight.bone >= skin->bones || !std::isfinite(weight.weight) || weight.weight <= 0)
                    throw std::runtime_error("Invalid character weight");
                sum += weight.weight;
                weights.push_back(weight);
            }
            for (auto& weight : weights) weight.weight = static_cast<float>(weight.weight / sum);
        }

        size_t totalTransforms = 0;
        for (size_t j = 0; j < clips; ++j) {
            SkinClip clip;
            read(in, std::quoted(clip.name));
            read(in, clip.fps);
            read(in, clip.samples);
            if (clip.name.empty() || !std::isfinite(clip.fps) || clip.fps <= 0 || clip.fps > 240 ||
                clip.samples < 1 || clip.samples > 100000 ||
                std::any_of(skin->clips.begin(), skin->clips.end(),
                            [&](const auto& other) { return other.name == clip.name; }))
                throw std::runtime_error("Invalid character clip");
            totalTransforms += static_cast<size_t>(clip.samples) * skin->bones;
            if (totalTransforms > 1000000) throw std::runtime_error("Character clip data exceeds the size limit");
            clip.transforms.resize(static_cast<size_t>(clip.samples) * skin->bones);
            for (auto& matrix : clip.transforms) {
                for (auto& component : matrix) {
                    read(in, component);
                    if (!std::isfinite(component)) throw std::runtime_error("Invalid character bone transform");
                }
            }
            skin->clips.push_back(std::move(clip));
        }
        auto& object = scene.objects[node];
        bool placed = true;
        if (version >= 3) read(in, placed);
        if (placed) {
            auto& placement = object.skinPlacement.emplace();
            read(in, placement.clip);
            read(in, placement.firstFrame);
            read(in, placement.lastFrame);
            read(in, placement.firstSample);
            read(in, placement.lastSample);
            read(in, placement.loop);
            if (placement.clip >= clips || placement.firstFrame < scene.start ||
                placement.lastFrame < placement.firstFrame || placement.lastFrame > scene.end ||
                placement.firstSample < 0 || placement.lastSample < placement.firstSample ||
                placement.lastSample >= skin->clips[placement.clip].samples)
                throw std::runtime_error("Character clip is outside its range");
            placement.firstFrame -= scene.start;
            placement.lastFrame -= scene.start;
        }
        if (version >= 2) {
            size_t controls;
            read(in, controls);
            if (controls > skin->bones) throw std::runtime_error("Invalid skin control count");
            std::vector<bool> driven(skin->bones);
            for (size_t k = 0; k < controls; ++k) {
                SkinControl control;
                size_t boneCount;
                read(in, std::quoted(control.node));
                read(in, boneCount);
                if (control.node.empty() || !boneCount || boneCount > skin->bones)
                    throw std::runtime_error("Invalid skin control");
                for (size_t j = 0; j < boneCount; ++j) {
                    size_t bone;
                    read(in, bone);
                    if (bone >= skin->bones || driven[bone]) throw std::runtime_error("Invalid driven bone");
                    driven[bone] = true;
                    control.bones.push_back(bone);
                }
                for (float& v : control.inverseBind) {
                    read(in, v);
                    if (!std::isfinite(v)) throw std::runtime_error("Invalid skin control bind matrix");
                }
                skin->controls.push_back(std::move(control));
            }
        }
        if (version >= 4) {
            size_t n;
            read(in, n);
            read(in, skin->autoRagdoll);
            if ((n && n != skin->bones) || (!n && skin->autoRagdoll))
                throw std::runtime_error("Invalid bind skeleton");
            for (size_t i = 0; i < n; ++i) {
                BindBone b;
                read(in, std::quoted(b.name));
                read(in, b.parent);
                read(in, b.mode);
                if (b.parent < -1 || b.parent >= int(n) || b.mode < 0 || b.mode > 2)
                    throw std::runtime_error("Invalid bone link");
                for (float &v : b.pivot) {
                    read(in, v);
                    if (!std::isfinite(v))
                        throw std::runtime_error("Invalid bind pivot");
                }
                skin->skeleton.push_back(std::move(b));
            }
        }
        object.skin = std::move(skin);
    }
}

void writeSkins(const Scene& scene, std::ostream& out) {
    const auto count = std::count_if(scene.objects.begin(), scene.objects.end(),
                                     [](const auto& object) { return object.skin != nullptr; });
    if (!count) return;
    const bool skeletons=std::any_of(scene.objects.begin(),scene.objects.end(),[](const auto& o){return o.skin && !o.skin->skeleton.empty();});
    out << "SKINS " << (skeletons?4:3) << " " << count << '\n';
    for (size_t i = 0; i < scene.objects.size(); ++i) {
        const auto& object = scene.objects[i];
        if (!object.skin) continue;
        const auto& skin = *object.skin;
        out << i << ' ' << skin.bones << ' ' << skin.weights.size() << ' ' << skin.clips.size() << '\n';
        for (const auto& [point, weights] : skin.weights) {
            out << point << ' ' << weights.size();
            for (const auto& weight : weights) out << ' ' << weight.bone << ' ' << weight.weight;
            out << '\n';
        }
        for (const auto& clip : skin.clips) {
            out << std::quoted(clip.name) << ' ' << clip.fps << ' ' << clip.samples << '\n';
            for (const auto& matrix : clip.transforms) {
                for (float value : matrix) out << value << ' ';
                out << '\n';
            }
        }
        out << object.skinPlacement.has_value() << '\n';
        if (object.skinPlacement) {
            const auto& placement = *object.skinPlacement;
            out << placement.clip << ' ' << scene.start + placement.firstFrame << ' '
                << scene.start + placement.lastFrame << ' ' << placement.firstSample << ' '
                << placement.lastSample << ' ' << placement.loop << '\n';
        }
        out << skin.controls.size() << '\n';
        for (const auto& control : skin.controls) {
            out << std::quoted(control.node) << ' ' << control.bones.size();
            for (const auto bone : control.bones) out << ' ' << bone;
            for (const float value : control.inverseBind) out << ' ' << value;
            out << '\n';
        }
        if (skeletons) {
            out << skin.skeleton.size() << ' ' << skin.autoRagdoll << '\n';
            for (const auto &b : skin.skeleton) {
                out << std::quoted(b.name) << ' ' << b.parent << ' ' << b.mode;
                for (float v : b.pivot)
                    out << ' ' << v;
                out << '\n';
            }
        }
    }
}

const SkinClip& checkedSkinClip(const Object& object, size_t index) {
    if (!object.skin || index >= object.skin->clips.size())
        throw std::runtime_error("Missing skeletal clip on " + object.name);
    const auto& clip = object.skin->clips[index];
    const auto bones = object.skin->bones;
    if (!bones || clip.samples < 1 || !(clip.fps > 0) || !std::isfinite(clip.fps) ||
        clip.transforms.size() / bones != size_t(clip.samples) || clip.transforms.size() % bones)
        throw std::runtime_error("Invalid skeletal samples on " + object.name);
    return clip;
}

std::vector<Matrix> skinPalette(const Object& object, int frame, double fps, const SkinPlacement* preview) {
    if (!preview && object.skinPlacement) preview = &*object.skinPlacement;
    const auto& clip = checkedSkinClip(object, preview ? preview->clip : 0);
    const auto& skin = *object.skin;
    if (!preview) return {clip.transforms.begin(), clip.transforms.begin() + skin.bones};
    const auto& place = *preview;
    if (place.firstSample < 0 || place.lastSample >= clip.samples || place.firstSample > place.lastSample ||
        place.firstFrame > place.lastFrame || !(fps > 0) || !std::isfinite(fps))
        throw std::runtime_error("Invalid skeletal placement on " + object.name);
    const int length = place.lastSample - place.firstSample + 1;
    const double time = double(std::clamp(frame, place.firstFrame, place.lastFrame)) - place.firstFrame;
    const double sample = time * clip.fps / fps;
    if (!std::isfinite(sample)) throw std::runtime_error("Invalid skeletal sample time");
    const double point = place.loop ? std::fmod(sample, length) : std::min(sample, double(length - 1));
    const int first = static_cast<int>(point);
    const int next = first + 1 < length ? first + 1 : (place.loop ? 0 : first);
    const float t = static_cast<float>(point - first);
    std::vector<Matrix> result(skin.bones);
    for (size_t bone = 0; bone < skin.bones; ++bone) {
        const auto& a = clip.transforms[(place.firstSample + first)*skin.bones + bone];
        const auto& b = clip.transforms[(place.firstSample + next)*skin.bones + bone];
        for (size_t j = 0; j < a.size(); ++j) result[bone][j] = a[j] + (b[j] - a[j]) * t;
    }
    return result;
}

void applySkinControls(const Scene& scene, size_t mesh, const std::vector<Matrix>& world,
                       std::vector<Matrix>& palette) {
    const auto& controls = scene.objects[mesh].skin->controls;
    if (controls.empty()) return;
    const auto inverseMesh = inverseAffine(world[mesh]);
    for (const auto& control : controls) {
        const auto node = std::find_if(scene.objects.begin(), scene.objects.end(), [&](const Object& object) {
            return object.parent == static_cast<int>(mesh) && object.matchesSidecarName(control.node);
        });
        if (node == scene.objects.end()) continue;
        const auto local = compose(inverseMesh, world[node - scene.objects.begin()]);
        const auto delta = compose(local, control.inverseBind);
        for (const auto bone : control.bones) palette.at(bone) = compose(delta, palette.at(bone));
    }
}

void deformSkin(const Skin& skin, const std::vector<Matrix>& palette, std::vector<Vertex>& vertices) {
    for (auto& vertex : vertices) {
        const auto weights = skin.weights.find(vertex.point);
        if (weights == skin.weights.end()) continue;
        const auto original = vertex;
        std::fill_n(vertex.position, 3, 0.0f);
        std::fill_n(vertex.normal, 3, 0.0f);
        for (const auto& weight : weights->second) {
            const auto& m = palette.at(weight.bone);
            for (int axis = 0; axis < 3; ++axis) {
                float position = m[12 + axis], normal = 0;
                for (int col = 0; col < 3; ++col) {
                    position += m[col*4 + axis] * original.position[col];
                    normal += m[col*4 + axis] * original.normal[col];
                }
                vertex.position[axis] += weight.weight * position;
                vertex.normal[axis] += weight.weight * normal;
            }
        }
        if (std::hypot(vertex.normal[0], vertex.normal[1], vertex.normal[2]) < .000001f)
            std::copy_n(original.normal, 3, vertex.normal);
    }
}
