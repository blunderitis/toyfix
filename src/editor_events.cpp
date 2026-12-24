#include "editor_session.hpp"

namespace toyfix {

void EditorSession::dispatchEvent(SDL_Event& event) {
    if (routeTools(event))
        return;
    switch (event.type) {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        switchDocument({}, !options.disableSaveWarning);
        break;
    case SDL_EVENT_WINDOW_MOVED:
    case SDL_EVENT_WINDOW_RESTORED:
        app.captureWindow(window);
        redraw = true;
        break;
    case SDL_EVENT_WINDOW_RESIZED:
        app.captureWindow(window);
        [[fallthrough]];
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        resizeSettlesAt = SDL_GetTicks() + 120;
        [[fallthrough]];
    case SDL_EVENT_WINDOW_EXPOSED:
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
#ifdef __ANDROID__
    case SDL_EVENT_DID_ENTER_FOREGROUND:
#endif
        resizePaint = true;
        repaintAfterSwap = true;
        updateInputGeometry();
        redraw = true;
        break;
    case SDL_EVENT_DROP_BEGIN:
    case SDL_EVENT_DROP_COMPLETE:
        break;
    case SDL_EVENT_DROP_FILE:
        if (navigator || transformMenu || interactive || inlineEdit)
            break;
        finishViewGesture();
        if (event.drop.data) {
            auto path = fs::absolute(fs::u8path(event.drop.data));
            if (path.extension() == ".toyfix") {
                switchDocument({std::move(path)});
            } else if (isFbxFile(path)) {
                addFbx(path, -1);
            } else {
                assign(path);
            }
        }
        break;
    case SDL_EVENT_USER: {
        finishViewGesture();
        auto* data = static_cast<char*>(event.user.data1);
        auto chosen = data ? fs::u8path(data) : fs::path{};
        SDL_free(data);
#if defined(__linux__) && !defined(__ANDROID__)
        if (event.user.code == scenePickerFallback || event.user.code == shaderPickerFallback ||
            event.user.code == postprocessFallback || event.user.code == imagePickerFallback ||
            event.user.code == notesPickerFallback) {
            try {
                if (scenePicker)
                    break;
                std::vector<std::string> extensions;
                if (event.user.code == shaderPickerFallback || event.user.code == postprocessFallback) {
                    pickerResult = event.user.code == postprocessFallback ? postprocessDialog : shaderDialog;
                    extensions = {".shader"};
                } else if (event.user.code == notesPickerFallback) {
                    pickerResult = notesDialog;
                    extensions = {".txt", ".md"};
                } else if (event.user.code == imagePickerFallback) {
                    pickerResult = imageDialog;
                    extensions = {".png", ".jpg", ".jpeg", ".ppm"};
                } else {
                    pickerResult = sceneDialog;
                    extensions = {".toyfix", ".fbx"};
                }
                scenePicker.emplace(window, workspaceRoot, std::move(extensions));
            } catch (const std::exception& error) {
                report(error.what());
            }
            redraw = true;
            break;
        }
#endif
        if (event.user.code == collectDialog) {
            if (!chosen.empty() && !interactive) {
                try {
                    collect(chosen);
                } catch (const std::exception& e) {
                    remember(std::string("Collect project | ") + e.what());
                    showErrorBox(window, "Collect project", e.what());
                }
                redraw = true;
            }
            break;
        }
        if (event.user.code == saveAsDialog) {
            if (!choosingSceneSave)
                break;
            choosingSceneSave = false;
            const bool resumeExport = std::exchange(exportAfterSave, false);
            auto request = std::exchange(switchAfterSave, std::nullopt);
            if (chosen.empty())
                break;
            try {
                if (SDL_strcasecmp(chosen.extension().u8string().c_str(), ".toyfix") != 0) {
                    chosen += ".toyfix";
                    if (fs::exists(chosen))
                        throw std::runtime_error("Choose the full .toyfix filename to confirm replacement");
                }
                save(fs::absolute(chosen).lexically_normal());
                if (request) {
                    finishSwitch(std::move(*request));
                } else if (resumeExport)
                    chooseMovieDestination();
            } catch (const std::exception& error) {
                report(error.what());
            }
            redraw = true;
            break;
        }
        if (event.user.code == videoDialog) {
            if (!choosingVideo)
                break;
            choosingVideo = false;
            if (chosen.empty())
                break;
            try {
                if (movieNeedsSave())
                    throw std::runtime_error("Scene changed. Choose Export video again to save it.");
#ifndef __ANDROID__
                if (SDL_strcasecmp(chosen.extension().u8string().c_str(), ".mp4") != 0) {
                    chosen += ".mp4";
                    if (fs::exists(chosen))
                        throw std::runtime_error("Choose the full .mp4 filename to confirm replacement");
                }
#endif
                videoExport.start(path, chosen);
                status = "Exporting video";
            } catch (const std::exception& error) {
                report(error.what());
            }
            redraw = true;
            break;
        }
        auto path = std::move(chosen);
        if (navigator || transformMenu || interactive || inlineEdit)
            break;
        if (event.user.code == imageDialog) {
            try {
                addImage(path);
                chooseImage();
            } catch (const std::exception& error) {
                report(error.what());
            }
        } else if (event.user.code == sceneDialog || event.user.code == fbxDialog) {
            if (path.empty())
                break;
            if (isFbxFile(path)) {
                int parent = -1;
                if (event.user.code == fbxDialog && !importParent.empty()) {
                    const auto it = std::find_if(scene.objects.begin(), scene.objects.end(),
                                                 [&](const Object& o) { return o.name == importParent; });
                    if (it == scene.objects.end()) {
                        status = "Import parent no longer exists";
                        redraw = true;
                        break;
                    }
                    parent = int(it - scene.objects.begin());
                }
                addFbx(path, parent);
            } else {
                switchDocument({std::move(path)});
            }
        } else if (event.user.code == notesDialog) {
            try {
                setNotes(path);
            } catch (const std::exception& error) {
                report(error.what());
            }
        } else if (event.user.code == postprocessDialog) {
            try {
                setEffect(fs::absolute(path).lexically_normal());
            } catch (const std::exception& error) {
                report(error.what());
            }
        } else if (event.user.code == shaderDialog) {
            assign(path);
        }
        break;
    }
    case SDL_EVENT_TEXT_INPUT:
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_KEY_DOWN:
        keyboardInput(event);
        break;
    default:
        pointerInput(event);
        break;
    }
}

void EditorSession::waitForInput() {
    resizePaint = false;
    SDL_Event event;
    const Uint64 now = SDL_GetTicks();
    const int paintDelay = resizeSettlesAt > now ? static_cast<int>(resizeSettlesAt - now) : 0;
    int waitMs = drop || pathPreview ? 16
                 : playing && !interactivePause
                     ? 5
                     : (redraw ? paintDelay : (run && !interactivePause && run->needsTick() ? 16 : 100));
#ifdef TOYFIX_WITH_SCHEME
    if (scheme.active())
        waitMs = std::min(waitMs, 16);
#endif
    if (fingers.pendingPair())
        waitMs = std::min(waitMs, ViewportGesture::pairWaitMs);
    const bool received = SDL_WaitEventTimeout(&event, paintDelay ? waitMs : tips.waitTime(waitMs));
    if (received) {
        do {
            try {
                // A failed layout must never swallow the event that would
                // close the document or undo the offending edit.
                try {
                    updateInputGeometry();
                } catch (const std::exception& error) {
                    report(error.what());
                    if (event.type != SDL_EVENT_KEY_DOWN && event.type != SDL_EVENT_QUIT &&
                        event.type != SDL_EVENT_WINDOW_CLOSE_REQUESTED)
                        continue;
                }
                dispatchEvent(event);
            } catch (const std::exception& error) {
                report(error.what());
            }
        } while (running && SDL_PollEvent(&event));
    }
    if (running)
        updateInputGeometry();
}

} // namespace toyfix
