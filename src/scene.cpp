#include "project_archive.hpp"
#include "project_input.hpp"
#include "material_files.hpp"
#include "scene.hpp"
#include "skin.hpp"
#include "scene_animation.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace {
template<class T>
void read(std::istream& in, T&& value) {
    if (!(in >> value)) throw std::runtime_error("Truncated or malformed scene");
}

template<class Range>
void readFloats(std::istream& in, Range& range) {
    for (float& value : range) {
        read(in, value);
        if (!std::isfinite(value)) throw std::runtime_error("Non-finite scene value");
    }
}

}

Matrix compose(const Matrix& parent, const Matrix& local) {
    Matrix world{};
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 4; ++row)
            for (int k = 0; k < 4; ++k)
                world[col * 4 + row] += parent[k * 4 + row] * local[col * 4 + k];
    return world;
}

Matrix axisRotation(int axis, float degrees) {
    const float radians = degrees * (3.14159265358979323846f / 180);
    const int a = (axis + 1) % 3;
    const int b = (axis + 2) % 3;
    Matrix result = identityMatrix;
    result[a * 4 + a] = result[b * 4 + b] = std::cos(radians);
    result[a * 4 + b] = std::sin(radians);
    result[b * 4 + a] = -result[a * 4 + b];
    return result;
}

AnimationKey sampleAnimation(const std::vector<AnimationKey>& keys, double time,
                             bool smooth, const AnimationKey* first) {
    if (keys.empty()) return {};
    if (time <= keys.front().frame) return first ? *first : keys.front();
    if (time >= keys.back().frame) return keys.back();
    const auto next = std::upper_bound(keys.begin(), keys.end(), time,
        [](double sample, const AnimationKey& key) { return sample < key.frame; });
    const auto prev = std::prev(next);
    const auto& a = first && prev == keys.begin() ? *first : *prev;
    if (time == prev->frame) return a;
    const auto& b = *next;
    float t = static_cast<float>((time - prev->frame) / (b.frame - prev->frame));
    if (prev->interpolation == KeyInterpolation::hold) t = 0;
    if (smooth || prev->interpolation == KeyInterpolation::smooth) t = t * t * (3 - 2 * t);
    auto interpolate = [t](float start, float end) { return (1 - t) * start + t * end; };
    AnimationKey result;
    for (int axis = 0; axis < 3; ++axis) {
        result.translate[axis] = interpolate(a.translate[axis], b.translate[axis]);
        result.rotate[axis] = interpolate(a.rotate[axis], b.rotate[axis]);
        result.scale[axis] = interpolate(a.scale[axis], b.scale[axis]);
    }
    return result;
}

Matrix animationMatrix(const AnimationKey& key) {
    const auto x = axisRotation(0, std::remainder(key.rotate[0], 360.0f));
    const auto y = axisRotation(1, std::remainder(key.rotate[1], 360.0f));
    const auto z = axisRotation(2, std::remainder(key.rotate[2], 360.0f));
    auto offset = compose(z, compose(y, x));
    for (int axis = 0; axis < 3; ++axis) {
        for (int row = 0; row < 3; ++row) offset[axis * 4 + row] *= key.scale[axis];
        offset[12 + axis] = key.translate[axis];
    }
    return offset;
}

void Object::validateParent(size_t index) const {
    if (parent < -1 || (parent >= 0 && size_t(parent) >= index))
        throw std::runtime_error("Parent must precede " + name);
}

Matrix Object::localPose(int frame) const {
    const Matrix& base = basePose(frame);
    return animation.empty() ? base : compose(base, animationMatrix(sampleAnimation(animation, frame)));
}

void Scene::collectImages(ImageCatalog& catalog,const Object& object) {
    for (const auto& batch : object.batches)
        if (!batch.texturePath.empty()) registerImagePath(catalog,batch.texturePath);
}

