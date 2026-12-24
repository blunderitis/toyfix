#include "project_input.hpp"
#include "fbx_import.hpp"
#include "node_names.hpp"
#include "skin.hpp"

#include "image_data.hpp"
#include "../third_party/ufbx.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <set>
#include <stdexcept>

namespace {
using FbxScene = std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)>;

std::string string(ufbx_string value) { return {value.data, value.length}; }

Matrix matrix(const ufbx_matrix& value) {
    Matrix result = identityMatrix;
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 3; ++j) {
            const auto component = static_cast<float>(value.cols[i].v[j]);
            if (!std::isfinite(component)) throw std::runtime_error("Invalid FBX transform");
            result[4*i+j] = component;
        }
    }
    return result;
}

std::runtime_error fbxError(const ufbx_error& error) {
    char message[1024]{};
    ufbx_format_error(message, sizeof(message), &error);
    return std::runtime_error(message);
}

fs::path textureFile(const ufbx_texture& texture, const fs::path& source) {
    for (auto filename : {texture.relative_filename, texture.filename, texture.absolute_filename}) {
        auto name = string(filename);
        std::replace(name.begin(), name.end(), '\\', '/');
        if (name.empty()) continue;
        auto path = fs::u8path(name);
        auto relative = source.parent_path() / path;
        if (projectExists(relative) && !fs::is_directory(relative)) return relative;
        relative = source.parent_path() / path.filename();
        if (projectExists(relative) && !fs::is_directory(relative)) return relative;
    }
    throw std::runtime_error("Missing FBX texture: " + string(texture.relative_filename));
}

struct Textures {
    const fs::path& source;
    const fs::path& project;
    fs::path& directory;
    std::map<uint32_t, fs::path> paths;

    fs::path save(const ufbx_texture& texture) {
        const auto existing = paths.find(texture.element_id);
        if (existing != paths.end()) return existing->second;
        std::vector<unsigned char> bytes;
        auto content = texture.content;
        if (!content.size && texture.video) content = texture.video->content;
        if (!content.size) {
            ProjectInput input(textureFile(texture, source), std::ios::binary | std::ios::ate);
            const auto size = input.tellg();
            if (size <= 0 || size > maxImageBytes)
                throw std::runtime_error("Cannot read FBX texture");
            bytes.resize(static_cast<size_t>(size));
            input.seekg(0);
            if (!input.read(reinterpret_cast<char*>(bytes.data()), size))
                throw std::runtime_error("Cannot read FBX texture");
            content = {bytes.data(), bytes.size()};
        }
        if (content.size > maxImageBytes) throw std::runtime_error("FBX texture is too large");
        const auto* data = static_cast<const stbi_uc*>(content.data);
        const auto size = static_cast<int>(content.size);
        int w, h, channels;
        if (!stbi_info_from_memory(data, size, &w, &h, &channels) ||
            w <= 0 || h <= 0 || static_cast<size_t>(w) > maxImagePixels / size_t(h))
            throw std::runtime_error("Unsupported or oversized FBX texture: " + string(texture.name));
        std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
            stbi_load_from_memory(data, size, &w, &h, &channels, 3), &stbi_image_free);
        if (!pixels) throw std::runtime_error("Cannot decode FBX texture: " + string(texture.name));

        if (directory.empty()) {
            const auto parent = project.parent_path() / "fbx-assets";
            fs::create_directories(parent);
            for (unsigned i = 1;; ++i) {
                auto candidate = parent / std::to_string(i);
                if (!projectExists(candidate) && fs::create_directory(candidate)) {
                    directory = std::move(candidate);
                    break;
                }
            }
        }
        const auto path = directory / (std::to_string(texture.element_id) + ".ppm");
        std::ofstream output(path, std::ios::binary);
        output << "P6\n" << w << ' ' << h << "\n255\n";
        const auto stride = static_cast<size_t>(w) * 3;
        for (int y = h - 1; y >= 0; --y)
            output.write(reinterpret_cast<const char*>(pixels.get() + y * stride), stride);
        output.close();
        if (!output) throw std::runtime_error("Cannot write imported texture: " + path.u8string());
        paths.emplace(texture.element_id, path);
        return path;
    }
};

