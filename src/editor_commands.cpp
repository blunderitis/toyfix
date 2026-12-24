#include "editor_session.hpp"

namespace toyfix {

std::string EditorSession::command(const std::string& command, const std::string& argument) {
    // Guard order is significant. Inspection remains available during modal edits.
    if (auto result = viewCommand(command, argument))
        return std::move(*result);
    if (scene.previewBaseNode >= 0)
        throw std::runtime_error("Leave base pose preview before editing");
    if (pendingDuplicate)
        throw std::runtime_error("Confirm or cancel duplicate placement first");
    if (selectionTransform || (transformMode && (command == "duplicate_mesh" || command == "repeat_duplicate" ||
                                                 command == "clear_parent" || command == "toggle_selection")))
        throw std::runtime_error("Finish the current transform first");
    if (auto result = dropCommand(command, argument))
        return std::move(*result);
    if (drop)
        throw std::runtime_error("Finish Test Drop first");
    if (auto result = runCommand(command, argument))
        return std::move(*result);
    if (auto result = geometryCommand(command, argument))
        return std::move(*result);
    if (auto result = behaviorCommand(command, argument))
        return std::move(*result);
    if (bodyEditor)
        throw std::runtime_error("Close the physics editor first");
    if (pathPreview)
        throw std::runtime_error("Leave spline preview before editing the project");
    if (auto result = scriptCommand(command, argument))
        return std::move(*result);
    if (transformMenu)
        throw std::runtime_error("Finish the menu choice first");
    if (inlineEdit)
        throw std::runtime_error("Finish the inline edit first");
    if (keyDrag || rangeDrag)
        throw std::runtime_error("Finish the timeline drag first");
    if (transformDragging || (editingMesh() && transformMode))
        throw std::runtime_error("Finish the mouse transform first");
    if (interactive && command == "set_playing") {
        if (run->skinOverride())
            throw std::runtime_error("Cannot toggle playback during a skin override");
        if (playing != (argument == "true"))
            togglePlayback();
        return state();
    }
    if (interactive)
        throw std::runtime_error("Exit Interactive mode before issuing scene commands");
    if (auto result = documentCommand(command, argument))
        return std::move(*result);
    static constexpr std::string_view clipEditorCommands[] = {"save_scene",
                                                              "set_frame",
                                                              "set_playing",
                                                              "close_clip",
                                                              "open_clip",
                                                              "create_clip",
                                                              "key_clip_pose",
                                                              "move_pose_key",
                                                              "remove_pose_key",
                                                              "set_key_interpolation",
                                                              "key_material_property",
                                                              "remove_material_key",
                                                              "set_palette_swatch",
                                                              "register_image"};
    if ((scene.previewClip || previewSkin) && std::find(std::begin(clipEditorCommands), std::end(clipEditorCommands),
                                                        command) == std::end(clipEditorCommands))
        closeClip();
    clearKeyEditTarget();
    finishViewGesture();
    if (auto result = sceneCommand(command, argument))
        return std::move(*result);
    if (auto result = clipCommand(command, argument))
        return std::move(*result);
    if (auto result = materialCommand(command, argument))
        return std::move(*result);
    if (auto result = movieCommand(command, argument))
        return std::move(*result);
    if (auto result = objectCommand(command, argument))
        return std::move(*result);
    throw std::runtime_error("Unknown ToyFix command");
}

std::string EditorSession::finishSceneCommand() {
    if (navigator) {
        navigator->refresh(activeTree());
        redraw = true;
    }
    return state();
}

int EditorSession::commandNode(const std::string& name) const {
    const auto it =
        std::find_if(scene.objects.begin(), scene.objects.end(), [&](const Object& o) { return o.name == name; });
    if (it == scene.objects.end())
        throw std::runtime_error("Unknown node: " + name);
    return int(it - scene.objects.begin());
}

std::optional<std::string> EditorSession::viewCommand(const std::string& command, const std::string& argument) {
#ifdef __ANDROID__
    if (command == "paired_selection" || command == "paired_rename") {
        std::istringstream input(argument);
        std::string token, expected, name;
        long long deadline = 0;
        input >> token >> deadline;
        auto now =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
                .count();
        if (pairing.token.empty() || token != pairing.token || now >= deadline)
            throw std::runtime_error("Pairing or request expired");
        if (command == "paired_rename") {
            if (interactive || !canNavigateViewport() || editingMesh() || !secondarySelection.empty() ||
                groupSelected || selected < 0 || !(input >> std::quoted(expected) >> std::quoted(name)) ||
                scene.objects[selected].name != expected)
                throw std::runtime_error("Select the expected single object in Object mode first");
            renameNode(selected, name);
        }
        return std::string("{\"selected\":") + (selected < 0 ? "null" : jsonString(scene.objects[selected].name)) + "}";
    }
#endif
    if (command == "get_state")
        return state();
    if (command == "capture_viewport") {
        CaptureRequest capture{argument, {}};
        present(std::max(0, lastRunFrame), &capture);
        if (capture.result.empty())
            throw std::runtime_error("Restore the minimized window before capturing");
        return capture.result;
    }
    if (command == "capture_render") {
        if (scene.previewClip || previewSkin || run || pathPreview || drop || transformMode)
            throw std::runtime_error("Return to the movie before capturing a render");
        const auto display = bitgui::DisplaySpace::fromWindow(window);
        const auto area = fit(scene, display.pixelWidth, display.pixelHeight, 0);
        redraw = true;
        renderer.draw(frame, area, RenderPass::scene, {}, -1, 0, false, nullptr, 0, nullptr,
                      {display.pixelWidth, display.pixelHeight}, nullptr, nullptr, true, nullptr, nullptr, true);
        return live::capture(control.mailbox(), argument, area.x, area.y, area.width, area.height);
    }
    if (command == "end_spline_preview") {
        if (!pathPreview)
            throw std::runtime_error("No active spline preview");
        pathPreview.reset();
        redraw = true;
        return state();
    }
    if (gridMove)
        throw std::runtime_error("Finish moving the grid first");
    if (command == "get_grid" || command == "set_grid") {
        if (command == "set_grid") {
            if (!canNavigateViewport())
                throw std::runtime_error("Finish the current edit first");
            auto draft = grid;
            std::istringstream input(argument);
            input.imbue(std::locale::classic());
            std::string field;
            if (argument.empty())
                throw std::runtime_error("Specify at least one grid setting");
            while (input >> field) {
                if (field == "preset") {
                    std::string name;
                    input >> name;
                    draft.select(name);
                } else if (field == "center")
                    input >> draft.center[0] >> draft.center[1] >> draft.center[2];
                else if (field == "visible")
                    input >> draft.visible;
                else if (field == "vertices")
                    input >> draft.vertices;
                else if (field == "origins")
                    input >> draft.origins;
                else if (field == "intersections")
                    input >> draft.intersections;
                else
                    throw std::runtime_error("Unknown grid setting");
                if (!input)
                    throw std::runtime_error("Invalid grid setting: " + field);
            }
            grid = draft;
            redraw = true;
        }
        std::ostringstream result;
        result.imbue(std::locale::classic());
        result.precision(std::numeric_limits<float>::max_digits10);
        const auto& layout = grid.layout();
        result << std::boolalpha << "{\"preset\":" << jsonString(layout.name) << ",\"center\":[" << grid.center[0]
               << ',' << grid.center[1] << ',' << grid.center[2] << "],\"visible\":" << grid.visible
               << ",\"spacing\":" << grid.spacing << ",\"width\":" << layout.halfWidth * 2
               << ",\"depth\":" << layout.halfDepth * 2 << ",\"vertices\":" << grid.vertices
               << ",\"origins\":" << grid.origins << ",\"intersections\":" << grid.intersections << '}';
        return result.str();
    }
    return std::nullopt;
}

std::optional<std::string> EditorSession::dropCommand(const std::string& command, const std::string& argument) {
    if (command == "test_drop" || command == "set_drop_bone" || command == "keep_drop" || command == "cancel_drop" ||
        command == "set_release_cue") {
        if (run || pathPreview || bodyEditor || inlineEdit || transformMenu || transformMode)
            throw std::runtime_error("Finish the current edit first");
        if (command == "set_drop_bone") {
            if (!drop)
                throw std::runtime_error("Start Test Drop first");
            std::istringstream input(argument);
            std::string name;
            bool separate;
            if (!(input >> std::quoted(name) >> separate))
                throw std::runtime_error("Specify a bone and its separate setting");
            const auto& bones = drop->skin->skeleton;
            auto it = std::find_if(bones.begin(), bones.end(), [&](const auto& b) { return b.name == name; });
            if (it == bones.end())
                throw std::runtime_error("Unknown bone: " + name);
            setDropBone(size_t(it - bones.begin()), separate);
            redraw = true;
        } else if (command == "keep_drop") {
            if (!drop)
                throw std::runtime_error("Start Test Drop first");
            int sample = std::stoi(argument);
            if (sample < -1 || sample >= int(drop->poses.size()))
                throw std::runtime_error("Drop sample outside preview");
            if (sample >= 0)
                drop->sample = sample;
            keepDrop(sample >= 0);
        } else if (command == "cancel_drop") {
            drop.reset();
            redraw = true;
        } else {
            if (drop)
                throw std::runtime_error("Finish Test Drop first");
            std::istringstream input(argument);
            std::string name;
            input >> std::quoted(name);
            int node = physicsTarget(name);
            if (command == "test_drop") {
                if (hidePhysics)
                    throw std::runtime_error("Enable Show physics controls for Test Drop");
                startDrop(node);
                return std::string("{\"bodies\":") + std::to_string(drop->rig.parts.size()) +
                       ",\"samples\":" + std::to_string(drop->poses.size()) + "}";
            }
            std::string kind, contact;
            int at;
            input >> kind;
            if (kind == "clear")
                setRelease(node, {});
            else if (kind == "frame" && input >> at && at >= scene.start && at <= scene.end)
                setRelease(node, ReleaseCue{at - scene.start, {}});
            else if (kind == "contact" && input >> std::quoted(contact) && !contact.empty())
                setRelease(node, ReleaseCue{-1, contact});
            else
                throw std::runtime_error("Invalid release cue");
        }
        return state();
    }
    return std::nullopt;
}

std::optional<std::string> EditorSession::runCommand(const std::string& command, const std::string& argument) {
    if (command == "get_physics_world" || command == "set_simulation_speed") {
        if (command == "set_simulation_speed") {
            if (run || bodyEditor || inlineEdit || transformMode || pathPreview)
                throw std::runtime_error("Finish the current edit or run first");
            setWorldSpeed(std::stod(argument));
        }
        const auto spec = interactionSpec();
        const bool generated = std::any_of(scene.objects.begin(), scene.objects.end(),
                                           [](const Object& o) { return o.skin && o.skin->autoRagdoll; });
        std::ostringstream result;
        result << "{\"speed\":" << spec.physicsSpeed << ",\"engine\":"
               << (spec.physics.empty() && !generated
                       ? "null"
                       : jsonString(physicsEngineName(spec.effectiveEngine(physicsOverride, generated))))
               << '}';
        return result.str();
    }
    if (command == "start_interactive" || command == "stop_interactive" || command == "tap_node" ||
        command == "pause_interactive" || command == "step_interactive" || command == "restart_interactive") {
        if (bodyEditor || inlineEdit || transformMenu || transformMode || pathPreview || keyDrag || rangeDrag)
            throw std::runtime_error("Finish the current edit first");
        if (command == "start_interactive") {
            if (run || editingMesh() || renderView)
                throw std::runtime_error("Return to Object mode before starting");
            bool record, paused;
            std::istringstream input(argument);
            if (!(input >> record >> paused))
                throw std::runtime_error("Expected recording and pause options");
            enterInteractive(record, true);
            try {
                if (paused)
                    setPaused(true);
            } catch (...) {
                exitInteractive();
                throw;
            }
            return state();
        }
        if (!run)
            throw std::runtime_error("Start Interactive first");
        if (command == "stop_interactive") {
            if (recordingRun() && argument == "keep") {
                if (!run->recordedTake())
                    throw std::runtime_error("Record rigid body samples before keeping a take");
                std::string name;
                keepRecording(&name);
                auto result = state();
                result.pop_back();
                return result + ",\"kept_take\":" + jsonString(name) + "}";
            }
            if (recordingRun() && argument != "discard")
                throw std::runtime_error("Choose keep or discard for the recording");
            if (!recordingRun() && argument == "keep")
                throw std::runtime_error("This run is not recording");
            exitInteractive();
        } else if (command == "pause_interactive")
            setPaused(argument == "1");
        else if (command == "step_interactive") {
            constexpr int maxTicksPerRequest = 240;
            const int steps = std::stoi(argument);
            if (steps < 1 || steps > maxTicksPerRequest)
                throw std::runtime_error("Choose 1 to 240 ticks");
            advanceTicks(steps);
        } else if (command == "restart_interactive") {
            if (recordingRun() && argument != "1")
                throw std::runtime_error("Restart discards the recording. Set discard_recording to true");
            const bool paused = bool(interactivePause);
            restartInteractive(true);
            if (paused)
                setPaused(true);
        } else {
            const auto node = commandNode(argument);
            const bool paused = bool(interactivePause);
            if (paused)
                restorePausedPoses(true);
            try {
                pressRunNode(node, true);
                run->release(frame);
            } catch (...) {
                if (paused)
                    pauseCurrentRun();
                throw;
            }
            if (paused)
                pauseCurrentRun();
        }
        return state();
    }
    return std::nullopt;
}

std::optional<std::string> EditorSession::geometryCommand(const std::string& command, const std::string& argument) {
    if (command == "get_take") {
        std::istringstream input(argument);
        std::string name;
        int sample;
        if (!(input >> std::quoted(name) >> sample))
            throw std::runtime_error("Expected a take and sample");
        return live::takeData(scene, name, sample);
    }
    if (command == "get_pose_keys") {
        std::istringstream input(argument);
        std::string clip;
        input >> std::quoted(clip);
        return live::poseKeys(scene, clip);
    }
    if (command == "get_mesh_geometry" || command == "get_mesh_uvs")
        return live::meshData(scene.objects[commandNode(argument)], command == "get_mesh_uvs");
    if (command == "get_spline_points")
        return live::splineData(scene, commandNode(argument), frame);
    if (command == "set_vertex_pivot") {
        if (!canNavigateViewport() || transformMode || keyDrag || rangeDrag || pathPreview)
            throw std::runtime_error("Finish the current edit first");
        std::istringstream input(argument);
        std::string name, target;
        if (!(input >> std::quoted(name) >> target) || (target != "orbit" && target != "origin"))
            throw std::runtime_error("Expected a mesh and orbit or origin");
        const int node = commandNode(name);
        MeshSelection vertices;
        while (!(input >> std::ws).eof()) {
            unsigned id;
            if (!(input >> id))
                throw std::runtime_error("Expected vertex IDs");
            vertices.insert(id);
        }
        if (vertices.empty()) {
            if (!editingMesh() || selected != node)
                throw std::runtime_error("Specify vertices or select them in vertex mode");
            vertices = vertexOverlay.selection;
        }
        setVertexPivot(node, vertices, target == "origin");
        return state();
    }
    if (command == "leave_vertex_mode" || command == "select_vertices" || command == "transform_vertices" ||
        command == "set_vertex_positions") {
        if (run || pathPreview || transformMode || editStrip >= 0 || scene.previewClip || previewSkin || bodyEditor ||
            inlineEdit || transformMenu || keyDrag || rangeDrag)
            throw std::runtime_error("Finish the current edit and return to the movie first");
        if (command == "leave_vertex_mode") {
            leaveMeshEdit();
            redraw = true;
            return state();
        }
        std::istringstream input(argument);
        input.imbue(std::locale::classic());
        std::string name;
        unsigned count;
        if (!(input >> std::quoted(name) >> count))
            throw std::runtime_error("Expected a mesh and vertex IDs");
        int node = commandNode(name);
        auto& object = scene.objects.at(node);
        if (object.batches.empty())
            throw std::runtime_error("Expected a mesh");
        MeshSelection points;
        std::vector<unsigned> ids;
        for (unsigned i = 0; i < count; ++i) {
            unsigned id;
            if (!(input >> id) || !points.insert(id).second)
                throw std::runtime_error("Invalid vertex list");
            ids.push_back(id);
        }
        if (command == "select_vertices") {
            if (count)
                meshSelectionCenter(object, points);
            selectNode(node, false, false);
            toggleVertexMode();
            vertexOverlay.selection = std::move(points);
            if (count)
                vertexOverlay.cursor = ids.back();
        } else {
            if (count == 0 && editingMesh() && selected == node)
                points = vertexOverlay.selection;
            Object changed = object;
            if (live::editVertices(changed, input, ids, points, command == "set_vertex_positions")) {
                renderer.prepareMesh(changed);
                history.record(scene.objects);
                object = std::move(changed);
            }
        }
        redraw = true;
        return state();
    }
    if (command == "get_transform" || command == "set_transform" || command == "apply_transform" ||
        command == "transform_selection") {
        if (run || pathPreview || transformMode || editingMesh() || editStrip >= 0 || scene.previewClip || previewSkin)
            throw std::runtime_error("Inspect transforms in Object mode on the movie timeline");
        std::istringstream input(argument);
        input.imbue(std::locale::classic());
        std::string name;
        if (command != "get_transform" && (inlineEdit || transformMenu || bodyEditor || keyDrag || rangeDrag))
            throw std::runtime_error("Finish the current edit first");
        const bool selection = command == "transform_selection";
        if (!selection && !(input >> std::quoted(name)))
            throw std::runtime_error("Expected a node name");
        const int target = selection ? -1 : commandNode(name);
        auto transform = selection ? NodeTransform{} : nodeTransform(scene, target, frame);
        if (command == "apply_transform") {
            std::string part;
            input >> part;
            auto option = std::find_if(std::begin(applyOptions), std::end(applyOptions),
                                       [&](auto item) { return part == item.token; });
            if (option == std::end(applyOptions) || !(input >> std::ws).eof())
                throw std::runtime_error("Expected scale, rotation, rotation_scale, location or all");
            applyTransform({target}, option->part);
            playing = false;
            transform = nodeTransform(scene, target, frame);
        } else if (command == "set_transform" || selection) {
            auto next = transform.values;
            bool changed = false;
            std::string field;
            while (input >> field) {
                auto v = field == "position"   ? &next.translate
                         : field == "rotation" ? &next.rotate
                         : field == "scale"    ? &next.scale
                                               : nullptr;
                if (!v || !(input >> (*v)[0] >> (*v)[1] >> (*v)[2]))
                    throw std::runtime_error("Expected position, rotation or scale and three numbers");
                changed = true;
            }
            if (!changed)
                throw std::runtime_error("Specify position, rotation or scale");
            if (selection) {
                transformSelection(next);
                playing = false;
                return state();
            }
            setNodeTransform(target, transform, next);
            playing = false;
            transform = nodeTransform(scene, target, frame);
        }
        std::ostringstream result;
        result.imbue(std::locale::classic());
        result.precision(std::numeric_limits<float>::max_digits10);
        const auto& node = scene.objects[target];
        result << "{\"name\":" << jsonString(name)
               << ",\"parent\":" << (node.parent < 0 ? "null" : jsonString(scene.objects[node.parent].name));
        auto vector = [&](const char* key, const std::optional<MeshPoint>& value) {
            result << ',' << jsonString(key) << ':';
            if (!value)
                result << "null";
            else
                result << '[' << (*value)[0] << ',' << (*value)[1] << ',' << (*value)[2] << ']';
        };
        vector("position", transform.values.translate);
        vector("rotation", transform.hasRotation ? std::optional<MeshPoint>(transform.values.rotate) : std::nullopt);
        vector("scale", transform.values.scale);
        vector("size", transform.scaledSize(transform.values.scale));
        result << ",\"read_only_reason\":" << jsonString(transform.readOnly) << '}';
        return result.str();
    }
    return std::nullopt;
}

std::optional<std::string> EditorSession::behaviorCommand(const std::string& command, const std::string& argument) {
    if (command == "set_tap_clip") {
        if (run || pathPreview || bodyEditor || inlineEdit || transformMenu || keyDrag || rangeDrag)
            throw std::runtime_error("Finish the current edit first");
        std::istringstream input(argument);
        std::string source, target, clip;
        if (!(input >> std::quoted(source) >> std::quoted(target) >> std::quoted(clip)) || !(input >> std::ws).eof() ||
            target.empty() != clip.empty())
            throw std::runtime_error("Specify both a target and a clip, or omit both to clear");
        if (target.empty())
            setTap(commandNode(source), {});
        else
            setTap(commandNode(source), TapClip{commandNode(target), clip});
        return state();
    }
    if (command == "set_look_at" || command == "set_follow_position") {
        std::string owner, target;
        std::istringstream input(argument);
        if (!(input >> std::quoted(owner) >> std::quoted(target)) || !(input >> std::ws).eof())
            throw std::runtime_error("Expected a node and a target");
        if (drop || inlineEdit || transformMenu)
            throw std::runtime_error("Finish the current edit first");
        setTracking(commandNode(owner), command == "set_follow_position", target.empty() ? -1 : commandNode(target));
        return state();
    }
    if (command == "get_shader_info" || command == "get_behavior") {
        std::istringstream input(argument);
        std::string name;
        input >> std::quoted(name);
        if (command == "get_shader_info")
            return "{\"shader_info\":" + jsonString(shaderDetails(commandNode(name))) + "}";
        return "{\"behavior\":" + jsonString(behavior(commandNode(name), true)) + "}";
    }
    if (command == "set_body_properties") {
        if (hidePhysics || !physicsSelection() || editingMesh() || editStrip >= 0 || run || scene.previewClip ||
            pathPreview || transformMode || bodyEditor || inlineEdit || transformMenu || keyDrag || rangeDrag)
            throw std::runtime_error("Select meshes in Object mode with physics enabled");
        auto editor = makeBodyEditor(selectedNodes());
        std::istringstream input(argument);
        input.imbue(std::locale::classic());
        std::string key;
        if (!(input >> key))
            throw std::runtime_error("Specify friction, bounce or density");
        do {
            float value;
            if (!(input >> value))
                throw std::runtime_error("Expected a numeric body property");
            editor.selection.edit([&](BodyDraft& t) {
                if (t.draft.body == "none")
                    throw std::runtime_error("Assign a body to " + t.name + " first");
                if (key == "friction")
                    t.draft.friction = value;
                else if (key == "bounce")
                    t.draft.restitution = value;
                else if (key == "density")
                    t.draft.density = value;
                else
                    throw std::runtime_error("Unknown body property");
            });
        } while (input >> key);
        applyBodies(editor);
        bodyBadgeNode = -1;
        return state();
    }
    if (command == "get_body" || command == "set_body") {
        std::istringstream input(argument);
        std::string name;
        input >> std::quoted(name);
        int node = physicsTarget(name);
        auto editor = makeBodyEditor({node});
        auto b = editor.selection.active().draft;
        if (command == "set_body") {
            if (bodyEditor || run || scene.previewClip || pathPreview || transformMode)
                throw std::runtime_error("Finish the current edit before setting physics");
            auto before = b;
            b = BodySettings::read(input);
            if (!b.sensorOverride && b.body != "none")
                b.sensorOverride = before.sensorOverride;
            b.inheritExtraBox(before);
            b.inheritDynamicMotion(before);
            editor.selection.edit([&](BodyDraft& target) { target.draft = b; });
            applyBodies(editor);
            bodyBadgeNode = -1;
        }
        std::ostringstream result;
        result << "{\"body\":" << jsonString(b.body) << ",\"shape\":"
               << jsonString(std::array<std::string, 5>{"box", "sphere", "capsule", "cylinder", "plane"}[int(b.shape)])
               << ",\"size\":[" << b.size[0] << ',' << b.size[1] << ',' << b.size[2]
               << "],\"friction\":" << b.effectiveFriction() << ",\"bounce\":" << b.effectiveRestitution()
               << ",\"density\":" << b.effectiveDensity() << ",\"sensor\":" << (b.isSensor() ? "true" : "false")
               << ",\"local_push\":" << (b.localPush ? "true" : "false") << ",\"push\":[";
        auto push = b.push.value_or(BodySettings::Vector{});
        result << push[0] << ',' << push[1] << ',' << push[2] << ']';
        auto vector = [&](const char* key, const std::optional<BodySettings::Vector>& value) {
            const auto v = value.value_or(BodySettings::Vector{});
            result << ",\"" << key << "\":[" << v[0] << ',' << v[1] << ',' << v[2] << ']';
        };
        result << ",\"extra_box\":";
        if (b.extraBox) {
            const auto& box = *b.extraBox;
            result << '[' << box.size[0] << ',' << box.size[1] << ',' << box.size[2] << ',' << box.offset[0] << ','
                   << box.offset[1] << ',' << box.offset[2] << ']';
        } else
            result << "[]";
        vector("velocity", b.velocity);
        vector("angular_velocity", b.angularVelocity);
        vector("linear_factor", b.linearFactor.value_or(BodySettings::freeAxes));
        vector("angular_factor", b.angularFactor.value_or(BodySettings::freeAxes));
        result << '}';
        return result.str();
    }
    return std::nullopt;
}

std::optional<std::string> EditorSession::scriptCommand(const std::string& command, const std::string& argument) {
    if (command == "eval_project") {
        if (!projectScript)
            throw std::runtime_error("The project has no selected language");
        auto reply = projectScript->submit(argument, run.get(), frame);
        redraw = true;
        return std::string("{\"output\":") + jsonString(reply.text) +
               ",\"incomplete\":" + (reply.incomplete ? "true}" : "false}");
    }
    if (command == "inspect_rules") {
        if (!run || !interactivePause)
            throw std::runtime_error("Pause an Interactive run with P first");
        return run->inspectRules();
    }
    if (command == "get_record_set") {
        loadRecordSet();
        const auto& choice = recordHud ? draftRecordSet : scene.recordSet;
        const auto enabled = candidates.resolve(choice);
        std::string result = std::string("{\"mode\":") + (choice ? "\"custom\"" : "\"automatic\"") + ",\"nodes\":[";
        bool comma = false;
        for (const auto& [node, reason] : candidates.reasons) {
            if (std::exchange(comma, true))
                result += ',';
            result += "{\"name\":" + jsonString(node) + ",\"reason\":" + jsonString(reason) +
                      ",\"enabled\":" + (enabled.count(node) ? "true" : "false") + "}";
        }
        return result + "]}";
    }
    return std::nullopt;
}

std::optional<std::string> EditorSession::documentCommand(const std::string& command, const std::string& argument) {
    if (command == "undo" || command == "redo") {
        const bool redo = command == "redo";
        finishViewGesture();
        if (redo ? !history.canRedo() : !history.canUndo())
            throw std::runtime_error(redo ? "Nothing to redo" : "Nothing to undo");
        stepHistory(redo, true);
        return state();
    }
    if (command == "open_scene" || command == "new_scene") {
        if (isDirty())
            throw std::runtime_error("Save the current scene before opening another");
        auto request = command == "new_scene" ? newDocument() : DocumentRequest{fs::absolute(fs::u8path(argument))};
        auto candidate = std::make_unique<EditorProject>(request);
        const auto& target = candidate->renderer.scene;
        const auto& editor = target.editor;
        const auto state =
            previewState(target, request.untitled ? fs::path{} : request.path, editor.frame, false,
                         editorSelection(target), editor.navigation, editor.group, false, candidate->files.packed());
        finishSwitch(std::move(request), std::move(candidate));
        return state;
    }
    if (command == "collect_project") {
        if (argument.empty())
            throw std::runtime_error("Choose a destination folder");
        return std::string("{\"scene\":") + jsonString(collect(fs::u8path(argument)).u8string()) + "}";
    }
    if (command == "set_project_notes") {
        setNotes(fs::u8path(argument));
        return state();
    }
    return std::nullopt;
}

std::optional<std::string> EditorSession::sceneCommand(const std::string& command, const std::string& argument) {
    if (command == "set_postprocessing") {
        setEffect(fs::u8path(argument));
        return state();
    }
    if (command == "set_render_range") {
        std::istringstream input(argument);
        int first, end;
        if (!(input >> first >> end) || first < scene.start || first > end || end > scene.end)
            throw std::runtime_error("Expected an ordered frame range inside the movie");
        setRenderRange({first - scene.start, end - scene.start});
        return state();
    }
    if (command == "rename_node" || command == "add_empty" || command == "set_parent" || command == "set_light" ||
        command == "set_dimensions" || command == "set_smooth_shading" || command == "set_spline_point" ||
        command == "add_spline_point") {
        if (editingMesh() || transformMode || editStrip >= 0 || scene.previewKey)
            throw std::runtime_error("Finish the current edit and return to Object mode first");
        std::istringstream input(argument);
        input.imbue(std::locale::classic());
        std::string name, other;
        if (!(input >> std::quoted(name)))
            throw std::runtime_error("Expected a node name");
        if (command == "add_empty" || command == "add_spline_point") {
            Object object;
            object.poses = {identityMatrix};
            if (command == "add_empty") {
                object.name = name;
                if (input >> std::quoted(other))
                    object.parent = commandNode(other);
            } else {
                object.parent = commandNode(name);
                if (!scene.objects[object.parent].spline || !(input >> std::quoted(object.name)))
                    throw std::runtime_error("Expected a spline and new point name");
                const auto point = live::readPoint(input);
                std::copy(point.begin(), point.end(), object.poses[0].begin() + 12);
            }
            insertNode(std::move(object));
            if (navigator)
                navigator->refresh(activeTree());
            return state();
        }
        int node = commandNode(name);
        if (command == "rename_node") {
            if (!(input >> std::quoted(other)))
                throw std::runtime_error("Expected a new node name");
            renameNode(node, other);
        } else if (command == "set_parent") {
            if (!(input >> std::quoted(other)))
                throw std::runtime_error("Expected a parent name");
            const int parent = commandNode(other);
            if (scene.objects[node].parent == parent)
                return state();
            const auto spec = interactionSpec();
            if (spec.colliderFor(scene.objects[node]))
                throw std::runtime_error("Remove the physics body before parenting this mesh");
            auto before = scene.objects;
            node = setParentAtFrame(scene, node, parent, frame);
            history.record(std::move(before));
            selectNode(node, false, false);
            bodyBadgeNode = -1;
            clearStripSelection();
            refreshTracks();
            redraw = true;
        } else if (command == "set_light") {
            if (!scene.objects[node].light)
                throw std::runtime_error("Expected a light");
            auto light = *scene.objects[node].light;
            while (input >> other) {
                if (other == "color")
                    light.color = live::readPoint(input);
                else if (other == "intensity")
                    input >> light.intensity;
                else if (other == "spot_degrees")
                    input >> light.spotDegrees;
                else if (other == "area_width")
                    input >> light.areaSize[0];
                else if (other == "area_height")
                    input >> light.areaSize[1];
                else
                    throw std::runtime_error("Unknown light property");
                if (!input)
                    throw std::runtime_error("Invalid light value");
            }
            setLight(node, light);
        } else if (command == "set_smooth_shading") {
            bool smooth;
            if (!(input >> smooth))
                throw std::runtime_error("Expected shading mode");
            setSmoothShading(node, smooth);
        } else {
            if (command == "set_spline_point") {
                int point;
                if (!(input >> point) || point < 0)
                    throw std::runtime_error("Expected a point index");
                node = live::splinePoint(scene, node, point);
            }
            const auto transform = nodeTransform(scene, node, frame);
            auto next = transform.values;
            auto xyz = live::readPoint(input);
            if (command == "set_dimensions") {
                if (!transform.meshSize)
                    throw std::runtime_error("Expected a mesh");
                for (int i = 0; i < 3; ++i) {
                    const float size = (*transform.meshSize)[i];
                    if (size > 0)
                        next.scale[i] = xyz[i] / size;
                    else if (xyz[i] != 0)
                        throw std::runtime_error("Flat axes must have size zero");
                }
            } else
                next.translate = xyz;
            setNodeTransform(node, transform, next);
        }
        if (navigator)
            navigator->refresh(activeTree());
        return state();
    }
    if (command == "set_frame_rate") {
        setFrameRate(argument);
        return state();
    }
    if (command == "set_resolution") {
        std::istringstream input(argument);
        int width, height;
        if (!(input >> width >> height) || !(input >> std::ws).eof())
            throw std::runtime_error("Expected width and height in pixels");
        setResolution(width, height);
        return state();
    }
    if (command == "save_scene" || command == "save_scene_as") {
        if (command == "save_scene_as") {
            auto destination = fs::absolute(fs::u8path(argument)).lexically_normal();
            if (SDL_strcasecmp(destination.extension().u8string().c_str(), ".toyfix") != 0 ||
                projectExists(destination))
                throw std::runtime_error("Choose a new .toyfix filename");
            save(destination);
        } else
            save();
        return state();
    }
    return std::nullopt;
}

std::optional<std::string> EditorSession::clipCommand(const std::string& command, const std::string& argument) {
    if (command == "set_record_set") {
        loadRecordSet();
        RecordSet choice;
        std::istringstream args(argument);
        std::string mode, name;
        args >> mode;
        if (mode == "custom") {
            choice.emplace();
            while (!(args >> std::ws).eof()) {
                if (!(args >> std::quoted(name)))
                    throw std::runtime_error("Invalid recording target");
                choice->insert(name);
            }
        } else if (mode != "automatic" || !(args >> std::ws).eof())
            throw std::runtime_error("Expected automatic or custom");
        applyRecordSet(choice);
    } else if (command == "bake_ragdoll_take") {
        std::istringstream input(argument);
        std::string name;
        int at;
        if (!(input >> std::quoted(name) >> at) || !validNewNodeName(name) || at < scene.start || at >= scene.end ||
            scene.hasClip(name))
            throw std::runtime_error("Expected a new take name and a trigger frame before the movie ends");
        Scene movie = scene;
        const int impact = bakeRagdollMovie(movie, renderer, workingScene, physicsOverride, name, at - scene.start);
        history.record(scene.objects, -1, {}, {}, {}, scene.sequence);
        scene.objects.swap(movie.objects);
        std::swap(scene.sequence, movie.sequence);
        playing = false;
        refreshTracks();
        redraw = true;
        return std::string("{\"breakaway_frame\":") + (impact < 0 ? "null" : std::to_string(impact)) + "}";
    } else if (command == "move_pose_key" || command == "remove_pose_key" || command == "set_key_interpolation") {
        std::istringstream input(argument);
        std::string clip;
        int at;
        if (!(input >> std::quoted(clip) >> at))
            throw std::runtime_error("Expected a clip and local frame");
        const int key = live::keyIndex(scene, clip, at);
        if (command == "remove_pose_key")
            erasePoseKey(clip, key);
        else if (command == "move_pose_key") {
            int to;
            if (!(input >> to))
                throw std::runtime_error("Expected destination frame");
            moveLocalKey(clip, key, to);
        } else {
            std::string mode;
            if (!(input >> mode) || (mode != "linear" && mode != "hold" && mode != "smooth"))
                throw std::runtime_error("Expected linear, smooth or hold");
            editPoseClip(clip, [&](AnimationClip& data) {
                // Expand imported clip-wide easing before overriding just one segment.
                if (data.smooth) {
                    for (auto& k : data.keys)
                        if (k.interpolation == KeyInterpolation::linear)
                            k.interpolation = KeyInterpolation::smooth;
                    data.smooth = false;
                }
                data.keys[key].interpolation = mode == "linear" ? KeyInterpolation::linear
                                               : mode == "hold" ? KeyInterpolation::hold
                                                                : KeyInterpolation::smooth;
            });
        }
        return live::poseKeys(scene, clip);
    } else if (command == "key_clip_pose") {
        std::istringstream input(argument);
        input.imbue(std::locale::classic());
        std::string clip;
        int local;
        AnimationKey key;
        if (!(input >> std::quoted(clip) >> local) || !scene.clips.count(clip) || local < 0 || local > last)
            throw std::runtime_error("Expected a pose clip and a local frame inside the movie duration");
        for (auto* values : {&key.translate, &key.rotate, &key.scale})
            for (auto& v : *values)
                if (!(input >> v) || !std::isfinite(v) || (values == &key.scale && v <= 0))
                    throw std::runtime_error("Invalid pose transform");
        key.frame = static_cast<int>(std::lround(local * 1000.0 / scene.fps));
        storePoseKey(clip, key, true);
        redraw = true;
    } else if (command == "inspect_camera") {
        if (!argument.empty() && scene.cameraNode(argument) < 0)
            throw std::runtime_error("Unknown inspection camera");
        inspectCamera(argument);
        redraw = true;
    } else if (command == "create_clip") {
        createClip(argument);
    } else if (command == "create_material_clip") {
        std::istringstream input(argument);
        std::string name, material;
        if (!(input >> std::quoted(name) >> std::quoted(material)) || material.empty())
            throw std::runtime_error("Expected a clip and material");
        createClip(name, material);
    } else if (command == "open_clip") {
        if (!scene.hasClip(argument))
            throw std::runtime_error("Unknown clip");
        openSource(clipSource(argument, selected));
    } else if (command == "close_clip") {
        closeClip();
    } else if (command == "place_clip") {
        std::istringstream input(argument);
        std::string name, node;
        int at;
        if (!(input >> std::quoted(name) >> std::quoted(node) >> at) || at < scene.start || at > scene.end)
            throw std::runtime_error("Expected a clip, target and movie frame");
        int target = -1;
        for (size_t i = 0; i < scene.objects.size(); ++i)
            if (scene.objects[i].name == node)
                target = static_cast<int>(i);
        placeClip(name, target, at - scene.start);
    } else if (command == "remove_placement") {
        strips = timelineStrips(scene);
        const int row = std::stoi(argument);
        if (row < 0 || row >= int(strips.size()) ||
            (strips[row].source != StripSource::placed && strips[row].source != StripSource::skin))
            throw std::runtime_error("Choose a placed strip");
        stripSelection = row;
        removeSelectedPlacement();
        redraw = true;
    } else if (command == "move_clip") {
        std::istringstream input(argument);
        int index, at;
        strips = timelineStrips(scene);
        if (!(input >> index >> at) || index < 0 || index >= static_cast<int>(strips.size()) || at < scene.start ||
            at > scene.end)
            throw std::runtime_error("Invalid strip index or movie frame");
        if (at - scene.start != strips[index].first && !moveStrip(index, at - scene.start - strips[index].first))
            throw std::runtime_error(status);
    } else {
        return std::nullopt;
    }
    return finishSceneCommand();
}

std::optional<std::string> EditorSession::materialCommand(const std::string& command, const std::string& argument) {
    if (command == "set_corner_uv" || command == "get_corner_uv") {
        std::istringstream input(argument);
        input.imbue(std::locale::classic());
        std::string name;
        size_t batch, corner;
        if (!(input >> std::quoted(name) >> batch >> corner))
            throw std::runtime_error("Expected mesh, batch and corner");
        auto node =
            std::find_if(scene.objects.begin(), scene.objects.end(), [&](const Object& o) { return o.name == name; });
        if (node == scene.objects.end())
            throw std::runtime_error("Unknown mesh");
        const auto& vertex = node->batches.at(batch).vertices.at(corner);
        if (command == "get_corner_uv")
            return "[" + bitgui::formatHudNumber(vertex.uv[0]) + "," + bitgui::formatHudNumber(vertex.uv[1]) + "]";
        float u, v;
        if (!(input >> u >> v))
            throw std::runtime_error("Expected U and V");
        setUv(int(node - scene.objects.begin()), {batch, corner}, u, v);
    } else if (command == "register_image") {
        addImage(fs::u8path(argument));
    } else if (command == "set_palette_swatch") {
        std::istringstream input(argument);
        input.imbue(std::locale::classic());
        size_t slot;
        if (!(input >> slot) || slot < 1 || slot > scene.palette.size())
            throw std::runtime_error("Invalid palette slot");
        std::optional<Swatch> color;
        if (!(input >> std::ws).eof()) {
            color.emplace();
            for (float& v : *color)
                if (!(input >> v) || !std::isfinite(v))
                    throw std::runtime_error("Expected four finite RGBA values");
            if (!(input >> std::ws).eof())
                throw std::runtime_error("Unexpected palette arguments");
        }
        setSwatch(slot - 1, color);
    } else if (command == "create_material") {
        addMaterial(argument);
    } else if (command == "duplicate_material") {
        std::string name, copy;
        std::istringstream values(argument);
        if (!(values >> std::quoted(name) >> std::quoted(copy)) || copy.empty() ||
            copy.find_first_of("\r\n\t") != std::string::npos || scene.materials.count(copy) ||
            !scene.materials.count(name))
            throw std::runtime_error("Use an existing material and an unused name");
        auto material = copyMaterial(name);
        history.record(scene.objects, -1, scene.materials);
        scene.materials.emplace(copy, std::move(material));
        redraw = true;
    } else if (command == "assign_material") {
        std::string nodeName, name;
        std::istringstream values(argument);
        if (!(values >> std::quoted(nodeName) >> std::quoted(name)))
            throw std::runtime_error("Unknown material");
        const auto node = std::find_if(scene.objects.begin(), scene.objects.end(), [&](const Object& object) {
            return object.name == nodeName && !object.batches.empty();
        });
        if (node == scene.objects.end())
            throw std::runtime_error("Unknown mesh: " + nodeName);
        assignMaterial(*node, name);
    } else if (command == "set_material_shader") {
        std::string name, shader;
        std::istringstream values(argument);
        if (!(values >> std::quoted(name) >> std::quoted(shader)))
            throw std::runtime_error("Expected a material and shader");
        setMaterialShader(name, shader.empty() ? fs::path{} : fs::absolute(fs::u8path(shader)));
    } else if (command == "set_material_property" || command == "key_material_property") {
        std::string name, property;
        MaterialValue value;
        int absoluteFrame = scene.start;
        std::istringstream values(argument);
        values.imbue(std::locale::classic());
        const bool keyed = command == "key_material_property";
        if (!(values >> std::quoted(name) >> property >> value.components) || value.components < 1 ||
            value.components > 4 ||
            property.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
                std::string::npos)
            throw std::runtime_error("Invalid material property");
        for (int i = 0; i < value.components; ++i)
            if (!(values >> value.values[i]) || !std::isfinite(value.values[i]))
                throw std::runtime_error("Invalid material property value");
        if (keyed && !activeMaterialClip())
            throw std::runtime_error("Open a material clip before keying");
        if (keyed && (!(values >> absoluteFrame) || absoluteFrame < 0 || absoluteFrame > last))
            throw std::runtime_error("Material key is outside the timeline");
        changeMaterialProperty(name, property, value, keyed ? std::optional<int>(absoluteFrame) : std::nullopt);
    } else if (command == "remove_material_key") {
        std::string name, property;
        int at;
        std::istringstream values(argument);
        if (!(values >> std::quoted(name) >> at >> std::quoted(property)) || at < 0 || at > last ||
            !activeMaterialClip() || activeMaterialClip()->material != name)
            throw std::runtime_error("Open the target material clip and specify a local frame");
        auto keys = activeMaterialClip()->keys;
        auto it = keys.find(at);
        if (it == keys.end() || (!property.empty() && !it->second.erase(property)))
            throw std::runtime_error("Material key not found");
        if (property.empty() || it->second.empty())
            keys.erase(it);
        changeClipKeys(std::move(keys));
        redraw = true;
    } else {
        return std::nullopt;
    }
    return finishSceneCommand();
}

std::optional<std::string> EditorSession::movieCommand(const std::string& command, const std::string& argument) {
    if (command == "add_camera" || command == "add_light") {
        Object node;
        std::istringstream values(argument);
        values.imbue(std::locale::classic());
        if (!(values >> std::quoted(node.name)) || !validNewNodeName(node.name))
            throw std::runtime_error("Enter a node name without spaces");
        if (std::any_of(scene.objects.begin(), scene.objects.end(),
                        [&](const Object& object) { return object.matchesSidecarName(node.name); }))
            throw std::runtime_error("Scene node name is empty or already in use");
        if (scene.objects.size() >= 0xffffff)
            throw std::runtime_error("Scene node limit reached");
        if (command == "add_camera") {
            addCamera(node.name);
        } else {
            auto& light = node.light.emplace();
            std::string kind;
            auto pose = identityMatrix;
            if (!(values >> kind >> pose[12] >> pose[13] >> pose[14] >> light.color[0] >> light.color[1] >>
                  light.color[2] >> light.intensity >> light.spotDegrees >> light.areaSize[0] >> light.areaSize[1]) ||
                !std::isfinite(pose[12]) || !std::isfinite(pose[13]) || !std::isfinite(pose[14]) ||
                !std::all_of(light.color.begin(), light.color.end(),
                             [](float v) { return std::isfinite(v) && v >= 0 && v <= 1; }) ||
                !std::isfinite(light.intensity) || light.intensity < 0 ||
                !(light.spotDegrees > 0 && light.spotDegrees < 180) || !std::isfinite(light.areaSize[0]) ||
                !std::isfinite(light.areaSize[1]) || !(light.areaSize[0] > 0 && light.areaSize[1] > 0))
                throw std::runtime_error("Invalid light parameters");
            if (kind == "point")
                light.kind = LightKind::point;
            else if (kind == "directional")
                light.kind = LightKind::directional;
            else if (kind == "spot")
                light.kind = LightKind::spot;
            else if (kind == "area")
                light.kind = LightKind::area;
            else
                throw std::runtime_error("Unknown light type: " + kind);
            node.poses.push_back(pose);
            addLight(std::move(node));
        }
    } else if (command == "set_camera_cut") {
        int at;
        std::string name;
        std::istringstream values(argument);
        if (!(values >> at >> std::quoted(name)) || at < scene.start || at > scene.end)
            throw std::runtime_error("Camera cut is outside the timeline");
        setCameraCut(at - scene.start, name);
    } else if (command == "set_frame") {
        const auto requested = std::stoll(argument);
        if (requested < scene.start || requested > scene.end)
            throw std::runtime_error("Frame is outside the scene frame range");
        seek(static_cast<int>(requested - scene.start));
    } else if (command == "set_playing") {
        if (playing != (argument == "true"))
            togglePlayback();
    } else if (command == "select_mesh" || command == "toggle_selection") {
        selectNode(argument.empty() ? -1 : commandNode(argument), false, command == "toggle_selection");
        redraw = true;
    } else if (command == "set_character_clip") {
        std::string name, clipName;
        SkinPlacement placement;
        std::istringstream values(argument);
        if (!(values >> std::quoted(name) >> std::quoted(clipName) >> placement.firstFrame >> placement.lastFrame >>
              placement.firstSample >> placement.lastSample >> placement.loop) ||
            placement.firstFrame < scene.start || placement.lastFrame > scene.end ||
            placement.lastFrame < placement.firstFrame)
            throw std::runtime_error("Character clip must be inside the scene frame range");
        const auto node = std::find_if(scene.objects.begin(), scene.objects.end(),
                                       [&](const Object& object) { return object.name == name && object.skin; });
        if (node == scene.objects.end())
            throw std::runtime_error("Unknown character: " + name);
        const auto& clips = node->skin->clips;
        const auto clip = std::find_if(clips.begin(), clips.end(),
                                       [&](const SkinClip& candidate) { return candidate.name == clipName; });
        if (clip == clips.end() || placement.firstSample < 0 || placement.lastSample < placement.firstSample ||
            placement.lastSample >= clip->samples)
            throw std::runtime_error("Invalid character clip or source sample range");
        placement.clip = static_cast<size_t>(clip - clips.begin());
        placement.firstFrame -= scene.start;
        placement.lastFrame -= scene.start;
        history.record(scene.objects);
        node->skinPlacement = placement;
        redraw = true;
    } else {
        return std::nullopt;
    }
    return finishSceneCommand();
}

std::optional<std::string> EditorSession::objectCommand(const std::string& command, const std::string& argument) {
    if (command == "add_spline") {
        std::istringstream input(argument);
        std::string name;
        size_t count;
        if (!(input >> std::quoted(name) >> count) || count < 2 || count > 0xffffff)
            throw std::runtime_error("Expected spline name and control points");
        std::vector<SplinePoint> points;
        for (size_t i = 0; i < count; ++i) {
            SplinePoint p;
            if (!(input >> p[0] >> p[1] >> p[2]) ||
                !std::all_of(p.begin(), p.end(), [](float v) { return std::isfinite(v); }))
                throw std::runtime_error("Invalid spline point");
            points.push_back(p);
        }
        addSpline(name, identityMatrix, points);
    } else if (command == "bake_spline" || command == "preview_spline") {
        std::istringstream input(argument);
        std::string path, target;
        RenderRange range;
        bool loc, rot;
        if (!(input >> std::quoted(path) >> std::quoted(target) >> range.first >> range.last >> loc >> rot))
            throw std::runtime_error("Expected spline, target, frame range and channels");
        int a = -1, b = -1;
        for (size_t i = 0; i < scene.objects.size(); ++i) {
            if (scene.objects[i].name == path && scene.objects[i].spline)
                a = int(i);
            if (scene.objects[i].name == target && !scene.objects[i].spline)
                b = int(i);
        }
        if (a < 0 || b < 0)
            throw std::runtime_error("Expected one spline and one non-spline target");
        if (range.first < scene.start || range.last > scene.end || range.last <= range.first)
            throw std::runtime_error("Invalid bake range");
        RenderRange local{range.first - scene.start, range.last - scene.start};
        prepareBake(a, b, local, loc, rot, command == "preview_spline");
        if (pathPreview)
            bakeRange = local;
    } else if (command == "duplicate_mesh") {
        std::istringstream input(argument);
        MeshPoint offset;
        if (!(input >> offset[0] >> offset[1] >> offset[2]) || !(input >> std::ws).eof())
            throw std::runtime_error("Expected a parent-space XYZ offset");
        duplicate(offset);
    } else if (command == "repeat_duplicate") {
        repeatDuplicate();
    } else if (command == "clear_parent") {
        clearParent(commandNode(argument));
    } else if (command == "add_primitive") {
        std::istringstream values(argument);
        std::string kind;
        std::array<float, 3> size;
        if (!(values >> kind >> size[0] >> size[1] >> size[2]))
            throw std::runtime_error("Expected primitive and X Y Z dimensions");
        std::string parent;
        if (!(values >> std::ws).eof() && (!(values >> std::quoted(parent)) || !(values >> std::ws).eof()))
            throw std::runtime_error("Expected a parent node name");
        addPrimitive(kind, size, parent.empty() ? -1 : commandNode(parent));
    } else if (command == "add_rectangle" || command == "add_mesh") {
        auto object = command == "add_rectangle" ? rectangleMesh(scene.cameras.at(frame), argument)
                                                 : importMesh(argument, workingScene);
        insertNode(std::move(object));
    } else if (command == "remove_mesh") {
        auto& objects = scene.objects;
        const auto mesh =
            std::find_if(objects.begin(), objects.end(), [&](const Object& object) { return object.name == argument; });
        if (mesh == objects.end())
            throw std::runtime_error("Unknown mesh: " + argument);
        const int index = static_cast<int>(mesh - objects.begin());
        deleteNodes({index});
    } else if (command == "rotate_node") {
        auto before = scene.objects;
        std::istringstream input(argument);
        input.imbue(std::locale::classic());
        std::string name;
        char axis;
        float degrees;
        if (!(input >> std::quoted(name) >> axis >> degrees) || axis < 'x' || axis > 'z' || !std::isfinite(degrees))
            throw std::runtime_error("Expected a node name, x/y/z axis and finite degrees");
        if (const auto* take = scene.controllingTake(scene.objects.at(commandNode(name)), frame, 'r'))
            throw std::runtime_error(take->clip + " controls rotation at this frame");
        transformNode(scene, name, 'r', axis, degrees, false);
        history.record(std::move(before));
        redraw = true;
    } else if (command == "assign_shader") {
        applyShaderToSelection(argument.empty() ? fs::path{} : fs::absolute(fs::u8path(argument)));
    } else if (command == "focus_view") {
        int node = -1;
        if (!argument.empty()) {
            const auto object = std::find_if(scene.objects.begin(), scene.objects.end(),
                                             [&](const Object& mesh) { return mesh.name == argument; });
            if (object == scene.objects.end())
                throw std::runtime_error("Unknown mesh: " + argument);
            node = static_cast<int>(object - scene.objects.begin());
        }
        if (!navigate(
                [&](Navigation& n) { return focusView(scene, frame, node, true, n, true, nullptr, previewAspect()); }))
            throw std::runtime_error("No geometry to frame");
        status.clear();
        redraw = true;
    } else if (command == "orbit_view") {
        float yaw, pitch;
        std::istringstream values(argument);
        if (!(values >> yaw >> pitch) || !std::isfinite(yaw) || !std::isfinite(pitch))
            throw std::runtime_error("Expected finite orbit angles");
        if (!navigate([&](Navigation& n) { return orbitView(scene, frame, yaw, pitch, n); }))
            throw std::runtime_error("No geometry to orbit");
        redraw = true;
    } else if (command == "reset_view") {
        auto before = std::exchange(nav, Navigation{});
        history.recordView(std::move(before), nav);
        redraw = true;
    } else if (command == "set_view") {
        auto next = nav;
        std::istringstream values(argument);
        if (!(values >> next.x >> next.y >> next.zoom) || !std::isfinite(next.x) || !std::isfinite(next.y) ||
            !(next.zoom >= minPreviewZoom && next.zoom <= maxPreviewZoom))
            throw std::runtime_error("Invalid view or zoom outside 0.0001 to 1000");
        navigate([&](Navigation& n) {
            n.x = next.x;
            n.y = next.y;
            n.zoom = next.zoom;
            return true;
        });
        redraw = true;
    } else {
        return std::nullopt;
    }
    return finishSceneCommand();
}

} // namespace toyfix