Scene Scene::load(const fs::path& path) {
    ProjectInput in(path);
    if (!in) throw std::runtime_error("Cannot open " + path.u8string());
    std::string magic;
    int version, objectCount;
    read(in, magic);
    read(in, version);
    if (magic != "TOYFIX" || (version < 1 || version > 4))
        throw std::runtime_error("Expected ToyFix scene version 1 through 4");
    Scene scene{};
    read(in, scene.width);
    read(in, scene.height);
    read(in, scene.fps);
    read(in, scene.start);
    read(in, scene.end);
    read(in, objectCount);
    in >> std::ws;
    if (in.peek()=='L') {
        std::string keyword,language;
        const auto start=in.tellg();read(in,keyword);
        if(keyword!="LANGUAGE") in.seekg(start);
        else {
            read(in,language);
            if(language!="scheme" && language!="yaml") throw std::runtime_error("Expected LANGUAGE scheme or yaml");
            scene.language=language=="scheme"?ProjectLanguage::scheme:ProjectLanguage::yaml;
        }
    }
    const auto count = static_cast<long long>(scene.end) - scene.start + 1;
    if (scene.width <= 0 || scene.height <= 0 ||
        scene.width > Scene::maxMovieDimension || scene.height > Scene::maxMovieDimension ||
        !std::isfinite(scene.fps) || scene.fps <= 0 || count < 1 || count > 1000000 ||
        objectCount < 0 || objectCount > 0xffffff)
        throw std::runtime_error("Invalid scene dimensions, timeline or object count");

    for (int i = 0; i < objectCount; ++i) {
        Object object;
        int batches, poseCount = 0;
        read(in, std::quoted(object.name));
        if (version >= 2) read(in, object.parent);
        read(in, batches);
        if (version >= 2) read(in, poseCount);
        if (object.parent < -1 || object.parent >= i)
            throw std::runtime_error("A node's parent must precede it");
        if (poseCount != 0 && poseCount != 1 && poseCount != count)
            throw std::runtime_error("Expected zero, one or one pose per frame");
        if (batches < 0) throw std::runtime_error("Invalid material batch count");
        std::map<std::array<float, 3>, unsigned> legacyPoints;
        std::map<unsigned, std::array<float, 3>> pointPositions;
        for (int j = 0; j < batches; ++j) {
            Batch batch;
            std::string texture;
            int count;
            read(in, std::quoted(texture));
            if (!texture.empty())
                batch.texturePath = fs::absolute(projectAsset(path.parent_path(), fs::u8path(texture)));
            read(in, count);
            if (count < 0 || (version < 3 && count % 3 != 0))
                throw std::runtime_error("Invalid mesh face or corner count");
            readFloats(in, batch.color);
            auto readCorner = [&] {
                Vertex vertex{};
                if (version >= 3) read(in, vertex.point);
                readFloats(in, vertex.position);
                readFloats(in, vertex.normal);
                readFloats(in, vertex.uv);
                const std::array<float, 3> position{vertex.position[0], vertex.position[1],
                                                     vertex.position[2]};
                if (version < 3) {
                    vertex.point = legacyPoints.try_emplace(position,
                        static_cast<unsigned>(legacyPoints.size())).first->second;
                } else {
                    const auto entry = pointPositions.try_emplace(vertex.point, position);
                    if (entry.first->second != position)
                        throw std::runtime_error("A mesh vertex ID has inconsistent positions");
                }
                batch.vertices.push_back(vertex);
            };
            if (version < 3) {
                for (int k = 0; k < count; ++k) readCorner();
            } else {
                for (int k = 0; k < count; ++k) {
                    int corners;
                    read(in, corners);
                    if (corners != 3 && corners != 4)
                        throw std::runtime_error("Expected a triangle or quad");
                    batch.faceSizes.push_back(static_cast<unsigned char>(corners));
                    for (int corner = 0; corner < corners; ++corner) readCorner();
                }
            }
            object.batches.push_back(std::move(batch));
        }
        object.poses.resize(poseCount);
        for (auto& pose : object.poses) readFloats(in, pose);
        scene.objects.push_back(std::move(object));
    }
    for (long long i = 0; i < count; ++i) {
        Camera camera;
        readFloats(in, camera.view);
        readFloats(in, camera.projection);
        scene.cameras.push_back(camera);
    }
    scene.renderRange = {0, static_cast<int>(scene.cameras.size()) - 1};
    int editorVersion = 0;
    bool hasTrailer = static_cast<bool>(in >> magic);
    if (hasTrailer && magic == "SHADING") {
        size_t count;
        read(in, count);
        if (version < 3 || count > scene.objects.size())
            throw std::runtime_error("Invalid shading overrides");
        for (size_t i = 0; i < count; ++i) {
            size_t node;
            bool smooth;
            read(in, node);
            read(in, smooth);
            if (node >= scene.objects.size() || scene.objects[node].smoothShading)
                throw std::runtime_error("Invalid or duplicate shading override");
            scene.objects[node].smoothShading = smooth;
        }
        hasTrailer = static_cast<bool>(in >> magic);
    }
    if (hasTrailer && magic == "SIDECAR_NAMES") {
        size_t count;
        read(in, count);
        if (version < 3 || count > scene.objects.size())
            throw std::runtime_error("Invalid sidecar names");
        for (size_t i = 0; i < count; ++i) {
            size_t node;
            std::string name;
            read(in, node);
            read(in, std::quoted(name));
            if (node >= scene.objects.size() || name.empty() || !scene.objects[node].sidecarName.empty())
                throw std::runtime_error("Invalid sidecar name");
            scene.objects[node].sidecarName = std::move(name);
        }
        hasTrailer = static_cast<bool>(in >> magic);
    }
    if (hasTrailer && magic == "STAGE") {
        scene.loadStage(in, path);
        hasTrailer = static_cast<bool>(in >> magic);
    } else loadProjectMaterials(scene.materials, projectFile(path,"mat",scene.language));
    if (hasTrailer && magic == "SEQUENCE") {
        scene.readSequence(in);
        hasTrailer = static_cast<bool>(in >> magic);
    }
    if (hasTrailer && magic == "DRIVER_TAKE") {
        size_t count;
        read(in, count);
        if (count > scene.materials.size()) throw std::runtime_error("Invalid material take count");
        for (size_t i = 0; i < count; ++i) {
            std::string name;
            int first, a, b, samples;
            read(in, std::quoted(name));
            read(in, first);
            read(in, a);
            read(in, b);
            read(in, samples);
            auto found = scene.materials.find(name);
            if (found == scene.materials.end() || found->second.recordedDriver || first < scene.start ||
                first > scene.end || a < scene.start || b > scene.end || a >= b ||
                samples < 1 || samples > scene.end - first + 1)
                throw std::runtime_error("Invalid material take");
            auto& driver = found->second.recordedDriver.emplace();
            driver.start = first - scene.start;
            driver.endpoints = {a - scene.start, b - scene.start};
            driver.blends.resize(samples);
            for (auto& blend : driver.blends) {
                read(in, blend);
                if (!std::isfinite(blend) || blend < 0 || blend > 1)
                    throw std::runtime_error("Invalid recorded material blend");
            }
        }
        hasTrailer = static_cast<bool>(in >> magic);
    }
    if (hasTrailer && magic == "SKINS") {
        readSkins(scene, in);
        hasTrailer = static_cast<bool>(in >> magic);
    }
    if (hasTrailer && magic == "PALETTE") {
        size_t count;
        read(in,count);
        if (count > scene.palette.size()) throw std::runtime_error("Invalid palette size");
        for (size_t i=0;i<count;++i) {
            size_t slot;
            read(in,slot);
            if (slot >= scene.palette.size() || scene.palette[slot]) throw std::runtime_error("Invalid palette slot");
            Swatch color;
            readFloats(in,color);
            scene.palette[slot] = color;
        }
        hasTrailer = static_cast<bool>(in >> magic);
    }
    if (hasTrailer && magic == "RENDER_RANGE") {
        int first, last;
        read(in, first);
        read(in, last);
        if (first < scene.start || first > last || last > scene.end)
            throw std::runtime_error("Invalid render range");
        scene.renderRange = {first - scene.start, last - scene.start};
        hasTrailer = static_cast<bool>(in >> magic);
    }
    if (hasTrailer && magic == "EDITOR") {
        read(in, editorVersion);
        if (editorVersion != 1 && editorVersion != 2) throw std::runtime_error("Unsupported editor state version");
        auto& editor = scene.editor;
        auto& nav = editor.navigation;
        int playhead;
        read(in, playhead);
        if (playhead < scene.start || playhead > scene.end)
            throw std::runtime_error("Saved playhead is outside the scene");
        editor.frame = playhead - scene.start;
        read(in, std::quoted(editor.selection));
        read(in, editor.group);
        std::array<float, 5> view;
        readFloats(in, view);
        nav.x = view[0]; nav.y = view[1]; nav.zoom = view[2];
        nav.yaw = view[3]; nav.pitch = view[4];
        if (nav.zoom <= 0) throw std::runtime_error("Invalid saved viewport zoom");
        bool hasFocus, hasOrientation;
        read(in, hasFocus);
        if (hasFocus) {
            auto& focus = nav.focus.emplace();
            read(in, std::quoted(focus.node));
            readFloats(in, focus.point);
            read(in, focus.radius);
            read(in, focus.framed);
            if (!std::isfinite(focus.radius) || focus.radius <= 0)
                throw std::runtime_error("Invalid saved focus radius");
        }
        read(in, hasOrientation);
        if (hasOrientation) readFloats(in, nav.viewOrientation.emplace());
        hasTrailer = static_cast<bool>(in >> magic);
    }
    if (hasTrailer && magic=="RECORD_NODES" && scene.language!=ProjectLanguage::legacy) {
        size_t count;read(in,count);
        if(count>scene.objects.size()) throw std::runtime_error("Invalid recording set");
        scene.recordSet.emplace();
        for(size_t i=0;i<count;++i) {
            std::string name;read(in,std::quoted(name));scene.recordSet->insert(name);
        }
        hasTrailer=static_cast<bool>(in>>magic);
    }
    if (hasTrailer && magic=="SPLINES") {
        size_t count; read(in,count);
        if(count>scene.objects.size()) throw std::runtime_error("Invalid spline count");
        for(size_t i=0;i<count;++i) {
            size_t index; read(in,index);
            auto& o=scene.objects.at(index);
            if(o.spline || !o.batches.empty() || o.light || o.isCamera()) throw std::runtime_error("Invalid spline node");
            o.spline=true;
        }
        hasTrailer=static_cast<bool>(in>>magic);
    }
    if (hasTrailer && magic == "BODIES") {
        size_t count;
        read(in, count);
        if (count > scene.objects.size())
            throw std::runtime_error("Invalid body count");
        for (size_t i = 0; i < count; ++i) {
            size_t index;
            read(in, index);
            auto &field = scene.objects.at(index).physics;
            if (field)
                throw std::runtime_error("Duplicate physics body");
            field = BodySettings::read(in);
        }
        hasTrailer = static_cast<bool>(in >> magic);
    }
    if (hasTrailer && magic == "RELEASES") {
        size_t count;
        read(in, count);
        if (count > scene.objects.size())
            throw std::runtime_error("Invalid release count");
        for (size_t n = 0; n < count; ++n) {
            size_t i;
            read(in, i);
            auto &o = scene.objects.at(i);
            ReleaseCue cue;
            read(in, cue.frame);
            read(in, std::quoted(cue.contact));
            if (o.release || (cue.frame == -1) != !cue.contact.empty() || cue.frame < -1 ||
                cue.frame > scene.end - scene.start)
                throw std::runtime_error("Invalid release cue");
            o.release = std::move(cue);
        }
        hasTrailer = bool(in >> magic);
    }
    if (hasTrailer && magic == "TAP_CLIPS") {
        size_t count;
        read(in, count);
        if (version < 4 || count > scene.objects.size()) throw std::runtime_error("Invalid tap clip count");
        for (size_t n = 0; n < count; ++n) {
            size_t source;
            TapClip tap;
            read(in, source);
            read(in, tap.target);
            read(in, std::quoted(tap.clip));
            auto& node = scene.objects.at(source);
            if (node.tap || node.batches.empty() || tap.clip.empty() || tap.target < 0 ||
                size_t(tap.target) >= scene.objects.size())
                throw std::runtime_error("Invalid tap clip binding");
            node.tap = std::move(tap);
        }
        hasTrailer = bool(in >> magic);
    }
    if (hasTrailer && magic == "TRACKING") {
        size_t count;
        read(in, count);
        if (version < 4 || count > scene.objects.size()) throw std::runtime_error("Invalid tracking section");
        for (size_t n = 0; n < count; ++n) {
            size_t owner;
            read(in, owner);
            auto& tracking = scene.objects.at(owner).tracking;
            if (tracking.active()) throw std::runtime_error("Duplicate tracking entry");
            read(in, tracking.lookAt);
            read(in, tracking.follow);
            readFloats(in, tracking.followOrigin);
            if (!tracking.active() || tracking.lookAt < -1 || tracking.follow < -1)
                throw std::runtime_error("Invalid tracking targets");
        }
        scene.poseOrder();
        hasTrailer = bool(in >> magic);
    }
    if (hasTrailer) {
        if (magic != "SETTINGS") throw std::runtime_error("Unexpected data after scene");
        scene.settings.read(in,fs::absolute(path).lexically_normal().parent_path());
    }
    if (version < 4) {
        Object camera;
        camera.name = "Imported_Camera";
        for (int suffix = 2; std::any_of(scene.objects.begin(), scene.objects.end(),
             [&](const Object& o) { return o.matchesSidecarName(camera.name); }); ++suffix)
            camera.name = "Imported_Camera_" + std::to_string(suffix);
        for (const auto& sample : scene.cameras) {
            camera.poses.push_back(inverseAffine(sample.view));
            camera.cameraProjections.push_back(sample.projection);
        }
        for (auto* samples : {&camera.poses, &camera.cameraProjections})
            if (std::adjacent_find(samples->begin(), samples->end(), std::not_equal_to<Matrix>{}) == samples->end())
                samples->resize(1);
        for (auto& cut : scene.cameraCuts)
            if (cut.second == "Imported Camera") cut.second = camera.name;
        for (auto& node : scene.objects) if (node.parent >= 0) ++node.parent;
        scene.objects.insert(scene.objects.begin(), std::move(camera));
    }
    for (const auto& cut : scene.cameraCuts)
        if (scene.cameraNode(cut.second) < 0) throw std::runtime_error("Unknown cut camera: " + cut.second);
    scene.images = loadProjectImages(projectFile(path,"images",scene.language));
    for (auto& [name,material] : scene.materials)
        if (material.shaderPath.empty())
            for (auto slot : phongMaps) material.properties.try_emplace(slot, MaterialValue{});
    for (auto& entry : scene.materials)
        for (auto& [property,value] : entry.second.properties) {
            value.image=entry.second.imageSlot(property);
            if (value.image && value.values[0] > 0 && scene.images.empty())
                requireCompanion(path, scene.language, "images", "image references in material '" + entry.first + "'");
            if (value.image) validateImageId(scene.images,value.values[0]);
        }
    loadAnimation(scene, path);
    for (const auto& node : scene.objects) collectImages(scene.images,node);
    scene.validateSequence(path);
    scene.syncSequenceMaterials();
    auto& focus = scene.editor.navigation.focus;
    if (editorVersion == 1 && focus && !focus->node.empty()) {
        // Older editor data stored a point in the selected node's local space.
        const auto node = std::find_if(scene.objects.begin(), scene.objects.end(),
            [&](const Object& object) { return object.name == focus->node; });
        if (node != scene.objects.end()) {
            const auto poses = scene.worldPoses(scene.editor.frame);
            const auto& world = poses[node - scene.objects.begin()];
            const auto local = focus->point;
            for (int row = 0; row < 3; ++row) {
                focus->point[row] = world[12 + row];
                for (int col = 0; col < 3; ++col)
                    focus->point[row] += world[4 * col + row] * local[col];
            }
        }
    }
    return scene;
}