void importMesh(Object& object, const ufbx_node& node, Textures& textures) {
    const auto& mesh = *node.mesh;
    struct Surface {
        size_t batch;
        const ufbx_vertex_vec2* uv = nullptr;
        const ufbx_texture* texture = nullptr;
    };
    std::map<unsigned, Surface> surfaces;
    std::vector<uint32_t> triangles(mesh.max_face_triangles * 3);
    for (size_t i = 0; i < mesh.faces.count; ++i) {
        const auto face = mesh.faces.data[i];
        if (face.num_indices < 3) continue;
        const unsigned materialIndex = i < mesh.face_material.count ? mesh.face_material.data[i] : 0;
        const auto [entry, added] = surfaces.emplace(materialIndex, Surface{object.batches.size()});
        auto& surface = entry->second;
        if (added) {
            Batch batch{};
            batch.color = {.8f, .8f, .8f};
            const ufbx_texture* texture = nullptr;
            if (materialIndex < node.materials.count) {
                const auto& material = *node.materials.data[materialIndex];
                const auto& diffuse = material.fbx.diffuse_color;
                const auto& base = material.pbr.base_color;
                const auto& color = diffuse.has_value ? diffuse : base;
                if (color.has_value)
                    for (int channel = 0; channel < 3; ++channel)
                        batch.color[channel] = static_cast<float>(color.value_vec3.v[channel]);
                texture = diffuse.texture ? diffuse.texture : base.texture;
                if (texture && texture->file_textures.count) texture = texture->file_textures.data[0];
                if (texture && texture->type == UFBX_TEXTURE_FILE) {
                    batch.texturePath = textures.save(*texture);
                    batch.color = {1, 1, 1};
                } else texture = nullptr;
            }
            const auto* uv = &mesh.vertex_uv;
            if (texture && texture->uv_set.length) {
                const auto name = string(texture->uv_set);
                for (const auto& set : mesh.uv_sets)
                    if (string(set.name) == name) { uv = &set.vertex_uv; break; }
            }
            surface.uv = uv;
            surface.texture = texture;
            object.batches.push_back(std::move(batch));
        }
        auto& batch = object.batches[surface.batch];
        auto corner = [&](uint32_t index) {
            const auto p = ufbx_get_vertex_vec3(&mesh.vertex_position, index);
            const auto n = ufbx_get_vertex_vec3(&mesh.vertex_normal, index);
            auto uv = surface.uv->exists ? ufbx_get_vertex_vec2(surface.uv, index) : ufbx_vec2{};
            if (surface.texture && surface.texture->has_uv_transform) {
                const auto mapped = ufbx_transform_position(&surface.texture->uv_to_texture, {uv.x, uv.y, 0});
                uv = {mapped.x, mapped.y};
            }
            batch.vertices.push_back({{float(p.x), float(p.y), float(p.z)},
                                      {float(n.x), float(n.y), float(n.z)},
                                      {float(uv.x), float(uv.y)}, mesh.vertex_indices.data[index]});
        };
        if (face.num_indices <= 4) {
            batch.faceSizes.push_back(static_cast<unsigned char>(face.num_indices));
            for (uint32_t j = 0; j < face.num_indices; ++j) corner(face.index_begin + j);
        } else {
            const auto count = ufbx_triangulate_face(triangles.data(), triangles.size(), &mesh, face);
            for (uint32_t j = 0; j < count; ++j) {
                batch.faceSizes.push_back(3);
                for (int k = 0; k < 3; ++k) corner(triangles[3*j+k]);
            }
        }
    }
}

struct Rig {
    const ufbx_node* node;
    std::shared_ptr<Skin> skin;
    ufbx_matrix toLocal;
};

