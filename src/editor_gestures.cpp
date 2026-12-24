#include "editor_session.hpp"

namespace toyfix {

bool EditorSession::runTouchNavigation() {
    return interactive && options.mouseCamera && editorLayer() == EditorLayer::viewport;
}

void EditorSession::pressRunObject(int x, int y) {
    renderer.draw(frame, framebufferView(space, view), RenderPass::objectIds, nav, -1, 0, false, nullptr, 0,
                  &run->localOffsets, {}, nullptr, nullptr, false, run->skinOverride());
    const int picked = Renderer::readObjectId(space.framebufferX(x), space.framebufferY(y));
    if (interactivePause) {
        if (hidePhysics)
            return;
        if (picked >= 0 && run->canRepose(static_cast<size_t>(picked)))
            selectNode(picked, false, false);
        else
            selectNode(-1, false, false);
    } else if (picked >= 0)
        pressRunNode(size_t(picked));
    else
        tapHint.clear();
}

void EditorSession::dragMouseView(const SDL_MouseMotionEvent& motion) {
    dragView(orbiting, motion.xrel, motion.yrel, 2 * motion.xrel * width / (std::max(1, logicalWidth) * view.width),
             2 * motion.yrel * height / (std::max(1, logicalHeight) * view.height));
}

void EditorSession::applyFingerMotion(const std::optional<ViewportGesture::Motion>& motion) {
    if (motion && (bodyEditor || canNavigateViewport() || runTouchNavigation()) && !penDown) {
        const float dx = motion->to.x - motion->from.x;
        const float dy = motion->to.y - motion->from.y;
        if (!motion->orbit) {
            const float anchorX = 2 * motion->from.x / width - 1;
            const float anchorY = 1 - 2 * motion->from.y / height;
            navigate(
                [&](Navigation& n) {
                    zoomView(n, motion->scale, anchorX, anchorY, true);
                    n.x += 2 * dx / width;
                    n.y -= 2 * dy / height;
                    return true;
                },
                true);
        } else if (((interactive || bodyEditor) ? !fingers.tapPending() : !barInput.selecting()) && (dx || dy)) {
            dragView(true, dx, dy, 0, 0);
        }
    }
}

void EditorSession::viewportFinger(const SDL_Event& event, const std::function<bool(int, int)>& acceptsFinger) {
    const auto& finger = event.tfinger;
    if (finger.touchID == SDL_PEN_TOUCHID || finger.touchID == SDL_MOUSE_TOUCHID)
        return;
    const ViewportGesture::Contact id{finger.touchID, finger.fingerID};
    const ViewportGesture::Point point{finger.x * width, finger.y * height};
    const int x = static_cast<int>(point.x), y = height - 1 - static_cast<int>(point.y);
    if (event.type == SDL_EVENT_FINGER_DOWN) {
        fingers.down(id, point, acceptsFinger(x, y), interactive || bodyEditor || barInput.selecting());
    } else if (event.type == SDL_EVENT_FINGER_MOTION) {
        applyFingerMotion(fingers.move(id, point, 8.f, SDL_GetTicks()));
    } else {
        if (event.type == SDL_EVENT_FINGER_UP)
            applyFingerMotion(fingers.flushPair(SDL_GetTicks(), true));
        const bool captured = fingers.captured();
        if (fingers.up(id) && event.type == SDL_EVENT_FINGER_UP && acceptsFinger(x, y) &&
            (interactive || bodyEditor || barInput.selecting())) {
            if (interactive) {
                if (run && x >= view.x && x < view.x + view.width && y >= view.y && y < view.y + view.height) {
                    pressRunObject(x, y);
                    run->release(frame);
                    redraw = true;
                }
            } else if (bodyEditor)
                pickBody(x, y);
            else
                pickWithTool(x, y);
        }
        if (captured && fingers.empty())
            finishViewGesture();
    }
}

void EditorSession::wheelZoom(int x, int y, float scroll) {
    const float cursorX = 2.0f * (x - view.x) / view.width - 1;
    const float cursorY = 2.0f * (y - view.y) / view.height - 1;
    if (!wheelDeadline && (viewBeforeGesture || cameraGestureRecorded))
        finishViewGesture();
    navigate(
        [&](Navigation& viewNav) {
            zoomView(viewNav, std::pow(zoomPerStep, scroll), cursorX, cursorY);
            return true;
        },
        true);
    wheelDeadline = Clock::now() + std::chrono::milliseconds(250);
}

bool EditorSession::bodyViewportInput(const SDL_Event& event) {
    const auto type = event.type;
    if (type == SDL_EVENT_WINDOW_FOCUS_LOST) {
        bodyPick.reset();
        panning = orbiting = false;
        return false;
    }
    if (type >= SDL_EVENT_FINGER_DOWN && type <= SDL_EVENT_FINGER_CANCELED && fingers.captured()) {
        viewportFinger(event, [&](int x, int y) { return y >= bar && !bodyEditor->overMenu(x, y); });
        return true;
    }
    if (bodyPick || orbiting || panning) {
        if (type == SDL_EVENT_MOUSE_MOTION) {
            if (bodyPick && event.motion.which != bodyPick->pointer)
                return true;
            constexpr int pickSlop = 8;
            if (bodyPick &&
                std::hypot(pixelX(event.motion.x) - bodyPick->x, pixelY(event.motion.y) - bodyPick->y) > pickSlop) {
                bodyPick.reset();
                orbiting = true;
            }
            if (orbiting || panning)
                dragMouseView(event.motion);
            return true;
        }
        if (type == SDL_EVENT_MOUSE_BUTTON_UP) {
            if (bodyPick && event.button.which == bodyPick->pointer && event.button.button == SDL_BUTTON_LEFT) {
                bodyPick.reset();
                pickBody(pixelX(event.button.x), pixelY(event.button.y));
            }
            panning = orbiting = false;
            finishViewGesture();
            return true;
        }
        if (type == SDL_EVENT_MOUSE_BUTTON_DOWN)
            return true;
    }
    if (!bodyEditor->canSwitch() || fingers.captured() || bodyPick)
        return false;
    if (type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
        if (event.key.key == SDLK_TAB) {
            cycleBody(event.key.mod & SDL_KMOD_SHIFT ? -1 : 1);
            redraw = true;
            return true;
        }
        if (event.key.key == SDLK_3 && (event.key.mod & SDL_KMOD_ALT)) {
            toolbarCommand(Button::multiSelect, view, bar);
            redraw = true;
            return true;
        }
        if ((event.key.mod & SDL_KMOD_CTRL) && (event.key.key == SDLK_Z || event.key.key == SDLK_Y)) {
            stepHistory(event.key.key == SDLK_Y || (event.key.mod & SDL_KMOD_SHIFT));
            try {
                auto next = makeBodyEditor(selectedNodes());
                if (!next.resume(*bodyEditor)) {
                    next.menuSource = bodyEditor->menuSource;
                    next.error.clear();
                }
                bodyEditor.emplace(std::move(next));
            } catch (const std::exception& e) {
                bodyEditor.reset();
                if (selected >= 0)
                    report(e.what());
            }
            redraw = true;
            return true;
        }
    }
    if (type == SDL_EVENT_MOUSE_WHEEL) {
        const int x = pixelX(event.wheel.mouse_x), y = pixelY(event.wheel.mouse_y);
        if (y >= bar && !bodyEditor->overMenu(x, y))
            wheelZoom(x, y, event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -event.wheel.y : event.wheel.y);
        return true;
    }
    if (type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.which != SDL_TOUCH_MOUSEID) {
        const int x = pixelX(event.button.x), y = pixelY(event.button.y);
        if (y >= bar && !bodyEditor->overMenu(x, y) && beginViewportDrag(event.button.button)) {
            finishViewGesture();
            return true;
        }
    }
    return false;
}

} // namespace toyfix