void Scene::save(const fs::path& path) const {
    const auto sceneDirectory = fs::absolute(path).lexically_normal().parent_path();
    auto temporary = path;
    temporary += ".tmp";
    std::ofstream out(temporary);
    if (!out) throw std::runtime_error("Cannot write " + temporary.u8string());
    out << "TOYFIX 4" << '\n' << width << ' ' << height << ' '
        << std::setprecision(std::numeric_limits<double>::max_digits10) << fps << ' '
        << start << ' ' << end << ' ' << objects.size() << '\n'
        << std::setprecision(std::numeric_limits<float>::max_digits10);
    if(language!=ProjectLanguage::legacy) out<<"LANGUAGE "<<(language==ProjectLanguage::scheme?"scheme":"yaml")<<'\n';
    auto values = [&](const auto& row) {
        for (float value : row) out << value << ' ';
    };
    for (const auto& object : objects) {
        out << std::quoted(object.name) << ' ';
        out << object.parent << ' ' << object.batches.size() << ' ' << object.poses.size();
        out << '\n';
        for (const auto& batch : object.batches) {
            fs::path texture;
            if (!batch.texturePath.empty()) {
                texture = fs::absolute(batch.texturePath).lexically_normal().lexically_relative(sceneDirectory);
                if (texture.empty() || texture.has_root_path())
                    throw std::runtime_error("Texture cannot be referenced relative to the scene: " +
                                             batch.texturePath.u8string());
            }
            const auto faceCount = batch.faceSizes.empty() ? batch.vertices.size() / 3 :
                                                              batch.faceSizes.size();
            out << std::quoted(texture.generic_u8string()) << ' ' << faceCount << '\n';
            values(batch.color);
            out << '\n';
            batch.eachFace([&](size_t offset, int size) {
                out << size << '\n';
                for (int i = 0; i < size; ++i) {
                    const auto& vertex = batch.vertices[offset + i];
                    out << vertex.point << ' ';
                    values(vertex.position);
                    values(vertex.normal);
                    values(vertex.uv);
                    out << '\n';
                }
            });
        }
        for (const auto& pose : object.poses) {
            values(pose);
            out << '\n';
        }
    }
    for (const auto& camera : cameras) {
        values(camera.view);
        out << '\n';
        values(camera.projection);
        out << '\n';
    }
    const auto shadingCount = std::count_if(objects.begin(), objects.end(),
        [](const Object& node) { return node.smoothShading.has_value(); });
    if (shadingCount) {
        out << "SHADING " << shadingCount << '\n';
        for (size_t i = 0; i < objects.size(); ++i)
            if (objects[i].smoothShading) out << i << ' ' << *objects[i].smoothShading << '\n';
    }
    const auto sidecarCount = std::count_if(objects.begin(), objects.end(),
        [](const Object& node) { return !node.sidecarName.empty(); });
    if (sidecarCount) {
        out << "SIDECAR_NAMES " << sidecarCount << '\n';
        for (size_t i = 0; i < objects.size(); ++i)
            if (!objects[i].sidecarName.empty())
                out << i << ' ' << std::quoted(objects[i].sidecarName) << '\n';
    }
    writeStage(out);
    writeSequence(out);
    const auto drivers = std::count_if(materials.begin(), materials.end(), [](const auto& entry) {
        return entry.second.recordedDriver.has_value();
    });
    if (drivers) {
        out << "DRIVER_TAKE " << drivers << '\n';
        for (const auto& [name, material] : materials) {
            if (!material.recordedDriver) continue;
            const auto& driver = *material.recordedDriver;
            out << std::quoted(name) << ' ' << driver.start + start << ' ' << driver.endpoints[0] + start
                << ' ' << driver.endpoints[1] + start << ' ' << driver.blends.size() << '\n';
            for (const auto blend : driver.blends) out << blend << '\n';
        }
    }
    writeSkins(*this, out);
    const auto swatches = std::count_if(palette.begin(),palette.end(),[](const auto& color){ return color.has_value(); });
    if (swatches) {
        out << "PALETTE " << swatches << '\n';
        for (size_t i=0;i<palette.size();++i) if (palette[i]) {
            out << i << ' ';
            values(*palette[i]);
            out << '\n';
        }
    }
    if (renderRange.first != 0 || renderRange.last != end - start)
        out << "RENDER_RANGE " << start + renderRange.first << ' '
            << start + renderRange.last << '\n';
    const auto& nav = editor.navigation;
    out << "EDITOR 2 " << start + editor.frame << ' ' << std::quoted(editor.selection)
        << ' ' << editor.group << '\n'
        << nav.x << ' ' << nav.y << ' ' << nav.zoom << ' ' << nav.yaw << ' ' << nav.pitch << '\n';
    out << nav.focus.has_value() << ' ';
    if (nav.focus) {
        out << std::quoted(nav.focus->node) << ' ';
        values(nav.focus->point);
        out << nav.focus->radius << ' ' << nav.focus->framed;
    }
    out << '\n' << nav.viewOrientation.has_value() << ' ';
    if (nav.viewOrientation) values(*nav.viewOrientation);
    out << '\n';
    if(language!=ProjectLanguage::legacy && recordSet) {
        out<<"RECORD_NODES "<<recordSet->size()<<'\n';
        for(const auto& name:*recordSet) out<<std::quoted(name)<<'\n';
    }
    const auto splineCount=std::count_if(objects.begin(),objects.end(),[](const auto& o){return o.spline;});
    if(splineCount) {
        out<<"SPLINES "<<splineCount<<'\n';
        for(size_t i=0;i<objects.size();++i) if(objects[i].spline) out<<i<<'\n';
    }
    auto bodies =
        std::count_if(objects.begin(), objects.end(), [](const auto &o) { return bool(o.physics); });
    if (bodies) {
        out << "BODIES " << bodies << '\n';
        for (size_t i = 0; i < objects.size(); ++i)
            if (objects[i].physics) {
                out << i << ' ';
                objects[i].physics->write(out);
                out << '\n';
            }
    }
    auto cues = std::count_if(objects.begin(), objects.end(), [](const auto &o) { return bool(o.release); });
    if (cues) {
        out << "RELEASES " << cues << '\n';
        for (size_t i = 0; i < objects.size(); ++i)
            if (auto &cue = objects[i].release)
                out << i << ' ' << cue->frame << ' ' << std::quoted(cue->contact) << '\n';
    }
    const auto taps = std::count_if(objects.begin(), objects.end(), [](const Object& o) { return bool(o.tap); });
    if (taps) {
        out << "TAP_CLIPS " << taps << '\n';
        for (size_t i = 0; i < objects.size(); ++i)
            if (const auto& tap = objects[i].tap)
                out << i << ' ' << tap->target << ' ' << std::quoted(tap->clip) << '\n';
    }
    const auto tracked = std::count_if(objects.begin(), objects.end(), [](const Object& o) { return o.tracking.active(); });
    if (tracked) {
        out << "TRACKING " << tracked << '\n';
        for (size_t i = 0; i < objects.size(); ++i) {
            const auto& t = objects[i].tracking;
            if (t.active()) out << i << ' ' << t.lookAt << ' ' << t.follow << ' '
                << t.followOrigin[0] << ' ' << t.followOrigin[1] << ' ' << t.followOrigin[2] << '\n';
        }
    }
    settings.write(out,sceneDirectory);
    out.close();
    if (!out) throw std::runtime_error("Cannot write " + temporary.u8string());
    fs::rename(temporary, path);
}

