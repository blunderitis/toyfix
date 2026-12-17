#pragma once

#include "scene.hpp"

#include <optional>

struct ShaderChannel {
    fs::path image;
    int buffer = -1;
    bool sceneFrame = false;
    bool flip = true;
    enum class Filter { nearest, linear, mipmap };
    Filter filter = Filter::mipmap;
    bool repeat = true;
};

struct ShaderPass {
    std::string source;
    std::array<std::optional<ShaderChannel>, 4> channels;
};

using ShaderPasses = std::array<std::optional<ShaderPass>, 5>;
ShaderPasses loadShader(const fs::path& path);
void copyShaderSource(const fs::path& path, const fs::path& target, const AssetCopy& copyImage);