std::shared_ptr<Skin> skinWeights(const ufbx_skin_deformer& source) {
    auto skin = std::make_shared<Skin>();
    skin->bones = source.clusters.count;
    if (!skin->bones || skin->bones > 512 || source.vertices.count > 1000000)
        throw std::runtime_error("FBX skin exceeds ToyFix limits");
    std::map<const ufbx_node *, int> ids;
    for (size_t i = 0; i < skin->bones; ++i)
        ids[source.clusters.data[i]->bone_node] = int(i);
    for (const auto *cluster : source.clusters) {
        if (!cluster->bone_node)
            throw std::runtime_error("Skin cluster has no bone");
        BindBone bone;
        bone.name = string(cluster->bone_node->name);
        constexpr size_t maxBoneAncestors = 4096;
        size_t depth = 0;
        for (auto *parent = cluster->bone_node->parent; parent; parent = parent->parent) {
            if (++depth > maxBoneAncestors) throw std::runtime_error("FBX bone hierarchy too deep");
            auto it = ids.find(parent);
            if (it != ids.end()) {
                bone.parent = it->second;
                break;
            }
        }
        auto bind = ufbx_matrix_invert(&cluster->geometry_to_bone);
        bone.pivot = {float(bind.m03), float(bind.m13), float(bind.m23)};
        skin->skeleton.push_back(std::move(bone));
    }
    for (size_t i = 0; i < source.vertices.count; ++i) {
        const auto vertex = source.vertices.data[i];
        if (!vertex.num_weights) continue;
        if (vertex.weight_begin > source.weights.count ||
            vertex.num_weights > source.weights.count - vertex.weight_begin)
            throw std::runtime_error("Invalid FBX weight range");
        std::vector<SkinWeight> weights;
        double sum = 0;
        for (size_t j = 0; j < vertex.num_weights; ++j) {
            const auto weight = source.weights.data[vertex.weight_begin + j];
            if (weight.cluster_index >= skin->bones || !std::isfinite(weight.weight))
                throw std::runtime_error("Invalid FBX skin weight");
            if (weight.weight <= 0) continue;
            sum += weight.weight;
        }
        if (!std::isfinite(sum)) throw std::runtime_error("Invalid FBX skin weight sum");
        if (sum == 0) continue;
        // FBX weights may be relative. Normalize before narrowing to float.
        for (size_t j = 0; j < vertex.num_weights; ++j) {
            const auto weight = source.weights.data[vertex.weight_begin + j];
            if (weight.weight > 0)
                weights.push_back({weight.cluster_index, static_cast<float>(weight.weight / sum)});
        }
        skin->weights.emplace(static_cast<unsigned>(i), std::move(weights));
    }
    return skin;
}

void sampleClips(const ufbx_scene& source, const std::vector<Rig>& rigs) {
    if (rigs.empty()) return;
    if (source.anim_stacks.count > 128) throw std::runtime_error("Too many FBX animation takes");
    const double fps = std::clamp(source.settings.frames_per_second, 1.0, 240.0);
    if (!std::isfinite(fps)) throw std::runtime_error("Invalid FBX frame rate");
    std::set<std::string> names;
    size_t totalSamples = 0;
    for (const auto* stack : source.anim_stacks) {
        const double length = std::ceil(std::max(0.0, stack->time_end - stack->time_begin) * fps - 1e-6);
        if (!std::isfinite(length) || length >= 100000)
            throw std::runtime_error("FBX animation is too long");
        const int samples = static_cast<int>(std::max(0.0, length)) + 1;
        totalSamples += samples;
        std::string base = string(stack->name);
        if (base.empty()) base = "Take";
        auto name = base;
        for (int i = 2; !names.insert(name).second; ++i) name = base + " " + std::to_string(i);
        for (const auto& rig : rigs) {
            if (totalSamples * rig.skin->bones > 1000000)
                throw std::runtime_error("FBX skin animation exceeds ToyFix limits");
            rig.skin->clips.push_back({name, fps, samples, {}});
            rig.skin->clips.back().transforms.reserve(samples * rig.skin->bones);
        }
        for (int frame = 0; frame < samples; ++frame) {
            ufbx_error error{};
            const auto time = std::min(stack->time_end, stack->time_begin + frame / fps);
            const FbxScene evaluated(ufbx_evaluate_scene(&source, stack->anim, time, nullptr, &error),
                                     ufbx_free_scene);
            if (!evaluated) throw fbxError(error);
            for (const auto& rig : rigs) {
                const auto id = rig.node->typed_id;
                const auto* node = id < evaluated->nodes.count ? evaluated->nodes.data[id] : nullptr;
                const auto* skin = node && node->mesh && node->mesh->skin_deformers.count
                    ? node->mesh->skin_deformers.data[0] : nullptr;
                if (!skin || skin->clusters.count != rig.skin->bones)
                    throw std::runtime_error("FBX skin changed on " + string(rig.node->name) +
                                             " in " + name + " at sample " + std::to_string(frame));
                for (const auto* cluster : skin->clusters)
                    rig.skin->clips.back().transforms.push_back(matrix(
                        ufbx_matrix_mul(&rig.toLocal, &cluster->geometry_to_world)));
            }
        }
    }
}
}

