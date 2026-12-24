#include "editor_session.hpp"

namespace toyfix {

void EditorSession::frameError(const std::exception& error) {
    playing = false;
    report(std::string("Preview paused | ") + error.what());
    redraw = false;
    SDL_Log("%s", status.c_str());
    try {
        // Discard the partial pass. The resize cache already holds the last
        // completed picture, including the tools needed to undo the edit.
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_TRUE);
        glDepthFunc(GL_LESS);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_CULL_FACE);
        auto& canvas = *overlayFonts.active;
        canvas.setVerticalOrigin(0);
        if (space.pixelWidth < 1 || space.pixelHeight < 1)
            return;
        renderer.flushHud(canvas, space);
        resizeFrame.draw(space.pixelWidth, space.pixelHeight);
        drawCalloutColumn(canvas, {status}, width, height, 0, bitgui::CalloutAnchor::center, std::max(1, width - 24));
        renderer.flushHud(canvas, space);
        must(SDL_GL_SwapWindow(window));
    } catch (const std::exception& fallback) {
        SDL_Log("Could not display preview error: %s", fallback.what());
    }
}

void EditorSession::present(int runFrame, CaptureRequest* capture) {
    const auto space = bitgui::DisplaySpace::fromWindow(window);
    const int width = space.width, height = space.height;
    if (space.pixelWidth < 1 || space.pixelHeight < 1 || (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED))
        return;
    auto swap = [&] {
        if (capture)
            capture->result = live::capture(control.mailbox(), capture->id, 0, 0, space.pixelWidth, space.pixelHeight);
        resizeFrame.capture(space.pixelWidth, space.pixelHeight);
        must(SDL_GL_SwapWindow(window));
    };
    visibleGizmo.reset();
    hoveredGizmo = {};
    tips.begin();
    bitgui::Tooltips::Binding binding(*overlayFonts.active, tips);
    if (drop) {
        auto& d = *drop;
        if (d.playing) {
            d.sample =
                std::min(int(d.poses.size()) - 1, int(std::chrono::duration<double>(Clock::now() - d.start).count() *
                                                      InteractiveStepClock::stepsPerSecond));
            if (d.sample + 1 == int(d.poses.size()))
                d.playing = false;
        }
        SkinPoseOverride pose{size_t(d.node), d.poses[d.sample]};
        renderer.draw(d.at, {0, 0, space.pixelWidth, space.pixelHeight}, RenderPass::isolatedSkin, d.previewNav, -1, 0,
                      false, nullptr, 0, nullptr, {}, nullptr, nullptr, false, &pose);
        auto& c = *overlayFonts.active;
        auto camera = previewCamera(scene, d.at, d.previewNav, float(width) / height);
        if (d.previewNav.focus) {
            const auto& f = *d.previewNav.focus;
            auto screen = compose(camera.projection, camera.view);
            auto point = [&](int x, int z) {
                return projectMeshPoint({f.point[0] + x * f.radius / 4, d.floorY, f.point[2] + z * f.radius / 4},
                                        screen, {0, 0, width, height});
            };
            for (int i = -4; i <= 4; ++i) {
                for (int j = -4; j < 4; ++j) {
                    auto a = point(i, j), b = point(i, j + 1), u = point(j, i), v = point(j + 1, i);
                    if (a && b)
                        c.line(a->x, a->y, b->x, b->y, 1, {.22f, .28f, .3f});
                    if (u && v)
                        c.line(u->x, u->y, v->x, v->y, 1, {.22f, .28f, .3f});
                }
            }
        }
        auto clip = compose(camera.projection, compose(camera.view, scene.worldPoses(d.at)[d.node]));
        d.joints.clear();
        for (size_t i = 0; i < d.skin->bones; ++i)
            d.joints.push_back(
                projectMeshPoint(d.skin->skeleton[i].pivot, compose(clip, pose.palette[i]), {0, 0, width, height}));
        for (size_t i = 0; i < d.joints.size(); ++i)
            if (auto p = d.joints[i]) {
                auto parent = d.skin->skeleton[i].parent;
                if (parent >= 0 && d.joints[parent])
                    c.line(p->x, p->y, d.joints[parent]->x, d.joints[parent]->y, 1, {.3f, .62f, .72f});
                c.tooltip(int(p->x) - 10, int(p->y) - 10, 21, 21, d.skin->skeleton[i].name);
                int r = int(i) == d.bone ? 5 : 2;
                c.rect(int(p->x) - r, int(p->y) - r, 2 * r, 2 * r,
                       int(i) == d.bone ? hudAccent : bitgui::Color{.9f, .7f, .25f});
            }
        const auto& bone = d.skin->skeleton[d.bone];
        bool separate = d.rig.parts[d.rig.owners[d.bone]].bone == size_t(d.bone);
        std::array<std::string, 7> labels{d.playing                             ? "Pause"
                                          : d.sample + 1 == int(d.poses.size()) ? "Replay"
                                                                                : "Play",
                                          "< Bone",
                                          "Bone >",
                                          separate ? "Merge" : "Bend here",
                                          "Keep rig",
                                          "Keep pose",
                                          "Cancel"};
        int cols = width >= 580 ? 7 : 4, rows = (7 + cols - 1) / cols, h = std::min(40, height / 6);
        for (int i = 0; i < 7; ++i) {
            int col = i % cols;
            d.buttons[i] = {col * width / cols, (rows - 1 - i / cols) * h,
                            (col + 1) * width / cols - col * width / cols, h};
            bitgui::HudControl(d.buttons[i]).button(c, labels[i]);
        }
        d.scrub = {0, rows * h, width, h};
        bitgui::HudControl(d.scrub).slider(
            c, "Drop " + std::to_string(d.sample) + "/" + std::to_string(d.poses.size() - 1), d.sample,
            int(d.poses.size()), "Scrub the test drop (Left / Right)");
        drawCalloutColumn(c,
                          {"Test drop | " + scene.objects[d.node].name,
                           bone.name + " | " + std::to_string(d.rig.parts.size()) + " bodies", d.error},
                          width, height, 0, bitgui::CalloutAnchor::left, width - 16);
        tips.draw(c, width, height);
        renderer.flushHud(c, space);
        swap();
        return;
    }
    if (pathPreview) {
        auto& preview = *pathPreview;
        const int count = int(preview.offsets.size());
        const int local = preview.localFrame(scene.fps);
        const int at = bakeRange.first + local;
        std::vector<Matrix> offsets(scene.objects.size(), identityMatrix);
        offsets.at(preview.target) = preview.offsets[local];
        const bool camera = scene.objects[preview.target].isCamera();
        auto previous = scene.inspectionCamera;
        if (camera)
            scene.inspectionCamera = scene.objects[preview.target].name;
        try {
            const Viewport area = camera ? fit(scene, space.pixelWidth, space.pixelHeight, 0)
                                         : Viewport{0, 0, space.pixelWidth, space.pixelHeight};
            renderer.draw(at, area, RenderPass::scene, camera ? Navigation{} : nav, -1, 0, false, nullptr, 0, &offsets);
        } catch (...) {
            scene.inspectionCamera = std::move(previous);
            throw;
        }
        scene.inspectionCamera = std::move(previous);
        auto& canvas = *overlayFonts.active;
        auto scale = TimelineScale(width, count - 1, {});
        drawTimeline(scale, width, timelineHeight, scene.start + bakeRange.first, !preview.scrub, canvas, 0, count - 1,
                     {}, std::nullopt, false);
        drawTimelinePlayhead(canvas, scale, local, timelineHeight);
        drawCalloutColumn(canvas, {"Spline preview | Tap view or Esc to return"}, width, height, timelineHeight,
                          bitgui::CalloutAnchor::center, width - 24);
        tips.draw(canvas, width, height);
        renderer.flushHud(canvas, space);
        swap();
        return;
    }
    lastRunFrame = runFrame;
    refreshTracks();
    const int base = timelineBottom(width, height);
    const int displayBar = interactive ? 0 : timelineBar(width, height);
    const auto displayView = interactive || renderView ? fit(scene, space.pixelWidth, space.pixelHeight, 0)
                                                       : Viewport{0, 0, space.pixelWidth, space.pixelHeight};
    const int rulerHeight = std::min(displayBar, timelineHeight);
    std::optional<SkinPoseOverride> skinAudition;
    if (previewSkin)
        skinAudition.emplace(
            SkinPoseOverride{static_cast<size_t>(previewSkinNode),
                             skinPalette(scene.objects[previewSkinNode], frame, scene.fps, &*previewSkin)});
    Navigation displayNavigation = nav;
    const int viewedNode = scene.inspectionCameraNode();
    if (viewedNode >= 0) {
        displayNavigation = {};
        if (const auto* pivot = cameraPivot(viewedNode))
            displayNavigation.focus = *pivot;
    }
    visibleGizmo = selectionGizmo(width, height);
    const auto lightPreview =
        inlineEdit && inlineEdit->target == EditTarget::lightValue ? draftLight(false) : std::nullopt;
    renderer.draw(frame, displayView, RenderPass::scene, displayNavigation,
                  (interactive && !interactivePause) || renderView ? -1 : selected,
                  renderView         ? 0
                  : interactivePause ? 1
                                     : space.framebufferY(base + displayBar),
                  groupSelected, run ? &run->looks : nullptr, runFrame, run ? &run->localOffsets : nullptr,
                  {space.pixelWidth, space.pixelHeight},
                  editingMesh() && !interactive && !renderView ? &vertexOverlay : nullptr,
                  interactive || renderView ? nullptr : &secondarySelection, renderView,
                  run            ? run->skinOverride()
                  : skinAudition ? &*skinAudition
                                 : nullptr,
                  run ? &run->materialFrames : nullptr, renderView || livePostprocess,
                  renderView && scene.renderCameraName(frame).empty(), !bodyEditor && !visibleGizmo,
                  lightPreview ? &*lightPreview : nullptr);
    auto& canvas = *overlayFonts.active;
    auto flushHud = [&] { renderer.flushHud(canvas, space); };
    if (scene.previewBaseNode >= 0) {
        drawCalloutColumn(canvas,
                          {"Base pose | " + scene.objects.at(scene.previewBaseNode).name + " | Tap or Esc to return"},
                          width, height, 0, bitgui::CalloutAnchor::center, width - 24);
        flushHud();
        swap();
        return;
    }
    const auto& movieCamera = scene.renderCameraName(frame);
    const auto viewedCamera = scene.inspectionCameraLabel();
    const bool splitCamera =
        !interactive && !renderView && editStrip < 0 && !movieCamera.empty() && movieCamera != viewedCamera;
    const auto cameraLabel = "Camera: " + (renderView && !movieCamera.empty() ? movieCamera : viewedCamera);
    if (interactive) {
        if (timelineVisible && overlayFonts.hasFont()) {
            drawCalloutColumn(canvas, {cameraLabel}, width, height, displayBar, bitgui::CalloutAnchor::left, width / 3);
            std::string label = interactivePause
                                    ? (hidePhysics ? "PAUSED  P RESUME" : "PAUSED  P RESUME  F8 STEP  M/R/S TRANSFORM")
                                : run && run->takeIsFull() ? "TAKE FULL  ENTER KEEP  ESC CANCEL"
                                : run && (run->recordingTake() || run->recordingRagdoll())
                                    ? "RECORDING  " + std::to_string(run->recordingCount) +
                                          (run->recordingCount == 1 ? " NODE  " : " NODES  ") + "ENTER KEEP  ESC CANCEL"
                                    : "INTERACTIVE (ESC to cancel)";
            if (!hidePhysics && run && run->hasSensors)
                label += "  |  Sensor hits: " + std::to_string(run->sensorHits());
            const auto text = run ? run->ruleHud(interactivePause.has_value()) : std::string{};
            using Lines = std::initializer_list<std::string_view>;
            const bool hint = !hidePhysics && !interactivePause && !tapHint.empty();
            drawCalloutColumn(canvas,
                              text.empty() ? (hint ? Lines{label, tapHint} : Lines{label})
                                           : (hint ? Lines{label, text, tapHint} : Lines{label, text}),
                              width, height, displayBar, bitgui::CalloutAnchor::center, width - 24);
        }
        flushHud();
    } else {
        if (visibleGizmo) {
            hoveredGizmo = gizmoHover(width, height, base + displayBar);
            visibleGizmo->draw(canvas, base + displayBar, transformMode ? transformMode : hoveredGizmo.first,
                               transformMode ? rotationAxis : hoveredGizmo.second);
        }
        if (transformDragging && snapDrag.marker) {
            drawSnapMarker(canvas, *snapDrag.marker);
            flushHud();
        }
        canvas.setVerticalOrigin(base);
        canvas.rect(0, 0, width, displayBar, {.12f, .15f, .19f, .5f});
        const TimelineScale scale(width, last, timelineView);
        drawTimeline(scale, width, rulerHeight, editStrip < 0 ? scene.start : strips[editStrip].displayFrame(0),
                     playing, canvas, rangeDrag ? rangeDrag->preview : scene.renderRange, scene.cameraCuts, keyDrag,
                     !scene.previewClip && !previewSkin);
        const TrackRows rows(displayBar, trackScroll, timelineRowCount());
        if (displayBar > timelineHeight && editStrip < 0) {
            for (int i = 0; i < rows.count; ++i) {
                const int row = rows.first + i;
                const auto& strip = strips.at(row);
                const int delta = row == stripSelection ? stripPreviewDelta : 0;
                drawStripRow(canvas, strip.label(), i, displayBar, width, scale, strip.first + delta,
                             strip.last + delta, row == stripSelection);
            }
            const int activeRow = stripSelection - trackScroll;
            if (rows.visible(activeRow))
                outlineTimelineRow(canvas, activeRow, displayBar, width);
        } else if (displayBar > timelineHeight && previewSkin) {
            const auto& strip = strips[editStrip];
            drawStripRow(canvas, "CLIP | " + strip.name, 0, displayBar, width, scale, 0, strip.last, true);
        } else if (displayBar > timelineHeight && strips[editStrip].source == StripSource::placed) {
            const auto& strip = strips[editStrip];
            const auto& p = stripPlacement(strip);
            auto drawTrack = [&](const std::string& name, int row, const std::vector<int>& keys) {
                drawStripRow(canvas, name, row, displayBar, width, scale, strip.first, strip.last, true, keys);
            };
            if (auto clip = activeMaterialClip()) {
                int row = -trackScroll;
                for (const auto& [property, value] : scene.materials.at(clip->material).properties) {
                    if (rows.visible(row)) {
                        std::vector<int> keys;
                        for (const auto& [at, values] : clip->keys)
                            if (values.count(property))
                                keys.push_back(at);
                        drawStripRow(canvas, clip->material + " / " + property, row, displayBar, width, scale, 0,
                                     strip.last, propertyRow == row + trackScroll, keys);
                        if (propertyRow == row + trackScroll)
                            outlineTimelineRow(canvas, row, displayBar, width);
                    }
                    ++row;
                }
            } else if (p.node.empty()) {
                int row = -trackScroll;
                for (const auto& [node, samples] : scene.sequence.takes.at(p.clip)->tracks) {
                    if (rows.visible(row))
                        drawTrack(strip.name + " / " + node + " | " + std::to_string(samples.size()) + " samples", row,
                                  {});
                    ++row;
                }
                for (const auto& [material, driver] : scene.sequence.takes.at(p.clip)->drivers) {
                    auto show = [&, materialName = material](const std::string& label, size_t samples) {
                        if (rows.visible(row))
                            drawTrack(materialName + " / " + label + " | " + std::to_string(samples) + " samples", row,
                                      {});
                        ++row;
                    };
                    if (driver.values.empty())
                        show("driver", driver.blends.size());
                    else
                        for (const auto& entry : driver.values.begin()->second)
                            show(entry.first, driver.values.size());
                }
            } else {
                std::vector<int> keys;
                for (const auto& key : scene.clips.at(p.clip).keys)
                    keys.push_back(p.start + static_cast<int>(std::lround(key.frame * scene.fps / 1000.0)));
                drawTrack("CLIP | " + p.clip + " | " + p.node + " | " +
                              std::to_string(scene.clips.at(p.clip).keys.back().frame) + " ms",
                          0, keys);
            }
        } else if (displayBar > timelineHeight)
            drawKeyTracks(scene, canvas, tracks, materialRows, selectedKeys, keyDrag, selectedMaterialKey, width,
                          displayBar, scale, trackScroll, selected, poseMode);
        drawTimelinePlayhead(canvas, scale, frame, displayBar);
        canvas.setVerticalOrigin(0);
        movieBadge = animationBadge = localTimeBadge = {};
        bodyBadge = {};
        dimensionsBadge = {};
        if (inlineEdit)
            tips.begin();
        if (!projectNotes && (timelineVisible || inlineEdit) && overlayFonts.hasFont()) {
            const int columnWidth = std::max(0, (width - 60) / 2);
            const int top = base + displayBar;
            const bool actionable = controlsVisible() && !panel;
            const bool local = editStrip >= 0;
            if (displayBar > 0 && !inlineEdit && !panel && !renderView) {
                const int left = showTimelineActions() ? 124 : 4;
                const auto time = local ? animationLabel(scene, strips[editStrip]) + " | " +
                                              std::to_string(strips[editStrip].displayFrame(frame))
                                        : "Movie | " + std::to_string(scene.start + frame);
                localTimeBadge = bitgui::HudControl::readout(
                    canvas, {left, top + 2, width - left - 4, height - top - 2}, time,
                    local ? "Local frame. Return to the movie (Esc)" : "Frame on the main timeline", local,
                    local && actionable, bitgui::CalloutAnchor::right);
            }
            constexpr int margin = 12, rowGap = 2, minButtonHeight = 32;
            bitgui::CalloutPanel cameraPanel;
            if (splitCamera) {
                cameraPanel.bounds = bitgui::HudControl::readoutColumn(
                    canvas, {margin, top, columnWidth, height - margin - top},
                    {{"View:", viewedCamera},
                     {"Movie:", movieCamera, "Preview the movie camera and cuts (F12)",
                      actionable ? &movieBadge : nullptr}});
            } else {
                drawCalloutColumn(canvas, {cameraLabel}, width, height, top, bitgui::CalloutAnchor::left, columnWidth,
                                  {}, true, margin, nullptr, &cameraPanel);
            }
            const int selectionTop = cameraPanel.bounds.y - rowGap;
            if (scene.objects.empty() && actionable && nav.focus && nav.focus->framed) {
                // Panning can move the orbit pivot away from the center of the viewport.
                const auto camera = previewCamera(scene, frame, nav, float(displayView.width) / displayView.height);
                const auto pivot =
                    projectMeshPoint(nav.focus->point, compose(camera.projection, camera.view), {0, 0, width, height});
                constexpr int pivotGap = 14;
                constexpr auto label = "Orbit pivot";
                const int labelHeight = canvas.font().ascent + canvas.font().descent;
                const int labelWidth = bitgui::measureBdfLine(canvas.font(), label);
                if (pivot && width >= labelWidth && pivot->y < selectionTop &&
                    pivot->y - pivotGap - labelHeight >= top) {
                    const int x = std::clamp(int(pivot->x) - labelWidth / 2, 0, width - labelWidth);
                    const int y = int(pivot->y) - pivotGap - labelHeight;
                    bitgui::drawBdfLine(canvas, label, x, width, y + canvas.font().descent, {.76f, .72f, .87f});
                    canvas.tooltip(x, y, labelWidth, labelHeight, "Select a node and press F to orbit around it.");
                }
            }
            const int selectionHeight = selectionTop + margin;
            if (selected >= 0) {
                const bool renaming = inlineEdit && inlineEdit->target == EditTarget::name;
                const auto& active = scene.objects[selected];
                const std::string prefix = secondarySelection.empty()
                                               ? ""
                                               : std::to_string(secondarySelection.size() + 1) + " selected | Active ";
                auto name = prefix + (renaming ? inlineEdit->text : active.name);
                if (!renaming && active.parent >= 0)
                    name += " | Parent " + scene.objects[active.parent].name;
                using Lines = std::initializer_list<std::string_view>;
                bitgui::CalloutPanel nodePanel{minButtonHeight};
                if (renaming) {
                    drawCalloutColumn(canvas, {name}, width, selectionHeight, top, bitgui::CalloutAnchor::left,
                                      columnWidth, bitgui::CalloutCaret{prefix.size() + inlineEdit->caret, 0}, true,
                                      margin, nullptr, &nodePanel);
                } else {
                    std::string detail;
                    if (editingPoints())
                        detail = "SPLINE POINT | [ ] cycle, M move, Tab finish";
                    else if (editingMesh())
                        detail = (scene.objects[selected].skin ? "BIND POSE | " : "VERTEX EDIT | ") +
                                 (vertexOverlay.cursor ? "Vertex " + std::to_string(*vertexOverlay.cursor) + " | "
                                                       : std::string{}) +
                                 std::to_string(vertexOverlay.selection.size()) + " selected";
                    else if (!scene.objects[selected].material.empty()) {
                        const auto& material = scene.objects[selected].material;
                        const auto uses = scene.materialUseCount(material);
                        detail = material + " | " + std::to_string(uses) + (uses == 1 ? " mesh" : " meshes");
                    }
                    drawCalloutColumn(canvas, detail.empty() ? Lines{name} : Lines{name, detail}, width,
                                      selectionHeight, top, bitgui::CalloutAnchor::left, columnWidth, {}, true, margin,
                                      nullptr, &nodePanel);
                    const auto& row = nodePanel.bounds;
                    if (row.width && actionable && !local && !editingMesh() && !editingPoints()) {
                        const auto rows = activeAnimationRows(scene, strips, selected, frame);
                        if (!rows.empty()) {
                            const auto& strip = strips[rows.front()];
                            auto text = animationLabel(scene, strip);
                            if (rows.size() > 1)
                                text += " +" + std::to_string(rows.size() - 1);
                            else
                                text += " | " + std::to_string(strip.displayFrame(std::min(frame, strip.last))) +
                                        (frame > strip.last ? " held" : "");
                            constexpr int sourceHeight = 36;
                            const int y = row.y - rowGap - sourceHeight;
                            if (y >= top)
                                animationBadge = bitgui::HudControl::readout(
                                    canvas, {margin, y, columnWidth, sourceHeight}, text,
                                    "Inspect animation driving " + active.name + " (O, I)", true, true);
                        }
                    }
                    if (!hidePhysics && row.width && (controlsVisible() || bodyEditor) && !editingMesh() &&
                        physicsSelection() && !scene.previewClip && editStrip < 0) {
                        if (bodyBadgeNode != selected || bodyBadgeText.empty()) {
                            bodyBadgeNode = selected;
                            try {
                                const auto settings = makeBodyEditor({selected}).selection.active().draft;
                                bodyBadgeText =
                                    settings.body == "none"
                                        ? "Physics"
                                        : settings.body + " | " +
                                              std::array<std::string, 5>{"Box", "Sphere", "Capsule", "Cylinder",
                                                                         "Plane"}[int(settings.shape)];
                            } catch (const std::exception&) {
                                bodyBadgeText = "Physics";
                            }
                        }
                        const int x = row.x + row.width + 4;
                        const std::string label = bodyEditor || !secondarySelection.empty() ? "Physics" : bodyBadgeText;
                        const int buttonWidth = 32 + bitgui::measureBdfLine(canvas.font(), label);
                        bodyBadge = {x, row.y, std::min(buttonWidth, width - x - 4), row.height};
                        bitgui::HudControl(bodyBadge).disclosure(canvas, label, "Edit physics body (O, B)",
                                                                 bool(bodyEditor));
                    } else
                        bodyBadgeNode = -1;
                    if (row.width && controlsVisible() && !inlineEdit && canSizePrimitive()) {
                        const int x = bodyBadge.width ? bodyBadge.x + bodyBadge.width + 4 : row.x + row.width + 4;
                        const int w = 32 + bitgui::measureBdfLine(canvas.font(), "Dimensions");
                        dimensionsBadge = x + w <= width ? bitgui::CalloutRow{x, row.y, w, row.height}
                                                         : bitgui::CalloutRow{std::max(0, width - w),
                                                                              row.y - rowGap - minButtonHeight,
                                                                              std::min(w, width), minButtonHeight};
                        bitgui::HudControl(dimensionsBadge)
                            .disclosure(canvas, "Dimensions", "Set local mesh dimensions (O, D)");
                    }
                }
            }
        }
        if (inlineEdit && inlineEdit->target != EditTarget::name && overlayFonts.hasFont()) {
            auto& edit = *inlineEdit;
            if (edit.target == EditTarget::uv) {
                const auto tile = uvTile(width, height);
                canvas.tooltip(tile.x, tile.y, tile.width, tile.height, "Position the UV corner");
                canvas.rect(tile.x, tile.y, tile.width, tile.height, {.09f, .12f, .15f, .94f});
                flushHud();
                renderer.drawUvFace(space.pixelWidth, space.pixelHeight, framebufferView(space, tile),
                                    scene.objects.at(selected).batches.at(uvCorner.first), uvCorner.second);
            }
            const bool range = edit.target == EditTarget::rangeStart || edit.target == EditTarget::rangeEnd;
            const int x = (edit.frame < 0 || edit.target == EditTarget::uv || edit.target == EditTarget::clipName)
                              ? width / 2 - 60
                          : range ? renderMarkerX(scale, scene.renderRange, edit.target == EditTarget::rangeEnd)
                                  : scale.x(edit.frame);
            const int y = (edit.frame < 0 || edit.target == EditTarget::uv || edit.target == EditTarget::clipName)
                              ? height / 2
                              : base + (edit.row < 0 ? rulerHeight : keyTrackCenter(displayBar, edit.row) + 14);
            const int top = std::min(height, y + 38);
            const std::string_view label = edit.target == EditTarget::uv              ? "U, V"
                                           : edit.target == EditTarget::clipName      ? "New clip name"
                                           : edit.target == EditTarget::bakeStart     ? "Bake start"
                                           : edit.target == EditTarget::bakeEnd       ? "Bake end"
                                           : edit.target == EditTarget::rangeStart    ? "Render start"
                                           : edit.target == EditTarget::rangeEnd      ? "Render end"
                                           : edit.target == EditTarget::materialValue ? std::string_view(edit.property)
                                                                                      : "Frame";
            if (edit.target == EditTarget::clipName || edit.pad) {
                const int w = std::min(width, 320), row = std::min(42, height / 8);
                const int left = (width - w) / 2, bottom = (height - 5 * row) / 2;
                if (edit.pad) {
                    edit.padBounds = {left, bottom, w, 4 * row};
                    bitgui::HudControl({left, bottom + 4 * row, w, row})
                        .button(canvas, (!edit.property.empty() ? edit.property + "   "
                                         : edit.clipTime        ? "Clip frame   "
                                                                : "Movie frame   ") +
                                            edit.pad->value());
                    edit.pad->draw(canvas, edit.padBounds);
                } else {
                    const auto layout = SDL_HasScreenKeyboardSupport() ? bitgui::TextPad::Layout::native
                                                                       : bitgui::TextPad::Layout::identifier;
                    edit.namePad.draw(canvas, width, height, label, edit.text, edit.caret, "Create clip", layout);
                }
            } else if (edit.fields) {
                if (edit.picker)
                    edit.picker->draw(canvas, width, height);
                else
                    edit.fields->draw(canvas, width, edit.target == EditTarget::uv ? height / 2 : height,
                                      draftSize(edit));
            } else
                drawCalloutColumn(canvas, {edit.text, label}, width, top, 0, bitgui::CalloutAnchor::left,
                                  std::min(edit.target == EditTarget::materialValue ? 300 : 180, width - 24),
                                  bitgui::CalloutCaret{edit.caret}, true, x - 28);
        }
        if (clipDrop && transformMenu && overlayFonts.hasFont()) {
            const auto& choice = currentClipChoice();
            const int duration = choice.kind == ClipKind::skin
                                     ? skinClipRange(scene, choice).lastFrame
                                     : scene.clipDuration(clipSource(choice.name, choice.node));
            const int x = scale.x(*clipDrop);
            flushHud();
            canvas.rect(x, base + 4, std::max(3, std::min(width, scale.x(*clipDrop + duration)) - x), 8,
                        {.2f, .9f, .85f, .85f});
        }
        flushHud();
        if (navigator || transformMenu || projectNotes || bodyEditor)
            tips.begin();
        if (files && navigator && overlayFonts.hasFont()) {
            files->draw(*navigator, canvas, width, height, hudAccent, fileSearch);
        } else if (navigator && overlayFonts.hasFont())
            navigator->draw(
                canvas, width, height, navigatorModel(scene),
                [&](int node) {
                    return node == selected || std::any_of(secondarySelection.begin(), secondarySelection.end(),
                                                           [node](const auto& entry) { return entry.first == node; });
                },
                hudAccent);
    }
    if (renderView) {
        previewPlay(width, height).toggle(canvas, playing ? "Pause" : "Play", playing, "Toggle playback (Space)");
        previewClose(width, height).closeButton(canvas, "Return to editor (Esc or F12)");
    }
    if (showTimelineActions())
        timelineActionControl(width, height).disclosure(canvas, "Timeline", "Actions for this clip or key (Shift+K)");
    if (hasToolbar())
        viewportBar(width, height).draw(canvas, barInput.selecting(), hudAccent, showControlLabels, barHelp);
    if (panel == Button::window && timelineVisible && controlsVisible()) {
        if (windowPage == WindowPage::grid) {
            auto row = [&](SettingControl id) { return widget(id, width, height); };
            row(SettingControl::gridBack).choice(canvas, "< Window", false, true, true, "Return to window settings");
            row(SettingControl::showGrid)
                .toggle(canvas, "Show grid", grid.visible, "Hide or show the grid (H). Hidden grids do not snap.");
            row(SettingControl::preset).disclosure(canvas, grid.layout().label, "Cycle Origin, Room and Loft (P)");
            row(SettingControl::moveGrid).disclosure(canvas, "Move grid", "Drag in the XZ plane (M)");
            row(SettingControl::positionGrid)
                .disclosure(canvas, "Grid center", "Set world coordinates (E) | " + xyz(grid.center));
            row(SettingControl::resetGrid)
                .choice(canvas, "Reset center", false, false, true, "Return to the world origin (R)");
            row(SettingControl::vertexSnap)
                .toggle(canvas, "Snap vertices", grid.vertices, "Match a vertex to another vertex (V)");
            row(SettingControl::originSnap)
                .toggle(canvas, "Snap origins", grid.origins, "Snap to another node's origin (O)");
            row(SettingControl::gridSnap)
                .toggle(canvas, grid.intersections && !grid.visible ? "Grid snap paused" : "Snap grid",
                        grid.intersections, "Snap to grid intersections every 0.25 units (G)");
        } else if (windowPage == WindowPage::gizmos) {
            widget(SettingControl::back, width, height).button(canvas, "< Window");
            widget(SettingControl::move, width, height).toggle(canvas, "Move", gizmoTypes[0]);
            widget(SettingControl::rotate, width, height).toggle(canvas, "Rotate", gizmoTypes[1]);
            widget(SettingControl::scale, width, height).toggle(canvas, "Scale", gizmoTypes[2]);
        } else {
            widget(SettingControl::view, width, height)
                .disclosure(canvas, "View", "Directions, transform steps, HUD font and postprocessing (F9, V)");
            widget(SettingControl::showPhysics, width, height)
                .toggle(canvas, "Show physics controls", !hidePhysics, "Toggle physics controls (F9, B)");
            widget(SettingControl::handedness, width, height)
                .toggle(canvas, "Left-handed toolbar", leftHanded, "Mirror toolbar positions (F9, H)");
            widget(SettingControl::labels, width, height).toggle(canvas, "Show control labels", showControlLabels);
            widget(SettingControl::setup, width, height).button(canvas, "Gizmo setup >");
            widget(SettingControl::snap, width, height)
                .disclosure(canvas, "Grid & snap", "Grid presets, position and snap targets (F9, S)", grid.snaps());
            const auto& levels = renderer.msaa.supported();
            const auto index = std::find(levels.begin(), levels.end(), app.msaaSamples) - levels.begin();
            widget(SettingControl::aa, width, height)
                .slider(canvas, "AA " + sampleLabel(app.msaaSamples), int(index), int(levels.size()),
                        "Adjust antialiasing (F9, A)");
        }
    }
    if (panel && panel != Button::window && timelineVisible && (controlsVisible() || projectRunPanel())) {
        for (int i = 0; i < int(panelItems.size()); ++i) {
            const auto& item = panelItems[i];
            panelRow(i, width, height)
                .choice(canvas, item.label, i == panelChoice, false, bool(item.action), item.hint);
        }
    }
    if (gridMove) {
        tips.begin();
        drawCalloutColumn(canvas, {status}, width, height, 0, bitgui::CalloutAnchor::center, width - 100);
        previewClose(width, height).closeButton(canvas, "Cancel grid move (Esc)");
    }
    if (timelineVisible && (hasToolbar() || inlineEdit) && overlayFonts.hasFont()) {
        if (!status.empty())
            drawCalloutColumn(canvas, {status}, width, height, 0, bitgui::CalloutAnchor::right, width / 2);
#ifdef TOYFIX_WITH_SCHEME
        else if (!schemeStatus.empty())
            drawCalloutColumn(canvas, {schemeStatus}, width, height, 0, bitgui::CalloutAnchor::right, width / 2);
#endif
    }
    if (bodyEditor) {
        const auto cam = previewCamera(scene, frame, displayNavigation, float(width) / height);
        bodyEditor->layout(width, height, scene.worldPoses(frame).at(selected), cam);
        bodyEditor->draw(canvas, base + displayBar, bodyBadge, multiSelect);
    }
    if (transformMenu && overlayFonts.hasFont() && !(placingClip && clipDrop)) {
        transformMenu->setBottomInset(base);
        transformMenu->draw(canvas, width, height, hudAccent);
    }
    if (projectNotes && overlayFonts.hasFont()) {
        tips.begin();
        projectNotes->draw(canvas, width, height);
    }
    if (console.open && overlayFonts.hasFont()) {
        auto& consoleCanvas = overlayFonts.system ? *overlayFonts.system : canvas;
        flushHud();
        tips.begin();
        bitgui::Tooltips::Binding consoleTips(consoleCanvas, tips);
        console.draw(consoleCanvas, width, std::max(1, height - 42),
                     scene.language == ProjectLanguage::scheme ? "Plague Scheme" : "YAML");
        renderer.flushHud(consoleCanvas, space);
    } else
        flushHud();
#if defined(__linux__) && !defined(__ANDROID__)
    if (scenePicker) {
        tips.begin();
        scenePicker->draw(canvas, width, height);
        flushHud();
    }
#endif
    const auto& commands = panelCommands();
    for (int i = 0; i < int(commands.size()); ++i) {
        const auto bounds = commandBounds(i, int(commands.size()), width, height);
        bitgui::HudControl(bounds).button(canvas, commands[i].label);
        canvas.tooltip(bounds.x, bounds.y, bounds.width, bounds.height, commands[i].hint);
    }
    tips.draw(canvas, width, height);
    flushHud();
    swap();
}

} // namespace toyfix