Scene::AnimationTracks Scene::animationTracks() const {
    AnimationTracks tracks;
    for (const auto& node : objects)
        if (!node.animation.empty())
            tracks.emplace(node.bindingName(), node.animation);
    return tracks;
}

void Scene::saveAnimation(const fs::path& scenePath, const AnimationTracks& tracks) const {
    auto path = scenePath;
    path = projectFile(path,"animation",language);
    auto temporary = path;
    temporary += ".tmp";
    for (const auto& entry : tracks)
        if (entry.first.empty() || entry.first.find_first_of("\r\n\t") != std::string::npos)
            throw std::runtime_error("Node name is incompatible with animation YAML: " + entry.first);
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<float>::max_digits10);
    auto writeKeys = [&](const std::vector<AnimationKey>& keys, int base, unsigned channels = 7) {
        auto vector = [&](const char* name, const std::array<float, 3>& values) {
            out << "      " << name << ": [" << values[0] << ", " << values[1]
                << ", " << values[2] << "]\n";
        };
        for (const auto& key : keys) {
            out << "    " << key.frame + base << ":\n";
            if (channels & 1) vector("translate", key.translate);
            if (channels & 2) vector("rotate", key.rotate);
            if (channels & 4) vector("scale", key.scale);
            if (key.interpolation != KeyInterpolation::linear)
                out << "      interpolation: "
                    << (key.interpolation == KeyInterpolation::smooth ? "smooth" : "hold") << '\n';
        }
    };
    out << "version: 1\nnodes:\n";
    for (const auto& [name, keys] : tracks) {
        out << "  " << std::quoted(name) << ":\n";
        writeKeys(keys, start);
    }
    if (!clips.empty()) {
        out << "clips:\n";
        for (const auto& [name, clip] : clips) {
            out << "  " << name << ":\n";
            if (!clip.owner.empty()) out << "    owner: " << std::quoted(clip.owner) << '\n';
            if (clip.smooth) out << "    easing: smooth\n";
            if (clip.fromCurrent) out << "    from_current: true\n";
            if (clip.loop) out << "    loop: true\n";
            writeKeys(clip.keys, 0, clip.channels);
        }
    }
    auto writeMaterialKeys = [&](const MaterialKeys& keys, int base) {
        for (const auto& [frame, values] : keys) {
            out << "    " << base + frame << ":\n";
            for (const auto& [uniform, value] : values) {
                out << "      " << uniform << ": [";
                for (int c = 0; c < value.components; ++c) {
                    if (c) out << ", ";
                    out << value.values[c];
                }
                out << "]\n";
            }
        }
    };
    if (!sequence.materialClips.empty()) {
        out << "material_clips:\n";
        for (const auto& [name, clip] : sequence.materialClips) {
            out << "  " << name << ":\n    material: " << std::quoted(clip.material) << '\n';
            writeMaterialKeys(clip.keys, 0);
        }
    }
    const auto materialKeys = materialTracks();
    if (!materialKeys.empty()) {
        out << "materials:\n";
        for (const auto& [name, keys] : materialKeys) {
            out << "  " << std::quoted(name) << ":\n";
            writeMaterialKeys(keys, start);
        }
    }
    std::ofstream file(temporary);
    file<<(language==ProjectLanguage::scheme ? encodeProjectAnimation(out.str()) : out.str());
    file.close();
    if (!file) throw std::runtime_error("Cannot write " + temporary.u8string());
    std::error_code error;
    fs::rename(temporary, path, error);
    if (error) {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        throw std::runtime_error("Cannot replace " + path.u8string() + ": " + error.message());
    }
}
