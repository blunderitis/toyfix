#include "editor_session.hpp"

namespace toyfix {

void EditorSession::toggleControls() {
    panel.reset();
    timelineVisible = !timelineVisible;
    if (!timelineVisible)
        clearStripSelection();
    scrubbing = false;
    barInput.reset();
    redraw = true;
}

auto EditorSession::editorLayer() -> EditorLayer {
    if (gridMove || bodyEditor || drop || pathPreview || renderView || scene.previewBaseNode >= 0 || inlineEdit ||
        console.open
#if defined(__linux__) && !defined(__ANDROID__)
        || scenePicker
#endif
    )
        return EditorLayer::modal;
    if (projectNotes)
        return EditorLayer::notes;
    if (navigator || transformMenu || transformMode)
        return EditorLayer::toolbarMenu;
    return EditorLayer::viewport;
}

bool EditorSession::canNavigateViewport() {
    return !interactive && editorLayer() == EditorLayer::viewport;
}

bool EditorSession::hasToolbar() {
    const auto layer = editorLayer();
    return layer == EditorLayer::viewport || layer == EditorLayer::toolbarMenu;
}

auto EditorSession::barHelp(Button b) -> Bar::Help {
    switch (b) {
    case Button::power:
        return {{}, "Show or hide controls (Ctrl+T)"};
    case Button::mode:
        return {{}, "Switch Pick / Orbit (Alt+1 / Alt+2)"};
    case Button::multiSelect:
        return {{}, "Toggle multiple selection (Alt+3). Shift+click adds or removes an object or vertex."};
    case Button::zoomExtents:
        return {{}, "Fit the whole scene in the viewport (Home)"};
    case Button::focus:
        return {{},
                "Set orbit pivot at selection (F). Ctrl+click a vertex for a quick pivot. Double-tap to deselect all."};
    case Button::gamepad:
        return {{}, "Interactive mode (F5 to enter, Esc to exit)"};
    case Button::save:
        return {{}, "Save project (Ctrl+S)"};
    case Button::project:
        return {{}, "Project files, notes and tools"};
    case Button::object:
        return {{}, "Add, duplicate and edit objects (A to add)"};
    case Button::physics:
        return {{}, "World settings, bodies and release cues"};
    case Button::recording:
        return {{}, "Choose recording targets or record an Interactive take"};
    case Button::window:
        return {{}, "Window and viewport settings"};
    case Button::move:
        return {{}, "Move selection (M)"};
    case Button::rotate:
        return {{}, "Rotate selection (R)"};
    case Button::scale:
        return {{}, "Scale selection (S)"};
    case Button::keyPose:
        return {{}, "Create or open a clip (O, C) or key the current pose (K)"};
    case Button::bake:
        return {{}, "Bake motion"};
    case Button::keep:
        return {{}, "Keep recording (Enter)"};
    case Button::discard:
        return {{}, "Discard recording (Esc)"};
    case Button::restart:
        return {{}, "Restart run (F7)"};
    case Button::step:
        return {{}, "Step physics (F8)"};
    case Button::pause:
    case Button::resume:
        return {{}, "Pause or resume the run (P)"};
    case Button::cameraLabel:
        return {{}, "Movie camera and cuts at the playhead (C / Shift+C)"};
    case Button::previousCamera:
        return {{}, "Previous camera (<)"};
    case Button::nextCamera:
        return {{}, "Next camera (>)"};
    case Button::vertexEdit:
        return {{},
                "Edit vertices or spline points (Tab). Ctrl+click a vertex for the orbit pivot, Ctrl+Shift+click for "
                "the origin."};
    default:
        return {};
    }
}

bool EditorSession::canTransform(bool rotation) {
    return selected >= 0 && (!editingPoints() || !rotation) &&
           (!editingMesh() || (!rotation && !vertexOverlay.selection.empty()));
}

bool EditorSession::poseClipOpen() {
    return scene.previewClip && !scene.previewClip->node.empty();
}

bool EditorSession::recordingRun() {
    return run && (run->recordingTake() || run->recordingRagdoll());
}

auto EditorSession::viewportBar(int width, int height) -> Bar {
    const bool modal = navigator || transformMenu;
    // Preserve the Project and Object commands even on a narrow phone.
    Bar result(width, height, timelineVisible, interactive, 9, multiSelect);
    result.setMirrored(leftHanded);
    if (modal || transformMode || interactive)
        result.clearTools(interactive && !recordingRun() && !modal && !transformMode);
    if (!timelineVisible)
        return result;
    if (modal) {
        if (navigator && !files) {
            result.append(Button::left, true);
            result.append(Button::up);
            result.append(Button::down);
            result.append(Button::right);
            result.append(Button::accept, true, navigator->current() >= 0);
        } else if (transformMenu && (choiceMenu == ChoiceMenu::material || choiceMenu == ChoiceMenu::baseProperty ||
                                     choiceMenu == ChoiceMenu::textureImages || choiceMenu == ChoiceMenu::uvCorners ||
                                     choiceMenu == ChoiceMenu::textureSlots)) {
            result.append(Button::up, true);
            result.append(Button::down);
            result.append(Button::accept, true);
        }
        result.append(Button::cancel, true);
    } else if (transformMode) {
        for (auto [button, axis] : {std::pair{Button::axisX, 'x'}, {Button::axisY, 'y'}, {Button::axisZ, 'z'}})
            result.append(button, axis == 'x', !transformDragging, rotationAxis == axis);
        result.append(Button::accept, true);
        result.append(Button::cancel);
    } else if (timelineVisible && interactive) {
        result.append(interactivePause ? Button::resume : Button::pause, true, run && run->canPause());
        if (!hidePhysics && interactivePause)
            result.append(Button::step);
        result.append(Button::restart);
        result.appendTrailing(Button::project, true, true, panel == Button::project);
        if (recordingRun()) {
            result.append(Button::keep, true, run->recordingCount > 0);
            result.append(Button::discard);
        }
    } else if (timelineVisible) {
        const bool dirty = isDirty();
        result.append(Button::zoomExtents);
        result.appendTrailing(Button::project, true, true, panel == Button::project);
        result.appendTrailing(Button::save, false, dirty, dirty);
        result.appendTrailing(Button::window, false, true, panel == Button::window);
        result.append(Button::object, true, true, panel == Button::object);
        result.append(Button::vertexEdit, false, canEditVertices(), editingMesh() || editingPoints());
        result.append(Button::deleteObject, false,
                      selected >= 0 && !editingMesh() && stripSelection < 0 && !selectedCut && editStrip < 0 &&
                          !scene.previewClip && !previewSkin);
        if (!hidePhysics) {
            result.append(Button::physics, true, !editingMesh() && editStrip < 0, panel == Button::physics);
            result.append(Button::recording, false, true, panel == Button::recording);
        }
        result.append(Button::move, true, canTransform(false));
        result.append(Button::rotate, false, canTransform(true));
        result.append(Button::scale, false, canTransform(false) && !editingPoints());
        result.append(Button::undo, true, history.canUndo());
        result.append(Button::redo, false, history.canRedo());
        const bool cameras =
            std::any_of(scene.objects.begin(), scene.objects.end(), [](const auto& o) { return o.isCamera(); });
        result.append(Button::previousCamera, true, cameras);
        result.append(Button::cameraLabel, false, editStrip < 0, panel == Button::cameraLabel);
        result.append(Button::nextCamera, false, cameras);
        result.append(Button::keyPose, true, selected >= 0 && !editingMesh());
        result.append(Button::bake);
    }
    if (showControlLabels)
        result.reserveLabels(overlayFonts.active->font(), barInput.selecting(), barHelp);
    return result;
}

int EditorSession::timelineBottom(int width, int height) {
    if (interactive || !hasToolbar() || !timelineVisible)
        return 0;
    return showControlLabels ? viewportBar(width, height).occupiedHeight() : Bar::height(height);
}

int EditorSession::timelineRowCount() {
    int rows = static_cast<int>(strips.size());
    if (editStrip >= 0) {
        const auto& strip = strips[editStrip];
        rows = 1;
        if (strip.source == StripSource::placed) {
            const auto& p = stripPlacement(strip);
            if (auto clip = activeMaterialClip())
                rows = static_cast<int>(scene.materials.at(clip->material).properties.size());
            else if (p.node.empty()) {
                const auto& take = *scene.sequence.takes.at(p.clip);
                rows = static_cast<int>(take.tracks.size() + take.propertyRowCount());
            }
        }
    }
    return rows;
}

int EditorSession::timelineBar(int width, int height) {
    return timelineVisible
               ? timelineStackHeight(height - timelineBottom(width, height), timelineRowCount(), trackScroll)
               : 0;
}

auto EditorSession::windowRows() -> std::pair<SettingControl, SettingControl> {
    if (windowPage == WindowPage::gizmos)
        return std::pair{SettingControl::scale, SettingControl::back};
    if (windowPage == WindowPage::grid)
        return std::pair{SettingControl::gridSnap, SettingControl::gridBack};
    return std::pair{SettingControl::snap, SettingControl::view};
}

bool EditorSession::physicsSelection() {
    return selected >= 0 && !scene.objects[selected].batches.empty() &&
           std::all_of(secondarySelection.begin(), secondarySelection.end(),
                       [&](auto entry) { return !scene.objects[entry.first].batches.empty(); });
}

void EditorSession::openPhysics() {
    if (selected < 0 || editingMesh() || editStrip >= 0 || interactive || scene.previewClip)
        throw std::runtime_error("Select meshes in Object mode");
    bodyEditor.emplace(makeBodyEditor(selectedNodes()));
    finishViewGesture();
    fingers = {};
    toolPress.reset();
    barInput.reset();
    controlPointer.cancel();
    panel.reset();
    timelinePanX.reset();
    rangeDrag.reset();
    keyDrag.reset();
    stripMouseFrame.reset();
    stripPreviewDelta = 0;
    playing = scrubbing = panning = orbiting = false;
    redraw = true;
}

void EditorSession::openGrid() {
    windowPage = WindowPage::grid;
    panel = Button::window;
    timelineVisible = true;
    status.clear();
    redraw = true;
}

void EditorSession::gridAction(SettingControl id) {
    switch (id) {
    case SettingControl::showGrid:
        grid.visible = !grid.visible;
        break;
    case SettingControl::preset:
        grid.preset = (grid.preset + 1) % std::size(EditorGrid::presets);
        grid.visible = true;
        break;
    case SettingControl::moveGrid:
        panel.reset();
        finishViewGesture();
        playing = scrubbing = orbiting = panning = false;
        fingers = {};
        gridMove.emplace(GridMove{grid});
        grid.visible = true;
        status = "Drag the grid on XZ | Release to apply, Esc to cancel";
        break;
    case SettingControl::positionGrid:
        panel.reset();
        startInlineEdit(EditTarget::gridCenter, {}, -1);
        if (inlineEdit)
            loadComponentValue("Grid center | World", {3, {grid.center[0], grid.center[1], grid.center[2]}});
        break;
    case SettingControl::resetGrid:
        grid.center = {};
        break;
    case SettingControl::vertexSnap:
        grid.vertices = !grid.vertices;
        break;
    case SettingControl::originSnap:
        grid.origins = !grid.origins;
        break;
    case SettingControl::gridSnap:
        grid.intersections = !grid.intersections;
        if (grid.intersections)
            grid.visible = true;
        break;
    case SettingControl::gridBack:
        windowPage = WindowPage::settings;
        break;
    default:
        return;
    }
    redraw = true;
}

bool EditorSession::controlsVisible() {
    return canNavigateViewport() && !keyDrag && !rangeDrag && overlayFonts.hasFont();
}

bool EditorSession::projectRunPanel() {
    return interactive && panel == Button::project && editorLayer() == EditorLayer::viewport;
}

bitgui::HudControl EditorSession::previewClose(int width, int height) {
    const int size = std::min({48, width, height});
    return bitgui::HudControl({width - size, height - size, size, size});
}

bitgui::HudControl EditorSession::previewPlay(int width, int height) {
    const int size = std::min({48, width, height});
    const int w = std::min(width - size, 96);
    return bitgui::HudControl({width - size - w, height - size, w, size});
}

auto EditorSession::panelCommands() -> const std::vector<PanelCommand>& {
    if (console.open)
        return consoleCommands;
    if (projectNotes)
        return notesCommands;
    if (navigator)
        return files ? workspaceCommands : nodeSearchCommands;
    return noCommands;
}

bitgui::CalloutRow EditorSession::commandBounds(int i, int count, int width, int height) {
    const int span = std::min(width, count * 90);
    const int left = (width - span) / 2;
    const int y = console.open      ? std::max(0, height - 42)
                  : projectNotes    ? std::max(0, projectNotes->bottom() - 42)
                  : timelineVisible ? viewportBar(width, height).occupiedHeight()
                                    : 0;
    return bitgui::CalloutRow{left + i * span / count, y, (i + 1) * span / count - i * span / count,
                              std::min(42, height - y)};
}

bool EditorSession::showTimelineActions() {
    return timelineVisible && controlsVisible() && !panel && !editingMesh() &&
           (editStrip >= 0 || stripSelection >= 0 || selectedCut.has_value());
}

bitgui::HudControl EditorSession::timelineActionControl(int width, int height) {
    return bitgui::HudControl(
        {4, timelineBottom(width, height) + timelineBar(width, height) + 2, std::min(width, 116), 36});
}

bitgui::HudControl EditorSession::widget(SettingControl control, int width, int height) {
    const auto bar = viewportBar(width, height);
    const auto [first, lastRow] = windowRows();
    const int rows = int(lastRow) - int(first) + 1;
    const int row =
        std::min(std::max(48, overlayFonts.active->font().ascent + overlayFonts.active->font().descent + 14),
                 std::max(1, (height - bar.occupiedHeight()) / rows));
    const int panelWidth = windowPage == WindowPage::grid ? 224 : 180;
    return bitgui::HudControl(bar.pullUpRow(Button::window, panelWidth, row, int(control) - int(first)));
}

bitgui::HudControl EditorSession::panelRow(int index, int width, int height) {
    const auto bar = viewportBar(width, height);
    // Size the fixed commands for the longest Object menu. Changing
    // selection must never move Add, Duplicate or their neighbours.
    constexpr int objectMenuRows = 17;
    const int rows = *panel == Button::object ? objectMenuRows : std::max(1, int(panelItems.size()));
    const int rowHeight = std::min(48, std::max(1, (height - bar.occupiedHeight() - 4) / rows));
    auto bounds = bar.pullUpRow(*panel, panelWidth, rowHeight, int(panelItems.size()) - 1 - index);
    if (index < panelGroupStart)
        bounds.y += 4;
    return bitgui::HudControl(bounds);
}

auto EditorSession::hitControl(int x, int y, int width, int height) -> std::optional<SettingControl> {
    if (timelineVisible && controlsVisible() && !panel) {
        if (editStrip >= 0 && localTimeBadge.contains(x, y))
            return SettingControl::localTime;
        if (editStrip < 0 && movieBadge.contains(x, y))
            return SettingControl::movieCamera;
        if (editStrip < 0 && selected >= 0 && animationBadge.contains(x, y))
            return SettingControl::animation;
    }
    if (showTimelineActions() && timelineActionControl(width, height).contains(x, y))
        return SettingControl::timelineActions;
    if (timelineVisible && controlsVisible() && canSizePrimitive() && dimensionsBadge.contains(x, y))
        return SettingControl::dimensions;
    if (!hidePhysics && timelineVisible && controlsVisible() && selected >= 0 && bodyBadgeNode == selected &&
        bodyBadge.contains(x, y))
        return SettingControl::physics;
    if (panel == Button::window && timelineVisible && controlsVisible()) {
        const auto [first, lastRow] = windowRows();
        for (int i = int(first); i <= int(lastRow); ++i) {
            auto id = static_cast<SettingControl>(i);
            if (widget(id, width, height).contains(x, y))
                return id;
        }
    }
    if (panel && panel != Button::window && timelineVisible && (controlsVisible() || projectRunPanel())) {
        for (int i = 0; i < int(panelItems.size()); ++i)
            if (panelRow(i, width, height).contains(x, y))
                return SettingControl(int(SettingControl::firstItem) + i);
    }
    return {};
}

std::optional<bitgui::TransformGizmo> EditorSession::selectionGizmo(int width, int height) {
    if (!timelineVisible || selected < 0 || (!controlsVisible() && !gizmoDrag) ||
        (editingMesh() && vertexOverlay.selection.empty()) || (!gizmoTypes[0] && !gizmoTypes[1] && !gizmoTypes[2]))
        return {};
    const auto camera = previewCamera(scene, frame, nav, float(width) / height);
    const auto world = scene.worldPoses(frame);
    auto eye =
        compose(camera.view,
                editingMesh() || secondarySelection.empty() ? world[selected] : selectionPivot(selectedNodes(), world));
    if (editingMesh()) {
        const auto center = meshSelectionCenter(scene.objects[selected], vertexOverlay.selection);
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                eye[12 + r] += eye[4 * c + r] * center[c];
    }
    const auto clip = compose(camera.projection, eye);
    float w = clip[15];
    if (!(w > 0) || std::abs(clip[14]) > w || std::abs(clip[12]) > w || std::abs(clip[13]) > w)
        return {};
    float nx = clip[12] / w, ny = clip[13] / w;
    bitgui::GizmoPoint pivot{(1 + nx) * width * .5f, (1 + ny) * height * .5f};
    std::array<bitgui::GizmoPoint, 3> axes{};
    for (int i = 0; i < 3; ++i) {
        int c = 4 * i;
        float norm = std::hypot(eye[c], eye[c + 1], eye[c + 2]) * std::abs(camera.projection[5]);
        if (norm > 0)
            axes[i] = {(clip[c] - nx * clip[c + 3]) * width / (height * norm), (clip[c + 1] - ny * clip[c + 3]) / norm};
    }
    auto enabled = gizmoTypes;
    if (editingMesh() || editingPoints())
        enabled[1] = false;
    if (editingPoints())
        enabled[2] = false;
    return bitgui::TransformGizmo(pivot, axes, enabled);
}

bool EditorSession::gizmoAvailable(int x, int y, int width, int height, int bottom) {
    return y >= bottom && !panel && controlsVisible() && !fingers.captured() && !toolPress &&
           !controlPointer.active() &&
           !(heldModifiers & (SDL_KMOD_SHIFT | SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) &&
           !hitControl(x, y, width, height);
}

std::pair<char, char> EditorSession::gizmoHover(int width, int height, int bottom) {
    auto pointer = tips.pointer();
    if (!pointer || !visibleGizmo || transformMode || orbiting || panning || scrubbing)
        return {};
    const auto [x, y] = *pointer;
    if (!gizmoAvailable(x, y, width, height, bottom))
        return {};
    if (auto hit = visibleGizmo->pick({float(x), float(y)}, bitgui::TransformGizmo::pointerRadius, float(bottom)))
        return {hit->mode, hit->axis};
    return {};
}

} // namespace toyfix
