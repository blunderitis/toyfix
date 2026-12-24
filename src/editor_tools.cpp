#include "editor_session.hpp"

namespace toyfix {

bool EditorSession::routeTools(SDL_Event& event) {
#ifdef __ANDROID__
    // SDL's Android backend sends QUIT from Activity.onDestroy().
    // The window token is already invalid for a save dialog.
    if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_TERMINATING) {
        interrupted = true;
        updateRecovery(DraftTiming::suspend);
        running = false;
        return true;
    }
#endif
    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
        fingers = {};
        penDown = false;
    }
    if (event.type == SDL_EVENT_PEN_DOWN)
        penDown = true;
    if (event.type == SDL_EVENT_PEN_UP)
        penDown = false;
    if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP)
        heldModifiers = event.key.mod;
    redraw |= tips.observe(event, space);
    if (gridMove) {
        auto cancel = [&] {
            grid = gridMove->before;
            gridMove.reset();
            status.clear();
            redraw = true;
        };
        if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST || event.type == SDL_EVENT_FINGER_CANCELED ||
            event.type == SDL_EVENT_WINDOW_RESIZED || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
            cancel();
        else if (event.type >= SDL_EVENT_KEY_DOWN && event.type < SDL_EVENT_USER) {
            // SDL synthesizes the primary mouse stream for pen and touch.
            const bool motion = event.type == SDL_EVENT_MOUSE_MOTION;
            const bool down = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            const bool up = event.type == SDL_EVENT_MOUSE_BUTTON_UP;
            if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE)
                cancel();
            else if (motion || ((up || down) && event.button.button == SDL_BUTTON_LEFT)) {
                const int x = pixelX(motion ? event.motion.x : event.button.x);
                const int y = pixelY(motion ? event.motion.y : event.button.y);
                const auto pointer = motion ? event.motion.which : event.button.which;
                if (down && previewClose(width, height).contains(x, y))
                    cancel();
                else if (down || (gridMove->start && pointer == gridMove->pointer)) {
                    const auto camera = previewCamera(scene, frame, nav, float(view.width) / view.height);
                    auto hit = y >= bar ? gridHit(grid, camera, view, x + .5f, y + .5f) : std::nullopt;
                    if (down && !gridMove->start) {
                        gridMove->pointer = pointer;
                        gridMove->start = hit;
                        if (!hit)
                            status = "Drag on the grid | Esc to cancel and change the view";
                    } else if (hit && gridMove->start && pointer == gridMove->pointer) {
                        for (int i : {0, 2})
                            grid.center[i] = gridMove->before.center[i] + (*hit)[i] - (*gridMove->start)[i];
                        status = "Grid center | " + xyz(grid.center);
                    }
                    if (up) {
                        gridMove.reset();
                        status.clear();
                    }
                    redraw = true;
                }
            }
            return true;
        }
    }
    if (drop && event.type >= SDL_EVENT_KEY_DOWN && event.type < SDL_EVENT_USER) {
        try {
            int action = -1;
            if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
                switch (event.key.key) {
                case SDLK_SPACE:
                    action = 0;
                    break;
                case SDLK_LEFTBRACKET:
                    action = 1;
                    break;
                case SDLK_RIGHTBRACKET:
                    action = 2;
                    break;
                case SDLK_B:
                    action = 3;
                    break;
                case SDLK_RETURN:
                case SDLK_KP_ENTER:
                    action = event.key.mod & SDL_KMOD_SHIFT ? 5 : 4;
                    break;
                case SDLK_ESCAPE:
                    action = 6;
                    break;
                case SDLK_LEFT:
                case SDLK_RIGHT:
                    drop->playing = false;
                    drop->sample = std::clamp(drop->sample + (event.key.key == SDLK_LEFT ? -1 : 1), 0,
                                              int(drop->poses.size()) - 1);
                    break;
                }
            }
            bool touch = event.type == SDL_EVENT_FINGER_DOWN && event.tfinger.touchID != SDL_MOUSE_TOUCHID &&
                         event.tfinger.touchID != SDL_PEN_TOUCHID;
            const bool mouse = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_LEFT &&
                               event.button.which != SDL_TOUCH_MOUSEID;
            if (event.type == SDL_EVENT_MOUSE_BUTTON_UP || event.type == SDL_EVENT_FINGER_UP)
                drop->scrubbing = false;
            if (drop->scrubbing && (event.type == SDL_EVENT_MOUSE_MOTION || event.type == SDL_EVENT_FINGER_MOTION)) {
                int x = event.type == SDL_EVENT_MOUSE_MOTION ? pixelX(event.motion.x) : int(event.tfinger.x * width);
                drop->sample = bitgui::HudControl(drop->scrub).sliderIndex(x, int(drop->poses.size()));
            }
            if (touch || mouse) {
                int x = touch ? int(event.tfinger.x * width) : pixelX(event.button.x),
                    y = touch ? height - 1 - int(event.tfinger.y * height) : pixelY(event.button.y);
                if (drop->scrub.contains(x, y)) {
                    drop->playing = false;
                    drop->scrubbing = true;
                    drop->sample = bitgui::HudControl(drop->scrub).sliderIndex(x, int(drop->poses.size()));
                    redraw = true;
                    return true;
                }
                for (int i = 0; i < 7; ++i)
                    if (drop->buttons[i].contains(x, y))
                        action = i;
                if (action < 0) {
                    float best = 18;
                    for (size_t i = 0; i < drop->joints.size(); ++i)
                        if (auto p = drop->joints[i]) {
                            float dist = std::hypot(p->x - x, p->y - y);
                            if (dist < best) {
                                best = dist;
                                drop->bone = int(i);
                                drop->playing = false;
                            }
                        }
                }
            }
            if (action >= 0)
                dropAction(action);
        } catch (const std::exception& e) {
            if (drop)
                drop->error = e.what();
        }
        redraw = true;
        return true;
    }
    if (bodyEditor) {
        if (bodyViewportInput(event))
            return true;
        const auto action = bodyEditor->handleInput(event, space);
        if (action == BodyEditor::Action::viewport) {
            finishViewGesture();
            if (event.type == SDL_EVENT_FINGER_DOWN)
                viewportFinger(event, [&](int, int y) { return y >= bar; });
            else if (pixelY(event.button.y) >= bar)
                bodyPick = ToolPress{event.button.which, pixelX(event.button.x), pixelY(event.button.y)};
            return true;
        }
        if (action == BodyEditor::Action::close) {
            finishViewGesture();
            bodyPick.reset();
            fingers = {};
            orbiting = panning = false;
            bodyEditor.reset();
            bodyBadgeNode = -1;
        } else if (action == BodyEditor::Action::toggleMultiple) {
            toolbarCommand(Button::multiSelect, view, bar);
        } else if (action && !bodyEditor->dragging() && bodyEditor->changed()) {
            const bool retry = action == BodyEditor::Action::applyScale;
            const bool detach = retry ? bodyEditor->retryDetach : action == BodyEditor::Action::clearParent;
            try {
                applyBodies(*bodyEditor, detach, retry ? ScaleFix::accept : ScaleFix::none);
                if (retry) {
                    const auto source = bodyEditor->menuSource;
                    bodyEditor.emplace(makeBodyEditor(selectedNodes()));
                    bodyEditor->menuSource = source;
                } else {
                    bodyEditor->commit(detach);
                }
            } catch (const NonRigidCollider& e) {
                if (retry || !offerScaleFix(*bodyEditor, e, detach)) {
                    bodyEditor->revert();
                    bodyEditor->error = e.what();
                    if (bodyEditor->selection.multiple())
                        bodyEditor->error += ". Edit this mesh individually to check for a scale fix.";
                }
            } catch (const std::exception& e) {
                bodyEditor->revert();
                bodyEditor->error = e.what();
            }
        }
        if (action) {
            if (bodyEditor && !bodyEditor->error.empty())
                remember(bodyEditor->title() + " | " + bodyEditor->error, true);
            redraw = true;
            return true;
        }
    }
    if (scene.previewBaseNode >= 0 && event.type >= SDL_EVENT_KEY_DOWN && event.type < SDL_EVENT_USER) {
        if ((event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE) ||
            (event.type == SDL_EVENT_MOUSE_BUTTON_UP && event.button.button == SDL_BUTTON_LEFT)) {
            scene.previewBaseNode = -1;
            redraw = true;
        }
        return true;
    }
    if (pathPreview) {
        const bool down = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_LEFT;
        const bool motion = event.type == SDL_EVENT_MOUSE_MOTION && (event.motion.state & SDL_BUTTON_LMASK);
        const bool touch = event.type == SDL_EVENT_FINGER_DOWN || event.type == SDL_EVENT_FINGER_MOTION;
        const int y = touch    ? height - 1 - int(event.tfinger.y * height)
                      : down   ? pixelY(event.button.y)
                      : motion ? pixelY(event.motion.y)
                               : height;
        if ((touch || down || motion) && y < timelineHeight) {
            int x = touch ? int(event.tfinger.x * width) : pixelX(down ? event.button.x : event.motion.x);
            if (x < timelineInset && (down || event.type == SDL_EVENT_FINGER_DOWN))
                pathPreview->togglePlayback(scene.fps);
            else if (x >= timelineInset)
                pathPreview->scrub = TimelineScale(width, int(pathPreview->offsets.size()) - 1, {}).frameAt(x);
            redraw = true;
            return true;
        }
        if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_SPACE && !event.key.repeat) {
            pathPreview->togglePlayback(scene.fps);
            redraw = true;
            return true;
        }
        if (down || event.type == SDL_EVENT_FINGER_DOWN ||
            (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE)) {
            pathPreview.reset();
            showBakeMenu();
            redraw = true;
            return true;
        }
        if (event.type >= SDL_EVENT_KEY_DOWN && event.type < SDL_EVENT_USER)
            return true;
    }
    const auto& commands = panelCommands();
    if (commands.empty() || event.type == SDL_EVENT_WINDOW_FOCUS_LOST)
        panelCommandPointer.cancel();
    if (!commands.empty() && (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP ||
                              event.type == SDL_EVENT_MOUSE_MOTION)) {
        const bool motion = event.type == SDL_EVENT_MOUSE_MOTION;
        const int x = pixelX(motion ? event.motion.x : event.button.x);
        const int y = pixelY(motion ? event.motion.y : event.button.y);
        std::optional<PanelAction> hit;
        for (int i = 0; i < int(commands.size()); ++i)
            if (commandBounds(i, int(commands.size()), width, height).contains(x, y))
                hit = commands[i].action;
        if (auto action = panelCommandPointer.update(event, hit)) {
            if (action->activate) {
                switch (action->target) {
                case PanelAction::pageUp:
                case PanelAction::pageDown: {
                    const auto key = action->target == PanelAction::pageUp ? SDLK_PAGEUP : SDLK_PAGEDOWN;
                    if (projectNotes)
                        projectNotes->key(key);
                    else
                        consoleKey(key, SDL_KMOD_NONE);
                    break;
                }
                case PanelAction::close:
                    if (console.open)
                        toggleConsole();
                    else
                        toggleNotes();
                    break;
                case PanelAction::type:
                    SDL_StartTextInput(window);
                    break;
                case PanelAction::submit:
                    consoleKey(SDLK_RETURN, SDL_KMOD_NONE);
                    break;
                case PanelAction::recall:
                    consoleKey(SDLK_UP, SDL_KMOD_NONE);
                    break;
                case PanelAction::find:
                    fileSearch = SDL_StartTextInput(window) && files.has_value();
                    break;
                case PanelAction::previous:
                case PanelAction::next: {
                    const int direction = action->target == PanelAction::next ? 1 : -1;
                    if (files)
                        navigator->findNext(activeTree(), navigator->searchQuery(), navigator->current(), direction);
                    else
                        continueNodeSearch(direction);
                    break;
                }
                case PanelAction::setRoot:
                case PanelAction::open:
                    chooseWorkspaceItem(action->target == PanelAction::setRoot);
                    break;
                }
                redraw = true;
            }
            return true;
        }
    }
    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST || !renderView)
        previewPointer.cancel();
    if (renderView && (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP ||
                       event.type == SDL_EVENT_MOUSE_MOTION)) {
        const bool motion = event.type == SDL_EVENT_MOUSE_MOTION;
        const int x = pixelX(motion ? event.motion.x : event.button.x);
        const int y = pixelY(motion ? event.motion.y : event.button.y);
        std::optional<PreviewButton> hit;
        if (previewClose(width, height).contains(x, y))
            hit = PreviewButton::close;
        else if (previewPlay(width, height).contains(x, y))
            hit = PreviewButton::play;
        if (auto action = previewPointer.update(event, hit)) {
            if (action->activate) {
                if (action->target == PreviewButton::play)
                    togglePlayback();
                else
                    toggleRenderView();
            }
            return true;
        }
    }
    expireWheelGesture();
    if (panel && (event.type == SDL_EVENT_WINDOW_FOCUS_LOST || (!controlsVisible() && !projectRunPanel()) ||
                  !viewportBar(width, height).contains(*panel))) {
        panel.reset();
        redraw = true;
    }
    if (gizmoDrag && (event.type == SDL_EVENT_WINDOW_FOCUS_LOST ||
                      (event.type == SDL_EVENT_FINGER_CANCELED && gizmoPointer == SDL_TOUCH_MOUSEID)))
        endTransform(false);
    if (panel == Button::window && windowPage == WindowPage::grid && event.type == SDL_EVENT_KEY_DOWN &&
        !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
        std::optional<SettingControl> target;
        switch (event.key.key) {
        case SDLK_H:
            target = SettingControl::showGrid;
            break;
        case SDLK_P:
            target = SettingControl::preset;
            break;
        case SDLK_M:
            target = SettingControl::moveGrid;
            break;
        case SDLK_E:
            target = SettingControl::positionGrid;
            break;
        case SDLK_R:
            target = SettingControl::resetGrid;
            break;
        case SDLK_V:
            target = SettingControl::vertexSnap;
            break;
        case SDLK_O:
            target = SettingControl::originSnap;
            break;
        case SDLK_G:
            target = SettingControl::gridSnap;
            break;
        }
        if (target) {
            if (!event.key.repeat)
                gridAction(*target);
            return true;
        }
    }
    if (panel == Button::window && windowPage == WindowPage::gizmos && event.type == SDL_EVENT_KEY_DOWN) {
        const auto key = event.key.key;
        if (key == SDLK_M || key == SDLK_R || key == SDLK_S) {
            auto& enabled = gizmoTypes[key == SDLK_M ? 0 : key == SDLK_R ? 1 : 2];
            if (!event.key.repeat)
                enabled = !enabled;
            redraw = true;
            return true;
        }
    }
    if (panel && event.type == SDL_EVENT_KEY_DOWN) {
        if (panel != Button::window) {
            if (event.key.key == SDLK_LEFT || event.key.key == SDLK_RIGHT) {
                constexpr Button sections[]{Button::object, Button::physics, Button::recording, Button::cameraLabel,
                                            Button::project};
                constexpr int sectionCount = int(std::size(sections));
                int index = int(std::find(std::begin(sections), std::end(sections), *panel) - sections);
                const auto bar = viewportBar(width, height);
                do {
                    const bool forward = (event.key.key == SDLK_RIGHT) != leftHanded;
                    index = (index + (forward ? 1 : sectionCount - 1)) % sectionCount;
                    const auto bounds = bar.pullUpRow(sections[index], 1, 1, 0);
                    if (bar.contains(sections[index]) && bar.hit(bounds.x, 0) == sections[index])
                        break;
                } while (sections[index] != *panel);
                if (sections[index] != *panel)
                    togglePanel(sections[index]);
                redraw = true;
                return true;
            }
            const int count = int(panelItems.size());
            if (event.key.key == SDLK_UP || event.key.key == SDLK_DOWN) {
                const int direction = event.key.key == SDLK_UP ? count - 1 : 1;
                for (int i = 0; i < count; ++i) {
                    panelChoice = (panelChoice + direction) % count;
                    if (panelItems[panelChoice].action)
                        break;
                }
                redraw = true;
                return true;
            }
            if (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER) {
                if (!event.key.repeat)
                    activatePanelItem(panelChoice, width, height);
                return true;
            }
        }
        panel.reset();
        redraw = true;
        if (event.key.key == SDLK_ESCAPE)
            return true;
    }
    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST || !hasToolbar()) {
        barInput.reset();
    } else if (!gizmoDrag && (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP ||
                              event.type == SDL_EVENT_MOUSE_MOTION ||
                              (event.type >= SDL_EVENT_FINGER_DOWN && event.type <= SDL_EVENT_FINGER_CANCELED))) {
        int x = 0, y = 0;
        const auto bottomBar = viewportBar(width, height);
        if (panel && (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_FINGER_DOWN)) {
            const bool touch = event.type == SDL_EVENT_FINGER_DOWN;
            const int px = touch ? int(event.tfinger.x * width) : pixelX(event.button.x);
            const int py = touch ? height - 1 - int(event.tfinger.y * height) : pixelY(event.button.y);
            if (!hitControl(px, py, width, height) && bottomBar.hit(px, py) != panel) {
                panel.reset();
                redraw = true;
            }
        }
        if (auto action = barInput.update(event, space, bottomBar, x, y)) {
            using Action = bitgui::ViewportBarInput::Action;
            if (*action == Action::toggleControls) {
                toggleControls();
                updateInputGeometry();
            } else if (*action == Action::toggleInteractive) {
                if (interactive)
                    exitInteractive();
                else {
                    try {
                        enterInteractive(false);
                    } catch (const std::exception& error) {
                        report(error.what());
                    }
                }
                updateInputGeometry();
            } else if (*action == Action::command) {
                try {
                    toolbarCommand(*bottomBar.hit(x, y), view, bar);
                } catch (const std::exception& error) {
                    report(error.what());
                }
                updateInputGeometry();
            } else if (*action == Action::clearSelection) {
                clearStripSelection();
                selectNode(-1, false, false);
            } else if (*action == Action::focus) {
                focusSelection();
            }
            redraw = true;
            return true;
        }
    }
    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST || (!controlsVisible() && !projectRunPanel()))
        controlPointer.cancel();
    if (event.type == SDL_EVENT_MOUSE_MOTION || event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
        event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
        const bool motion = event.type == SDL_EVENT_MOUSE_MOTION;
        const int x = pixelX(motion ? event.motion.x : event.button.x);
        const int y = pixelY(motion ? event.motion.y : event.button.y);
        auto hit = motion ? std::nullopt : hitControl(x, y, width, height);
        if (fingers.captured() || toolPress)
            hit.reset();
        if (auto action = controlPointer.update(event, hit)) {
            if (action->target >= SettingControl::firstItem) {
                if (action->activate && panel && panel != Button::window)
                    activatePanelItem(int(action->target) - int(SettingControl::firstItem), width, height);
            } else if (action->target == SettingControl::aa) {
                const auto& levels = renderer.msaa.supported();
                const auto slider = widget(SettingControl::aa, width, height);
                const int samples = levels[slider.sliderIndex(x, int(levels.size()))];
                if (samples != app.msaaSamples)
                    setSamples(samples);
            } else if (action->activate && action->target >= SettingControl::gridSnap &&
                       action->target <= SettingControl::gridBack) {
                gridAction(action->target);
            } else if (action->activate) {
                switch (action->target) {
                case SettingControl::movieCamera:
                    toggleRenderView();
                    break;
                case SettingControl::animation:
                    runMenuAction(animationBadge, [this] { inspectAnimation(); });
                    break;
                case SettingControl::localTime:
                    closeClip();
                    status.clear();
                    break;
                case SettingControl::dimensions:
                    openDimensions();
                    break;
                case SettingControl::timelineActions:
                    runMenuAction(timelineActionControl(width, height).bounds(), [this] { openTimelineActions(); });
                    break;
                case SettingControl::physics:
                    try {
                        openPhysics();
                    } catch (const std::exception& e) {
                        report(e.what());
                    }
                    break;
                case SettingControl::snap:
                    openGrid();
                    break;
                case SettingControl::showPhysics:
                    togglePreference(hidePhysics, physicsHiddenFile);
                    break;
                case SettingControl::handedness:
                    togglePreference(leftHanded, handednessFile);
                    break;
                case SettingControl::labels:
                    showControlLabels = !showControlLabels;
                    break;
                case SettingControl::view:
                    runMenuAction(widget(action->target, width, height).bounds(), [this] { openViewMenu(); });
                    break;
                case SettingControl::setup:
                    windowPage = WindowPage::gizmos;
                    break;
                case SettingControl::back:
                    windowPage = WindowPage::settings;
                    break;
                case SettingControl::move:
                case SettingControl::rotate:
                case SettingControl::scale: {
                    auto& enabled = gizmoTypes[int(SettingControl::move) - int(action->target)];
                    enabled = !enabled;
                    break;
                }
                default:
                    break;
                }
                redraw = true;
            }
            return true;
        }
    }
