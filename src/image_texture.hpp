#pragma once
#include "gl_shaders.hpp"
#include "scene.hpp"
#include "image_data.hpp"

struct Texture {
    GLuint id = 0;
    int width = 0;
    int height = 0;
};

inline void uploadImage(Texture& result, const fs::path& path, bool flip, bool meshOrientation) {
    GLint limit;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE,&limit);
    auto image = decodeImage(path,limit);
    result.width = image.width;
    result.height = image.height;
    auto& pixels = image.pixels;
    if (flip && !(meshOrientation && image.binaryPpm)) {
        const size_t stride = static_cast<size_t>(result.width) * 4;
        for (int row = 0; row < result.height / 2; ++row) {
            auto* first = pixels.get() + row * stride;
            std::swap_ranges(first, first + stride, pixels.get() + (result.height - row - 1) * stride);
        }
    }
    glGenTextures(1, &result.id);
    glBindTexture(GL_TEXTURE_2D, result.id);

    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, result.width, result.height, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, pixels.get());
    if (glGetError() != GL_NO_ERROR) {
        glDeleteTextures(1,&result.id);
        result.id=0;
        throw std::runtime_error("Cannot upload image: " + path.u8string());
    }
}
