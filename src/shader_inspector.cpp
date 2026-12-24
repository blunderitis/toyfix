#include "shader_inspector.hpp"
#include "interactive_runtime.hpp"
#include "shader_effect.hpp"

#include <sstream>
#include <stdexcept>

namespace {
std::string asset(const fs::path& path, const fs::path& directory) {
    const auto relative = path.lexically_normal().lexically_relative(directory);
    return (relative.empty() ? path : relative).generic_u8string();
}

std::string shaderName(const fs::path& path, const fs::path& directory) {
    return path.empty() ? "Phong" : asset(path, directory);
}

std::string channelName(int index) {
    return "iChannel" + std::to_string(index);
}

std::string sampling(const ShaderChannel& channel) {
    using Filter = ShaderChannel::Filter;
    std::string text = channel.filter == Filter::nearest ? "nearest" :
                       channel.filter == Filter::linear ? "linear" : "mipmap";
    text += channel.repeat ? ", repeat" : ", clamp";
    if (channel.buffer < 0 && channel.flip) text += ", flip Y";
    return text;
}
}

std::string textureSlotLabel(const Material& material, const std::string& slot) {
    if (material.shader)
        for (const auto& pass : material.shader->passInfo())
            for (const auto& input : pass.channels)
                if (input.slot == slot) return pass.name + " / " + channelName(input.index);
    return slot;
}

std::string describeShader(const Scene& scene, const Object& mesh, int frame, const fs::path& directory) {
    if (mesh.batches.empty()) throw std::runtime_error("Select a mesh to inspect its shader");
    const auto match = scene.materials.find(mesh.material);
    if (!mesh.material.empty() && match == scene.materials.end())
        throw std::runtime_error("Missing material: " + mesh.material);
    const auto* material = mesh.material.empty() ? nullptr : &match->second;
    const auto& effect = material ? material->shader : mesh.shader;
    const auto& path = material ? material->shaderPath : mesh.shaderPath;
    const auto properties = material ? material->sampleForSceneFrame(frame) : MaterialProperties{};
    std::ostringstream out;
    out << mesh.name << " | Movie frame " << scene.start + frame << '\n';
    if (material) {
        out << "Material: " << mesh.material << '\n';
        if (!material->presetPath.empty()) out << "Preset: " << asset(material->presetPath, directory) << '\n';
    }
    out << "Assigned shader: " << shaderName(path, directory) << '\n';

    // Zero inherits the shader or mesh image. A negative slot explicitly clears it.
    auto image = [&](const std::string& slot, const std::string& fallback) {
        const auto it = properties.find(slot);
        if (it == properties.end() || it->second.values[0] == 0) return fallback;
        const int id = int(it->second.values[0]);
        const auto image = scene.images.find(id);
        std::string source = id < 0 ? "None" : "Image " + std::to_string(id) + " / " +
            (image == scene.images.end() ? "missing" : asset(image->second, directory));
        return source + " (override, default: " + fallback + ")";
    };
    if (!effect) {
        std::set<std::string> diffuse;
        for (const auto& batch : mesh.batches)
            if (!batch.texturePath.empty()) diffuse.insert(asset(batch.texturePath, directory));
        std::string defaults;
        for (const auto& file : diffuse) defaults += (defaults.empty() ? "" : ", ") + file;
        out << "\nTexture maps\n";
        for (size_t i = 0; i < phongMaps.size(); ++i) {
            const auto fallback = i == 0 && !defaults.empty() ? defaults : "None";
            out << "  " << phongMaps[i] << ": " << image(phongMaps[i], fallback) << '\n';
        }
        return out.str();
    }
    for (const auto& pass : effect->passInfo()) {
        out << '\n' << pass.name << '\n';
        if (pass.channels.empty()) out << "  No texture inputs\n";
        for (const auto& input : pass.channels) {
            const auto& channel = input.source;
            out << "  " << channelName(input.index) << ": ";
            if (channel.buffer >= 0) {
                out << "Buffer " << char('A' + channel.buffer);
                if (input.previousFrame) out << " (previous frame)";
            } else {
                out << image(input.slot, channel.image.empty() ? "None" : asset(channel.image, directory));
            }
            out << "  [" << sampling(channel) << "]\n";
        }
    }
    return out.str();
}

std::string describeLooks(const Scene& scene, const Object& mesh, const InteractiveSpec& spec,
                          const fs::path& directory, const InteractiveRun* run) {
    std::ostringstream out;
    for (const auto& [name, channel] : spec.channels) {
        if (channel.target.empty() || !mesh.matchesSidecarName(channel.target)) continue;
        out << "\nInteractive looks | " << name << '\n';
        for (const auto& [look, file] : channel.looks) {
            // Script projects bind named materials. Legacy channels name shader files directly.
            const auto& path = file.empty() ? scene.materials.at(look).shaderPath : file;
            out << "  " << look;
            if (look == channel.initial) out << " (initial)";
            if (run && look == run->currentLook(name)) out << " (active)";
            out << "  " << shaderName(path, directory) << '\n';
        }
    }
    return out.str();
}
