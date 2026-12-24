#include "editor_session.hpp"

namespace toyfix {

void EditorSession::applyRecordSet(const RecordSet& choice) {
    if (choice)
        for (const auto& name : *choice)
            if (!candidates.reasons.count(name))
                throw std::runtime_error("Unavailable recording target: " + name);
    if (scene.recordSet != choice) {
        history.record(scene.objects, -1, {}, {}, {}, {}, {}, std::optional<RecordSet>(std::in_place, scene.recordSet));
        scene.recordSet = choice;
        redraw = true;
    }
}

void EditorSession::refreshRecordRows() {
    const auto enabled = candidates.resolve(draftRecordSet);
    transformMenu->setLabel(0, draftRecordSet ? "Mode: Custom" : "Mode: Automatic");
    for (size_t i = 0; i < recordRows.size(); ++i) {
        const auto& name = recordRows[i];
        const auto reason = candidates.reasons.find(name);
        auto node = std::find_if(scene.objects.begin(), scene.objects.end(),
                                 [&](const Object& o) { return o.matchesSidecarName(name); });
        transformMenu->setLabel(i + 1, std::string(enabled.count(name) ? "[x] " : "[ ] ") +
                                           (node == scene.objects.end() ? name : node->name) + " - " +
                                           (reason == candidates.reasons.end() ? "unavailable" : reason->second));
    }
}

void EditorSession::openRecordHud() {
    loadRecordSet();
    draftRecordSet = scene.recordSet;
    recordRows.clear();
    for (const auto& entry : candidates.reasons)
        recordRows.push_back(entry.first);
    if (draftRecordSet)
        for (const auto& name : *draftRecordSet)
            if (!candidates.reasons.count(name))
                recordRows.push_back(name);
    std::vector<bitgui::NumericHudMenu::Row> rows(recordRows.size() + 1, bitgui::NumericHudMenu::Row(""));
    if (recordRows.empty())
        rows.emplace_back(candidates.hint);
    rows.emplace_back("Apply");
    rows.emplace_back("Cancel");
    placingClip = false;
    transformMenu.emplace("Recording set", std::move(rows), "Space toggle   Enter apply   Esc cancel");
    recordHud = true;
    refreshRecordRows();
    redraw = true;
}

void EditorSession::finishRecordHud(bool confirm) {
    if (confirm)
        applyRecordSet(draftRecordSet);
    recordHud = false;
    transformMenu.reset();
    redraw = true;
    status = confirm ? "Recording set updated" : "";
}

void EditorSession::toggleRecordRow() {
    const auto row = transformMenu->choiceIndex();
    if (row == 0) {
        if (draftRecordSet)
            draftRecordSet.reset();
        else
            draftRecordSet = candidates.resolve({});
    } else if (row <= recordRows.size()) {
        if (!draftRecordSet)
            draftRecordSet = candidates.resolve({});
        const auto& name = recordRows[row - 1];
        if (!draftRecordSet->erase(name) && candidates.reasons.count(name))
            draftRecordSet->insert(name);
    } else if (transformMenu->choice() == "Apply") {
        finishRecordHud(true);
        return;
    } else if (transformMenu->choice() == "Cancel") {
        finishRecordHud(false);
        return;
    }
    refreshRecordRows();
    redraw = true;
}

int EditorSession::localPoseKeyIndex() {
    if (!scene.previewClip || scene.previewClip->node.empty())
        return -1;
    const auto& keys = scene.clips.at(scene.previewClip->clip).keys;
    for (size_t i = 0; i < keys.size(); ++i)
        if (frame == int(std::lround(keys[i].frame * scene.fps / 1000)))
            return int(i);
    return -1;
}

void EditorSession::editPoseClip(const std::string& clip, const std::function<void(AnimationClip&)>& edit) {
    auto before = scene.clips;
    try {
        edit(scene.clips.at(clip));
        scene.validateSequence();
    } catch (...) {
        scene.clips.swap(before);
        throw;
    }
    history.record(scene.objects, -1, {}, {}, {}, {}, std::move(before));
    scene.previewKey.reset();
    redraw = true;
}

void EditorSession::erasePoseKey(const std::string& clip, int index) {
    if (index <= 0)
        throw std::runtime_error("The first pose key must stay at frame zero");
    editPoseClip(clip, [&](AnimationClip& data) {
        if (data.fromCurrent && data.keys.size() <= 2)
            throw std::runtime_error("A from-current clip needs at least two keys");
        data.keys.erase(data.keys.begin() + index);
    });
}

void EditorSession::removeClipPoseKey(int index) {
    if (index > 0)
        erasePoseKey(scene.previewClip->clip, index);
}

void EditorSession::moveLocalKey(const std::string& clip, int index, int local) {
    if (index <= 0 || local < 1 || local > last)
        throw std::runtime_error("Move a noninitial key within the movie duration");
    const auto& keys = scene.clips.at(clip).keys;
    if (local == int(std::lround(keys.at(index).frame * scene.fps / 1000)))
        return;
    const int ms = static_cast<int>(std::lround(local * 1000.0 / scene.fps));
    if (ms <= keys[index - 1].frame || (index + 1 < int(keys.size()) && ms >= keys[index + 1].frame))
        throw std::runtime_error("Keys must remain in order");
    editPoseClip(clip, [&](AnimationClip& data) { data.keys[index].frame = ms; });
}

bool EditorSession::retimeClipKey(int index, int at) {
    const auto& placement = stripPlacement(strips.at(editStrip));
    try {
        moveLocalKey(placement.clip, index, at - placement.start);
        seek(at);
        return true;
    } catch (const std::exception& error) {
        report(error.what());
        return false;
    }
}

bool EditorSession::moveStrip(int row, int delta) {
    if (!delta || row < 0 || row >= static_cast<int>(strips.size()))
        return false;
    const auto strip = strips[row];
    if (strip.first + delta < 0 || strip.last + delta > last) {
        report("Placement exceeds timeline");
        return false;
    }
    auto oldObjects = scene.objects;
    auto oldMaterials = scene.materials;
    auto oldSequence = scene.sequence;
    if (strip.source == StripSource::placed) {
        auto& p = scene.sequence.placements[strip.index];
        p.start += delta;
    } else if (strip.source == StripSource::pose) {
        for (auto& key : scene.objects[strip.index].animation)
            key.frame += delta;
    } else if (strip.source == StripSource::skin) {
        auto& p = *scene.objects[strip.index].skinPlacement;
        p.firstFrame += delta;
        p.lastFrame += delta;
    } else {
        auto& keys = scene.materials.at(strip.name).keys;
        MaterialKeys moved;
        for (const auto& [at, value] : keys)
            moved.emplace(at + delta, value);
        keys.swap(moved);
    }
    try {
        scene.validateSequence();
    } catch (const std::exception& error) {
        scene.objects.swap(oldObjects);
        scene.materials.swap(oldMaterials);
        scene.sequence = std::move(oldSequence);
        report(error.what());
        return false;
    }
    scene.syncSequenceMaterials();
    history.record(std::move(oldObjects), -1, std::move(oldMaterials), {}, {}, std::move(oldSequence));
    status = "Moved " + strip.name + " to frame " + std::to_string(scene.start + strip.first + delta);
    redraw = true;
    return true;
}

void EditorSession::placeClip(const std::string& name, int target, int at) {
    const bool needsTarget = scene.clips.count(name) != 0;
    if (needsTarget && target < 0)
        throw std::runtime_error("Select a target node");
    auto before = scene.sequence;
    std::string node;
    if (needsTarget) {
        const auto& o = scene.objects.at(target);
        node = o.bindingName();
    }
    scene.sequence.placements.push_back({name, node, at});
    try {
        scene.validateSequence();
    } catch (...) {
        scene.sequence = std::move(before);
        throw;
    }
    history.record(scene.objects, -1, scene.materials, {}, {}, std::move(before));
    scene.syncSequenceMaterials();
    stripSelection = static_cast<int>(scene.sequence.placements.size()) - 1;
    status = "Placed " + name;
    redraw = true;
}

void EditorSession::removePlacement(int index) {
    history.record(scene.objects, -1, scene.materials, {}, {}, scene.sequence);
    scene.sequence.placements.erase(scene.sequence.placements.begin() + index);
    scene.syncSequenceMaterials();
    stripSelection = editStrip = -1;
    redraw = true;
}

void EditorSession::removeSelectedPlacement() {
    const auto strip = strips.at(stripSelection);
    if (strip.source == StripSource::placed)
        removePlacement(strip.index);
    else if (strip.source == StripSource::skin) {
        history.record(scene.objects);
        scene.objects.at(strip.index).skinPlacement.reset();
        clearStripSelection();
    }
}

void EditorSession::togglePlayback() {
    playing = !playing;
    if (playing)
        scene.previewKey.reset();
    if (playing && frame == last) {
        if (run && run->animationFrame())
            playing = false;
        else
            frame = 0;
    }
    startFrame = frame;
    start = Clock::now();
    redraw = true;
}

EditorState EditorSession::editorState() {
    return EditorState{interactive      ? editFrame
                       : editStrip >= 0 ? arrangementFrame
                                        : frame,
                       interactive ? editNavigation : nav,
                       interactive ? (editSelection < 0 ? "" : scene.objects[editSelection].name)
                                   : (selected < 0 ? "" : scene.objects[selected].name),
                       interactive ? editGroup : groupSelected};
}

} // namespace toyfix
