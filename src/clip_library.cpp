#include "clip_library.hpp"
#include "interactive_scene.hpp"
#include "skin.hpp"

#include <algorithm>
#include <sstream>

namespace {
using Targets = std::map<std::string, std::set<std::string>>;

Targets clipTargets(const Scene& scene, const InteractiveSpec& spec) {
    Targets targets=spec.playTargets();
    for (const auto& node : scene.objects)
        if (node.tap) targets[node.tap->clip].insert(scene.objects.at(node.tap->target).bindingName());
    for (const auto& [name, clip] : scene.clips)
        if (!clip.owner.empty()) targets[name].insert(clip.owner);
    for (const auto& placement : scene.sequence.placements)
        if (!placement.node.empty()) targets[placement.clip].insert(placement.node);
    return targets;
}
}

std::vector<ClipChoice> selectionClips(const Scene& scene, const fs::path& sceneFile,
                                       const std::vector<int>& nodes) {
    auto sidecar = sceneFile;
    const auto targets = clipTargets(scene, scene.language==ProjectLanguage::legacy ? InteractiveSpec::load(sidecar += ".inter") : InteractiveSpec{});
    std::vector<ClipChoice> choices;
    if (!nodes.empty()) choices.push_back({ClipKind::create, {}, nodes.front()});
    std::set<std::string> listedMaterials;
    for (int index : nodes) {
        const auto& node = scene.objects.at(index);
        for (const auto& [name, bound] : targets)
            if (scene.clips.count(name) && (bound.count(node.name) || bound.count(node.sidecarName)))
                choices.push_back({ClipKind::pose, name, index});
        if (!node.material.empty() && listedMaterials.insert(node.material).second) {
            choices.push_back({ClipKind::createMaterial, {}, index});
            for (const auto& [name,clip] : scene.sequence.materialClips)
                if (clip.material == node.material) choices.push_back({ClipKind::material,name,index});
        }
        if (node.skin) {
            for (size_t i=0; i<node.skin->clips.size(); ++i)
                choices.push_back({ClipKind::skin, node.skin->clips[i].name, index, i});
        }
    }
    for (const auto& entry : scene.sequence.takes) {
        const auto& take = entry.second;
        const bool matches = std::any_of(nodes.begin(), nodes.end(), [&](int index) {
            const auto& node = scene.objects.at(index);
            return take->tracks.count(node.name) || take->tracks.count(node.sidecarName) ||
                   take->drivers.count(node.material);
        });
        if (nodes.empty() || matches) choices.push_back({ClipKind::take, entry.first, -1});
    }
    return choices;
}

std::string clipChoiceLabel(const Scene& scene, const ClipChoice& choice, bool multiple) {
    if (choice.kind == ClipKind::create) return "New clip...";
    if (choice.kind == ClipKind::createMaterial) return "New material clip... / "+scene.objects.at(choice.node).material;
    if (choice.kind == ClipKind::material) return choice.name+" / "+scene.objects.at(choice.node).material;
    auto label = choice.kind == ClipKind::skin ? "Skin / " + choice.name : choice.name;
    if (multiple && choice.node >= 0) label += " / " + scene.objects.at(choice.node).name;
    return label;
}

SkinPlacement skinClipRange(const Scene& scene, const ClipChoice& choice) {
    const auto& clip = checkedSkinClip(scene.objects.at(choice.node), choice.skinIndex);
    return {choice.skinIndex, 0, static_cast<int>(std::ceil((clip.samples-1)*scene.fps/clip.fps)),
            0, clip.samples-1, false};
}
