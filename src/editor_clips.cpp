#include "editor_session.hpp"

namespace toyfix {

void EditorSession::startInlineEdit(EditTarget target, std::string value, int at, int row, std::string material) {
    if (!overlayFonts.hasFont()) {
        status = "A BDF font is required for inline editing";
        redraw = true;
        return;
    }
    if (target != EditTarget::frameRate && target != EditTarget::resolution && target != EditTarget::dimensions &&
        target != EditTarget::gridCenter && target != EditTarget::nodeTransform && target != EditTarget::worldSpeed &&
        target != EditTarget::transformStep && target != EditTarget::timelineMove &&
        target != EditTarget::materialValue && target != EditTarget::lightValue && target != EditTarget::uv &&
        !SDL_StartTextInput(window)) {
        report(SDL_GetError());
        redraw = true;
        return;
    }
    const auto size = value.size();
    inlineEdit = InlineEdit{std::move(value), size, target, at, row, std::move(material), target != EditTarget::name};
    if (target != EditTarget::name)
        playing = false;
    scrubbing = panning = orbiting = false;
    status = target == EditTarget::name       ? "Rename node | Enter confirm, Esc cancel"
             : target == EditTarget::clipName ? "Name the new clip"
                                              : "Type an absolute frame | Enter confirm, Esc cancel";
    redraw = true;
}

ClipPlacement EditorSession::clipSource(const std::string& name, int target) {
    if (scene.sequence.takes.count(name) || scene.sequence.materialClips.count(name))
        return {name, {}, 0};
    if (target < 0)
        throw std::runtime_error("Select a target node");
    const auto& node = scene.objects.at(target);
    return {name, node.bindingName(), 0};
}

void EditorSession::createClip(const std::string& name, const std::string& material) {
    if (name.empty() ||
        name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos)
        throw std::runtime_error("Use letters, digits, underscores or hyphens for a clip name");
    if (scene.hasClip(name))
        throw std::runtime_error("Clip name already exists");
    if (!material.empty()) {
        if (!scene.materials.count(material) || scene.materials.at(material).properties.empty())
            throw std::runtime_error("Material has no editable properties");
        history.record(scene.objects, -1, {}, {}, {}, scene.sequence);
        scene.sequence.materialClips.emplace(name, MaterialClip{material, {}});
        openSource({name, {}, 0});
        return;
    }
    auto source = clipSource(name, selected);
    AnimationClip clip;
    clip.owner = source.node;
    clip.channels = 7;
    clip.keys.emplace_back();
    history.record(scene.objects, -1, {}, {}, {}, {}, scene.clips);
    scene.clips.emplace(name, std::move(clip));
    openSource(source);
}

void EditorSession::confirmClipName() {
    try {
        createClip(inlineEdit->text, inlineEdit->material);
        stopInlineEdit();
    } catch (const std::exception& error) {
        report(error.what());
    }
}

const ClipChoice& EditorSession::currentClipChoice() {
    return clipChoices.at(pressedClipRow.value_or(transformMenu->choiceIndex()));
}

void EditorSession::chooseClip(bool place, int at) {
    const auto choice = currentClipChoice();
    const auto& name = choice.name;
    transformMenu.reset();
    placingClip = false;
    pressedClipRow.reset();
    clipPress.reset();
    clipDrop.reset();
    try {
        if (choice.kind == ClipKind::create || choice.kind == ClipKind::createMaterial) {
            startInlineEdit(EditTarget::clipName, "", 0, -1,
                            choice.kind == ClipKind::createMaterial ? scene.objects.at(choice.node).material : "");
            status = "Name the new clip | Enter create | Esc cancel";
        } else if (choice.kind == ClipKind::skin) {
            auto skin = skinClipRange(scene, choice);
            if (place) {
                if (at + skin.lastFrame > last)
                    throw std::runtime_error("Character clip exceeds the movie timeline");
                skin.firstFrame = at;
                skin.lastFrame += at;
                history.record(scene.objects);
                scene.objects[choice.node].skinPlacement = skin;
                refreshTracks();
                auto placed = std::find_if(strips.begin(), strips.end(), [&](const TimelineStrip& strip) {
                    return strip.source == StripSource::skin && strip.index == choice.node;
                });
                if (placed != strips.end())
                    stripSelection = static_cast<int>(placed - strips.begin());
                status = "Placed " + name;
            } else {
                arrangementFrame = frame;
                arrangementView = timelineView;
                previewSkin = skin;
                previewSkinNode = choice.node;
                trackScroll = 0;
                timelineView.first = 0;
                timelineView.span = std::min(last, std::max(1, skin.lastFrame));
                refreshTracks();
                seek(0);
                status = "CLIP | " + name + " | Esc movie";
            }
        } else if (place)
            placeClip(name, choice.node, at);
        else
            openSource(clipSource(name, choice.node));
    } catch (const std::exception& error) {
        report(error.what());
    }
    redraw = true;
}

void EditorSession::editFrameNumber(EditTarget target, int at, int row, std::string material) {
    startInlineEdit(target, std::to_string(scene.start + at), at, row, std::move(material));
}

void EditorSession::changeClipKeys(MaterialKeys keys) {
    auto& clip = *activeMaterialClip();
    if (keys == clip.keys)
        return;
    auto before = scene.sequence;
    clip.keys.swap(keys);
    try {
        scene.validateSequence();
    } catch (...) {
        clip.keys.swap(keys);
        throw;
    }
    history.record(scene.objects, -1, {}, {}, {}, std::move(before));
    scene.syncSequenceMaterials();
    redraw = true;
}

void EditorSession::removePropertyKey() {
    auto keys = activeMaterialClip()->keys;
    auto at = keys.find(frame);
    if (at == keys.end() || !at->second.erase(activeProperty()))
        return;
    if (at->second.empty())
        keys.erase(at);
    changeClipKeys(std::move(keys));
}

void EditorSession::retimeProperty(int from, int to) {
    if (from == to)
        return;
    auto keys = activeMaterialClip()->keys;
    const auto property = activeProperty();
    if (to < 0 || to > last || !keys.count(from) || !keys.at(from).count(property))
        return;
    if (keys[to].count(property))
        throw std::runtime_error("Property already keyed at that frame");
    keys[to][property] = keys.at(from).at(property);
    keys.at(from).erase(property);
    if (keys.at(from).empty())
        keys.erase(from);
    changeClipKeys(std::move(keys));
    seek(to);
}

void EditorSession::changeMaterialProperty(const std::string& name, const std::string& property, MaterialValue value,
                                           std::optional<int> at) {
    auto found = scene.materials.find(name);
    if (found == scene.materials.end())
        throw std::runtime_error("Unknown material: " + name);
    auto material = found->second;
    value.image = material.imageSlot(property);
    if (value.image)
        validateImageId(scene.images, value.values[0]);
    if (at && activeMaterialClip()) {
        auto& clip = *activeMaterialClip();
        if (clip.material != name)
            throw std::runtime_error("Clip targets a different material");
        material.setProperty(property, value);
        auto keys = clip.keys;
        keys[*at][property] = value;
        changeClipKeys(std::move(keys));
        return;
    }
    material.setProperty(property, value, at);
    if (material.properties != found->second.properties || material.keys != found->second.keys) {
        history.record(scene.objects, -1, scene.materials);
        found->second = std::move(material);
        redraw = true;
    }
}

std::string EditorSession::formatMaterialValue(const MaterialValue& value) {
    std::string formatted;
    for (int i = 0; i < value.components; ++i) {
        if (i)
            formatted += ", ";
        char number[32];
        const auto result = std::to_chars(number, number + sizeof(number), value.values[i]);
        formatted.append(number, result.ptr);
    }
    return formatted;
}

} // namespace toyfix