bool isFbxFile(const fs::path& path) {
    auto extension = path.extension().u8string();
    for (auto& c : extension) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return extension == ".fbx";
}

std::vector<Object> importFbx(const fs::path& source, const fs::path& project,
                              fs::path& assets) {
    ufbx_load_opts options{};
    options.target_axes = ufbx_axes_right_handed_y_up;
    options.target_unit_meters = 1;
    options.space_conversion = UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY;
    options.generate_missing_normals = true;
    options.geometry_transform_handling = UFBX_GEOMETRY_TRANSFORM_HANDLING_HELPER_NODES;
    options.inherit_mode_handling = UFBX_INHERIT_MODE_HANDLING_HELPER_NODES;
    ufbx_error error{};
    const auto filename = source.u8string();
    auto load = [&] {
#ifdef __ANDROID__
        if (isAndroidDocument(source)) {
            ProjectInput input(source,std::ios::binary);
            if (!input) throw std::runtime_error("Cannot read FBX document");
            std::string bytes{std::istreambuf_iterator<char>(input),{}};
            return ufbx_load_memory(bytes.data(),bytes.size(),&options,&error);
        }
#endif
        return ufbx_load_file_len(filename.data(),filename.size(),&options,&error);
    };
    const FbxScene scene(load(),ufbx_free_scene);
    if (!scene) throw fbxError(error);
    if (!scene->meshes.count) throw std::runtime_error("The FBX contains no meshes");

    Textures textures{source, project, assets, {}};
    std::vector<Object> objects;
    std::vector<Rig> rigs;
    std::vector<std::pair<const ufbx_node*, int>> pending{{scene->root_node, -1}};
    while (!pending.empty()) {
        const auto [node, parent] = pending.back();
        pending.pop_back();
        Object object;
        object.name = importedNodeName(node->is_root ? source.stem().u8string() : string(node->name));
        object.parent = parent;
        object.poses.push_back(matrix(node->node_to_parent));
        if (node->mesh) {
            importMesh(object, *node, textures);
            if (!object.batches.empty() && node->mesh->skin_deformers.count) {
                auto skin = skinWeights(*node->mesh->skin_deformers.data[0]);
                if (!scene->anim_stacks.count) {
                    SkinClip clip{"Bind Pose", 24, 1, {}};
                    const auto inverse = ufbx_matrix_invert(&node->geometry_to_world);
                    for (const auto* cluster : node->mesh->skin_deformers.data[0]->clusters)
                        clip.transforms.push_back(matrix(ufbx_matrix_mul(&inverse, &cluster->geometry_to_world)));
                    skin->clips.push_back(std::move(clip));
                } else {
                    rigs.push_back({node, skin, ufbx_matrix_invert(&node->geometry_to_world)});
                }
                object.skin = std::move(skin);
            }
        }
        const int index = static_cast<int>(objects.size());
        objects.push_back(std::move(object));
        for (size_t i = node->children.count; i > 0; --i)
            pending.emplace_back(node->children.data[i-1], index);
    }
    if (std::none_of(objects.begin(), objects.end(), [](const auto& node) { return !node.batches.empty(); }))
        throw std::runtime_error("The FBX contains no polygon meshes");
    sampleClips(*scene, rigs);
    return objects;
}
