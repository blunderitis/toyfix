#include "editor_session.hpp"

namespace toyfix {

void EditorSession::stepHistory(bool redo, bool propagate) {
    if (pendingDuplicate) {
        endTransform(false);
        return;
    }
    closeClip();
    stripSelection = -1;
    if (transformMode)
        endTransform(false);
    auto name = selected < 0 ? std::string{} : scene.objects[selected].name;
    std::vector<std::pair<std::string, bool>> secondaryNames;
    for (const auto& [node, group] : secondarySelection)
        secondaryNames.emplace_back(scene.objects[node].name, group);
    const bool wasPoseEditing = poseMode;
    finishViewGesture();
    panning = orbiting = false;
    bool restored;
    try {
        restored = history.step(scene, nav, name, redo);
    } catch (const std::exception& error) {
        if (propagate)
            throw;
        report(error.what());
        return;
    }
    if (restored) {
        bodyBadgeNode = -1;
        resetTrackSelection();
        const auto it = std::find_if(scene.objects.begin(), scene.objects.end(),
                                     [&](const Object& node) { return node.name == name; });
        selected = name.empty() || it == scene.objects.end() ? -1 : static_cast<int>(it - scene.objects.begin());
        if (selected < 0) {
            groupSelected = false;
            leaveMeshEdit();
        } else {
            poseMode = wasPoseEditing;
            for (const auto& entry : secondaryNames) {
                const auto node = std::find_if(scene.objects.begin(), scene.objects.end(),
                                               [&](const Object& object) { return object.name == entry.first; });
                if (node != scene.objects.end() && node != it)
                    secondarySelection.emplace_back(static_cast<int>(node - scene.objects.begin()), entry.second);
            }
        }
        if (nav.focus && !nav.focus->node.empty() &&
            std::none_of(scene.objects.begin(), scene.objects.end(),
                         [&](const Object& node) { return node.name == nav.focus->node; }))
            nav.focus->node.clear();
        status = redo ? "Redid edit" : "Undid edit";
    } else {
        status = redo ? "Nothing to redo" : "Nothing to undo";
    }
    redraw = true;
}

bool EditorSession::usesAxisSteps() {
    return rotationAxis && (transformMode == 'm' || transformMode == 'r');
}

void EditorSession::confirmTransform(bool pointer) {
    if (transformDragging || (rotationAngle.empty() && (pointer || pendingDuplicate || usesAxisSteps()))) {
        endTransform(true);
        return;
    }
    std::istringstream input(rotationAngle);
    input.imbue(std::locale::classic());
    float amount;
    if (!(input >> amount) || !input.eof() || !std::isfinite(amount)) {
        status = "Enter a numeric transform value";
        return;
    }
    try {
        applyKeyboardTransform(amount);
        endTransform(true);
    } catch (const std::exception& error) {
        report(error.what());
    }
}

void EditorSession::transformPrompt() {
    const char* label = transformMode == 'r'   ? "Rotate by (deg)"
                        : transformMode == 'm' ? "Move by (units)"
                                               : "Scale by (factor)";
    status = std::string(label) + (rotationAxis ? std::string(" ") + rotationAxis : "") + ": " + rotationAngle +
             "_ | X/Y/Z axis";
    if (usesAxisSteps()) {
        status += transformMode == 'r' ? ", Left/Right turn, Up/Down double/halve "
                                       : ", Left/Right move, Up/Down double/halve ";
        status += bitgui::formatHudNumber(transformSteps[transformMode == 'r' ? 1 : 0]);
    } else
        status += ", Up/Down step";
    status += ", Enter apply, or left-drag";
    redraw = true;
}

fs::path EditorSession::projectName() {
    if (recovery.recovered())
        return fs::u8path(path.stem().u8string() + " recovered.toyfix");
    return untitled ? fs::path("Untitled.toyfix") : path.filename();
}

void EditorSession::chooseSceneDestination() {
    if (choosingSceneSave)
        return;
    const auto suggested = untitled ? fs::current_path() / projectName() : path;
#ifdef __ANDROID__
    pickAndroidDocument(AndroidPicker::save, suggested.filename());
#elif defined(__linux__)
    pickerResult = saveAsDialog;
    scenePicker.emplace(window, suggested.parent_path(), std::vector<std::string>{".toyfix"}, suggested.filename());
#else
    static int saveCode = saveAsDialog;
    static const SDL_DialogFileFilter filter[] = {{"ToyFix scene", "toyfix"}};
    SDL_ShowSaveFileDialog(saveDialogResult, &saveCode, window, filter, 1, suggested.u8string().c_str());
#endif
    choosingSceneSave = true;
}

std::unique_ptr<EditorProject> EditorSession::prepareProject(const DocumentRequest& request) {
    try {
        return std::make_unique<EditorProject>(request);
    } catch (const std::exception& e) {
        remember(std::string("Open project | ") + e.what());
        showErrorBox(window, "Open project", e.what());
        redraw = true;
        return {};
    }
}

void EditorSession::finishSwitch(DocumentRequest request, std::unique_ptr<EditorProject> candidate) {
    if (request.chooseTemplate) {
        choiceMenu = ChoiceMenu::newScene;
        placingClip = recordHud = false;
        transformMenu.emplace("New scene",
                              std::vector<bitgui::NumericHudMenu::Row>{{"Empty scene"}, {"Stool"}, {"Zombie"}},
                              "Up/Down choose   Enter open   Esc cancel");
        redraw = true;
    } else {
        if (!request.path.empty() && !candidate) {
            candidate = prepareProject(request);
            if (!candidate)
                return;
        }
        replacement = std::move(candidate);
        nextScene = std::move(request);
        running = false;
    }
}

void EditorSession::updateProjectTitle() {
    SDL_SetWindowTitle(window, ("Toyfix|" + projectName().stem().u8string()).c_str());
}

void EditorSession::save(fs::path destination) {
    if (untitled && destination.empty())
        throw std::runtime_error("Choose a project filename with Ctrl+S");
    // Save preserves the open format. Save As always makes a portable archive.
    const bool saveAs = !destination.empty();
    if (untitled && fs::exists(destination) && fs::equivalent(path, destination))
        throw std::runtime_error("Choose a filename outside the source template");
    if (!saveAs)
        destination = path;
    app.captureWindow(window);
    if (!saveAs && !isDirty()) {
        workspaceRoot = fs::absolute(path).parent_path();
        return;
    }
    // The worker may still be reading the current archive's working files.
    recovery.wait();
    scene.editor = editorState();
    const auto tracksToSave = scene.animationTracks();
    const auto materialTracksToSave = scene.materialTracks();
    const bool animationChanged = savedMaterialClips != scene.sequence.materialClips || savedClips != scene.clips ||
                                  tracksToSave != savedTracks || materialTracksToSave != savedMaterialTracks;
    const bool recordingChanged = recordSetLoaded && scene.recordSet != savedRecordSet;
    if (saveAs || project.files.packed()) {
        const auto moved = project.files.savePacked(scene, destination, recordingChanged);
        if (!moved.paths.empty()) {
            renderer.relocateTextures(moved.paths);
            history.relocateAssets(moved);
        }
    } else
        saveSceneBundle(scene, destination, tracksToSave, animationChanged, recordingChanged);
    if (saveAs) {
        path = std::move(destination);
        scheme = SchemePreview(workingScene, scene.language == ProjectLanguage::legacy);
        untitled = false;
        updateProjectTitle();
    }
    workspaceRoot = fs::absolute(path).parent_path();
    savedRecordSet = scene.recordSet;
    savedClips = scene.clips;
    savedMaterialClips = scene.sequence.materialClips;
    savedTracks = tracksToSave;
    savedMaterialTracks = materialTracksToSave;
    savedEditor = scene.editor;
    history.markSaved();
    savedSettings = app;
    recovery.clear();
    status = "Saved " + path.filename().u8string();
    redraw = true;
}

fs::path EditorSession::collect(const fs::path& directory) {
    Scene snapshot = scene;
    snapshot.editor = editorState();
    snapshot.settings.captureWindow(window);
    const auto output = collectProject(std::move(snapshot), workingScene, fs::absolute(directory).lexically_normal(),
                                       projectName(), recordSetLoaded && scene.recordSet != savedRecordSet);
    status = "Collected " + output.parent_path().filename().u8string() + "/" + output.filename().u8string();
    redraw = true;
    return output;
}

void EditorSession::chooseCollectionFolder() {
#ifdef __ANDROID__
    pickAndroidDocument(AndroidPicker::collect);
#elif defined(__linux__)
    pickerResult = collectDialog;
    scenePicker.emplace(window, workspaceRoot, std::vector<std::string>{});
#else
    static int code = collectDialog;
    SDL_ShowOpenFolderDialog(dialogResult, &code, window, workspaceRoot.u8string().c_str(), false);
#endif
}

void EditorSession::requestSave(bool saveAs) {
    if (untitled || saveAs) {
        chooseSceneDestination();
        return;
    }
    try {
        save();
    } catch (const std::exception& error) {
        report(error.what());
    }
}

void EditorSession::setSamples(int count) {
    app.msaaSamples = renderer.msaa.select(count);
    status = "MSAA " + sampleLabel(app.msaaSamples);
    redraw = true;
}

void EditorSession::stopInlineEdit() {
    if (!inlineEdit)
        return;
    SDL_StopTextInput(window);
    inlineEdit.reset();
    status.clear();
    redraw = true;
}

} // namespace toyfix
