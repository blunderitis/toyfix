#include "project_archive.hpp"
#include "project_input.hpp"
#include "shader_source.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <regex>
#include <sstream>
#include <stdexcept>

namespace {
std::string trim(const std::string& text) {
    const auto start = text.find_first_not_of(" \t\r");
    if (start == std::string::npos) return {};
    return text.substr(start, text.find_last_not_of(" \t\r") - start + 1);
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

int bufferIndex(const std::string& name) {
    if (name.size() == 8 && name.compare(0, 7, "buffer ") == 0 &&
        name.back() >= 'a' && name.back() <= 'd') return name.back() - 'a';
    return -1;
}

ShaderChannel parseChannel(const fs::path& shader, std::string value, size_t& nameLength) {
    ShaderChannel channel;
    std::vector<std::pair<std::string, std::string>> options;
    static const std::regex option(R"([ \t]+(\w+)=(\S+)$)");
    std::smatch match;
    while (std::regex_search(value, match, option)) {
        options.emplace_back(match[1].str(), lower(match[2].str()));
        value = trim(match.prefix().str());
    }
    nameLength = value.size();
    channel.buffer = bufferIndex(lower(value));
    if (channel.buffer >= 0) {
        channel.repeat = false;
        channel.filter = ShaderChannel::Filter::linear;
    } else if (lower(value) == "frame") {
        channel.sceneFrame = true;
        channel.flip = false;
        channel.repeat = false;
        channel.filter = ShaderChannel::Filter::linear;
    } else if (lower(value) != "none") {
        channel.image = projectAsset(shader.parent_path(), fs::u8path(value));
    }
    for (auto it = options.rbegin(); it != options.rend(); ++it) {
        const auto& [key, setting] = *it;
        if (key == "filter" && setting == "nearest") channel.filter = ShaderChannel::Filter::nearest;
        else if (key == "filter" && setting == "linear") channel.filter = ShaderChannel::Filter::linear;
        else if (key == "filter" && setting == "mipmap") channel.filter = ShaderChannel::Filter::mipmap;
        else if (key == "wrap" && setting == "repeat") channel.repeat = true;
        else if (key == "wrap" && setting == "clamp") channel.repeat = false;
        else if (key == "vflip" && (setting == "yes" || setting == "no")) channel.flip = setting == "yes";
        else throw std::runtime_error("Unsupported channel option: " + key + "=" + setting);
    }
    return channel;
}
}

static ShaderPasses parseShader(const fs::path& path, std::ostream* copy, const AssetCopy& imageReference) {
    ProjectInput in(path);
    if (!in) throw std::runtime_error("Cannot open " + path.u8string());
    ShaderPasses passes;
    std::array<std::ostringstream, 5> code;
    std::ostringstream common;
    std::string line;
    bool hasTabs = false, hasCommon = false;
    int number = 0, tab = 4;
    static const std::regex channelLine(R"(^[ \t]*//[ \t]*iChannel([0-3])[ \t]*:[ \t]*(.+)[ \t]*$)");
    while (std::getline(in, line)) {
        // Keep the original tabs, comments, attribution and channel options in a collected copy.
        std::string original;
        if (copy) original = line;
        ++number;
        if (number == 1 && line.compare(0, 3, "\xef\xbb\xbf") == 0) line.erase(0, 3);
        std::smatch match;
        const bool channel = tab >= 0 && std::regex_match(line, match, channelLine);
        if (channel) {
            if (!passes[tab]) passes[tab].emplace();
            auto& slot = passes[tab]->channels[match[1].str()[0] - '0'];
            if (slot) throw std::runtime_error("Duplicate channel at line " + std::to_string(number));
            size_t length;
            slot = parseChannel(path, trim(match[2].str()), length);
            if (copy && !slot->image.empty()) {
                const auto offset = original.size() - line.size() + match.position(2);
                original.replace(offset, length, imageReference(slot->image).generic_u8string());
            }
        }
        if (copy) {
            *copy << original;
            if (!in.eof()) *copy << '\n';
        }
        if (line.compare(0, 3, "***") == 0) {
            if (!hasTabs && !trim(code[4].str()).empty())
                throw std::runtime_error("Code before the first shader tab");
            if (!hasTabs) { passes[4].reset(); code[4].str(""); }
            hasTabs = true;
            const auto name = lower(trim(line.substr(3)));
            if (name == "info") { tab = -2; continue; }
            if (name == "common") {
                if (hasCommon) throw std::runtime_error("Duplicate Common shader tab");
                hasCommon = true;
                tab = -1;
                common << "\n#line " << number + 1 << '\n';
                continue;
            }
            tab = name == "image" ? 4 : bufferIndex(name);
            if (tab < 0) throw std::runtime_error("Unsupported shader tab: " + name);
            if (passes[tab]) throw std::runtime_error("Duplicate shader tab: " + name);
            passes[tab].emplace();
            code[tab] << "\n#line " << number + 1 << '\n';
        } else if (tab == -1) {
            common << line << '\n';
        } else if (tab >= 0) {
            if (!passes[tab]) passes[tab].emplace();
            code[tab] << line << '\n';
        }
    }
    if (!passes[4]) throw std::runtime_error("Missing Image shader tab");

    bool pixelCoordinates = false;
    for (int i = 0; i < 5; ++i) {
        if (!passes[i]) continue;
        if (i < 4) pixelCoordinates = true;
        for (const auto& slot : passes[i]->channels) {
            if (!slot) continue;
            pixelCoordinates = true;
            if (slot->buffer >= 0 && !passes[slot->buffer])
                throw std::runtime_error("Channel references a missing Buffer tab");
        }
    }
    pixelCoordinates |= (code[4].str() + common.str()).find("iResolution") != std::string::npos;
    for (int i = 0; i < 5; ++i) {
        if (!passes[i]) continue;
        passes[i]->source = R"GLSL(#version 300 es
precision highp float;
precision highp int;
precision highp sampler2D;
#define texture2D texture
out vec4 toyfixPixel;
uniform float iTime;
uniform float iTimeDelta;
uniform float iFrameRate;
uniform int iFrame;
uniform vec3 iResolution;
uniform vec3 iChannelResolution[4];
uniform sampler2D iChannel0;
uniform sampler2D iChannel1;
uniform sampler2D iChannel2;
uniform sampler2D iChannel3;
in vec2 meshUV;
)GLSL" + common.str() + code[i].str() +
            "\nvoid main() { vec4 color = vec4(0.0, 0.0, 0.0, 1.0); mainImage(color, " +
            (pixelCoordinates ? "meshUV * iResolution.xy" : "meshUV") +
            "); toyfixPixel = color; }\n";
    }
    return passes;
}

ShaderPasses loadShader(const fs::path& path) {
    return parseShader(path,nullptr,{});
}

void copyShaderSource(const fs::path& path, const fs::path& target, const AssetCopy& copyImage) {
    std::ofstream out(target,std::ios::binary);
    parseShader(path,&out,[&](const fs::path& image) {
        return copyImage(image).lexically_relative(target.parent_path());
    });
    out.close();
    if (!out) throw std::runtime_error("Cannot write " + target.u8string());
}
