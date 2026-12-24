#include "editor_session.hpp"

namespace toyfix {

EditorSession::EditorSession(SDL_Window* window, EditorProject& project, ProjectRecovery& recovery, fs::path path,
                             bool untitled, const AppControl& control, std::unique_ptr<EditorProject>& replacement,
                             std::optional<PhysicsEngine> physicsOverride, VideoExport& videoExport,
                             const CommandLine& options, OverlayFonts& overlayFonts, fs::path& workspaceRoot)
    : window(window), project(project), recovery(recovery), path(std::move(path)), untitled(untitled), control(control),
      replacement(replacement), physicsOverride(physicsOverride), videoExport(videoExport), options(options),
      overlayFonts(overlayFonts), workspaceRoot(workspaceRoot) {
    app.msaaSamples = renderer.msaa.select(app.msaaSamples);
    savedSettings.msaaSamples = app.msaaSamples;
    if (recovery.recovered() && status.empty())
        status = "Recovered copy | Save to choose a project file";
    remember(status);
    barInput.focusDoubleTap = true;
}

std::string EditorSession::sampleLabel(int count) {
    return count ? std::to_string(count) + "x" : std::string("Off");
}

bitgui::TreeModel EditorSession::activeTree() {
    return files ? files->model() : navigatorModel(scene);
}

void EditorSession::inspectCamera(std::string name) {
    scene.inspectionCamera = std::move(name);
    if (!scene.inspectionCamera.empty())
        lastInspectionCamera = scene.inspectionCamera;
}

void EditorSession::cycleCamera(bool next) {
    std::vector<std::string> cameras{""};
    for (const auto& node : scene.objects)
        if (node.isCamera())
            cameras.push_back(node.name);
    int index = scene.inspectionCameraNode();
    auto current = index < 0 ? std::string{} : scene.objects[index].name;
    size_t at = std::find(cameras.begin(), cameras.end(), current) - cameras.begin();
    inspectCamera(cameras[(at + (next ? 1 : cameras.size() - 1)) % cameras.size()]);
    viewKeys.clear();
    redraw = true;
}

void EditorSession::toggleInspectionCamera() {
    if (!scene.inspectionCamera.empty()) {
        inspectCamera({});
        return;
    }
    if (scene.cameraNode(lastInspectionCamera) >= 0) {
        inspectCamera(lastInspectionCamera);
        return;
    }
    const auto first =
        std::find_if(scene.objects.begin(), scene.objects.end(), [](const Object& node) { return node.isCamera(); });
    inspectCamera(first == scene.objects.end() ? std::string{} : first->name);
}

void EditorSession::remember(std::string text, bool physics) {
    constexpr size_t recentLimit = 12;
    if (text.empty())
        return;
    auto found = std::find_if(messages.begin(), messages.end(),
                              [&](const Message& entry) { return entry.text == text && entry.physics == physics; });
    if (found != messages.end())
        messages.erase(found);
    messages.insert(messages.begin(), {std::move(text), physics});
    if (messages.size() > recentLimit)
        messages.pop_back();
}

void EditorSession::report(std::string message) {
    status = std::move(message);
    remember(status);
    redraw = true;
}

void EditorSession::clearKeyEditTarget() {
    if (selectedMaterialKey || selectedCut)
        redraw = true;
    selectedCut.reset();
    editSelectedKey = {};
    selectedMaterialKey.reset();
}

void EditorSession::resetTrackSelection() {
    secondarySelection.clear();
    selectedKeys.clear();
    keyDrag.reset();
    clearKeyEditTarget();
    scene.previewKey.reset();
    poseMode = false;
    trackScroll = 0;
}

void EditorSession::updateRecovery(DraftTiming timing) {
    // Never capture provisional drags, a test drop or a simulated pose.
    if (interactive || transformDragging || pendingDuplicate || keyDrag || rangeDrag || gridMove || drop ||
        pathPreview || gizmoDrag)
        return;
    if (!isDirty()) {
        recovery.clear();
        return;
    }
    auto error = recovery.update(scene, workingScene, untitled ? fs::path("Untitled.toyfix") : path.filename(),
                                 history.currentRevision(), editorState(),
                                 recordSetLoaded && scene.recordSet != savedRecordSet, timing);
    if (!error.empty())
        report(std::move(error));
}

void EditorSession::enterInteractive(bool recording, bool remote) {
    closeClip();
    objectKeys = visualKeys = false;
    viewKeys.clear();
    status.clear();
    redraw = true;
    if (recording) {
        loadRecordSet();
        if (candidates.resolve(scene.recordSet).empty()) {
            if (remote)
                throw std::runtime_error("No eligible recording targets");
            openRecordHud();
            return;
        }
    }
    updateRecovery(DraftTiming::beforeRun);
    run = makeRun(0, recording);
    scene.previewKey.reset();
    poseMode = false;
    selectedKeys.clear();
    runStart = Clock::now();
    lastRunFrame = -1;
    editFrame = frame;
    editPlaying = playing;
    frame = startFrame = 0;
    start = runStart;
    editNavigation = nav;
    editSelection = selected;
    editGroup = groupSelected;
    editSecondary = secondarySelection;
    interactive = true;
    keyboardPress = false;
#ifdef TOYFIX_WITH_SCHEME
    scheme.event("interactive-start", "enter");
#endif
    scrubbing = panning = orbiting = false;
    SDL_SetCursor(SDL_GetDefaultCursor());
}

void EditorSession::pressRunNode(size_t node, bool propagate) {
    tapHint.clear();
    try {
        const auto result = run->press(node, frame, playing);
        if (result == InteractiveRun::PressResult::ragdoll)
            playing = false;
        if (!hidePhysics && result == InteractiveRun::PressResult::zeroPush) {
            status.clear();
            tapHint = scene.objects[node].name + " | Push is zero. Set X, Y or Z in Physics > Push.";
            remember(tapHint, true);
        }
    } catch (const std::exception& error) {
        if (propagate)
            throw;
        report(error.what());
    }
    redraw = true;
}

void EditorSession::updateFrame() {
    if (barInput.takeFocus(SDL_GetTicksNS()) && canNavigateViewport() && timelineVisible)
        focusSelection();
    applyFingerMotion(fingers.flushPair(SDL_GetTicks()));
    if (!running)
        return;
#ifdef TOYFIX_WITH_SCHEME
    scheme.advance();
    if (auto text = scheme.status(); text != schemeStatus) {
        schemeStatus = std::move(text);
        redraw = true;
    }
#endif
    if (auto result = videoExport.poll()) {
        if (!result->checkOnly)
            report(std::move(result->message));
        // Never reopen the picker after cancellation or a project switch.
        else if (transformMenu && choiceMenu == ChoiceMenu::videoCheck) {
            transformMenu.reset();
            toolbarMenuItems.clear();
            try {
                if (result->message.empty())
                    prepareMovie();
                else
                    report(std::move(result->message));
            } catch (const std::exception& error) {
                report(error.what());
            }
        }
    }
    expireWheelGesture();
    updateRecovery(DraftTiming::periodic);
    if (pathPreview || drop)
        redraw = true;
    const int runFrame = advancePreview();
    updateCursor();
    if (SDL_GetTicks() < resizeSettlesAt) {
        if (resizePaint && space.pixelWidth > 0 && space.pixelHeight > 0 &&
            !(SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED)) {
            resizeFrame.draw(space.pixelWidth, space.pixelHeight);
            must(SDL_GL_SwapWindow(window));
        }
        return;
    }
    if (!redraw && visibleGizmo && hoveredGizmo != gizmoHover(width, height, bar))
        redraw = true;
    if (!redraw && !tips.due())
        return;
    present(runFrame);
    redraw = std::exchange(repaintAfterSwap, false);
}

DocumentRequest EditorSession::runLoop(bool startInteractive) {
#ifdef TOYFIX_WITH_SCHEME
    if (startInteractive)
        scheme.advance();
#endif
    if (startInteractive)
        enterInteractive(false);
    BackgroundCheckpoint checkpoint([&] {
        if (running)
            updateRecovery(DraftTiming::suspend);
    });
    updateProjectTitle();
    while (running) {
        if (!scene.inspectionCamera.empty() && scene.inspectionCameraNode() < 0)
            scene.inspectionCamera.clear();
        try {
            control.publish([this] { return state(); });
        } catch (const std::exception& error) {
            // A bad snapshot must not prevent the next repair or undo command.
            report(error.what());
        }
        control.poll([this](const std::string& name, const std::string& argument) { return command(name, argument); });
        if (!running)
            break;
        try {
            waitForInput();
            updateFrame();
        } catch (const std::exception& error) {
            frameError(error);
        }
    }
    if (interactivePause)
        restorePausedPoses(false);
    if (!interrupted)
        recovery.clear();
    return nextScene;
}

} // namespace toyfix