#ifdef __ANDROID__
    if (event.type == SDL_EVENT_USER && event.user.code == touchSampleComplete) {
        applyFingerMotion(fingers.flushPair(SDL_GetTicks(), true));
        return true;
    }
#endif
    auto hitGizmo = [&](int x, int y, bool touch) -> std::optional<bitgui::GizmoHandle> {
        if (!gizmoAvailable(x, y, width, height, bar))
            return {};
        using Gizmo = bitgui::TransformGizmo;
        if (auto shape = selectionGizmo(width, height))
            return shape->pick({float(x), float(y)}, touch ? Gizmo::fingerRadius : Gizmo::pointerRadius, float(bar));
        return {};
    };
    if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_LEFT && !transformMode) {
        const int x = pixelX(event.button.x), y = pixelY(event.button.y);
        if (auto handle = hitGizmo(x, y, event.button.which == SDL_TOUCH_MOUSEID)) {
            finishViewGesture();
            beginEditorTransform(handle->mode);
            if (transformMode) {
                gizmoDrag = handle;
                gizmoPointer = event.button.which;
                rotationAxis = handle->axis;
                transformPrompt();
                transformButton = true;
                dragX = dragY = gizmoAngle = 0;
                dragStartX = x + .5f;
                dragStartY = y + .5f;
                gizmoPrevious = {dragStartX, dragStartY};
            }
            return true;
        }
    }
    if (gizmoDrag && ((event.type == SDL_EVENT_MOUSE_MOTION && event.motion.which != gizmoPointer) ||
                      ((event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP) &&
                       event.button.which != gizmoPointer)))
        return true;
    const auto acceptsFinger = [&](int x, int y) {
        return (canNavigateViewport() || runTouchNavigation()) && !toolPress && !penDown && !controlPointer.active() &&
               !hitControl(x, y, width, height) && y >= bar && !hitGizmo(x, y, true) &&
               !(heldModifiers & (SDL_KMOD_SHIFT | SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI));
    };
    // SDL also sends mouse events for the first finger. Keep those
    // for widgets and editing tools, but let viewport taps wait for lift.
    if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.which == SDL_TOUCH_MOUSEID &&
        (fingers.captured() || (fingers.empty() && acceptsFinger(pixelX(event.button.x), pixelY(event.button.y)))))
        return true;
    if (fingers.captured() && ((event.type == SDL_EVENT_MOUSE_MOTION && event.motion.which == SDL_TOUCH_MOUSEID) ||
                               (event.type == SDL_EVENT_MOUSE_BUTTON_UP && event.button.which == SDL_TOUCH_MOUSEID)))
        return true;
    if (event.type == SDL_EVENT_FINGER_DOWN || event.type == SDL_EVENT_FINGER_MOTION ||
        event.type == SDL_EVENT_FINGER_UP || event.type == SDL_EVENT_FINGER_CANCELED) {
        viewportFinger(event, acceptsFinger);
        return true;
    }
    if (toolPress && (!canNavigateViewport() || event.type == SDL_EVENT_WINDOW_FOCUS_LOST)) {
        finishViewGesture();
        toolPress.reset();
    }
