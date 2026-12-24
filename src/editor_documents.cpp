#include "editor_session.hpp"

namespace toyfix {

bool EditorSession::openNavigator(bool workspace) {
    if (navigator)
        return true;
    if (!overlayFonts.hasFont()) {
        status = "No overlay font for the scene navigator";
        redraw = true;
        return false;
    }
    if (!workspace && !SDL_HasScreenKeyboardSupport() && !SDL_StartTextInput(window)) {
        report(SDL_GetError());
        redraw = true;
        return false;
    }
    if (workspace) {
#ifdef __ANDROID__
        if (isAndroidDocument(path)) {
            pickAndroidDocument(AndroidPicker::folder);
            return true;
        }
#endif
        redraw = true;
        if (!browseFolder(workspaceRoot, false))
            return false;
    } else {
        navigator.emplace();
        const auto remembered = std::find_if(scene.objects.begin(), scene.objects.end(),
                                             [&](const Object& object) { return object.name == lastNavigatorNode; });
        const int highlight = selected >= 0 || remembered == scene.objects.end()
                                  ? selected
                                  : static_cast<int>(remembered - scene.objects.begin());
        navigator->refresh(navigatorModel(scene), highlight);
    }
    objectKeys = visualKeys = false;
    viewKeys.clear();
    scrubbing = panning = orbiting = false;
    redraw = true;
    return true;
}

void EditorSession::closeNavigator() {
    if (!navigator)
        return;
    const int highlighted = navigator->current();
    if (!files && highlighted >= 0)
        lastNavigatorNode = scene.objects[highlighted].name;
    if (!files && !navigator->searchQuery().empty())
        lastSearchNode = highlighted;
    files.reset();
    fileSearch = false;
    SDL_StopTextInput(window);
    navigator.reset();
    redraw = true;
}

bool EditorSession::extendSelection() {
    return multiSelect || (heldModifiers & SDL_KMOD_SHIFT);
}

void EditorSession::chooseNode(bool keepOpen) {
    const int node = navigator->current();
    if (node < 0)
        return;
    const bool group = std::any_of(scene.objects.begin(), scene.objects.end(),
                                   [node](const Object& object) { return object.parent == node; });
    // Space keeps the tree open for another pick. Enter or a double tap
    // accepts the same selection and returns to the viewport.
    selectNode(node, group, keepOpen || extendSelection());
    if (!keepOpen)
        closeNavigator();
}

void EditorSession::rememberNodeSearch() {
    if (navigator->searchQuery().empty())
        return;
    lastNodeSearch = navigator->searchQuery();
    lastSearchNode = navigator->current();
}

void EditorSession::continueNodeSearch(int direction) {
    if (lastNodeSearch.empty())
        return;
    const int from = navigator && !navigator->searchQuery().empty() ? navigator->current() : lastSearchNode;
    if (!openNavigator())
        return;
    navigator->findNext(navigatorModel(scene), lastNodeSearch, from, direction);
    lastSearchNode = navigator->current();
    redraw = true;
}

void EditorSession::switchDocument(DocumentRequest request, bool warnBeforeDiscard) {
    if (choosingSceneSave)
        return;
    std::unique_ptr<EditorProject> candidate;
    // An unreadable project must never prompt the user to discard their work.
    if (!request.path.empty()) {
        candidate = prepareProject(request);
        if (!candidate)
            return;
    }
    closeNavigator();
    if (transformMenu) {
        recordHud = false;
        transformMenu.reset();
        redraw = true;
    }
    rangeDrag.reset();
    timelinePanX.reset();
    stopInlineEdit();
    if (transformMode)
        endTransform(false);
    app.captureWindow(window);
    if (warnBeforeDiscard && isDirty()) {
        const SDL_MessageBoxButtonData buttons[] = {{SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Save"},
                                                    {0, 2, "Discard"},
                                                    {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel"}};
        const SDL_MessageBoxData box{
            SDL_MESSAGEBOX_WARNING, window, "Unsaved scene", "Save changes before continuing?", 3, buttons,
            &dialogColors};
        int choice = 0;
        if (!SDL_ShowMessageBox(&box, &choice) || choice == 0)
            return;
        if (choice == 2) {
            finishSwitch(std::move(request), std::move(candidate));
            return;
        }
        if (untitled) {
            switchAfterSave = std::move(request);
            chooseSceneDestination();
            return;
        } else {
            try {
                save();
                if (request.path == path)
                    candidate.reset();
            } catch (const std::exception& error) {
                report(error.what());
                return;
            }
        }
    }
    finishSwitch(std::move(request), std::move(candidate));
}

void EditorSession::restartInteractive(bool remote) {
    const bool recording = run->recordingTake() || run->recordingRagdoll();
    if (!remote && (run->recordedTake() || (run->recordingRagdoll() && run->skinOverride()))) {
        const SDL_MessageBoxButtonData buttons[] = {
            {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, "Cancel"},
            {0, 1, "Restart"}};
        const SDL_MessageBoxData box{SDL_MESSAGEBOX_WARNING,
                                     window,
                                     "Restart Interactive run",
                                     "Discard the unbaked recording and restart?",
                                     2,
                                     buttons,
                                     &dialogColors};
        int choice = 0;
        const auto before = Clock::now();
        const bool confirmed = SDL_ShowMessageBox(&box, &choice) && choice == 1;
        if (!interactivePause) {
            const auto elapsed = Clock::now() - before;
            start += elapsed;
            runStart += elapsed;
            run->resumeClock(elapsed);
        }
        if (!confirmed)
            return;
    }
    if (transformMode)
        endTransform(false);
    // Give the replacement run the authored data while keeping the paused run recoverable.
    for (auto& entry : pausedPoses)
        scene.objects[entry.node].poses.swap(entry.authored);
    try {
        auto next = makeRun(0, recording);
        run = std::move(next);
    } catch (const std::exception& error) {
        for (auto& entry : pausedPoses)
            scene.objects[entry.node].poses.swap(entry.authored);
        if (remote)
            throw;
        report(error.what());
        return;
    }
#ifdef TOYFIX_WITH_SCHEME
    scheme.event("interactive-start", "restart");
#endif
    pausedPoses.clear();
    interactivePause.reset();
    frame = startFrame = 0;
    playing = editPlaying;
    start = runStart = Clock::now();
    lastRunFrame = -1;
    selected = editSelection;
    groupSelected = editGroup;
    secondarySelection = editSecondary;
    panning = orbiting = false;
    tapHint.clear();
    status = "Interactive run restarted";
    redraw = true;
}

void EditorSession::setCameraCut(int at, const std::string& name) {
    if (!name.empty() && std::none_of(scene.objects.begin(), scene.objects.end(),
                                      [&](const Object& node) { return node.name == name && node.isCamera(); }))
        throw std::runtime_error("Unknown camera: " + name);
    auto cuts = scene.cameraCuts;
    if (name.empty())
        cuts.erase(at);
    else
        cuts[at] = name;
    if (cuts == scene.cameraCuts)
        return;
    history.record(scene.objects, -1, {}, scene.cameraCuts);
    scene.cameraCuts.swap(cuts);
    status = name.empty() ? "Removed camera cut" : "Camera cut: " + name;
    redraw = true;
}

void EditorSession::cutToCurrentView() {
    if (scene.inspectionCameraNode() >= 0) {
        setCameraCut(frame, scene.inspectionCamera);
        return;
    }
    // Capture at movie aspect so viewport navigation after the cut cannot change the shot.
    auto camera = captureCamera("Viewport");
    if (auto cut = scene.cameraCuts.find(frame); cut != scene.cameraCuts.end()) {
        const auto& existing = scene.objects.at(scene.cameraNode(cut->second));
        if (existing.name.rfind("Viewport", 0) == 0 && existing.parent < 0 && !existing.tracking.active() &&
            existing.poses == camera.poses && existing.animation.empty() &&
            existing.cameraProjections == camera.cameraProjections &&
            scene.worldPoses(frame).at(scene.cameraNode(cut->second)) == camera.poses.front())
            return;
    }
    if (scene.objects.size() >= 0xffffff) {
        report("Scene node limit reached");
        return;
    }
    for (int suffix = 2; std::any_of(scene.objects.begin(), scene.objects.end(),
                                     [&](const Object& o) { return o.matchesSidecarName(camera.name); });
         ++suffix)
        camera.name = "Viewport_" + std::to_string(suffix);
    history.record(scene.objects, -1, {}, scene.cameraCuts);
    scene.cameraCuts[frame] = camera.name;
    status = "Camera cut: " + camera.name;
    scene.objects.push_back(std::move(camera));
}

void EditorSession::setMaterialShader(const std::string& name, const fs::path& shader) {
    auto found = scene.materials.find(name);
    if (found == scene.materials.end())
        throw std::runtime_error("Unknown material: " + name);
    if (found->second.shaderPath == shader)
        return;
    auto next = found->second.withShader(shader, shader.empty() ? nullptr : renderer.loadEffect(shader));
    auto checkProperties = [&](const MaterialKeys& keys) {
        for (const auto& [at, values] : keys)
            for (const auto& [property, value] : values)
                if (!next.properties.count(property) || next.propertyComponents(property) != value.components)
                    throw std::runtime_error("Shader lacks animated property " + property + " on " + name);
    };
    for (const auto& entry : scene.sequence.materialClips)
        if (entry.second.material == name)
            checkProperties(entry.second.keys);
    for (const auto& entry : scene.sequence.takes)
        if (auto it = entry.second->drivers.find(name); it != entry.second->drivers.end())
            checkProperties(it->second.values);
    history.record(scene.objects, -1, scene.materials);
    found->second = std::move(next);
    redraw = true;
}

void EditorSession::applyShaderToSelection(const fs::path& shader) {
    if (editingMesh())
        throw std::invalid_argument("Leave vertex edit mode to assign a shader");
    if (selected < 0 || groupSelected || scene.objects[selected].batches.empty())
        throw std::invalid_argument("Select a mesh to assign a shader");
    auto& object = scene.objects[selected];
    status.clear();
    if (!object.material.empty()) {
        setMaterialShader(object.material, shader);
        const auto uses = scene.materialUseCount(object.material);
        status = "Material: " + object.material + " | " + std::to_string(uses) + (uses == 1 ? " mesh" : " meshes");
    } else if (object.shaderPath != shader) {
        auto before = scene.objects;
        renderer.assign(object, shader);
        history.record(std::move(before));
    }
    redraw = true;
}

} // namespace toyfix
