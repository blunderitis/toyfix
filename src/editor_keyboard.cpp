#include "editor_session.hpp"

namespace toyfix {

void EditorSession::keyboardInput(SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_TEXT_INPUT:
        if (navigator && event.text.text && (files ? fileSearch : std::string_view(event.text.text) != " ")) {
            navigator->append(activeTree(), event.text.text);
            if (!files)
                rememberNodeSearch();
            redraw = true;
        } else if (inlineEdit &&
                   (inlineEdit->target == EditTarget::name || inlineEdit->target == EditTarget::clipName) &&
                   event.text.text) {
            const std::string_view input(event.text.text);
            if (input.find_first_of("\r\n\t") == std::string_view::npos) {
                inlineEdit->text.insert(inlineEdit->caret, input);
                inlineEdit->caret += input.size();
                redraw = true;
            }
        }
        break;
    case SDL_EVENT_KEY_UP:
        if (keyboardPress && event.key.key == SDLK_RETURN) {
            keyboardPress = false;
            if (run)
                run->release(frame);
            redraw = true;
            break;
        }
        if (run && run->ruleKey(event.key.key, false, frame))
            redraw = true;
        break;
    case SDL_EVENT_KEY_DOWN: {
        if (!event.key.repeat)
            finishViewGesture();
        const auto key = event.key.key;
        if (projectNotes) {
            if (!event.key.repeat && (key == SDLK_F4 || key == SDLK_ESCAPE)) {
                toggleNotes();
            } else if (projectNotes->key(key))
                redraw = true;
            break;
        }
        if (key == SDLK_F4 && !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_SHIFT | SDL_KMOD_GUI))) {
            if (!event.key.repeat && !navigator && !transformMenu && !inlineEdit && !transformMode &&
                !SDL_GetMouseState(nullptr, nullptr)) {
                toggleNotes();
            }
            break;
        }
        const bool findNode =
            key == SDLK_F && (event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) && !(event.key.mod & SDL_KMOD_ALT);
        const bool repeatFind = key == SDLK_F3 && !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI));
        const int findDirection = event.key.mod & SDL_KMOD_SHIFT ? -1 : 1;
        if (navigator) {
            if (files && findNode) {
                fileSearch = SDL_StartTextInput(window);
                redraw = true;
                break;
            }
            if (files && !fileSearch && key == SDLK_W && !event.key.repeat) {
                chooseWorkspaceItem(true);
                break;
            }
            if (repeatFind && files) {
                navigator->findNext(activeTree(), navigator->searchQuery(), navigator->current(), findDirection);
                redraw = true;
                break;
            }
            if (repeatFind) {
                continueNodeSearch(findDirection);
                break;
            }
            switch (key) {
            case SDLK_ESCAPE:
                if (files && fileSearch) {
                    fileSearch = false;
                    SDL_StopTextInput(window);
                } else
                    closeNavigator();
                break;
            case SDLK_BACKSPACE:
                if (!files || fileSearch) {
                    navigator->backspace(activeTree());
                    if (!files)
                        rememberNodeSearch();
                    break;
                }
                [[fallthrough]];
            case SDLK_LEFT:
                if (files) {
                    const auto folder = files->folder();
                    if (folder != folder.root_path())
                        browseFolder(folder.parent_path(), folder == workspaceRoot);
                } else
                    navigator->branch(activeTree(), false);
                break;
            case SDLK_UP:
                navigator->move(-1);
                break;
            case SDLK_DOWN:
                navigator->move(1);
                break;
            case SDLK_RIGHT:
                if (files) {
                    const int i = navigator->current();
                    if (i >= 0 && files->at(i).directory && !event.key.repeat)
                        chooseWorkspaceItem(false);
                } else
                    navigator->branch(activeTree(), true);
                break;
            case SDLK_SPACE:
            case SDLK_RETURN:
            case SDLK_KP_ENTER: {
                if (files) {
                    if (key != SDLK_SPACE && !event.key.repeat)
                        chooseWorkspaceItem(false);
                    break;
                }
                if (!event.key.repeat)
                    chooseNode(key == SDLK_SPACE);
                break;
            }
            }
            redraw = true;
            break;
        }
        if (keyDrag || rangeDrag || timelinePanX) {
            if (key == SDLK_ESCAPE) {
                keyDrag.reset();
                rangeDrag.reset();
                timelinePanX.reset();
                status.clear();
                redraw = true;
            }
            break;
        }
        if (recordHud && transformMenu) {
            try {
                if (key == SDLK_ESCAPE)
                    finishRecordHud(false);
                else if (!event.key.repeat && (key == SDLK_RETURN || key == SDLK_KP_ENTER))
                    finishRecordHud(transformMenu->choice() != "Cancel");
                else if (!event.key.repeat && key == SDLK_SPACE)
                    toggleRecordRow();
                else
                    transformMenu->key(key, event.key.mod);
            } catch (const std::exception& error) {
                report(error.what());
            }
            redraw = true;
            break;
        }
        if (transformMenu) {
            if (key == SDLK_ESCAPE) {
                if (!event.key.repeat) {
                    transformMenu.reset();
                    placingClip = false;
                    pressedClipRow.reset();
                    clipPress.reset();
                    clipDrop.reset();
                    status.clear();
                }
            } else if (transformMenu->choosing() && (key == SDLK_RETURN || key == SDLK_KP_ENTER)) {
                if (!event.key.repeat) {
                    if (placingClip)
                        chooseClip(event.key.mod & SDL_KMOD_SHIFT, frame);
                    else
                        confirmObjectChoice();
                }
            } else {
                transformMenu->key(key, event.key.mod);
            }
            redraw = true;
            break;
        }
        if (key == SDLK_K && (event.key.mod & SDL_KMOD_SHIFT) &&
            !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) && showTimelineActions()) {
            if (!event.key.repeat)
                openTimelineActions();
            break;
        }
        if (!interactive && !renderView && !inlineEdit && !transformMode && !navigator && !editingMesh()) {
            if (editStrip < 0 && stripSelection >= 0 && (key == SDLK_RETURN || key == SDLK_KP_ENTER)) {
                if (!event.key.repeat)
                    openStrip(stripSelection);
                break;
            }
            if (key == SDLK_ESCAPE && editStrip >= 0) {
                closeClip();
                status.clear();
                break;
            }
            const bool retiming = (key == SDLK_LEFT || key == SDLK_RIGHT) && (event.key.mod & SDL_KMOD_SHIFT);
            if (auto clip = activeMaterialClip(); clip &&
                                                  !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) &&
                                                  (retiming || key == SDLK_UP || key == SDLK_DOWN || key == SDLK_K ||
                                                   key == SDLK_E || key == SDLK_DELETE)) {
                try {
                    if (key == SDLK_UP || key == SDLK_DOWN) {
                        const int count = static_cast<int>(scene.materials.at(clip->material).properties.size());
                        propertyRow = std::clamp(propertyRow + (key == SDLK_DOWN ? 1 : -1), 0, std::max(0, count - 1));
                        const int visible = std::max(1, TrackRows::capacity(bar - base));
                        trackScroll = std::clamp(trackScroll, propertyRow - visible + 1, propertyRow);
                    } else if (key == SDLK_K || key == SDLK_E) {
                        if (!event.key.repeat)
                            editClipProperty(key == SDLK_K);
                    } else if (key == SDLK_DELETE) {
                        removePropertyKey();
                    } else if (retiming)
                        retimeProperty(frame, frame + (key == SDLK_LEFT ? -1 : 1));
                } catch (const std::exception& error) {
                    report(error.what());
                }
                redraw = true;
                break;
            }
            if (editStrip >= 0 && strips[editStrip].source == StripSource::placed &&
                (key == SDLK_LEFT || key == SDLK_RIGHT) && (event.key.mod & SDL_KMOD_SHIFT)) {
                const auto& placement = stripPlacement(strips[editStrip]);
                if (!placement.node.empty()) {
                    const auto& keys = scene.clips.at(placement.clip).keys;
                    for (size_t i = 1; i < keys.size(); ++i)
                        if (frame ==
                            placement.start + static_cast<int>(std::lround(keys[i].frame * scene.fps / 1000))) {
                            retimeClipKey(static_cast<int>(i), frame + (key == SDLK_LEFT ? -1 : 1));
                            break;
                        }
                }
                break;
            }
            if (editStrip < 0 && bar > base + timelineHeight && !strips.empty() &&
                (key == SDLK_UP || key == SDLK_DOWN) &&
                !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_SHIFT | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
                stripSelection =
                    std::clamp(stripSelection + (key == SDLK_DOWN ? 1 : -1), 0, static_cast<int>(strips.size()) - 1);
                const int visibleRows = std::max(1, TrackRows::capacity(bar - base));
                trackScroll = std::clamp(trackScroll, stripSelection - visibleRows + 1, stripSelection);
                status = strips[stripSelection].name;
                redraw = true;
                break;
            }
            if (editStrip < 0 && stripSelection >= 0 && (key == SDLK_LEFT || key == SDLK_RIGHT) &&
                (event.key.mod & SDL_KMOD_SHIFT)) {
                moveStrip(stripSelection, key == SDLK_LEFT ? -1 : 1);
                break;
            }
        }
        if (inlineEdit && inlineEdit->pad) {
            numericPadAction(inlineEdit->pad->key(key));
            break;
        }
        if (inlineEdit && inlineEdit->picker) {
            pickerAction(inlineEdit->picker->key(key));
            redraw = true;
            break;
        }
        if (inlineEdit && inlineEdit->fields) {
            if (event.key.repeat && (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_ESCAPE))
                break;
            if ((key == SDLK_UP || key == SDLK_DOWN) && inlineEdit->target == EditTarget::materialValue) {
                if (!event.key.repeat)
                    cycleMaterialProperty(key == SDLK_DOWN);
            } else if (key == SDLK_C && inlineEdit->offersColorPicker() &&
                       !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
                openColorPicker();
            } else
                componentAction(inlineEdit->fields->key(key, event.key.mod));
            break;
        }
        if (inlineEdit) {
            auto& text = inlineEdit->text;
            auto& caret = inlineEdit->caret;
            if (inlineEdit->target != EditTarget::name && inlineEdit->target != EditTarget::clipName) {
                char digit = keyDigit(key);
                if (key == SDLK_MINUS || key == SDLK_KP_MINUS)
                    digit = '-';
                if (digit && !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
                    if (std::exchange(inlineEdit->replaceOnInput, false)) {
                        text.clear();
                        caret = 0;
                    }
                    text.insert(caret++, 1, digit);
                    redraw = true;
                    break;
                }
            }
            if (key == SDLK_ESCAPE) {
                const bool baking =
                    inlineEdit->target == EditTarget::bakeStart || inlineEdit->target == EditTarget::bakeEnd;
                stopInlineEdit();
                if (baking)
                    showBakeMenu();
            } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                if (!event.key.repeat) {
                    if (inlineEdit->target == EditTarget::clipName) {
                        confirmClipName();
                    } else if (inlineEdit->target == EditTarget::name)
                        confirmNameEdit();
                    else
                        confirmFrameEdit();
                }
            } else {
                if (bitgui::editTextKey(text, caret, key))
                    inlineEdit->replaceOnInput = false;
                redraw = true;
            }
            break;
        }
        if (key == SDLK_E && !objectKeys && !transformMode && !interactive &&
            !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
            if (auto selection = materialKeyForEdit()) {
                if (!event.key.repeat)
                    editMaterialValue(*selection);
                break;
            }
        }
        if (editSelectedKey && (key == SDLK_LSHIFT || key == SDLK_RSHIFT))
            break;
        if (editSelectedKey && !editingMesh()) {
            if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                if (!event.key.repeat) {
                    auto edit = std::move(editSelectedKey);
                    clearKeyEditTarget();
                    edit();
                }
                break;
            }
            clearKeyEditTarget();
        }
        if (key == SDLK_F1) {
            if (!event.key.repeat) {
                if (event.key.mod & SDL_KMOD_SHIFT)
                    showMessages();
                else
                    showHelp();
            }
            break;
        }
        const auto shortcutMods = event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI | SDL_KMOD_SHIFT);
        if (!transformMode && key == SDLK_F9 && !shortcutMods) {
            if (!event.key.repeat) {
                visualKeys = true;
                objectKeys = false;
                viewKeys.clear();
                status = "Viewport settings | V view, F font, S grid & snap, A antialiasing, G gizmos, L control "
                         "labels, H handedness, B physics controls, P postprocessing";
                redraw = true;
            }
            break;
        }
        if (visualKeys) {
            if (event.key.repeat)
                break;
            visualKeys = false;
            status.clear();
            redraw = true;
            if (key == SDLK_V && !shortcutMods && !interactive && !renderView) {
                openViewMenu();
                break;
            }
            if (key == SDLK_B && !shortcutMods) {
                togglePreference(hidePhysics, physicsHiddenFile);
                break;
            }
            if (key == SDLK_H && !shortcutMods) {
                togglePreference(leftHanded, handednessFile);
                break;
            }
            if (key == SDLK_L && !shortcutMods) {
                showControlLabels = !showControlLabels;
                break;
            }
            if (key == SDLK_G && !shortcutMods) {
                timelineVisible = true;
                windowPage = WindowPage::gizmos;
                panel = Button::window;
                status = "Gizmos | M move, R rotate, S scale";
                break;
            }
            if (key == SDLK_F && !shortcutMods) {
                status = overlayFonts.cycle();
                break;
            }
            if (key == SDLK_A && !shortcutMods) {
                if (!overlayFonts.hasFont()) {
                    status = "No HUD font available";
                    break;
                }
                std::vector<bitgui::NumericHudMenu::Row> rows;
                for (int count : renderer.msaa.supported())
                    rows.emplace_back(sampleLabel(count));
                transformMenu.emplace("MSAA", std::move(rows), "Up/Down choose   Enter apply   Esc cancel");
                transformMenu->highlight(sampleLabel(app.msaaSamples));
                choiceMenu = ChoiceMenu::msaa;
                placingClip = recordHud = false;
                break;
            }
            if (key == SDLK_S && !shortcutMods) {
                if (!interactive && !renderView)
                    openGrid();
                break;
            }
            if (key == SDLK_P && !shortcutMods) {
                try {
                    toggleEffect();
                } catch (const std::exception& error) {
                    report(error.what());
                }
                break;
            }
            if (key == SDLK_ESCAPE)
                break;
        }
        const bool shiftOnly = (shortcutMods & SDL_KMOD_SHIFT) && !(shortcutMods & ~SDL_KMOD_SHIFT);
        if (!transformMode && !(shortcutMods & ~SDL_KMOD_SHIFT)) {
            const auto symbol = SDL_GetKeyFromScancode(event.key.scancode, event.key.mod, false);
            if (symbol == SDLK_LESS || symbol == SDLK_GREATER) {
                if (!event.key.repeat) {
                    cycleCamera(symbol == SDLK_GREATER);
                }
                break;
            }
            if (key == SDLK_V && !shortcutMods && !event.key.repeat) {
                toggleInspectionCamera();
                redraw = true;
                if (renderView || interactive)
                    break;
            }
        }
        if (!transformMode && key == SDLK_T && (event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI))) {
            if (!event.key.repeat) {
                toggleControls();
                updateInputGeometry();
            }
            break;
        }
        if (interactive && run && !event.key.repeat && !shortcutMods && key == SDLK_F7) {
            restartInteractive();
            break;
        }
        if (!hidePhysics && interactive && run && !event.key.repeat && !shortcutMods && key == SDLK_F8) {
            stepRun();
            break;
        }
        if (interactive && !event.key.repeat && key == SDLK_P && !shortcutMods) {
            pauseRun();
            break;
        }
        if (interactive && !(interactivePause && transformMode)) {
            const bool confirmRecording =
                !shortcutMods && (key == SDLK_RETURN || key == SDLK_KP_ENTER) && run && run->recordingCount;
            if (!confirmRecording && !interactivePause && !shortcutMods && run &&
                run->ruleKey(key, true, frame, event.key.repeat)) {
                redraw = true;
                break;
            }
            if (!hidePhysics && interactivePause && !event.key.repeat && !shortcutMods &&
                (key == SDLK_M || key == SDLK_R || key == SDLK_S)) {
                if (selected >= 0 && run->canRepose(static_cast<size_t>(selected))) {
                    transformMode = static_cast<char>(key);
                    rotationNode = scene.objects[selected].name;
                    rotationAngle.clear();
                    transformPrompt();
                } else
                    status = "Select a dynamic box first";
                redraw = true;
                break;
            }
            if (!event.key.repeat && key == SDLK_ESCAPE) {
                exitInteractive();
            } else if (key == SDLK_PAGEUP || key == SDLK_PAGEDOWN) {
                pageZoom(key, event.key.mod, event.key.repeat);
            } else if (!event.key.repeat && key == SDLK_SPACE && !interactivePause && (!run || !run->skinOverride())) {
                togglePlayback();
            } else if (!event.key.repeat && confirmRecording)
                keepRecording();
            else if (!event.key.repeat && key == SDLK_RETURN && !shortcutMods && !interactivePause && run &&
                     selected >= 0) {
                keyboardPress = true;
                pressRunNode(size_t(selected));
            }
            break;
        }
        if (!transformMode && !renderView && (findNode || repeatFind)) {
            if (!event.key.repeat) {
                if (repeatFind)
                    continueNodeSearch(findDirection);
                else
                    openNavigator();
            }
            break;
        }
        if (!transformMode && key == SDLK_F12) {
            if (!event.key.repeat && !shortcutMods) {
                toggleRenderView();
            } else if (!event.key.repeat && (shortcutMods & SDL_KMOD_SHIFT) && !(shortcutMods & ~SDL_KMOD_SHIFT))
                requestVideoExport();
            break;
        }
        if (renderView) {
            if (event.key.repeat && (key == SDLK_SPACE || key == SDLK_ESCAPE))
                break;
            switch (key) {
            case SDLK_ESCAPE:
                toggleRenderView();
                break;
            case SDLK_SPACE:
                togglePlayback();
                break;
            case SDLK_LEFT:
                seek(frame - 1);
                break;
            case SDLK_RIGHT:
                seek(frame + 1);
                break;
            case SDLK_HOME:
                seek(0);
                break;
            case SDLK_END:
                seek(last);
                break;
            }
            break;
        }
        if (!transformMode && !editingMesh() && !editingPoints() &&
            ((shiftOnly && (key == SDLK_D || key == SDLK_R)) ||
             (key == SDLK_P && (shortcutMods & SDL_KMOD_ALT) && !(shortcutMods & ~SDL_KMOD_ALT)))) {
            if (event.key.repeat)
                break;
            try {
                if (key == SDLK_D)
                    duplicate(std::nullopt);
                else if (key == SDLK_R)
                    repeatDuplicate();
                else if (!singleObject() || editStrip >= 0 || scene.previewClip || previewSkin)
                    throw std::runtime_error("Select one child on the movie timeline");
                else
                    clearParent(selected);
            } catch (const std::exception& e) {
                report(e.what());
            }
            redraw = true;
            break;
        }
        if (!transformMode && key == SDLK_F2) {
            if (event.key.repeat)
                break;
            objectKeys = visualKeys = false;
            viewKeys.clear();
            if (selected < 0) {
                status = "Select a node to rename";
            } else {
                startInlineEdit(EditTarget::name, scene.objects[selected].name);
            }
            redraw = true;
            break;
        }
        if (!hidePhysics && !transformMode && !renderView && key == SDLK_F6 && !shortcutMods && !event.key.repeat) {
            try {
                openRecordHud();
            } catch (const std::exception& error) {
                report(error.what());
            }
            redraw = true;
            break;
        }
        if (!transformMode && key == SDLK_F5 && (!shortcutMods || (shiftOnly && !hidePhysics))) {
            if (!event.key.repeat) {
                try {
                    enterInteractive(shiftOnly);
                } catch (const std::exception& error) {
                    report(error.what());
                }
            }
            break;
        }
        if (!transformMode && newSceneShortcut(event.key)) {
            if (!event.key.repeat)
                switchDocument({{}, false, true});
            break;
        }
        if (!transformMode && !(shortcutMods & SDL_KMOD_ALT) && key == SDLK_O &&
            (event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI))) {
            if (!event.key.repeat) {
                objectKeys = visualKeys = false;
                viewKeys.clear();
                if (shortcutMods & SDL_KMOD_SHIFT)
                    openNavigator(true);
                else
                    chooseFile(window, OpenFile::sceneOrFbx);
            }
            break;
        }
        if (key == SDLK_APPLICATION && !shortcutMods && !transformMode && !event.key.repeat) {
            timelineVisible = true;
            togglePanel(Button::project);
            redraw = true;
            break;
        }
        if (objectKeys) {
            if (event.key.repeat)
                break;
            objectKeys = false;
            status.clear();
            redraw = true;
            if (key == SDLK_ESCAPE)
                break;
            if (editingMesh() && key == SDLK_O && !shortcutMods) {
                vertexPivotCommand(vertexOverlay.selection, true);
                break;
            }
            if (key == SDLK_X && !shortcutMods) {
                try {
                    openNodeTransform();
                } catch (const std::exception& e) {
                    report(e.what());
                }
                break;
            }
            if (key == SDLK_D && !shortcutMods) {
                openDimensions();
                break;
            }
            if (key == SDLK_U && !shortcutMods) {
                openMaterialMenu();
                break;
            }
            if (key == SDLK_I && !shortcutMods) {
                inspectAnimation();
                break;
            }
            if (key == SDLK_C && !shortcutMods) {
                showClips();
                break;
            }
            if ((key == SDLK_R || key == SDLK_L) && !shortcutMods) {
                if (hidePhysics)
                    break;
                try {
                    if (key == SDLK_R)
                        ragdollMenu();
                    else
                        releaseMenu();
                } catch (const std::exception& e) {
                    report(e.what());
                }
                break;
            }
            if (key == SDLK_B && !shortcutMods) {
                if (hidePhysics)
                    break;
                try {
                    openPhysics();
                } catch (const std::exception& e) {
                    report(e.what());
                }
                break;
            }
            if (key == SDLK_E && !shortcutMods) {
                openMaterialProperties();
                break;
            }
            if (key == SDLK_T && !shortcutMods) {
                openTextureSlots();
                break;
            }
            if (key == SDLK_M && !shortcutMods) {
                openMaterialHud();
                break;
            }
            if (key == SDLK_A && !shortcutMods) {
                if (selected >= 0 && !groupSelected && !scene.objects[selected].batches.empty())
                    chooseFile(window, OpenFile::materialShader);
                else
                    status = "Select a mesh to assign a shader";
                break;
            }
            if (key == SDLK_P && !shortcutMods) {
                assign({});
                break;
            }
            if (key == SDLK_S && !shortcutMods) {
                toggleSmoothShading();
                break;
            }
        }
        if (editingMesh() && selected >= 0 && !transformMode && !shortcutMods) {
            if (key == SDLK_LEFTBRACKET || key == SDLK_RIGHTBRACKET) {
                stepVertex(key == SDLK_RIGHTBRACKET);
                break;
            }
            if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                if (!event.key.repeat && vertexOverlay.cursor)
                    toggleVertex(*vertexOverlay.cursor);
                break;
            }
        }
        if (editingMesh() && selected >= 0 && key == SDLK_U && !shortcutMods && !transformMode) {
            openUvCorners();
            break;
        }
        if (editingPoints() && !transformMode && !shortcutMods &&
            (key == SDLK_LEFTBRACKET || key == SDLK_RIGHTBRACKET)) {
            chooseSplinePoint(pointRoot(), key == SDLK_LEFTBRACKET ? -1 : 1);
            break;
        }
        if (key == SDLK_TAB && !event.key.repeat) {
            toggleVertexMode();
            break;
        }
        if ((event.key.mod & SDL_KMOD_CTRL) && (key == SDLK_Z || key == SDLK_Y)) {
            if (!event.key.repeat) {
                viewKeys.clear();
                visualKeys = false;
                stepHistory(key == SDLK_Y || (event.key.mod & SDL_KMOD_SHIFT));
            }
            break;
        }
        if (transformMode) {
            if (key == SDLK_ESCAPE) {
                endTransform(false);
            } else if (confirmBarTransform && transformDragging && key == SDLK_RETURN) {
                endTransform(true);
            } else if (!transformDragging) {
                if (key == SDLK_X || key == SDLK_Y || key == SDLK_Z) {
                    rotationAxis = static_cast<char>(key);
                    transformPrompt();
                } else if (usesAxisSteps() &&
                           (key == SDLK_UP || key == SDLK_DOWN || key == SDLK_LEFT || key == SDLK_RIGHT)) {
                    const bool rotating = transformMode == 'r';
                    auto& step = transformSteps[rotating ? 1 : 0];
                    try {
                        if (key == SDLK_UP || key == SDLK_DOWN) {
                            const auto next = std::ldexp(step, key == SDLK_UP ? 1 : -1);
                            if (std::isfinite(next) && next > 0)
                                step = next;
                        } else {
                            const bool positive = rotating ? key == SDLK_LEFT : key == SDLK_RIGHT;
                            applyKeyboardTransform(positive ? step : -step);
                        }
                        transformPrompt();
                    } catch (const std::exception& error) {
                        report(error.what());
                    }
                } else if (key == SDLK_UP || key == SDLK_DOWN) {
                    const int type = transformMode == 'm' ? 0 : transformMode == 'r' ? 1 : 2;
                    float amount = type == 2 ? 1.0f : 0.0f;
                    if (!rotationAngle.empty()) {
                        std::istringstream input(rotationAngle);
                        input.imbue(std::locale::classic());
                        if (!(input >> std::noskipws >> amount) || !input.eof())
                            break;
                    }
                    const float value = amount + (key == SDLK_UP ? transformSteps[type] : -transformSteps[type]);
                    if (std::isfinite(value) && (type != 2 || value > 0))
                        rotationAngle = bitgui::formatHudNumber(value);
                    transformPrompt();
                } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                    confirmTransform(false);
                } else {
                    char digit = keyDigit(key);
                    if (digit && rotationAngle.size() < 24)
                        rotationAngle += digit;
                    else if ((key == SDLK_MINUS || key == SDLK_KP_MINUS) && !event.key.repeat) {
                        if (!rotationAngle.empty() && rotationAngle.front() == '-')
                            rotationAngle.erase(0, 1);
                        else
                            rotationAngle.insert(0, 1, '-');
                    } else if (key == SDLK_PERIOD || key == SDLK_KP_PERIOD || key == SDLK_KP_DECIMAL) {
                        if (rotationAngle.find('.') == std::string::npos)
                            rotationAngle += '.';
                    } else if (key == SDLK_BACKSPACE && !rotationAngle.empty()) {
                        rotationAngle.pop_back();
                    }
                    transformPrompt();
                }
                redraw = true;
            }
            break;
        }
        if (!viewKeys.empty() && event.key.repeat)
            break;
        if (key == SDLK_V && !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
            if (!event.key.repeat)
                viewKeys = "v";
            break;
        }
        if (!viewKeys.empty()) {
            if (key >= SDLK_A && key <= SDLK_Z)
                viewKeys += static_cast<char>(key);
            else
                viewKeys.clear();
            if (viewKeys == "vf" || viewKeys == "vb" || viewKeys == "vt" || viewKeys == "vl" || viewKeys == "vr")
                break;

            const bool cancel = key == SDLK_ESCAPE;
            if (viewKeys == "vre") {
                viewKeys.clear();
                resetViewport();
                break;
            }
            auto direction = std::find_if(std::begin(directions), std::end(directions),
                                          [&](const ViewDirection& d) { return viewKeys == d.keys; });
            viewKeys.clear();
            if (cancel)
                break;
            if (direction != std::end(directions)) {
                alignView(direction->orientation);
                break;
            }
        }
        switch (key) {
        case SDLK_ESCAPE:
            if (!event.key.repeat)
                selectNode(-1, false, false);
            break;
        case SDLK_I:
            if (!event.key.repeat && overlayFonts.hasFont() &&
                !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI | SDL_KMOD_SHIFT))) {
                openSteps();
            }
            break;
        case SDLK_SPACE:
            if (!event.key.repeat)
                togglePlayback();
            break;
        case SDLK_LEFT:
            seek(frame - 1);
            break;
        case SDLK_RIGHT:
            seek(frame + 1);
            break;
        case SDLK_PAGEUP:
        case SDLK_PAGEDOWN:
            pageZoom(key, event.key.mod, event.key.repeat);
            break;
        case SDLK_HOME:
            if (!event.key.repeat) {
                if (event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) {
                    seek(0);
                } else if (!(event.key.mod & SDL_KMOD_ALT)) {
                    zoomExtents(view, bar);
                }
            }
            break;
        case SDLK_END:
            seek(last);
            break;
        case SDLK_C:
            if (!event.key.repeat && !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
                if (editStrip >= 0)
                    status = "Return to the movie timeline to edit camera cuts";
                else if (event.key.mod & SDL_KMOD_SHIFT)
                    setCameraCut(frame, {});
                else
                    cutToCurrentView();
                redraw = true;
            }
            break;
        case SDLK_B:
            if (!event.key.repeat && !shortcutMods) {
                try {
                    openBake();
                } catch (const std::exception& error) {
                    report(error.what());
                }
                redraw = true;
            }
            break;
        case SDLK_K:
            if (!event.key.repeat && !shortcutMods && scene.previewClip && !scene.previewClip->node.empty()) {
                setKey();
                redraw = true;
            }
            break;
        case SDLK_E:
            if (!event.key.repeat && !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)))
                redraw |= changeSelectedKeys(false);
            break;
        case SDLK_X:
            if (!event.key.repeat && !shortcutMods) {
                try {
                    deleteSelected();
                } catch (const std::exception& error) {
                    report(error.what());
                }
            }
            break;
        case SDLK_DELETE:
            if (event.key.repeat)
                break;
            if (editStrip < 0 && stripSelection >= 0 &&
                (strips[stripSelection].source == StripSource::placed ||
                 strips[stripSelection].source == StripSource::skin))
                removeSelectedPlacement();
            else if (scene.previewClip && !scene.previewClip->node.empty()) {
                try {
                    removeClipPoseKey(localPoseKeyIndex());
                } catch (const std::exception& error) {
                    report(error.what());
                }
            } else
                redraw |= changeSelectedKeys(true);
            break;
        case SDLK_O:
            if (!event.key.repeat && !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
                objectKeys = true;
                status = editingMesh() ? "Object | O set origin at selected vertices"
                         : selected >= 0 && secondarySelection.empty() && scene.objects[selected].isCamera()
                             ? "Object | X transform, C camera clips, I inspect animation"
                         : canSizePrimitive()
                             ? "Object | X transform, D dimensions, U material, C clips, I inspect animation"
                         : hidePhysics ? "Object | X transform, I inspect animation, C clips, U material, M assign, T "
                                         "textures, A shader, S smoothing, P restore Phong"
                                       : "Object | X transform, I inspect animation, C clips, U material, B physics, L "
                                         "release, M assign, T textures, A shader";
                redraw = true;
            }
            break;
        case SDLK_A:
            if (!event.key.repeat) {
                if (editingMesh() && selected >= 0) {
                    if (shiftOnly)
                        clearVertices();
                    else if (!shortcutMods)
                        selectAllVertices();
                } else if (!transformMode && (shortcutMods & SDL_KMOD_CTRL) && !(shortcutMods & ~SDL_KMOD_CTRL)) {
                    try {
                        openApplyTransform();
                    } catch (const std::exception& e) {
                        report(e.what());
                    }
                    redraw = true;
                } else if ((!shortcutMods || shiftOnly) && overlayFonts.hasFont()) {
                    openAddMenu(shiftOnly);
                }
            }
            break;
        case SDLK_S:
            if (event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) {
                const bool ctrl = (shortcutMods & SDL_KMOD_CTRL) != 0;
                const bool gui = (shortcutMods & SDL_KMOD_GUI) != 0;
                if (event.key.repeat || ctrl == gui || (shortcutMods & SDL_KMOD_ALT))
                    break;
                requestSave(shortcutMods & SDL_KMOD_SHIFT);
                break;
            }
            [[fallthrough]];
        case SDLK_M:
        case SDLK_R:
            if (event.key.repeat || shortcutMods)
                break;
            beginEditorTransform(key);
            break;
        case SDLK_F:
            if (!event.key.repeat)
                focusSelection();
            break;
        }
        break;
    }
    }
}

} // namespace toyfix