#if defined(__linux__) && !defined(__ANDROID__)
    if (scenePicker && LinuxScenePicker::handles(event)) {
        auto chosen = scenePicker->input(event);
        if (chosen) {
            scenePicker.reset();
            if (!chosen->empty() || pickerResult == videoDialog || pickerResult == saveAsDialog)
                postDialogResult(pickerResult, SDL_strdup(chosen->c_str()));
        }
        redraw = true;
        return true;
    }
#endif
    if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_F10 && !event.key.repeat && !inlineEdit &&
        !navigator && !transformMenu && !transformMode && !projectNotes) {
        toggleConsole();
        redraw = true;
        return true;
    }
    if (console.open) {
        if (event.type == SDL_EVENT_TEXT_INPUT) {
            console.append(event.text.text);
            redraw = true;
            return true;
        }
        if (event.type == SDL_EVENT_KEY_DOWN && event.key.key != SDLK_F8) {
            if (event.key.key == SDLK_ESCAPE)
                toggleConsole();
            else
                consoleKey(event.key.key, event.key.mod);
            redraw = true;
            return true;
        }
        if (event.type == SDL_EVENT_MOUSE_WHEEL) {
            console.scroll(event.wheel.y > 0 ? 1 : -1);
            redraw = true;
            return true;
        }
        if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP ||
            event.type == SDL_EVENT_MOUSE_MOTION)
            return true;
    }
