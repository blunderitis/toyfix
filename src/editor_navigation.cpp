#include "editor_session.hpp"

namespace toyfix {

bool EditorSession::isDirty() {
    return recovery.recovered() || history.dirty() || !(editorState() == savedEditor) ||
           app.changedSince(savedSettings);
}

float EditorSession::previewAspect() {
    int width = 0, height = 0;
    must(SDL_GetWindowSizeInPixels(window, &width, &height));
    return height > 0 ? static_cast<float>(width) / height : 0.0f;
}

const ViewFocus* EditorSession::cameraPivot(int camera) {
    if (camera < 0)
        return nullptr;
    const auto it = cameraPivots.find(scene.objects[camera].bindingName());
    return it == cameraPivots.end() ? nullptr : &it->second;
}

bool EditorSession::navigate(const std::function<bool(Navigation&)>& change, bool gesture) {
    const int camera = scene.inspectionCameraNode();
    auto update = [&](Navigation& n) {
        if (!change(n))
            return false;
        // Keep a stable depth reference across pan, dolly and the first orbit.
        if (!n.focus && (n.zoom != 1 || n.x || n.y))
            focusView(scene, frame, -1, false, n);
        return true;
    };
    if (camera < 0) {
        const auto before = nav;
        if (!update(nav))
            return false;
        if (!interactive && !(before == nav)) {
            if (!gesture)
                history.recordView(before, nav);
            else if (!viewBeforeGesture)
                viewBeforeGesture = before;
        }
    } else {
        const auto& node = scene.objects[camera];
        if (!interactive) {
            if (const auto* take = scene.controllingTake(node, frame, 'm')) {
                status = take->clip + " controls " + node.name + " | V for the free viewport";
                redraw = true;
                return false;
            }
        }
        const auto name = node.bindingName();
        Navigation step;
        const auto pivot = cameraPivots.find(name);
        if (pivot != cameraPivots.end()) {
            step.focus = pivot->second;
            step.focus->framed = false;
        }
        const auto before = step;
        if (!update(step))
            return false;
        if (!(step == before)) {
            if (!gesture || !cameraGestureRecorded)
                history.record(scene.objects);
            if (gesture)
                cameraGestureRecorded = true;
            applyCameraNavigation(scene, frame, camera, step, previewAspect());
            if (step.focus) {
                const bool showPivot = step.focus->framed || (pivot != cameraPivots.end() && pivot->second.framed);
                cameraPivots[name] = *step.focus;
                cameraPivots[name].framed = showPivot;
            }
        }
    }
    redraw = true;
    return true;
}

void EditorSession::finishViewGesture() {
    if (viewBeforeGesture) {
        history.recordView(std::move(*viewBeforeGesture), nav);
        viewBeforeGesture.reset();
    }
    cameraGestureRecorded = false;
    wheelDeadline.reset();
}

void EditorSession::zoomView(Navigation& n, float factor, float anchorX, float anchorY, bool pinch) {
    const float zoom = std::clamp(n.zoom * factor, minPreviewZoom, maxPreviewZoom);
    const bool framed = n.focus && n.focus->framed;
    if (pinch || !framed) {
        // Keep the point on the pivot plane under the cursor or fingers.
        const int index = scene.inspectionCameraNode();
        const auto& lens = index < 0 ? scene.cameras.at(frame).projection : scene.objects[index].projectionAt(frame);
        if (!framed && lens[15] != 1) {
            anchorX += lens[8];
            anchorY += lens[9];
        }
        const float ratio = zoom / n.zoom;
        n.x = anchorX + (n.x - anchorX) * ratio;
        n.y = anchorY + (n.y - anchorY) * ratio;
    }
    n.zoom = zoom;
}

void EditorSession::dragView(bool orbit, float dx, float dy, float ndcX, float ndcY) {
    navigate(
        [&](Navigation& viewNav) {
            if (orbit)
                return orbitView(scene, frame, dx * .35f, dy * .35f, viewNav);
            viewNav.x += ndcX;
            viewNav.y -= ndcY;
            return true;
        },
        true);
}

void EditorSession::restorePausedPoses(bool apply) {
    if (!interactivePause)
        return;
    if (apply) {
        for (const auto& entry : pausedPoses) {
            const auto& pose = scene.objects[entry.node].poses.front();
            for (int i = 0; i < 12; i += 4) {
                const auto scale = std::hypot(pose[i], pose[i + 1], pose[i + 2]);
                if (!std::isfinite(scale) || scale < .01f || scale > 100)
                    throw std::runtime_error("Actor scale must be between 0.01 and 100");
            }
        }
    }
    for (auto& entry : pausedPoses) {
        auto& object = scene.objects[entry.node];
        const auto pose = object.poses.front();
        object.poses.swap(entry.authored);
        if (apply && pose != entry.initial) {
            run->repose(entry.node, pose);
            run->localOffsets[entry.node] = compose(inverseAffine(scene.sequencePose(object, frame)), pose);
        } else
            run->localOffsets[entry.node] = entry.offset;
    }
    pausedPoses.clear();
    if (apply) {
        const auto elapsed = Clock::now() - *interactivePause;
        start += elapsed;
        runStart += elapsed;
        run->resumeClock(elapsed);
    }
    interactivePause.reset();
}

void EditorSession::leaveInteractive() {
    restorePausedPoses(false);
    selected = editSelection;
    groupSelected = editGroup;
    secondarySelection = editSecondary;
    interactive = false;
    tapHint.clear();
    run.reset();
    nav = editNavigation;
    panning = orbiting = false;
#ifdef TOYFIX_WITH_SCHEME
    scheme.event("interactive-stop", "exit");
#endif
}

void EditorSession::exitInteractive() {
    leaveInteractive();
    seek(editFrame);
    if (editPlaying) {
        playing = true;
        startFrame = frame;
        start = Clock::now();
    }
    status.clear();
    redraw = true;
}

bool EditorSession::beginViewportDrag(Uint8 button) {
    const auto modifiers = heldModifiers;
    if (button == SDL_BUTTON_MIDDLE) {
        orbiting = (modifiers & SDL_KMOD_SHIFT) == 0;
        panning = !orbiting;
    } else if (button == SDL_BUTTON_LEFT && (modifiers & SDL_KMOD_ALT)) {
        orbiting = true;
        panning = false;
    } else
        return false;
    return true;
}

void EditorSession::pageZoom(SDL_Keycode key, SDL_Keymod modifiers, bool repeat) {
    if (repeat || (modifiers & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)))
        return;
    navigate([&](Navigation& view) {
        zoomView(view, key == SDLK_PAGEUP ? zoomPerStep : 1 / zoomPerStep, 0, 0);
        return true;
    });
}

void EditorSession::expireWheelGesture() {
    if (wheelDeadline && Clock::now() >= *wheelDeadline)
        finishViewGesture();
}

std::vector<int> EditorSession::selectedNodes() {
    std::vector<int> nodes;
    for (auto entry : secondarySelection)
        nodes.push_back(entry.first);
    if (selected >= 0)
        nodes.push_back(selected);
    return nodes;
}

} // namespace toyfix
