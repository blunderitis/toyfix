#include "editor_session.hpp"

namespace toyfix {

const ClipPlacement& EditorSession::stripPlacement(const TimelineStrip& strip) {
    return strip.index < 0 ? *scene.previewClip : scene.sequence.placements.at(strip.index);
}

void EditorSession::clearStripSelection() {
    if (stripSelection < 0)
        return;
    stripSelection = -1;
    stripMouseFrame.reset();
    stripPreviewDelta = 0;
    redraw = true;
}

void EditorSession::refreshTracks() {
    strips = timelineStrips(scene);
    if (scene.previewClip) {
        const auto& clip = *scene.previewClip;
        editStrip = static_cast<int>(strips.size());
        strips.push_back({StripSource::placed, -1, clip.clip, 0, scene.clipDuration(clip)});
    }
    if (previewSkin) {
        const auto& object = scene.objects.at(previewSkinNode);
        editStrip = static_cast<int>(strips.size());
        strips.push_back({StripSource::skin, previewSkinNode, object.skin->clips[previewSkin->clip].name, 0,
                          previewSkin->lastFrame});
    }
    if (editStrip >= static_cast<int>(strips.size()))
        editStrip = -1;
    if (stripSelection >= static_cast<int>(strips.size()))
        stripSelection = -1;
    tracks.clear();
    if (selected >= 0)
        tracks.push_back(selected);
    for (const auto& entry : secondarySelection)
        tracks.push_back(entry.first);
    std::sort(tracks.begin(), tracks.end());
    materialRows.clear();
    for (int node : tracks) {
        const auto& name = scene.objects[node].material;
        if (!name.empty() && std::find(materialRows.begin(), materialRows.end(), name) == materialRows.end())
            materialRows.push_back(name);
    }
    if (editStrip >= 0) {
        const auto& strip = strips[editStrip];
        tracks.clear();
        materialRows.clear();
        if (strip.source == StripSource::pose || strip.source == StripSource::skin)
            tracks.push_back(strip.index);
        if (strip.source == StripSource::material)
            materialRows.push_back(strip.name);
    }
}

MaterialClip* EditorSession::activeMaterialClip() {
    if (!scene.previewClip)
        return nullptr;
    auto it = scene.sequence.materialClips.find(scene.previewClip->clip);
    return it == scene.sequence.materialClips.end() ? nullptr : &it->second;
}

std::string EditorSession::activeProperty() {
    const auto& properties = scene.materials.at(activeMaterialClip()->material).properties;
    if (properties.empty())
        return {};
    return std::next(properties.begin(), std::clamp(propertyRow, 0, int(properties.size()) - 1))->first;
}

void EditorSession::seek(int next) {
    next = std::clamp(next, 0, last);
    if (frame != next)
        scene.previewKey.reset();
    frame = next;
    playing = false;
    redraw = true;
}

void EditorSession::closeClip() {
    if (editStrip < 0)
        return;
    clearKeyEditTarget();
    scene.previewClip.reset();
    scene.syncSequenceMaterials();
    previewSkin.reset();
    scene.previewKey.reset();
    poseMode = playing = false;
    editStrip = -1;
    trackScroll = 0;
    timelineView = arrangementView;
    seek(arrangementFrame);
    refreshTracks();
}

void EditorSession::openSource(ClipPlacement source) {
    if (editStrip < 0) {
        arrangementView = timelineView;
        arrangementFrame = frame;
    }
    clearKeyEditTarget();
    propertyRow = 0;
    source.start = 0;
    previewSkin.reset();
    scene.previewClip = source;
    scene.syncSequenceMaterials();
    scene.previewKey.reset();
    for (size_t i = 0; !source.node.empty() && i < scene.objects.size(); ++i)
        if (scene.objects[i].matchesSidecarName(source.node)) {
            selected = static_cast<int>(i);
            groupSelected = false;
            secondarySelection.clear();
        }
    poseMode = !source.node.empty();
    trackScroll = 0;
    timelineVisible = true;
    timelineView.first = 0;
    timelineView.span = std::min(last, std::max(static_cast<int>(scene.fps), scene.clipDuration(source)));
    refreshTracks();
    seek(0);
    status = activeMaterialClip()                      ? "Material clip | Up/Down property | K key | E edit | Esc movie"
             : scene.sequence.takes.count(source.clip) ? "Recorded samples | Esc returns to movie"
                                                       : "Pose keys | K to key | Esc returns to movie";
}

void EditorSession::openStrip(int row) {
    const auto strip = strips.at(row);
    stripSelection = row;
    if (strip.source == StripSource::placed) {
        openSource(stripPlacement(strip));
        return;
    }
    arrangementView = timelineView;
    arrangementFrame = frame;
    editStrip = row;
    trackScroll = 0;
    timelineView.first = strip.first;
    timelineView.span = std::max(1, strip.last - strip.first);
    if (strip.source == StripSource::pose) {
        selected = strip.index;
        poseMode = true;
    }
    seek(std::clamp(frame, strip.first, strip.last));
    status = strip.name + " | local time | Esc movie";
}

void EditorSession::showClips(std::string_view highlight) {
    closeClip();
    std::vector<int> nodes;
    if (selected >= 0)
        nodes.push_back(selected);
    for (const auto& entry : secondarySelection)
        nodes.push_back(entry.first);
    try {
        clipChoices = selectionClips(scene, workingScene, nodes);
    } catch (const std::exception& error) {
        report(error.what());
        return;
    }
    std::vector<bitgui::NumericHudMenu::Row> rows;
    for (const auto& choice : clipChoices)
        rows.emplace_back(clipChoiceLabel(scene, choice, nodes.size() > 1));
    pressedClipRow.reset();
    if (rows.empty()) {
        status = "Select a node to create or edit a clip";
        return;
    }
    placingClip = true;
    timelineVisible = true;
    transformMenu.emplace("Clips", std::move(rows), "Enter open   Shift+Enter place   Esc close");
    transformMenu->highlight(highlight);
    playing = false;
    redraw = true;
}

void EditorSession::updateRangeDrag(int x) {
    auto& drag = *rangeDrag;
    const int delta = x - drag.mouseX;
    if (!drag.moved && std::abs(delta) < 3)
        return;
    drag.moved = true;
    const TimelineScale scale(width, last, timelineView);
    const auto& original = scene.renderRange;
    const int at = scale.frameAt(scale.x(drag.end ? original.last : original.first) + delta);
    if (drag.end)
        drag.preview.last = std::max(at, original.first);
    else
        drag.preview.first = std::min(at, original.last);
    status = "Render frames " + std::to_string(scene.start + drag.preview.first) + " to " +
             std::to_string(scene.start + drag.preview.last);
    redraw = true;
}

void EditorSession::updateKeyDrag(int x) {
    if (updateTimelineKeyDrag(*keyDrag, x, TimelineScale(width, last, timelineView), bar - base, scene, tracks,
                              materialRows, trackScroll, selectedKeys)) {
        if (keyDrag->kind == TimelineKeyKind::pose)
            clearKeyEditTarget();
        redraw = true;
    }
}

void EditorSession::finishKeyDrag() {
    const auto drag = *keyDrag;
    keyDrag.reset();
    redraw = true;
    if (!drag.moved || !drag.offset)
        return;
    if (!drag.valid) {
        report("A key already exists at the destination");
        return;
    }
    const int at = drag.frame + drag.offset;
    if (drag.kind == TimelineKeyKind::material) {
        moveMaterialKey(drag.material, drag.frame, at);
        selectMaterialKey(drag.material, at, selectedMaterialKey->row);
        status = "Moved material key | E edit value";
    } else if (drag.kind == TimelineKeyKind::cameraCut) {
        moveCameraCut(drag.frame, at);
        selectCameraCut(at);
        status = "Moved camera cut";
    } else {
        movePoseKeys(drag.offset);
        status = "Moved pose keys";
    }
    seek(at);
}

int EditorSession::stripDragDelta(int x) {
    if (stripSelection < 0 || stripSelection >= static_cast<int>(strips.size()))
        return 0;
    const auto& strip = strips[stripSelection];
    const int delta = TimelineScale(width, last, timelineView).frameAt(x) - *stripMouseFrame;
    return std::clamp(delta, -strip.first, last - strip.last);
}

bool EditorSession::hitsPlayhead(const TimelineScale& scale, int x) {
    return scale.visible(frame) && std::abs(x - scale.x(frame)) <= playheadSnapPixels;
}

void EditorSession::scrub(int x) {
    const TimelineScale scale(width, last, timelineView);
    scrubOffset = hitsPlayhead(scale, x) ? scale.x(frame) - x : 0;
    seek(scale.frameAt(x + scrubOffset));
}

bool EditorSession::timelineAcceptsPointer() {
    return canNavigateViewport() || (!interactive && editorLayer() == EditorLayer::notes);
}

bool EditorSession::overTimelinePlayhead(int x, int y) {
    return timelineAcceptsPointer() && y >= base && y < bar && (!projectNotes || y < projectNotes->bottom()) &&
           hitsPlayhead(TimelineScale(width, last, timelineView), x);
}

std::optional<int> EditorSession::movableRow(int y) {
    if (editStrip >= 0)
        return {};
    return TrackRows(bar - base, trackScroll, strips.size()).hit(bar, y);
}

void EditorSession::updateCursor() {
    if (SDL_GetMouseFocus() != window)
        return;
    float mouseX, mouseY;
    SDL_GetMouseState(&mouseX, &mouseY);
    const int x = pixelX(mouseX), y = pixelY(mouseY);
    const bool overPlayhead = overTimelinePlayhead(x, y);
    const bool available = timelineAcceptsPointer() && !hitControl(x, y, width, height) && !rangeDrag && !keyDrag &&
                           !timelinePanX && !panning && !orbiting;
    auto* cursor = SDL_GetDefaultCursor();
    if (available) {
        if (stripMouseFrame && stripCursor)
            cursor = stripCursor.get();
        else if ((scrubbing || overPlayhead) && playheadCursor)
            cursor = playheadCursor.get();
        else if (!projectNotes && movableRow(y).has_value() && stripCursor)
            cursor = stripCursor.get();
    }
    if (SDL_GetCursor() != cursor)
        SDL_SetCursor(cursor);
}

} // namespace toyfix
