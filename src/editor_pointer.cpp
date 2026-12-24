#include "editor_session.hpp"

namespace toyfix {

void EditorSession::pointerInput(SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        if (navigator && !files && event.button.button == SDL_BUTTON_LEFT) {
            const int x = pixelX(event.button.x), y = pixelY(event.button.y);
            if (navigator->overPrompt(x, y))
                SDL_StartTextInput(window);
            else if (navigator->pick(x, y) && event.button.clicks >= 2)
                chooseNode(false);
            redraw = true;
            break;
        }
        if (files && navigator) {
            const int x = pixelX(event.button.x), y = pixelY(event.button.y);
            if (event.button.button == SDL_BUTTON_LEFT && navigator->overPrompt(x, y)) {
                fileSearch = SDL_StartTextInput(window);
                redraw = true;
            } else if (navigator->pick(x, y)) {
                if (event.button.button == SDL_BUTTON_RIGHT)
                    chooseWorkspaceItem(true);
                else if (event.button.button == SDL_BUTTON_LEFT && event.button.clicks >= 2)
                    chooseWorkspaceItem(false);
                redraw = true;
            }
            break;
        }
        if (inlineEdit && (inlineEdit->target == EditTarget::clipName || inlineEdit->pad)) {
            if (event.button.button == SDL_BUTTON_LEFT) {
                const int x = pixelX(event.button.x), y = pixelY(event.button.y);
                if (inlineEdit->pad)
                    numericPadAction(inlineEdit->pad->press(x, y, inlineEdit->padBounds));
                else {
                    const auto action = inlineEdit->namePad.press(x, y, inlineEdit->text, inlineEdit->caret);
                    if (action == bitgui::TextPad::Action::accept)
                        confirmClipName();
                    else if (action == bitgui::TextPad::Action::cancel)
                        stopInlineEdit();
                    redraw = true;
                }
            }
            break;
        }
        if (inlineEdit && inlineEdit->target == EditTarget::uv) {
            auto tile = uvTile(width, height);
            const int x = pixelX(event.button.x) - tile.x, y = pixelY(event.button.y) - tile.y;
            if (event.button.button == SDL_BUTTON_LEFT && x >= 0 && y >= 0 && x < tile.width && y < tile.height) {
                setUv(selected, uvCorner, (float(x) / tile.width - .05f) / .9f, (float(y) / tile.height - .05f) / .9f);
                stopInlineEdit();
                break;
            }
        }
        if (inlineEdit && inlineEdit->fields && event.button.button == SDL_BUTTON_LEFT) {
            const int x = pixelX(event.button.x), y = pixelY(event.button.y);
            if (inlineEdit->picker) {
                pickerAction(inlineEdit->picker->press(x, y, overlayFonts.active->font(), width, height));
            } else
                componentAction(inlineEdit->fields->press(x, y));
            redraw = true;
            break;
        }
        if (recordHud && transformMenu && overlayFonts.hasFont() && event.button.button == SDL_BUTTON_LEFT) {
            if (transformMenu->pick(pixelX(event.button.x), pixelY(event.button.y), overlayFonts.active->font(), width,
                                    height))
                try {
                    toggleRecordRow();
                } catch (const std::exception& error) {
                    report(error.what());
                }
            redraw = true;
            break;
        }
        if (transformMenu && transformMenu->choosing() && !placingClip && !recordHud && overlayFonts.hasFont() &&
            event.button.button == SDL_BUTTON_LEFT) {
            if (transformMenu->pick(pixelX(event.button.x), pixelY(event.button.y), overlayFonts.active->font(), width,
                                    height))
                confirmObjectChoice();
            redraw = true;
            break;
        }
        if (transformMenu && placingClip && overlayFonts.hasFont() && event.button.button == SDL_BUTTON_LEFT) {
            int x = pixelX(event.button.x), y = pixelY(event.button.y);
            if (transformMenu->pick(x, y, overlayFonts.active->font(), width, height)) {
                const auto kind = clipChoices.at(transformMenu->choiceIndex()).kind;
                if (kind == ClipKind::create || kind == ClipKind::createMaterial || event.button.clicks >= 2)
                    chooseClip(false, frame);
                else {
                    clipPress = std::make_pair(x, y);
                    pressedClipRow = transformMenu->choiceIndex();
                }
            }
            redraw = true;
            break;
        }
        if (navigator || transformMenu || inlineEdit || keyDrag || rangeDrag || timelinePanX)
            break;
        clearKeyEditTarget();
        if (width < 1 || height < 1)
            break;
        if (interactive && !(interactivePause && transformMode)) {
            if (options.mouseCamera && beginViewportDrag(event.button.button))
                break;
            if (run && (event.button.button == SDL_BUTTON_LEFT ||
                        (!hidePhysics && event.button.button == SDL_BUTTON_RIGHT && run->physicsEngine()))) {
                const auto& targetView = view;
                const int x = pixelX(event.button.x), y = pixelY(event.button.y);
                if (x >= targetView.x && x < targetView.x + targetView.width && y >= targetView.y &&
                    y < targetView.y + targetView.height) {
                    if (event.button.button == SDL_BUTTON_RIGHT) {
                        const float ndcX = 2 * (x - targetView.x + .5f) / targetView.width - 1;
                        const float ndcY = 2 * (y - targetView.y + .5f) / targetView.height - 1;
                        const float aspect = static_cast<float>(targetView.width) / targetView.height;
                        const auto ray = previewRay(previewCamera(scene, frame, nav, aspect), ndcX, ndcY);
                        const auto hit = ray ? run->raycast(ray->first, ray->second) : std::nullopt;
                        status = hit ? "Ray: " + scene.objects[*hit].name : "Ray: miss";
                    } else {
                        pressRunObject(x, y);
                    }
                    redraw = true;
                }
            }
            break;
        }
        if (pixelY(event.button.y) < base || (renderView && pixelY(event.button.y) >= bar))
            break;
        finishViewGesture();
        if (transformMode) {
            if (event.button.button == SDL_BUTTON_LEFT && pixelY(event.button.y) >= bar) {
                transformButton = true;
                if (transformDragging)
                    break; // Continue the pending touch transform.
                dragX = dragY = 0;
                dragStartX = pixelX(event.button.x) + .5f;
                dragStartY = pixelY(event.button.y) + .5f;
            }
            break;
        }
        if (event.button.button == SDL_BUTTON_MIDDLE) {
            if (pixelY(event.button.y) < bar) {
                scrubbing = false;
                timelinePanX = pixelX(event.button.x);
            } else
                beginViewportDrag(event.button.button);
            break;
        }
        if (event.button.button != SDL_BUTTON_LEFT)
            break;
        const int x = pixelX(event.button.x), y = pixelY(event.button.y);
        const bool extend = (heldModifiers & SDL_KMOD_SHIFT) != 0;
        if (const auto row = movableRow(y)) {
            if (overTimelinePlayhead(x, y)) {
                scrubbing = true;
                scrub(x);
                break;
            }
            stripSelection = *row;
            if (event.button.clicks >= 2)
                openStrip(*row);
            else {
                stripMouseFrame = TimelineScale(width, last, timelineView).frameAt(x);
                status = strips[*row].name + " | drag to move, Enter to open";
            }
            redraw = true;
            break;
        }
        if (y >= base + timelineHeight && y < bar && editStrip >= 0 &&
            strips[editStrip].source == StripSource::placed) {
            const auto& p = stripPlacement(strips[editStrip]);
            const TimelineScale scale(width, last, timelineView);
            if (auto clip = activeMaterialClip()) {
                const auto hit = TrackRows(bar - base, trackScroll, timelineRowCount()).hit(bar, y);
                if (!hit)
                    break;
                propertyRow = *hit;
                if (event.button.clicks < 2 && !extend && overTimelinePlayhead(x, y)) {
                    scrubbing = true;
                    scrub(x);
                    break;
                }
                const auto property = activeProperty();
                const bool keyLane = std::abs(y - keyTrackCenter(bar, propertyRow - trackScroll)) <= 7;
                int at = scale.frameAt(x), distance = 8;
                for (const auto& [key, values] : clip->keys) {
                    const int pixels = std::abs(x - scale.x(key));
                    if (keyLane && scale.visible(key) && values.count(property) && pixels < distance) {
                        distance = pixels;
                        at = key;
                    }
                }
                seek(at);
                try {
                    if (event.button.clicks >= 2)
                        editClipProperty(true);
                    else if (distance < 8) {
                        clipKeyDrag = at;
                        materialDragX = x;
                    } else {
                        scrubbing = true;
                        scrubOffset = 0;
                    }
                } catch (const std::exception& error) {
                    report(error.what());
                }
                redraw = true;
                break;
            }
            if (!p.node.empty()) {
                const auto& keys = scene.clips.at(p.clip).keys;
                for (size_t k = 0; k < keys.size(); ++k) {
                    int at = p.start + static_cast<int>(std::lround(keys[k].frame * scene.fps / 1000));
                    if (std::abs(x - scale.x(at)) <= 6) {
                        clipKeyDrag = static_cast<int>(k);
                        seek(at);
                        break;
                    }
                }
            }
            if (!clipKeyDrag)
                seek(scale.frameAt(x));
            scrubOffset = 0;
            scrubbing = !clipKeyDrag;
            break;
        }
        if (previewSkin && y >= base + timelineHeight && y < bar) {
            scrub(x);
            scrubbing = true;
            break;
        }
        if (y >= base + timelineHeight && y < bar) {
            const TrackRows rows(bar - base, trackScroll, tracks.size() + materialRows.size());
            const auto hit = rows.hit(bar, y);
            if (!hit)
                break;
            const int row = *hit - rows.first;
            const auto index = static_cast<size_t>(*hit);
            const TimelineScale scale(width, last, timelineView);
            const int center = keyTrackCenter(bar, row);
            const bool onKeyLane = std::abs(y - center) <= 7;
            const bool onPlayhead = hitsPlayhead(scale, x);
            if (onPlayhead && !onKeyLane) {
                scrubbing = true;
                scrub(x);
                break;
            }
            if (index >= tracks.size()) {
                const auto& name = materialRows[index - tracks.size()];
                int pickedFrame = -1, distance = 8;
                if (onKeyLane && x >= scale.left - 5) {
                    for (const auto& entry : scene.materials.at(name).keys) {
                        if (!scale.visible(entry.first))
                            continue;
                        const int pixels = std::abs(scale.x(entry.first) - x);
                        if (pixels < distance) {
                            pickedFrame = entry.first;
                            distance = pixels;
                        }
                    }
                    if (!onPlayhead || pickedFrame >= 0)
                        seek(pickedFrame >= 0 ? pickedFrame : scale.frameAt(x));
                }
                if (onPlayhead && pickedFrame < 0) {
                    scrubbing = true;
                    scrub(x);
                    break;
                }
                status = "Material: " + name;
                if (pickedFrame >= 0) {
                    if (event.button.clicks >= 2) {
                        editFrameNumber(EditTarget::materialKey, pickedFrame, row, name);
                    } else {
                        selectMaterialKey(name, pickedFrame, row);
                        keyDrag = KeyDrag{-1, pickedFrame, x, TimelineKeyKind::material, name};
                        status += " | E edit value, Enter retime";
                    }
                }
                redraw = true;
                break;
            }
            const int node = tracks[index];
            int pickedFrame = -1, distance = 8;
            if (onKeyLane) {
                for (const auto& key : scene.objects[node].animation) {
                    if (!scale.visible(key.frame))
                        continue;
                    const int pixels = std::abs(x - scale.x(key.frame));
                    if (pixels >= distance)
                        continue;
                    pickedFrame = key.frame;
                    distance = pixels;
                }
            }
            if (onPlayhead && pickedFrame < 0) {
                scrubbing = true;
                scrub(x);
                break;
            }
            activateTrack(node);
            leaveMeshEdit();
            poseMode = true;
            seek(frame);
            if (pickedFrame >= 0) {
                const auto picked = std::make_pair(node, pickedFrame);
                if (extend && selectedKeys.erase(picked))
                    break;
                if (!extend && !selectedKeys.count(picked))
                    selectedKeys.clear();
                selectedKeys.insert(picked);
                seek(pickedFrame);
                if (event.button.clicks >= 2 && !extend) {
                    editFrameNumber(EditTarget::poseKey, pickedFrame, row);
                    break;
                }
                editSelectedKey = [&, pickedFrame, row] { editFrameNumber(EditTarget::poseKey, pickedFrame, row); };
                keyDrag = KeyDrag{node, pickedFrame, x};
            } else {
                if (!extend)
                    selectedKeys.clear();
                if (onKeyLane && x >= scale.left) {
                    scrubbing = true;
                    scrub(x);
                }
            }
            status = "Pose track | Drag keys to retime, E interpolation";
        } else if (y < bar) {
            const TimelineScale scale(width, last, timelineView);
            const int ruler = std::min(bar - base, timelineHeight);
            const int controlBase = base + frameRulerOffset(ruler);
            if (!scene.previewClip && !previewSkin && ruler >= 28 && y >= controlBase + 4 && y <= controlBase + 14) {
                const auto& range = scene.renderRange;
                const int startDistance =
                    scale.visible(range.first) ? std::abs(x - renderMarkerX(scale, range, false)) : 100;
                const int endDistance =
                    scale.visible(range.last) ? std::abs(x - renderMarkerX(scale, range, true)) : 100;
                if (std::min(startDistance, endDistance) <= 6) {
                    playing = false;
                    scrubbing = false;
                    rangeDrag = RangeDrag{endDistance < startDistance, x, range};
                    redraw = true;
                    break;
                }
            }
            if (!scene.previewClip && !previewSkin && ruler >= 28 && y >= base + ruler - 13) {
                const auto cut = std::find_if(scene.cameraCuts.begin(), scene.cameraCuts.end(), [&](const auto& entry) {
                    return scale.visible(entry.first) && std::abs(scale.x(entry.first) - x) <= 5;
                });
                if (cut != scene.cameraCuts.end()) {
                    seek(cut->first);
                    if (event.button.clicks >= 2)
                        editFrameNumber(EditTarget::cameraCut, cut->first);
                    else {
                        selectCameraCut(cut->first);
                        keyDrag = KeyDrag{-1, cut->first, x, TimelineKeyKind::cameraCut};
                    }
                    break;
                }
            }
            if (x < scale.left && !hitsPlayhead(scale, x)) {
                if (y >= controlBase)
                    togglePlayback();
            } else {
                scrubbing = true;
                scrub(x);
            }
        } else if (x >= view.x && x < view.x + view.width && y >= view.y && y < view.y + view.height) {
            if (beginViewportDrag(event.button.button))
                break;
            if (barInput.selecting() || vertexShortcut())
                pickViewport(x, y);
        }
        break;
    }
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        heldModifiers = SDL_GetModState();
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        if (inlineEdit && inlineEdit->picker)
            inlineEdit->picker->release();
        pressedClipRow.reset();
        clipPress.reset();
        clipDrop.reset();
        stripMouseFrame.reset();
        clipKeyDrag.reset();
        stripPreviewDelta = 0;
        heldModifiers = SDL_KMOD_NONE;
        clearKeyEditTarget();
        timelinePanX.reset();
        if (rangeDrag) {
            rangeDrag.reset();
            status.clear();
            redraw = true;
        }
        if (keyDrag) {
            keyDrag.reset();
            redraw = true;
        }
        if (run) {
            run->release(frame);
            run->clearRuleInput(frame);
        }
        finishViewGesture();
        if (transformMode)
            endTransform(false);
        viewKeys.clear();
        if (visualKeys || objectKeys) {
            status.clear();
            redraw = true;
        }
        visualKeys = objectKeys = false;
        scrubbing = panning = orbiting = false;
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (inlineEdit && inlineEdit->picker && event.button.button == SDL_BUTTON_LEFT) {
            inlineEdit->picker->drag(pixelX(event.button.x), width);
            inlineEdit->picker->release();
            redraw = true;
            break;
        }
        if (event.button.button == SDL_BUTTON_LEFT && clipPress) {
            if (clipDrop && pixelY(event.button.y) >= base && pixelY(event.button.y) < bar &&
                pixelX(event.button.x) >= 0 && pixelX(event.button.x) < width && transformMenu)
                chooseClip(true, TimelineScale(width, last, timelineView).frameAt(pixelX(event.button.x)));
            pressedClipRow.reset();
            clipDrop.reset();
            clipPress.reset();
            redraw = true;
            break;
        }
        if (event.button.button == SDL_BUTTON_LEFT && stripMouseFrame) {
            moveStrip(stripSelection, stripDragDelta(pixelX(event.button.x)));
            stripMouseFrame.reset();
            stripPreviewDelta = 0;
            redraw = true;
            break;
        }
        if (event.button.button == SDL_BUTTON_LEFT && clipKeyDrag) {
            const auto i = *clipKeyDrag;
            clipKeyDrag.reset();
            const int at = TimelineScale(width, last, timelineView).frameAt(pixelX(event.button.x));
            if (activeMaterialClip()) {
                try {
                    if (std::abs(materialDragX - pixelX(event.button.x)) > 2)
                        retimeProperty(i, at);
                } catch (const std::exception& error) {
                    report(error.what());
                }
            } else
                retimeClipKey(i, at);
            redraw = true;
            break;
        }
        if (timelinePanX && event.button.button == SDL_BUTTON_MIDDLE) {
            timelinePanX.reset();
            break;
        }
        if (rangeDrag && event.button.button == SDL_BUTTON_LEFT) {
            if (!rangeDrag->moved)
                updateRangeDrag(pixelX(event.button.x));
            const auto drag = *rangeDrag;
            rangeDrag.reset();
            if (drag.moved)
                setRenderRange(drag.preview);
            else
                editFrameNumber(drag.end ? EditTarget::rangeEnd : EditTarget::rangeStart,
                                drag.end ? drag.preview.last : drag.preview.first);
            break;
        }
        if (keyDrag && event.button.button == SDL_BUTTON_LEFT) {
            finishKeyDrag();
            break;
        }
        if (interactive && !(interactivePause && transformButton)) {
            if (event.button.button == SDL_BUTTON_MIDDLE)
                panning = orbiting = false;
            if (event.button.button == SDL_BUTTON_LEFT) {
                if (run) {
                    run->release(frame);
                    redraw = true;
                }
                orbiting = false;
            }
            break;
        }
        if ((panning || orbiting) &&
            (event.button.button == SDL_BUTTON_LEFT || event.button.button == SDL_BUTTON_MIDDLE))
            finishViewGesture();
        if (event.button.button == SDL_BUTTON_LEFT && transformButton) {
            transformButton = false;
            if (gizmoDrag || (transformDragging && !confirmBarTransform))
                endTransform(true);
            break;
        }
        if (event.button.button == SDL_BUTTON_LEFT) {
            if (scrubbing)
                seek(TimelineScale(width, last, timelineView).frameAt(pixelX(event.button.x) + scrubOffset));
            scrubbing = orbiting = false;
        }
        if (event.button.button == SDL_BUTTON_MIDDLE)
            panning = orbiting = false;
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (inlineEdit && inlineEdit->picker) {
            if (event.motion.state & SDL_BUTTON_LMASK) {
                inlineEdit->picker->drag(pixelX(event.motion.x), width);
                redraw = true;
            }
            break;
        }
        if (clipPress && transformMenu && placingClip) {
            const int x = pixelX(event.motion.x), y = pixelY(event.motion.y);
            if (currentClipChoice().kind != ClipKind::create && currentClipChoice().kind != ClipKind::createMaterial &&
                (clipDrop || std::abs(x - clipPress->first) + std::abs(y - clipPress->second) > 5))
                clipDrop = TimelineScale(width, last, timelineView).frameAt(x);
            redraw = true;
            break;
        }
        if (stripMouseFrame) {
            stripPreviewDelta = stripDragDelta(pixelX(event.motion.x));
            redraw = true;
            break;
        }
        if (width < 1 || height < 1)
            break;
        if (navigator || transformMenu)
            break;
        if (timelinePanX) {
            const int x = pixelX(event.motion.x);
            const int delta = x - std::exchange(*timelinePanX, x);
            const TimelineScale scale(width, last, timelineView);
            timelineView.pan(-static_cast<double>(delta) / std::max(1, scale.right - scale.left), last);
            redraw = true;
            break;
        }
        if (rangeDrag) {
            updateRangeDrag(pixelX(event.motion.x));
            break;
        }
        if (keyDrag) {
            updateKeyDrag(pixelX(event.motion.x));
            break;
        }
        if (transformButton) {
            dragX += event.motion.xrel;
            dragY -= event.motion.yrel;
            if (!transformDragging && std::hypot(dragX, dragY) < 3)
                break;
            const auto node = transformTarget();
            if (node == scene.objects.end()) {
                endTransform(false);
                break;
            }
            if (!transformDragging) {
                if (poseMode && !editingMesh()) {
                    poseBeforeDrag = scene.previewKey;
                    dragOriginalKey = poseAtPlayhead();
                }
                if (!selectionTransform)
                    dragOriginal = node->poses;
                if (editingMesh())
                    dragOriginalMesh = *node;
                if (transformMode == 'm' || (transformMode == 'r' && !rotationAxis)) {
                    const auto world = scene.worldPoses(frame, interactivePause ? &run->localOffsets : nullptr);
                    const auto camera = previewCamera(scene, frame, nav, static_cast<float>(view.width) / view.height);
                    dragParentView = selectionTransform || node->parent < 0 ? camera.view
                                                                            : compose(camera.view, world[node->parent]);
                    if (transformMode == 'm') {
                        dragProjection = camera.projection;
                        auto eye = compose(camera.view, selectionTransform ? selectionTransform->pivot
                                                                           : world[node - scene.objects.begin()]);
                        if (grid.snaps())
                            snapDrag.begin(scene, static_cast<size_t>(node - scene.objects.begin()), world,
                                           editingMesh() ? &vertexOverlay.selection : nullptr,
                                           dragOriginalKey.has_value(), camera, view, dragStartX, dragStartY,
                                           rotationAxis, frame, selectionTransform ? &*selectionTransform : nullptr);
                        if (editingMesh()) {
                            dragParentView = eye;
                            const auto center = meshSelectionCenter(*node, vertexOverlay.selection);
                            for (int row = 0; row < 3; ++row)
                                for (int col = 0; col < 3; ++col)
                                    eye[12 + row] += eye[col * 4 + row] * center[col];
                        }
                        const auto clip = compose(dragProjection, eye);
                        dragClipW = clip[15];
                        dragNdcX = 2.0f * width / (std::max(1, logicalWidth) * view.width);
                        dragNdcY = 2.0f * height / (std::max(1, logicalHeight) * view.height);
                        const auto& base = node->basePose(frame);
                        if (dragOriginalKey)
                            dragParentView = compose(dragParentView, base);
                        if (rotationAxis) {
                            dragMoveAxis = projectMoveAxis(
                                dragParentView, dragProjection,
                                editingMesh() || dragOriginalKey || selectionTransform ? identityMatrix : base, clip,
                                rotationAxis, dragNdcX, dragNdcY);
                        }
                    }
                }
                transformDragging = true;
            }
            if (dragOriginalMesh)
                node->batches = dragOriginalMesh->batches;
            else if (!selectionTransform)
                node->poses = dragOriginal;
            try {
                const float delta = rotationAxis == 'y' ? dragY : dragX;
                float amount = transformMode == 'r'   ? delta * .5f
                               : transformMode == 's' ? std::exp(std::clamp(delta * .01f, -8.0f, 8.0f))
                               : rotationAxis         ? dragMoveAxis.amount(dragX, dragY)
                                                      : 0;
                if (gizmoDrag && transformMode != 'm') {
                    bitgui::GizmoPoint now{pixelX(event.motion.x) + .5f, pixelY(event.motion.y) + .5f};
                    if (transformMode == 'r') {
                        gizmoAngle += gizmoDrag->rotationStep(gizmoPrevious, now);
                        amount = gizmoAngle;
                    } else {
                        const auto dir = gizmoDrag->direction;
                        float travel = (now.x - dragStartX) * dir.x + (now.y - dragStartY) * dir.y;
                        amount = std::max(.01f, 1 + travel / gizmoDrag->pixelsPerUnit);
                    }
                    gizmoPrevious = now;
                }
                const float neutral = transformMode == 's' ? 1.0f : 0.0f;
                if (dragOriginalKey) {
                    auto key = *dragOriginalKey;
                    if (transformMode == 'm') {
                        MeshPoint offset{};
                        if (rotationAxis)
                            offset[rotationAxis - 'x'] = amount;
                        else
                            offset = viewPlaneMove(dragParentView, dragProjection, dragClipW, dragX * dragNdcX,
                                                   dragY * dragNdcY);
                        if (grid.snaps())
                            offset = snapDrag.snap(offset, pixelX(event.motion.x) + .5f, pixelY(event.motion.y) + .5f);
                        for (int i = 0; i < 3; ++i)
                            key.translate[i] += offset[i];
                        applyPose(key, 'm', 0, 0);
                    } else if (transformMode == 'r' && !rotationAxis) {
                        key.rotate[0] -= dragY * .5f;
                        applyPose(key, 'r', 'y', dragX * .5f);
                    } else {
                        applyPose(key, transformMode, rotationAxis, amount);
                    }
                } else if (transformMode == 'm') {
                    MeshPoint offset{};
                    if (rotationAxis) {
                        const int col = 4 * (rotationAxis - 'x');
                        const auto& base = editingMesh() || selectionTransform ? identityMatrix : node->basePose(frame);
                        const float length = std::hypot(base[col], base[col + 1], base[col + 2]);
                        if (!(length > 0))
                            throw std::runtime_error("Local move axis has zero length");
                        for (int i = 0; i < 3; ++i)
                            offset[i] = amount * base[col + i] / length;
                    } else if (dragX != 0 || dragY != 0) {
                        offset = viewPlaneMove(dragParentView, dragProjection, dragClipW, dragX * dragNdcX,
                                               dragY * dragNdcY);
                    }
                    if (grid.snaps())
                        offset = snapDrag.snap(offset, pixelX(event.motion.x) + .5f, pixelY(event.motion.y) + .5f);
                    if (selectionTransform) {
                        auto move = identityMatrix;
                        std::copy(offset.begin(), offset.end(), move.begin() + 12);
                        selectionTransform->apply(scene, move);
                    } else if (editingMesh()) {
                        meshDragChanged = applyMeshEdit(*node, offset);
                    } else if (offset != MeshPoint{}) {
                        if (snapDrag.marker || !rotationAxis) {
                            if (node->poses.empty())
                                node->poses.push_back(identityMatrix);
                            for (auto& pose : node->poses)
                                for (int i = 0; i < 3; ++i) {
                                    pose[12 + i] += offset[i];
                                    if (!std::isfinite(pose[12 + i]))
                                        throw std::runtime_error("Move exceeds the scene's numeric range");
                                }
                        } else {
                            transformNode(scene, rotationNode, transformMode, rotationAxis, amount);
                        }
                    }
                } else if (selectionTransform) {
                    const auto offset = transformMode == 'r' && !rotationAxis
                                            ? trackballOffset(dragParentView, dragX, dragY)
                                            : selectionOffset(transformMode, rotationAxis, amount);
                    selectionTransform->apply(scene, offset);
                } else if (editingMesh()) {
                    meshDragChanged = applyMeshEdit(*node, {}, rotationAxis, amount);
                } else if (transformMode == 'r' && !rotationAxis) {
                    if (dragX != 0 || dragY != 0) {
                        const auto offset = trackballOffset(dragParentView, dragX, dragY);
                        if (node->poses.empty())
                            node->poses.push_back(identityMatrix);
                        for (auto& pose : node->poses)
                            rotateAroundPivot(pose, offset);
                    }
                } else if (amount != neutral) {
                    transformNode(scene, rotationNode, transformMode, rotationAxis, amount);
                }
                status = snapDrag.marker ? std::string("Snapped to ") + snapDrag.kind + " | Release to apply"
                                         : "Release to apply | Esc cancel";
            } catch (const std::exception& error) {
                snapDrag.marker.reset();
                if (dragOriginalKey) {
                    scene.previewKey = poseBeforeDrag;
                } else if (dragOriginalMesh) {
                    node->batches = dragOriginalMesh->batches;
                    meshDragChanged = false;
                } else if (selectionTransform)
                    selectionTransform->restore(scene.objects);
                else
                    node->poses = dragOriginal;
                report(error.what());
            }
            redraw = true;
            break;
        }
        if (scrubbing)
            seek(TimelineScale(width, last, timelineView).frameAt(pixelX(event.motion.x) + scrubOffset));
        if (panning || orbiting)
            dragMouseView(event.motion);
        break;
    case SDL_EVENT_MOUSE_WHEEL: {
        if (files && navigator) {
            float delta = event.wheel.y;
            if (event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED)
                delta = -delta;
            if (delta)
                navigator->move(delta > 0 ? -1 : 1);
            redraw = true;
            break;
        }
        if (transformMenu && transformMenu->choosing() && !clipPress && event.wheel.y) {
            const bool up = (event.wheel.y > 0) != (event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED);
            transformMenu->key(up ? SDLK_UP : SDLK_DOWN, SDL_KMOD_NONE);
            redraw = true;
            break;
        }
        if (projectNotes) {
            projectNotes->wheel(event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -event.wheel.y : event.wheel.y);
            redraw = true;
            break;
        }
        if (navigator || transformMenu || inlineEdit || keyDrag || rangeDrag || timelinePanX)
            break;
        if (width < 1 || height < 1)
            break;
        const int x = pixelX(event.wheel.mouse_x), y = pixelY(event.wheel.mouse_y);
        if (hasToolbar() && viewportBar(width, height).hit(x, y))
            break;
        const float scroll = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -event.wheel.y : event.wheel.y;
        if (y >= base && y < bar && scroll != 0) {
            const TimelineScale scale(width, last, timelineView);
            if (y < base + timelineHeight || (heldModifiers & SDL_KMOD_CTRL))
                timelineView.zoom(scale.positionAt(x), std::pow(1.3, scroll), last);
            else {
                trackScroll += scroll > 0 ? -1 : 1;
                timelineBar(width, height);
            }
            redraw = true;
            break;
        }
        if ((interactive && !options.mouseCamera) || renderView || y < bar || x < view.x || x >= view.x + view.width ||
            y < view.y || y >= view.y + view.height)
            break;
        wheelZoom(x, y, scroll);
        break;
    }
    }
}

} // namespace toyfix
