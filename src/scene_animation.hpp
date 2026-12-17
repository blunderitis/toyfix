#pragma once
#include "project_input.hpp"

#include "scene.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include <set>
#include <stdexcept>

inline void loadAnimation(Scene& scene, const fs::path& source) {
    const auto path = projectFile(source,"animation",scene.language);
    if (!projectExists(path)) return;
    std::istringstream in(readProjectAnimation(path));
    size_t lineNumber = 0;
    auto fail = [&](const char* reason) {
        throw std::runtime_error(path.u8string() + ":" + std::to_string(lineNumber) + ": " + reason);
    };
    if (!in) fail("Cannot read animation");
    std::string line;
    bool version = false;
    std::string section;
    std::set<std::string> sections;
    std::vector<AnimationKey>* track = nullptr;
    AnimationClip* clip = nullptr;
    MaterialClip* materialClip = nullptr;
    Material* material = nullptr;
    MaterialProperties* materialKey = nullptr;
    std::set<std::string> clipProperties;
    AnimationKey* keyframe = nullptr;
    std::set<std::string> properties;
    auto finishTrack = [&] {
        if (track && track->empty()) fail("Animation track has no keyframes");
        if (keyframe && properties.empty()) fail("Keyframe has no transform");
        track = nullptr;
        keyframe = nullptr;
        if (material && !materialClip && (material->keys.empty() || (materialKey && materialKey->empty())))
            fail("Material animation has an empty track or key");
        if (materialClip && (!material || (materialKey && materialKey->empty()))) fail("Incomplete material clip");
        clip = nullptr;
        material = nullptr;
        materialClip = nullptr;
        materialKey = nullptr;
        properties.clear();
        clipProperties.clear();
    };
    while (std::getline(in, line)) {
        ++lineNumber;
        const auto last = line.find_last_not_of(" \r");
        if (last == std::string::npos) continue;
        line.resize(last + 1);
        const auto indent = line.find_first_not_of(' ');
        if (line[indent] == '#') continue;
        auto colon = line.find(':', indent);
        std::string quotedName;
        if (!section.empty() && indent == 2 && line[indent] == '"') {
            std::istringstream name(line.substr(indent));
            if ((name >> std::quoted(quotedName)) && name.peek() == ':')
                colon = indent + static_cast<size_t>(name.tellg());
            else
                quotedName.clear();
        }
        if (colon == std::string::npos || colon == indent || line.find('\t') != std::string::npos ||
            (colon + 1 < line.size() && line[colon + 1] != ' '))
            fail("Expected a YAML block mapping");
        const auto key = quotedName.empty() ? line.substr(indent, colon - indent) : quotedName;
        const auto start = line.find_first_not_of(' ', colon + 1);
        const auto value = start == std::string::npos ? std::string{} : line.substr(start);
        if (indent == 0) {
            finishTrack();
            if (!sections.insert(key).second) fail("Repeated animation section");
            if (key == "version" && value == "1" && sections.size() == 1) version = true;
            else if (version && (key == "nodes" || key == "clips" || key == "materials" || key == "material_clips") && value.empty()) section = key;
            else fail("Expected version: 1 and a nodes or clips mapping");
        } else if (indent == 2 && !section.empty() && value.empty()) {
            finishTrack();
            if (section == "nodes") {
                const auto found = std::find_if(scene.objects.begin(), scene.objects.end(),
                    [&](const Object& object) { return object.matchesSidecarName(key); });
                if (found == scene.objects.end()) fail("Animation node not found");
                if (!found->animation.empty()) fail("Repeated animation node");
                track = &found->animation;
            } else if (section == "material_clips") {
                auto inserted = scene.sequence.materialClips.try_emplace(key);
                if (!inserted.second) fail("Repeated material clip");
                materialClip = &inserted.first->second;
            } else if (section == "materials") {
                const auto found = scene.materials.find(key);
                if (found == scene.materials.end())
                    requireCompanion(source,scene.language,"mat","animated material '" + key + "'");
                if (found == scene.materials.end() || !found->second.keys.empty())
                    fail("Unknown or duplicate material animation");
                material = &found->second;
            } else {
                const auto inserted = scene.clips.try_emplace(key);
                if (!inserted.second) fail("Repeated animation clip");
                clip = &inserted.first->second;
                track = &clip->keys;
            }
        } else if (materialClip && indent == 4 && key == "material" && !material) {
            std::istringstream input(value);
            if (!(input >> std::quoted(materialClip->material)) || !(input >> std::ws).eof())
                fail("Invalid clip material");
            if (!scene.materials.count(materialClip->material)) {
                requireCompanion(source,scene.language,"mat","clip material '" + materialClip->material + "'");
                fail("Unknown clip material");
            }
            material = &scene.materials.at(materialClip->material);
        } else if (material && indent == 4 && value.empty()) {
            int frame;
            const auto parsed = std::from_chars(key.data(), key.data() + key.size(), frame);
            if ((materialKey && materialKey->empty()) || parsed.ec != std::errc{} ||
                parsed.ptr != key.data() + key.size() || (materialClip ? frame < 0 : frame < scene.start || frame > scene.end))
                fail("Invalid material keyframe");
            const auto inserted = materialClip ? materialClip->keys.try_emplace(frame) : material->keys.try_emplace(frame - scene.start);
            if (!inserted.second) fail("Duplicate material keyframe");
            materialKey = &inserted.first->second;
        } else if (materialKey && indent == 6) {
            const auto base = material->properties.find(key);
            if (base == material->properties.end()) fail("Unknown keyed material property");
            auto property = base->second;
            std::istringstream values(value);
            values.imbue(std::locale::classic());
            char token;
            if (!(values >> token) || token != '[') fail("Expected a material value vector");
            for (int c = 0; c < property.components; ++c) {
                if (!(values >> property.values[c]) || !std::isfinite(property.values[c]) ||
                    !(values >> token) || token != (c + 1 == property.components ? ']' : ','))
                    fail("Material property type mismatch");
            }
            if (property.image && property.values[0] > 0 && scene.images.empty())
                requireCompanion(source,scene.language,"images","animated image references");
            if (property.image) validateImageId(scene.images,property.values[0]);
            if (!(values >> std::ws).eof() || !materialKey->emplace(key, property).second)
                fail("Invalid or duplicate material value");
        } else if (indent == 4 && clip && !value.empty()) {
            if (keyframe && properties.empty()) fail("Keyframe has no transform");
            keyframe = nullptr;
            if (!clipProperties.insert(key).second) fail("Repeated clip setting");
            if (key == "owner") {
                std::istringstream input(value);
                if (!(input >> std::quoted(clip->owner)) || clip->owner.empty() || !(input >> std::ws).eof())
                    fail("Invalid clip owner");
            } else if (key == "easing" && (value == "linear" || value == "smooth")) clip->smooth = value == "smooth";
            else if (key == "from_current" && (value == "true" || value == "false"))
                clip->fromCurrent = value == "true";
            else if (key == "loop" && (value == "true" || value == "false")) clip->loop = value == "true";
            else fail("Invalid clip setting");
        } else if (indent == 4 && track && value.empty()) {
            int frame;
            const auto parsed = std::from_chars(key.data(), key.data() + key.size(), frame);
            if (parsed.ec != std::errc{} || parsed.ptr != key.data() + key.size())
                fail("Expected a frame number or clip time in milliseconds");
            if (clip ? frame < 0 : frame < scene.start || frame > scene.end)
                fail("Keyframe outside the animation range");
            if (keyframe && properties.empty()) fail("Keyframe has no transform");
            track->push_back({clip ? frame : frame - scene.start});
            keyframe = &track->back();
            properties.clear();
        } else if (indent == 6 && keyframe) {
            if (!properties.insert(key).second) fail("Repeated transform property");
            if (key == "interpolation") {
                if (value == "linear") keyframe->interpolation = KeyInterpolation::linear;
                else if (value == "smooth") keyframe->interpolation = KeyInterpolation::smooth;
                else if (value == "hold") keyframe->interpolation = KeyInterpolation::hold;
                else fail("Invalid keyframe interpolation");
                continue;
            }
            auto* vector = key == "translate" ? &keyframe->translate :
                           key == "rotate" ? &keyframe->rotate :
                           key == "scale" ? &keyframe->scale : nullptr;
            if (clip) clip->channels |= key == "translate" ? 1 : key == "rotate" ? 2 : key == "scale" ? 4 : 0;
            std::istringstream values(value);
            values.imbue(std::locale::classic());
            char open, comma1, comma2, close;
            if (!vector || !(values >> open >> (*vector)[0] >> comma1 >> (*vector)[1] >>
                comma2 >> (*vector)[2] >> close) || open != '[' || comma1 != ',' ||
                comma2 != ',' || close != ']' || !(values >> std::ws).eof())
                fail("Expected a transform vector [x, y, z]");
            for (float number : *vector)
                if (!std::isfinite(number) || (key == "scale" && number <= 0))
                    fail("Invalid transform component");
        } else fail("Unexpected animation mapping");
    }
    if (!version || sections.size() < 2 || in.bad()) fail("Incomplete animation");
    finishTrack();
    auto sortKeys = [&](std::vector<AnimationKey>& keys) {
        std::sort(keys.begin(), keys.end(), [](const auto& a, const auto& b) { return a.frame < b.frame; });
        if (std::adjacent_find(keys.begin(), keys.end(), [](const auto& a, const auto& b) {
                return a.frame == b.frame;
            }) != keys.end()) fail("Duplicate keyframe");
    };
    for (auto& object : scene.objects) sortKeys(object.animation);
    for (auto& entry : scene.clips) {
        auto& keys = entry.second.keys;
        sortKeys(keys);
        if (keys.front().frame != 0 || (entry.second.fromCurrent && keys.size() < 2))
            fail("Clips must start at 0 ms, and from_current clips need at least two keys");
    }
}
