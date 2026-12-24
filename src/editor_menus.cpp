#include "editor_session.hpp"

namespace toyfix {

void EditorSession::assign(const fs::path& path) {
    try {
        applyShaderToSelection(path);
    } catch (const std::invalid_argument& error) {
        report(error.what());
    } catch (const std::exception& error) {
        remember(std::string("Shader | ") + error.what());
        status = "Shader error";
        redraw = true;
        showErrorBox(window, "ToyFix shader", error.what());
    }
}

int EditorSession::advancePreview() {
    if (interactivePause)
        return std::max(0, lastRunFrame);
    if (run) {
        try {
            if (run->tick(scene, frame, playing))
                redraw = true;
        } catch (...) {
            // Keep the run available for inspection or restart without
            // retrying a failed rule on every frame.
            pauseCurrentRun();
            throw;
        }
    }
    const auto simulatedFrame = run ? run->animationFrame() : std::nullopt;
    if (simulatedFrame) {
        const int target = static_cast<int>(*simulatedFrame);
        redraw |= target != frame;
        frame = target;
        if (frame == last)
            playing = false;
    } else if (playing) {
        const double elapsed = std::chrono::duration<double>(Clock::now() - start).count();
        const double next = std::min<double>(last + 1, startFrame + elapsed * scene.fps);
        if (next >= last + 1)
            playing = false;
        const int target = std::min(last, static_cast<int>(next));
        redraw = redraw || target != frame || !playing;
        frame = target;
    }
    const int runFrame =
        run && run->animated()
            ? static_cast<int>(std::min(std::chrono::duration<double>(Clock::now() - runStart).count() * scene.fps,
                                        static_cast<double>(std::numeric_limits<int>::max() - 1)))
            : 0;
    if (run && run->animated() && runFrame != lastRunFrame)
        redraw = true;
    return runFrame;
}

int EditorSession::pointRoot() {
    return selected >= 0 && isSplinePoint(scene, selected) ? scene.objects[selected].parent : -1;
}

bool EditorSession::editingPoints() {
    return editMode == EditMode::splinePoints && pointRoot() >= 0;
}

void EditorSession::openToolbarMenu(std::string title, std::vector<MenuItem> items, bool withClose) {
    if (withClose)
        items.emplace_back("Close", nullptr);
    std::vector<bitgui::NumericHudMenu::Row> rows;
    for (const auto& item : items)
        rows.emplace_back(item.first);
    toolbarMenuItems = std::move(items);
    choiceMenu = ChoiceMenu::toolbar;
    placingClip = recordHud = false;
    transformMenu.emplace(title, std::move(rows), "Up/Down choose   Enter select   Esc close");
    redraw = true;
}

void EditorSession::inspectSource(int row) {
    const auto strip = strips.at(row);
    const int local = std::clamp(frame, strip.first, strip.last) - strip.first;
    openStrip(row);
    if (strip.source == StripSource::placed) {
        seek(local);
        // Scroll the selected actor into view even on a large recorded set.
        if (selected >= 0 && scene.sequence.takes.count(strip.name)) {
            const auto& tracks = scene.sequence.takes.at(strip.name)->tracks;
            const auto actor = tracks.find(scene.objects[selected].bindingName());
            if (actor != tracks.end())
                trackScroll = int(std::distance(tracks.begin(), actor));
        }
    }
}

void EditorSession::inspectAnimation() {
    if (editStrip >= 0 || editingMesh())
        return;
    refreshTracks();
    const auto rows = activeAnimationRows(scene, strips, selected, frame);
    if (rows.empty()) {
        status = "No animation drives this object at the playhead";
        redraw = true;
    } else if (rows.size() == 1)
        inspectSource(rows.front());
    else {
        playing = false;
        std::vector<MenuItem> choices;
        for (int row : rows)
            choices.emplace_back(animationLabel(scene, strips[row]), [&, row] { inspectSource(row); });
        openToolbarMenu("Driving " + scene.objects[selected].name, std::move(choices));
    }
}

void EditorSession::warnAboutTake(const ClipPlacement& source, int node) {
    playing = false;
    const auto name = source.clip;
    const int local = std::min(frame - source.start, scene.clipDuration(source));
    std::vector<MenuItem> choices;
    if (!scene.previewClip)
        choices.emplace_back("Inspect take", [&, name, local] {
            openSource({name, {}, 0});
            seek(local);
        });
    choices.emplace_back("Preview base pose", [&, node] {
        scene.previewBaseNode = node;
        redraw = true;
    });
    if (scene.previewClip)
        choices.emplace_back("Return to movie", [this] { closeClip(); });
    openToolbarMenu(name + " controls " + scene.objects[node].name, std::move(choices));
}

void EditorSession::beginEditorTransform(SDL_Keycode key) {
    if (!interactive && !editingMesh() && selected >= 0) {
        const auto nodes = selectedNodes();
        for (int node : nodes) {
            auto* take = scene.controllingTake(scene.objects[node], frame, char(key));
            if (!take && nodes.size() > 1 && key != SDLK_M)
                take = scene.controllingTake(scene.objects[node], frame, 'm');
            if (take) {
                warnAboutTake(*take, node);
                return;
            }
        }
        if (nodes.size() > 1) {
            playing = false;
            try {
                selectionTransform.emplace(scene, nodes, frame);
            } catch (const std::exception& error) {
                report(error.what());
                return;
            }
        }
    }
    if (editingPoints() && key != SDLK_M) {
        status = "Use Move to reposition a spline point";
    } else if (editingMesh() && (vertexOverlay.selection.empty() || key == SDLK_R)) {
        status = key == SDLK_R ? "Vertex edit supports move and scale" : "Select vertices first";
    } else if (selected >= 0) {
        if (poseMode && !editingMesh())
            seek(frame);
        transformMode = static_cast<char>(key);
        rotationNode = scene.objects[selected].name;
        rotationAngle.clear();
        transformPrompt();
    } else {
        status = "Select a node first";
    }
    redraw = true;
}

bool EditorSession::singleObject() {
    return selected >= 0 && secondarySelection.empty() && !editingMesh() && !editingPoints();
}

bool EditorSession::singleMovieMesh() {
    return singleObject() && !groupSelected && editStrip < 0 && !scene.previewClip && !previewSkin &&
           !scene.objects[selected].batches.empty();
}

void EditorSession::alignView(const Matrix& orientation) {
    auto before = nav;
    scene.inspectionCamera.clear();
    if (frameSelection(nav, false)) {
        nav.focus->framed = true;
        nav.viewOrientation = orientation;
        nav.yaw = nav.pitch = nav.x = nav.y = 0;
        history.recordView(std::move(before), nav);
        status.clear();
    } else
        status = "No geometry to frame";
    redraw = true;
}

void EditorSession::resetViewport() {
    scene.inspectionCamera.clear();
    auto before = std::exchange(nav, Navigation{});
    if (!(before == nav))
        history.recordView(std::move(before), nav);
    status.clear();
    redraw = true;
}

void EditorSession::openSteps() {
    static constexpr const char* labels[]{"Translation", "Rotation (degrees)", "Scaling"};
    std::vector<MenuItem> items;
    for (int i = 0; i < 3; ++i) {
        items.emplace_back(std::string(labels[i]) + "   " + bitgui::formatHudNumber(transformSteps[i]), [&, i] {
            startInlineEdit(EditTarget::transformStep, {}, -1, i);
            if (inlineEdit) {
                inlineEdit->property = labels[i];
                inlineEdit->pad.emplace(transformSteps[i]);
                status = "Enter a positive transform step";
            }
        });
    }
    playing = false;
    openToolbarMenu("Transform steps", std::move(items));
}

void EditorSession::setEffect(const fs::path& shader) {
    renderer.setPostprocess(shader); // Compile before replacing the project's working reference.
    app.postprocessShader = shader;
    livePostprocess = !shader.empty();
    status = livePostprocess ? "Postprocessing: " + shader.filename().u8string() : "Postprocessing cleared";
    redraw = true;
}

void EditorSession::toggleEffect() {
    if (app.postprocessShader.empty()) {
        if (interactive)
            status = "Choose a postprocessing shader in the editor first";
        else
            chooseFile(window, OpenFile::postprocess);
        return;
    }
    if (!livePostprocess)
        renderer.setPostprocess(app.postprocessShader);
    livePostprocess = !livePostprocess;
    status = livePostprocess ? "Live postprocessing on" : "Live postprocessing off";
    redraw = true;
}

void EditorSession::openEffect() {
    std::vector<MenuItem> items;
    const auto& file = app.postprocessShader;
    if (!file.empty())
        items.emplace_back(livePostprocess ? "Turn live preview off" : "Turn live preview on",
                           [this] { toggleEffect(); });
    items.emplace_back("Choose shader...", [&] { chooseFile(window, OpenFile::postprocess); });
    if (!file.empty())
        items.emplace_back("Clear shader", [&] { setEffect({}); });
    openToolbarMenu("Postprocessing | " + (file.empty() ? std::string("None") : file.filename().u8string()),
                    std::move(items));
}

void EditorSession::openViewMenu() {
    panel.reset();
    std::vector<MenuItem> items;
    for (const auto& direction : directions)
        items.emplace_back(direction.label, [&, orientation = direction.orientation] { alignView(orientation); });
    items.emplace_back("Reset view", [this] { resetViewport(); });
    items.emplace_back("Transform steps...", [this] { openSteps(); });
    items.emplace_back("Next HUD font (" + overlayFonts.currentName() + ")", [&] { status = overlayFonts.cycle(); });
    items.emplace_back("Postprocessing...", [this] { openEffect(); });
    openToolbarMenu("View", std::move(items));
}

void EditorSession::openTimelineActions() {
    std::vector<MenuItem> items;
    std::string title = "Timeline";
    playing = false;
    auto move = [&](int at, bool local, std::function<bool(int)> apply) {
        items.emplace_back(local ? "Move to clip frame..." : "Move to movie frame...",
                           [&, at, local, apply] { startTimelineMove(at, local, apply); });
    };
    if (editStrip < 0 && stripSelection >= 0) {
        const int row = stripSelection;
        const auto strip = strips.at(row);
        title = strip.label();
        items.emplace_back("Open clip", [&, row] { openStrip(row); });
        move(strip.first, false, [&, row, strip](int to) { return moveStrip(row, to - strip.first); });
        if (strip.source == StripSource::placed || strip.source == StripSource::skin)
            items.emplace_back("Remove placement", [this] { removeSelectedPlacement(); });
    } else if (selectedCut && scene.cameraCuts.count(*selectedCut)) {
        const int at = *selectedCut;
        title = "Cut to " + scene.cameraCuts.at(at);
        move(at, false, [&, at](int to) {
            if (scene.cameraCuts.count(to))
                throw std::runtime_error("A camera cut already exists there");
            moveCameraCut(at, to);
            selectCameraCut(to);
            return true;
        });
        items.emplace_back("Remove camera cut", [&, at] {
            setCameraCut(at, {});
            clearKeyEditTarget();
        });
    } else if (editStrip >= 0) {
        title = strips.at(editStrip).label();
        if (auto clip = activeMaterialClip()) {
            const auto prop = activeProperty();
            title += " / " + prop;
            const bool keyed = clip->keys.count(frame) && clip->keys.at(frame).count(prop);
            if (!prop.empty())
                items.emplace_back(keyed ? "Edit value..." : "Add property key...",
                                   [&, keyed] { editClipProperty(!keyed); });
            if (keyed) {
                move(frame, true, [&, from = frame](int to) {
                    retimeProperty(from, to);
                    return true;
                });
                items.emplace_back("Remove property key", [this] { removePropertyKey(); });
            }
        } else if (scene.previewClip && !scene.previewClip->node.empty()) {
            const int key = localPoseKeyIndex();
            items.emplace_back(key >= 0 ? "Update pose key" : "Add pose key", [this] { setKey(); });
            if (key > 0) {
                move(frame, true, [&, key](int to) { return retimeClipKey(key, to); });
                items.emplace_back("Remove pose key", [&, key] { removeClipPoseKey(key); });
            }
        } else if (auto selection = materialKeyForEdit()) {
            const auto key = *selection;
            for (const auto& entry : materialKeysForEdit(key.material).at(key.frame)) {
                const auto& property = entry.first;
                items.emplace_back("Edit " + property + "...",
                                   [&, key, property] { editMaterialValue(key, property); });
            }
            move(key.frame, false, [&, key](int to) {
                if (scene.materials.at(key.material).keys.count(to))
                    throw std::runtime_error("Material key already exists there");
                moveMaterialKey(key.material, key.frame, to);
                selectMaterialKey(key.material, to, key.row);
                return true;
            });
            items.emplace_back("Remove material key", [&, key] {
                history.record(scene.objects, -1, scene.materials);
                scene.materials.at(key.material).removeKey(key.frame, {});
                clearKeyEditTarget();
                closeClip();
            });
        } else if (strips.at(editStrip).source == StripSource::pose && !selectedKeys.empty()) {
            const int from = selectedKeys.count({selected, frame}) ? frame : selectedKeys.begin()->second;
            move(from, false, [&, from](int to) {
                if (!canMovePoseKeys(scene, selectedKeys, to - from, last))
                    throw std::runtime_error("Keys collide or exceed the timeline");
                movePoseKeys(to - from);
                clearKeyEditTarget();
                return true;
            });
            items.emplace_back("Cycle interpolation", [&] { changeSelectedKeys(false); });
            items.emplace_back("Remove selected pose keys", [&] {
                changeSelectedKeys(true);
                clearKeyEditTarget();
                closeClip();
            });
        }
        items.emplace_back("Return to movie", [this] { closeClip(); });
    }
    if (!items.empty())
        openToolbarMenu(title, std::move(items));
}

void EditorSession::openMaterialProperties() {
    if (selected < 0 || !scene.materials.count(scene.objects[selected].material)) {
        status = "Select a mesh with a material";
        return;
    }
    const auto& material = scene.materials.at(scene.objects[selected].material);
    std::vector<bitgui::NumericHudMenu::Row> rows;
    for (const auto& entry : material.properties)
        if (!material.imageSlot(entry.first))
            rows.emplace_back(entry.first);
    if (rows.empty()) {
        status = "This material has no numeric properties";
        return;
    }
    transformMenu.emplace(scene.objects[selected].material, std::move(rows),
                          "Up/Down choose   Enter edit   Esc cancel");
    choiceMenu = ChoiceMenu::baseProperty;
    placingClip = false;
}

void EditorSession::setSmoothShading(int index, bool smooth) {
    auto changed = scene.objects.at(index);
    if (changed.batches.empty())
        throw std::runtime_error("Select a mesh for smoothing");
    if (changed.smoothShading == smooth)
        return;
    changed.smoothShading = smooth;
    renderer.prepareMesh(changed);
    history.record(scene.objects);
    scene.objects[index] = std::move(changed);
    status = smooth ? "Smooth shading" : "Flat shading";
    redraw = true;
}

void EditorSession::toggleSmoothShading() {
    if (selected < 0 || groupSelected) {
        status = "Select a mesh for smoothing";
        return;
    }
    try {
        setSmoothShading(selected, !scene.objects[selected].smoothShading.value_or(false));
    } catch (const std::exception& error) {
        report(error.what());
    }
}

} // namespace toyfix
