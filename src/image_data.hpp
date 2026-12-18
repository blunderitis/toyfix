#pragma once

#include "project_input.hpp"
#define STBI_NO_STDIO
#include "../third_party/stb_image.h"
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

struct DecodedImage {
    int width = 0, height = 0;
    bool binaryPpm = false;
    std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels{nullptr, stbi_image_free};
};

// Recovery runs off the render thread. Decode the staged bytes using the
// renderer's decoder without requiring a current graphics context.
inline DecodedImage decodeImage(const std::filesystem::path& path, int limit = std::numeric_limits<int>::max()) {
    ProjectInput in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot open image: " + path.u8string());
    in.seekg(0, std::ios::end);
    const auto size = in.tellg();
    if (size <= 0 || size > std::numeric_limits<int>::max())
        throw std::runtime_error("Invalid image file size: " + path.u8string());
    const int count = static_cast<int>(size);
    std::vector<stbi_uc> bytes(count);
    if (!in.seekg(0).read(reinterpret_cast<char*>(bytes.data()), count))
        throw std::runtime_error("Cannot read image: " + path.u8string());

    DecodedImage image;
    image.binaryPpm = count >= 2 && bytes[0] == 'P' && bytes[1] == '6';
    if (!stbi_info_from_memory(bytes.data(), count, &image.width, &image.height, nullptr) ||
        image.width > limit || image.height > limit)
        throw std::runtime_error("Invalid or oversized image: " + path.u8string());
    image.pixels.reset(stbi_load_from_memory(bytes.data(), count, &image.width, &image.height, nullptr, STBI_rgb_alpha));
    if (!image.pixels) throw std::runtime_error("Cannot decode image: " + path.u8string());
    return image;
}
