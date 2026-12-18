#include "material.hpp"
#include "shader_effect.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

bool isPhongMap(const std::string& name) {
    return std::find(phongMaps.begin(), phongMaps.end(), name) != phongMaps.end();
}

bool Material::imageSlot(const std::string& name) const {
    return (shaderPath.empty() && isPhongMap(name)) || name.rfind("toyfixImage_",0)==0;
}

int registerImagePath(ImageCatalog& images,const fs::path& file) {
    const auto asset=fs::absolute(file).lexically_normal();
    for (const auto& [id,path] : images) if (path==asset) return id;
    int id=images.empty() ? 1 : images.rbegin()->first+1;
    if (id>16777215) throw std::runtime_error("Image catalog full");
    images.emplace(id,asset);
    return id;
}

void validateImageId(const ImageCatalog& images,float id) {
    if (!std::isfinite(id) || id < -1 || id > 16777215 || id != std::floor(id) ||
        (id>0 && !images.count(static_cast<int>(id)))) throw std::runtime_error("Unknown project image ID");
}

Material Material::phong() {
    Material material;
    material.properties = {{"baseColor", {3, {.8f, .8f, .8f, 0}}},
                           {"shininess", {1, {32, 0, 0, 0}}}};
    for (auto slot : phongMaps) material.properties[slot] = {1, {0}, true};
    return material;
}

MaterialProperties sampleMaterialKeys(const MaterialKeys& keys, double frame) {
    MaterialProperties result;
    std::map<std::string,int> previous;
    for (const auto& [at, changes] : keys) {
        for (const auto& [name, value] : changes) {
            const auto prior = previous.find(name);
            if (at <= frame || prior == previous.end()) {
                result[name] = value;
                previous[name] = at;
            } else if (prior->second <= frame) {
                const float t = static_cast<float>((frame - prior->second) / (at - prior->second));
                auto& out = result.at(name);
                if (value.image) continue;
                for (int i = 0; i < value.components; ++i)
                    out.values[i] += t * (value.values[i] - out.values[i]);
                prior->second = at;
            }
        }
    }
    return result;
}

MaterialProperties Material::sample(double frame) const {
    auto result = sampleMaterialKeys(keys, frame);
    result.insert(properties.begin(), properties.end());
    return result;
}

std::optional<MaterialFrame> materialFrameOverride(const MaterialFrames* frames, const std::string& name) {
    if (frames) {
        const auto found = frames->find(name);
        if (found != frames->end()) return found->second;
    }
    return std::nullopt;
}

MaterialProperties Material::sampleForSceneFrame(int frame, std::optional<MaterialFrame> liveFrame,
                                                    std::map<std::string,int>* sourceStarts) const {
    if (liveFrame) {
        if (!liveFrame->keys) return sample(liveFrame->frame);
        auto result = sampleForSceneFrame(frame);
        for (const auto& [name,value] : sampleMaterialKeys(*liveFrame->keys,liveFrame->frame)) result[name] = value;
        return result;
    }
    auto result = sample(frame);
    std::map<std::string,int> latest;
    auto apply = [&](int start, const MaterialProperties& changes) {
        for (const auto& [name,value] : changes) {
            if (latest[name] <= start) {
                result[name] = value;
                latest[name] = start;
            }
        }
    };
    auto applyTake = [&](int start, const RecordedMaterialDriver& driver) {
        if (frame < start) return;
        const int local = frame-start;
        if (!driver.values.empty()) {
            apply(start,driver.values.at(std::min(local,driver.values.rbegin()->first)));
        } else {
            const float blend = driver.blends.at(std::min<size_t>(local,driver.blends.size()-1));
            const auto [low,high] = driver.endpoints;
            apply(start,sampleMaterialKeys(keys,low+double(blend)*(high-low)));
        }
    };
    if (recordedDriver) applyTake(recordedDriver->start,*recordedDriver);
    for (const auto& [start,driver] : placedDrivers) {
        if (start > frame) break;
        applyTake(start,*driver);
    }
    for (const auto& [start,curve] : placedValues) {
        if (start > frame) break;
        apply(start,sampleMaterialKeys(*curve,frame-start));
    }
    if (sourceStarts) *sourceStarts = std::move(latest);
    return result;
}

int Material::propertyComponents(const std::string& property) const {
    if (shader) return shader->propertyComponents(property);
    if (property == "baseColor") return 3;
    if (isPhongMap(property)) return 1;
    if (property == "shininess") return 1;
    return 0;
}

Material Material::withShader(fs::path path, std::shared_ptr<ShaderEffect> effect) const {
    auto next = *this;
    if (path != shaderPath) next.absoluteShaderPath = false;
    next.shader = std::move(effect);
    next.shaderPath = std::move(path);
    for (auto it = next.properties.begin(); it != next.properties.end();) {
        if (next.propertyComponents(it->first) == it->second.components) ++it;
        else it = next.properties.erase(it);
    }
    for (auto& [name,value] : next.properties) value.image=next.imageSlot(name);
    for (auto it = next.keys.begin(); it != next.keys.end();) {
        for (auto key = it->second.begin(); key != it->second.end();) {
            if (next.properties.count(key->first)) { key->second.image=next.imageSlot(key->first); ++key; }
            else key = it->second.erase(key);
        }
        if (it->second.empty()) it = next.keys.erase(it);
        else ++it;
    }
    if (next.shader) {
        const auto& defaults = next.shader->defaults();
        next.properties.insert(defaults.begin(),defaults.end());
    } else next.properties.merge(phong().properties);
    return next;
}

void Material::setProperty(const std::string& name, MaterialValue value, std::optional<int> frame) {
    value.image=imageSlot(name);
    if (value.components < 1 || value.components > 4 || propertyComponents(name) != value.components)
        throw std::runtime_error("Unknown property or wrong number of components: " + name);
    if (!std::all_of(value.values.begin(), value.values.begin() + value.components,
                     [](float component) { return std::isfinite(component); }))
        throw std::runtime_error("Invalid material property value");
    if (!shader && name == "shininess" && value.values[0] < 1)
        throw std::runtime_error("Phong shininess must be at least 1");
    if (!shader && name == "baseColor" &&
        std::any_of(value.values.begin(), value.values.begin() + value.components,
                    [](float channel) { return channel < 0 || channel > 1; }))
        throw std::runtime_error("Phong baseColor components must be between 0 and 1");
    if (frame) {
        properties.try_emplace(name, value);
        keys[*frame][name] = value;
    } else properties[name] = value;
}

void Material::removeKey(int frame, const std::string& property) {
    const auto key = keys.find(frame);
    if (key == keys.end() || (!property.empty() && !key->second.count(property)))
        throw std::runtime_error("Material key not found");
    if (!property.empty()) key->second.erase(property);
    if (property.empty() || key->second.empty()) keys.erase(key);
}
