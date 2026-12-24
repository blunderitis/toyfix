#include "editor_session.hpp"

namespace toyfix {

bool EditorSession::movieNeedsSave() {
    return untitled || history.dirty() || savedSettings.msaaSamples != app.msaaSamples ||
           savedSettings.postprocessShader != app.postprocessShader;
}

void EditorSession::chooseMovieDestination() {
    auto output = fs::absolute(path);
    output.replace_extension(".mp4");
#ifdef __ANDROID__
    pickAndroidDocument(AndroidPicker::video, output.filename());
#elif defined(__linux__)
    pickerResult = videoDialog;
    scenePicker.emplace(window, output.parent_path(), std::vector<std::string>{".mp4"}, output.filename());
#else
    static const SDL_DialogFileFilter filter[] = {{"MP4 video", "mp4"}};
    static int code = videoDialog;
    SDL_ShowSaveFileDialog(saveDialogResult, &code, window, filter, 1, output.u8string().c_str());
#endif
    choosingVideo = true;
    redraw = true;
}

void EditorSession::saveAndExport() {
    if (untitled) {
        chooseSceneDestination();
        exportAfterSave = choosingSceneSave;
    } else {
        save();
        chooseMovieDestination();
    }
}

void EditorSession::exportSavedMovie() {
    if (movieNeedsSave())
        openToolbarMenu("Save project before exporting", {{"Save and export...", [this] { saveAndExport(); }}});
    else
        chooseMovieDestination();
}

void EditorSession::prepareMovie() {
    if (scene.renderCameraName(frame).empty())
        openToolbarMenu("A movie camera is needed", {{"Use current viewport", [&] {
                                                          cutToCurrentView();
                                                          if (!scene.renderCameraName(frame).empty())
                                                              exportSavedMovie();
                                                      }}});
    else
        exportSavedMovie();
    redraw = true;
}

void EditorSession::requestVideoExport() {
    if (choosingVideo || choosingSceneSave)
        return;
    playing = false;
    if (videoExport.running()) {
        openToolbarMenu("An export is already running", {});
        return;
    }
    try {
        videoExport.check({scene.width, scene.height, scene.fps});
        openToolbarMenu("Checking video export...", {{"Cancel", nullptr}}, false);
        choiceMenu = ChoiceMenu::videoCheck;
    } catch (const std::exception& error) {
        report(error.what());
    }
}

void EditorSession::toggleNotes() {
    if (projectNotes) {
        projectNotes.reset();
        status.clear();
    } else {
        try {
            if (!overlayFonts.hasFont())
                throw std::runtime_error("Project notes require a HUD font");
            projectNotes.emplace(app.projectText.empty() ? "This project has no notes." : readNotes(app.projectText));
            if (run)
                run->clearRuleInput(frame);
        } catch (const std::exception& error) {
            report(error.what());
        }
    }
    redraw = true;
}

void EditorSession::setNotes(fs::path file) {
    if (!file.empty()) {
        file = fs::absolute(file).lexically_normal();
        if ((!untitled && !project.files.packed() && file.lexically_relative(path.parent_path()).empty()) ||
            file.u8string().find_first_of("\r\n") != std::string::npos)
            throw std::runtime_error("Choose a notes file that can be saved relative to the project");
        readNotes(file); // Keep the previous reference if the replacement cannot be read.
    }
    app.projectText = std::move(file);
    status =
        app.projectText.empty() ? "Notes reference cleared" : "Project notes: " + app.projectText.filename().u8string();
    redraw = true;
}

void EditorSession::openNotesMenu() {
    const auto& file = app.projectText;
    std::vector<MenuItem> items;
    if (!file.empty())
        items.emplace_back("Read notes (F4)", [this] { toggleNotes(); });
    items.emplace_back("Choose notes file...", [&] {
        chooseNotesFile(window, app.projectText.empty() || project.files.packed() ? path.parent_path()
                                                                                  : app.projectText.parent_path());
    });
    if (!file.empty())
        items.emplace_back("Clear reference", [&] { setNotes({}); });
    openToolbarMenu("Project notes | " + (file.empty() ? std::string("None") : file.filename().u8string()),
                    std::move(items));
}

void EditorSession::toggleConsole() {
    if (!projectScript)
        status = "The project console requires LANGUAGE yaml or scheme";
    else if (console.open) {
        console.open = false;
        SDL_StopTextInput(window);
    } else if (SDL_StartTextInput(window)) {
        console.open = true;
        if (run) {
            run->clearRuleInput(frame);
            run->release(frame);
        }
    } else
        report(SDL_GetError());
    redraw = true;
}

void EditorSession::consoleKey(SDL_Keycode key, SDL_Keymod modifiers) {
    console.key(key, modifiers, [&](const std::string& source) {
        auto reply = projectScript->submit(source, run.get(), frame);
        return bitgui::ConsoleReply{std::move(reply.text), reply.incomplete};
    });
}

void EditorSession::showMessages() {
    std::string text = "Recent messages";
    for (const auto& entry : messages)
        if (!hidePhysics || !entry.physics)
            text += "\n\n" + entry.text;
    if (text == "Recent messages")
        text += "\n\nNo messages for this project yet.";
    projectNotes.emplace(text);
    if (run)
        run->clearRuleInput(frame);
    redraw = true;
}

void EditorSession::showHelp() {
    constexpr char guideUrl[] = "https://toyfix.org/guide/";
    if (!SDL_OpenURL(guideUrl))
        status = std::string("Open the guide in your browser at ") + guideUrl;
    redraw = true;
}

void EditorSession::togglePanel(Button button) {
    if (panel == button) {
        panel.reset();
        return;
    }
    panelItems.clear();
    panelWidth = minPanelWidth;
    panelGroupStart = -1;
    panelChoice = 0;
    windowPage = WindowPage::settings;
    switch (button) {
    case Button::cameraLabel:
        playing = false;
        panelItems.emplace_back(scene.inspectionCameraNode() < 0 ? "Cut to viewport here"
                                                                 : "Cut to " + scene.inspectionCamera + " here",
                                [this] { cutToCurrentView(); });
        if (scene.cameraCuts.count(frame))
            panelItems.emplace_back("Clear cut here", [&] { setCameraCut(frame, {}); });
        break;
    case Button::project:
        if (!interactive) {
            panelItems = {
                {"New", [&] { switchDocument({{}, false, true}); }},
                {"Open", [&] { chooseFile(window, OpenFile::sceneOrFbx); }},
                {"Save As (ZIP)...", [&] { requestSave(true); }, "Save as one portable .toyfix file (Ctrl+Shift+S)"},
                {"Collect unpacked...", [this] { chooseCollectionFolder(); },
                 "Copy the scene and assets to a folder, keeping this project open"}};
#ifdef __ANDROID__
            panelItems.emplace_back("Open project folder", [] { pickAndroidDocument(AndroidPicker::folder); });
            if (pairing.available())
                panelItems.emplace_back(pairing.token.empty() ? "Connect to ChatGPT" : "Disconnect ChatGPT", [&] {
                    if (pairing.token.empty())
                        status = "Pairing code: " + pairing.connect(control.mailbox());
                    else {
                        pairing.disconnect();
                        status = "ChatGPT disconnected";
                    }
                });
#endif
            panelItems.emplace_back("Browse workspace", [&] { openNavigator(true); });
        }
        if (interactive)
            panelItems.emplace_back("Project notes", [this] { toggleNotes(); });
        else
            panelItems.emplace_back("Project notes...", [this] { openNotesMenu(); });
        panelItems.emplace_back("Recent messages", [this] { showMessages(); }, "Review warnings and tips (Shift+F1)");
        panelItems.emplace_back("Help", [this] { showHelp(); });
        if (projectScript)
            panelItems.emplace_back("Script console", [this] { toggleConsole(); });
        if (!interactive) {
            panelItems.emplace_back("Movie settings...", [&] {
                const auto fps = bitgui::formatHudNumber(float(scene.fps));
                openToolbarMenu(
                    "Movie settings",
                    {{"Resolution   " + std::to_string(scene.width) + " x " + std::to_string(scene.height) + " px",
                      [&] {
                          startInlineEdit(EditTarget::resolution, {}, -1);
                          if (inlineEdit)
                              loadComponentValue("Resolution (px)", {2, {float(scene.width), float(scene.height)}});
                      }},
                     {"Frame rate   " + fps + " fps", [&, fps] {
                          closeClip();
                          startInlineEdit(EditTarget::frameRate, fps, -1);
                          if (!inlineEdit)
                              return;
                          inlineEdit->property = "Frame rate (fps)";
                          inlineEdit->pad.emplace(float(scene.fps));
                          status = "Frames per second | Keys and cuts stay on their frames";
                      }}});
            });
            panelItems.emplace_back("Preview render", [this] { toggleRenderView(); });
            panelItems.emplace_back("Export video...", [this] { requestVideoExport(); });
        }
        break;
    case Button::object:
        if (editingMesh()) {
            const bool ready = !vertexOverlay.selection.empty();
            panelItems.emplace_back(
                "Set Origin",
                ready ? std::function<void()>([&] { vertexPivotCommand(vertexOverlay.selection, true); }) : nullptr,
                ready ? "Move the mesh origin to selected vertices (O, O or Ctrl+Shift+click a vertex)"
                      : "Select one or more vertices first");
        }
        if (!editingMesh()) {
            const auto space = bitgui::DisplaySpace::fromWindow(window);
            if (selected >= 0 && !viewportBar(space.width, space.height).contains(Button::keyPose))
                panelItems.emplace_back(poseClipOpen() ? "Set pose key" : "Clips...", [this] { keyFromBar(); });
        }
        if (editStrip < 0 && selected >= 0 && !groupSelected && secondarySelection.empty() &&
            !scene.objects[selected].batches.empty()) {
            panelItems.emplace_back("Mesh...", [&] {
                const bool smooth = scene.objects.at(selected).smoothShading.value_or(false);
                std::vector<MenuItem> items;
                if (canSizePrimitive())
                    items.emplace_back("Dimensions...", [this] { openDimensions(); });
                if (editingMesh()) {
                    items.emplace_back("Edit UV corners...", [this] { openUvCorners(); });
                    items.emplace_back("Select all vertices", [this] { selectAllVertices(); });
                    items.emplace_back("Clear vertex selection", [this] { clearVertices(); });
                    items.emplace_back("Previous vertex", [&] { stepVertex(false); });
                    items.emplace_back("Next vertex", [&] { stepVertex(true); });
                    if (vertexOverlay.cursor) {
                        const unsigned id = *vertexOverlay.cursor;
                        const auto action = vertexOverlay.selection.count(id) ? "Deselect vertex " : "Select vertex ";
                        items.emplace_back(action + std::to_string(id), [&, id] { toggleVertex(id); });
                    }
                } else
                    items.emplace_back(smooth ? "Smooth shading: On" : "Smooth shading: Off",
                                       [this] { toggleSmoothShading(); });
                openToolbarMenu("Mesh", std::move(items));
            });
            if (!editingMesh())
                panelItems.emplace_back("Material...", [this] { openMaterialMenu(); });
        }
        if (!editingMesh() && editStrip < 0 && selected >= 0 && !groupSelected && secondarySelection.empty() &&
            scene.objects[selected].light) {
            panelItems.emplace_back("Light...", [&] {
                if (selected < 0 || !scene.objects.at(selected).light)
                    throw std::runtime_error("Select a light to edit its properties");
                const auto& light = *scene.objects[selected].light;
                MaterialValue color{3};
                std::copy(light.color.begin(), light.color.end(), color.values.begin());
                const MaterialValue intensity{1, {light.intensity}};
                std::vector<MenuItem> items;
                auto property = [&](const std::string& label, MaterialValue value) {
                    items.emplace_back(label + "   " + formatMaterialValue(value), [&, label, value] {
                        startInlineEdit(EditTarget::lightValue, {}, -1);
                        if (!inlineEdit)
                            return;
                        inlineEdit->nodeName = scene.objects.at(selected).name;
                        loadComponentValue(label, value);
                    });
                };
                property("Color", color);
                property("Intensity", intensity);
                openToolbarMenu("Light", std::move(items));
            });
        }
        if (selected >= 0 && !editingMesh() && editStrip < 0 && !scene.previewClip && !previewSkin) {
            const auto& child = scene.objects.at(selected);
            if (secondarySelection.size() <= 1)
                panelItems.emplace_back("When -> Do...", [this] { whenMenu(); });
            panelItems.emplace_back("Behavior...", [&, name = child.name] {
                if (selected < 0 || scene.objects.at(selected).name != name)
                    return;
                projectNotes.emplace(behavior(selected, !hidePhysics));
                redraw = true;
            });
            if (child.parent >= 0 && secondarySelection.empty()) {
                const auto parentName = scene.objects.at(child.parent).name;
                panelItems.emplace_back(
                    "Parent > " + parentName,
                    [&, childName = child.name, parentName] {
                        if (selected < 0 || scene.objects.at(selected).name != childName)
                            return;
                        const int parent = scene.objects[selected].parent;
                        if (parent >= 0 && scene.objects.at(parent).name == parentName)
                            selectNode(parent, false, false);
                    },
                    "Select the parent object");
                if (!isSplinePoint(scene, selected))
                    panelItems.emplace_back(
                        "Clear parent", [&] { clearParent(selected); }, "Keep the current world pose (Alt+P)");
            }
        }
        if (!editingMesh() && editStrip < 0 && selected >= 0 && secondarySelection.size() <= 1) {
            const bool pair = !secondarySelection.empty();
            const int owner = pair ? secondarySelection.front().first : selected;
            const auto& node = scene.objects[owner];
            for (bool follow : {false, true}) {
                int target = pair ? selected : (follow ? node.tracking.follow : node.tracking.lookAt);
                if (target < 0)
                    continue;
                auto label = pair ? node.name + (follow ? " follows " : " looks at ")
                                  : std::string(follow ? "Clear Follow Position: " : "Clear Look At: ");
                panelItems.emplace_back(label + scene.objects[target].name, [&, owner, follow, pair, target] {
                    setTracking(owner, follow, pair ? target : -1);
                });
            }
        }
        if (movieSelection())
            panelItems.emplace_back(
                "Transform...", [this] { openNodeTransform(); },
                secondarySelection.empty() ? "Absolute position, rotation, scale and size (O, X)"
                                           : "Move, rotate and scale about the selection center (O, X)");
        if (meshSelection())
            panelItems.emplace_back(
                "Apply Transform...", [this] { openApplyTransform(); },
                "Bake local transforms into each mesh and keep it in place (Ctrl+A)");
        panelGroupStart = int(panelItems.size());
        panelItems.emplace_back("Scene navigator", [&] { openNavigator(); }, "Find an object (Ctrl+F)");
        if (!editingMesh()) {
            auto command = [&](std::string text, bool enabled, std::function<void()> action, std::string hint,
                               std::string reason) {
                panelItems.emplace_back(std::move(text), enabled ? std::move(action) : nullptr,
                                        enabled ? std::move(hint) : std::move(reason));
            };
            command(
                "Rename", singleObject(), [&] { startInlineEdit(EditTarget::name, scene.objects[selected].name); },
                "Rename the active object (F2)", "Select one object to rename");
            command(
                "Repeat duplicate", singleMovieMesh() && duplicateOffset.has_value(), [this] { repeatDuplicate(); },
                "Copy with the last displacement (Shift+R)",
                duplicateOffset ? "Select one mesh on the movie timeline" : "Duplicate and move a mesh first");
            command(
                "Duplicate", singleMovieMesh(), [&] { duplicate(std::nullopt, true); },
                "Copy this mesh and move it (Shift+D)", "Select one mesh on the movie timeline");
            command(
                "Add child...", singleObject(), [&] { openAddMenu(true); }, "Create under the active object (Shift+A)",
                "Select one object to use as parent");
            panelItems.emplace_back("Add object...", [&] { openAddMenu(false); }, "Create at the scene root (A)");
        }
        panelChoice = int(panelItems.size()) - 1;
        break;
    case Button::physics:
        panelItems.emplace_back("World settings...", [&] {
            const auto spec = interactionSpec();
            const bool generated = std::any_of(scene.objects.begin(), scene.objects.end(),
                                               [](const Object& node) { return node.skin && node.skin->autoRagdoll; });
            const auto engine = spec.effectiveEngine(physicsOverride, generated);
            const auto speed = static_cast<float>(spec.physicsSpeed);
            const char* engineLabel =
                spec.physics.empty() && !generated ? "None (no bodies)" : physicsEngineName(engine);
            openToolbarMenu(std::string("World settings | Engine: ") + engineLabel,
                            {{"Simulation speed   " + bitgui::formatHudNumber(speed) + "x", [&, speed] {
                                  startInlineEdit(EditTarget::worldSpeed, bitgui::formatHudNumber(speed), -1);
                                  if (!inlineEdit)
                                      return;
                                  inlineEdit->property = "Simulation speed";
                                  inlineEdit->pad.emplace(speed);
                                  report("Enter a speed greater than 0 and at most 1");
                              }}});
        });
        if (selected < 0)
            break;
        if (physicsSelection())
            panelItems.emplace_back(
                "Body settings", [this] { openPhysics(); }, "Edit physics for the selected meshes (O, B)");
        panelItems.emplace_back("Release cue", [this] { releaseMenu(); });
        if (scene.objects[selected].skin && secondarySelection.empty())
            panelItems.emplace_back("Auto Ragdoll", [this] { ragdollMenu(); });
        break;
    case Button::recording:
        panelItems = {{"Recording set", [this] { openRecordHud(); }},
                      {"Record Interactive take", [&] { enterInteractive(true); }}};
        break;
    default:
        break;
    }
    if ((button == Button::object || button == Button::cameraLabel) && overlayFonts.active)
        for (const auto& item : panelItems)
            panelWidth = std::max(panelWidth, bitgui::measureBdfLine(overlayFonts.active->font(), item.label) + 24);
    panel = button;
}

void EditorSession::activatePanelItem(int index, int width, int height) {
    const auto& item = panelItems.at(index);
    const auto& action = item.action;
    if (!action) {
        status = item.hint;
        redraw = true;
        return;
    }
    const auto source = panelRow(index, width, height).bounds();
    panel.reset();
    runMenuAction(source, action);
}

void EditorSession::zoomExtents(Viewport view, int bottomInset) {
    finishViewGesture();
    status = navigate([&](Navigation& n) {
        return frameSceneExtents(scene, frame, n, view.width, view.height, bottomInset);
    })
                 ? ""
                 : "No geometry to frame";
    redraw = true;
}

void EditorSession::toolbarCommand(Button button, Viewport view, int bottomInset) {
    switch (button) {
    case Button::window:
    case Button::project:
    case Button::object:
    case Button::cameraLabel:
    case Button::physics:
    case Button::recording:
        togglePanel(button);
        break;
    case Button::multiSelect:
        multiSelect = !multiSelect;
        if (multiSelect)
            barInput.select(true);
        break;
    case Button::zoomExtents:
        zoomExtents(view, bottomInset);
        break;
    case Button::save:
        requestSave(false);
        break;
    case Button::vertexEdit:
        toggleVertexMode();
        break;
    case Button::deleteObject:
        deleteSelected();
        break;
    case Button::move:
        barTransform(SDLK_M);
        break;
    case Button::rotate:
        barTransform(SDLK_R);
        break;
    case Button::scale:
        barTransform(SDLK_S);
        break;
    case Button::undo:
        stepHistory(false);
        break;
    case Button::redo:
        stepHistory(true);
        break;
    case Button::axisX:
    case Button::axisY:
    case Button::axisZ:
        rotationAxis = button == Button::axisX ? 'x' : button == Button::axisY ? 'y' : 'z';
        transformPrompt();
        break;
    case Button::left:
    case Button::right:
        navigator->branch(activeTree(), button == Button::right);
        break;
    case Button::up:
    case Button::down:
        if (navigator)
            navigator->move(button == Button::up ? -1 : 1);
        else if (transformMenu)
            transformMenu->key(button == Button::up ? SDLK_UP : SDLK_DOWN, SDL_KMOD_NONE);
        break;
    case Button::accept:
        if (navigator)
            chooseNode(false);
        else if (transformMenu)
            confirmObjectChoice();
        else
            confirmTransform(true);
        break;
    case Button::cancel:
        if (navigator)
            closeNavigator();
        else if (recordHud)
            finishRecordHud(false);
        else if (transformMenu) {
            transformMenu.reset();
            placingClip = false;
            pressedClipRow.reset();
            clipPress.reset();
            clipDrop.reset();
            status.clear();
        } else
            endTransform(false);
        break;
    case Button::previousCamera:
        cycleCamera(false);
        break;
    case Button::nextCamera:
        cycleCamera(true);
        break;
    case Button::keyPose:
        keyFromBar();
        break;
    case Button::bake:
        openBake();
        break;
    case Button::pause:
    case Button::resume:
        pauseRun();
        break;
    case Button::step:
        stepRun();
        break;
    case Button::restart:
        restartInteractive();
        break;
    case Button::keep:
        keepRecording();
        break;
    case Button::discard:
        exitInteractive();
        break;
    default:
        break;
    }
    redraw = true;
}

} // namespace toyfix
