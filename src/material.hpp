#pragma once

#include <array>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class ShaderEffect;

using ImageCatalog = std::map<int, std::filesystem::path>;
inline constexpr std::array<const char*,4> phongMaps{"diffuseMap","normalMap","specularMap","opacityMap"};

int registerImagePath(ImageCatalog& images,const std::filesystem::path& file);
void validateImageId(const ImageCatalog& images,float id);
bool isPhongMap(const std::string& name);

using Swatch = std::array<float, 4>;
using ColorPalette = std::array<std::optional<Swatch>, 12>;

struct MaterialValue {
    int components = 1;
    std::array<float, 4> values{};
    bool image = false;
    bool operator==(const MaterialValue& rhs) const {
        return components == rhs.components && values == rhs.values;
    }
};

using MaterialProperties = std::map<std::string, MaterialValue>;
using MaterialKeys = std::map<int, MaterialProperties>;

struct MaterialClip {
    std::string material;
    MaterialKeys keys;
    int duration() const { return keys.empty() ? 0 : keys.rbegin()->first; }
    bool operator==(const MaterialClip& rhs) const { return material == rhs.material && keys == rhs.keys; }
};

MaterialProperties sampleMaterialKeys(const MaterialKeys& keys, double frame);

struct RecordedMaterialDriver {
    int start = 0;
    std::array<int, 2> endpoints{};
    std::vector<float> blends;
    MaterialKeys values;

    bool operator==(const RecordedMaterialDriver& rhs) const {
        return start == rhs.start && endpoints == rhs.endpoints && blends == rhs.blends && values == rhs.values;
    }
};

struct MaterialFrame {
    double frame = 0;
    const MaterialKeys* keys = nullptr;
};
using MaterialFrames = std::map<std::string,MaterialFrame>;

struct Material {
    std::filesystem::path shaderPath; // Empty selects the built-in Phong shader.
    // Reference and inherited defaults allow project edits without modifying the shared preset.
    std::filesystem::path presetPath, presetShader;
    bool absolutePresetPath = false, absoluteShaderPath = false;
    MaterialProperties presetProperties;
    MaterialProperties properties;
    MaterialKeys keys;
    std::optional<RecordedMaterialDriver> recordedDriver;
    std::multimap<int,std::shared_ptr<const RecordedMaterialDriver>> placedDrivers;
    std::multimap<int, std::shared_ptr<const MaterialKeys>> placedValues;
    std::shared_ptr<ShaderEffect> shader;

    bool imageSlot(const std::string& name) const;
    static Material phong();
    MaterialProperties sample(double frame) const;
    MaterialProperties sampleForSceneFrame(int frame, std::optional<MaterialFrame> liveFrame = {},
                                           std::map<std::string,int>* sourceStarts = nullptr) const;
    int propertyComponents(const std::string& property) const;
    Material withShader(std::filesystem::path path, std::shared_ptr<ShaderEffect> effect) const;
    void setProperty(const std::string& name, MaterialValue value, std::optional<int> frame = {});
    void removeKey(int frame, const std::string& property);
};

// One runtime channel entry. Legacy shader-only looks have no material.
struct InteractiveLook {
    std::string name;
    std::shared_ptr<ShaderEffect> shader;
    const Material* material = nullptr;
};

using Materials = std::map<std::string, Material>;
using MaterialTracks = std::map<std::string, MaterialKeys>;

std::optional<MaterialFrame> materialFrameOverride(const MaterialFrames* frames, const std::string& name);