#ifdef TOYFIX_WITH_SCHEME
    if (event.type == SDL_EVENT_KEY_UP || (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat)) {
        scheme.event(event.type == SDL_EVENT_KEY_DOWN ? "key-down" : "key-up", SDL_GetKeyName(event.key.key));
    }
#endif
    if (toolPress && event.type == SDL_EVENT_MOUSE_BUTTON_UP && event.button.which == toolPress->pointer &&
        event.button.button == SDL_BUTTON_LEFT) {
        finishViewGesture();
        toolPress.reset();
        return true;
    }
    if (toolPress && event.type == SDL_EVENT_MOUSE_MOTION && event.motion.which == toolPress->pointer) {
        const int x = pixelX(event.motion.x), y = pixelY(event.motion.y);
        const int dx = x - std::exchange(toolPress->x, x);
        const int dy = std::exchange(toolPress->y, y) - y;
        if (!barInput.selecting() && (dx || dy)) {
            dragView(true, dx, dy, 0, 0);
        }
        return true;
    }
    // SDL gives pen and touch their own synthetic mouse IDs. Keep a second
    // pointer from selecting a mesh or ending the active pen stroke.
    if (toolPress && (event.type == SDL_EVENT_MOUSE_MOTION || event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                      event.type == SDL_EVENT_MOUSE_BUTTON_UP))
        return true;
    if (canNavigateViewport() && !toolPress && event.type == SDL_EVENT_KEY_DOWN && (event.key.mod & SDL_KMOD_ALT) &&
        !(event.key.mod & (SDL_KMOD_SHIFT | SDL_KMOD_CTRL | SDL_KMOD_GUI))) {
        const auto key = event.key.key;
        if (key == SDLK_3) {
            if (!event.key.repeat)
                toolbarCommand(Button::multiSelect, view, bar);
            return true;
        }
        if (key >= SDLK_1 && key <= SDLK_2) {
            barInput.select(key == SDLK_1);
            redraw = true;
            return true;
        }
        const int dx = (key == SDLK_RIGHT) - (key == SDLK_LEFT);
        const int dy = (key == SDLK_DOWN) - (key == SDLK_UP);
        if ((dx || dy) && !barInput.selecting()) {
            dragView(true, 16.f * dx, 16.f * dy, 0, 0);
            finishViewGesture();
            return true;
        }
    }
    if (canNavigateViewport() && event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_LEFT &&
        !toolPress) {
        const int x = pixelX(event.button.x), y = pixelY(event.button.y);
        if (!barInput.selecting() && y >= bar &&
            !(heldModifiers & (SDL_KMOD_SHIFT | SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
            finishViewGesture();
            toolPress = ToolPress{event.button.which, x, y};
            return true;
        }
    }
    // A movie-row click will select its target again after HUD hit testing.
    if (!transformMenu && !inlineEdit &&
        (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
         (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE)))
        clearStripSelection();
    if (projectNotes) {
        if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
            if (event.button.button == SDL_BUTTON_LEFT) {
                if (event.type == SDL_EVENT_MOUSE_BUTTON_UP)
                    scrubbing = false;
                else if (!interactive && overTimelinePlayhead(pixelX(event.button.x), pixelY(event.button.y))) {
                    scrubbing = true;
                    scrub(pixelX(event.button.x));
                }
            }
            return true;
        }
        if (event.type == SDL_EVENT_MOUSE_MOTION) {
            if (scrubbing)
                seek(TimelineScale(width, last, timelineView).frameAt(pixelX(event.motion.x) + scrubOffset));
            return true;
        }
    }
    return false;
}

} // namespace toyfix
