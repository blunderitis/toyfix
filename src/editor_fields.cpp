#include "editor_session.hpp"

namespace toyfix {

bool EditorSession::movieSelection() {
    return selected >= 0 && (!groupSelected || !secondarySelection.empty()) && !editingMesh() && editStrip < 0 &&
           !scene.previewClip && !previewSkin;
}

void EditorSession::openNodeTransform() {
    if (!movieSelection() || transformMode || interactive) {
        report("Select objects on the movie timeline");
        return;
    }
    playing = false;
    const auto& node = scene.objects[selected];
    const auto title = node.name + (node.parent < 0 ? " | World" : " | Parent " + scene.objects[node.parent].name);
    const bool multiple = !secondarySelection.empty();
    const auto transform = multiple ? NodeTransform{} : nodeTransform(scene, selected, frame);
    const auto& pose = transform.values;
    if (!transform.readOnly.empty()) {
        projectNotes.emplace(title + " | Read only\n\nPosition XYZ   " + xyz(pose.translate) +
                             "\nRotation XYZ (deg)   " + (transform.hasRotation ? xyz(pose.rotate) : "Unavailable") +
                             "\nScale XYZ   " + xyz(pose.scale) + "\n" + sizeSummary(transform, pose.scale) + "\n\n" +
                             transform.readOnly);
        redraw = true;
        return;
    }
    startInlineEdit(EditTarget::nodeTransform, {}, -1);
    if (!inlineEdit)
        return;
    auto& edit = *inlineEdit;
    edit.nodeName = node.name;
    edit.transform = transform;
    std::vector<bitgui::NumberFields::Field> fields;
    for (const auto& vector : {pose.translate, pose.rotate, pose.scale})
        for (int i = 0; i < 3; ++i)
            fields.emplace_back(std::string(1, "XYZ"[i]), vector[i], transformNumber(vector[i]));
    edit.fields.emplace(multiple ? "Selection | World offsets about center" : "Absolute | " + title, std::move(fields));
    edit.fields->setRows({multiple ? "Move" : "Position", "Rotation (deg)", "Scale"});
    componentHint();
}

void EditorSession::setResolution(int width, int height) {
    if (width == scene.width && height == scene.height)
        return;
    // The H.264 encoder pads odd sizes for 4:2:0. Keep the requested frame exact.
    if (width <= 0 || height <= 0 || width > Scene::maxMovieDimension || height > Scene::maxMovieDimension ||
        width % 2 || height % 2)
        throw std::runtime_error("Use even pixel dimensions from 2 to " + std::to_string(Scene::maxMovieDimension));
    const int oldWidth = scene.width, oldHeight = scene.height;
    history.recordResolution(scene, width, height);
    // Keep vertical framing fixed, including sampled and off-axis projections.
    const float ratio = float(double(oldWidth) * height / (double(oldHeight) * width));
    auto resizeLens = [ratio](Matrix& lens) {
        for (int col = 0; col < 4; ++col)
            lens[4 * col] *= ratio;
    };
    for (auto& camera : scene.cameras)
        resizeLens(camera.projection);
    for (auto& node : scene.objects)
        for (auto& lens : node.cameraProjections)
            resizeLens(lens);
    scene.width = width;
    scene.height = height;
    redraw = true;
}

void EditorSession::applyComponentEdit() {
    if (inlineEdit->transform) {
        auto& edit = *inlineEdit;
        if (selected < 0 || scene.objects[selected].name != edit.nodeName) {
            stopInlineEdit();
            return;
        }
        AnimationKey next;
        size_t i = 0;
        for (auto vec : {&next.translate, &next.rotate, &next.scale}) {
            for (auto& n : *vec) {
                auto value = edit.fields->number(i);
                if (!value || (vec == &next.scale && *value <= 0)) {
                    edit.fields->focus(i);
                    report(!value ? "Enter a finite number" : "Scale must be positive");
                    return;
                }
                n = *value;
                ++i;
            }
        }
        try {
            if (secondarySelection.empty())
                setNodeTransform(selected, *edit.transform, next);
            else
                transformSelection(next);
            stopInlineEdit();
        } catch (const std::exception& error) {
            report(error.what());
        }
        return;
    }
    if (inlineEdit->target == EditTarget::resolution) {
        const auto value = readComponentValues();
        if (!value)
            return;
        try {
            for (int i = 0; i < 2; ++i) {
                const float n = value->values[i];
                if (n < 1 || n > Scene::maxMovieDimension || n != std::floor(n))
                    throw std::runtime_error("Enter whole pixel dimensions up to " +
                                             std::to_string(Scene::maxMovieDimension));
            }
            setResolution(int(value->values[0]), int(value->values[1]));
            stopInlineEdit();
        } catch (const std::exception& error) {
            report(error.what());
        }
        return;
    }
    if (inlineEdit->target == EditTarget::gridCenter) {
        if (auto value = readComponentValues()) {
            std::copy_n(value->values.begin(), 3, grid.center.begin());
            stopInlineEdit();
        }
        return;
    }
    if (inlineEdit->target == EditTarget::dimensions) {
        if (!canSizePrimitive()) {
            stopInlineEdit();
            return;
        }
        const auto value = readComponentValues();
        if (!value)
            return;
        auto& primitive = *createdPrimitive;
        auto size = primitive.size;
        size[0] = value->values[0];
        size[2] = value->values[primitive.flat() ? 1 : 2];
        if (!primitive.flat())
            size[1] = value->values[1];
        if (size != primitive.size) {
            try {
                auto updated = scene.objects.at(selected);
                auto geometry = primitiveGeometry(primitive.kind, size);
                updated.batches.front().vertices = std::move(geometry.vertices);
                renderer.prepareMesh(updated);
                history.record(scene.objects);
                scene.objects[selected] = std::move(updated);
                primitive.size = size;
                primitive.geometry = scene.objects[selected].batches.front().gpuVertices;
            } catch (const std::exception& e) {
                report(e.what());
                return;
            }
        }
        stopInlineEdit();
        return;
    }
    if (inlineEdit->target == EditTarget::materialValue || inlineEdit->target == EditTarget::lightValue) {
        confirmPropertyValue();
    } else if (auto uv = readComponentValues()) {
        try {
            setUv(selected, uvCorner, uv->values[0], uv->values[1]);
            stopInlineEdit();
        } catch (const std::exception& error) {
            report(error.what());
        }
    }
}

void EditorSession::componentAction(bitgui::NumberFields::Action action) {
    using Action = bitgui::NumberFields::Action;
    if (action == Action::accept)
        applyComponentEdit();
    else if (action == Action::cancel)
        stopInlineEdit();
    else if (action == Action::option)
        openColorPicker();
    else
        componentHint();
    redraw = true;
}

void EditorSession::openUvCorners() {
    if (vertexOverlay.selection.empty()) {
        status = "Select vertices to edit UVs";
        redraw = true;
        return;
    }
    uvCorners.clear();
    std::vector<bitgui::NumericHudMenu::Row> rows;
    const auto& batches = scene.objects.at(selected).batches;
    for (size_t b = 0; b < batches.size(); ++b) {
        int face = 0;
        batches[b].eachFace([&](size_t offset, int count) {
            ++face;
            for (int c = 0; c < count; ++c) {
                const auto& vertex = batches[b].vertices[offset + c];
                if (!vertexOverlay.selection.count(vertex.point))
                    continue;
                uvCorners.emplace_back(b, offset + c);
                rows.emplace_back("Batch " + std::to_string(b + 1) + " face " + std::to_string(face) + " corner " +
                                  std::to_string(c + 1) + "   " + bitgui::formatHudNumber(vertex.uv[0]) + ", " +
                                  bitgui::formatHudNumber(vertex.uv[1]));
            }
        });
    }
    if (rows.empty())
        return;
    choiceMenu = ChoiceMenu::uvCorners;
    placingClip = false;
    transformMenu.emplace("Vertex UVs", std::move(rows), "Up/Down choose corner   Enter edit   Esc close");
    redraw = true;
}

void EditorSession::runMenuAction(bitgui::CalloutRow source, const std::function<void()>& action) {
    try {
        if (action)
            action();
        if (transformMenu)
            transformMenu->anchorTo(source);
        if (bodyEditor)
            bodyEditor->menuSource = source;
    } catch (const std::exception& error) {
        report(error.what());
    }
    redraw = true;
}

void EditorSession::confirmObjectChoice() {
    const auto source = transformMenu->selectedBounds();
    if (choiceMenu == ChoiceMenu::toolbar || choiceMenu == ChoiceMenu::videoCheck) {
        auto apply = toolbarMenuItems.at(transformMenu->choiceIndex()).second;
        transformMenu.reset();
        toolbarMenuItems.clear();
        runMenuAction(source, apply);
        return;
    }
    if (choiceMenu == ChoiceMenu::msaa) {
        setSamples(renderer.msaa.supported().at(transformMenu->choiceIndex()));
        transformMenu.reset();
        redraw = true;
        return;
    }
    const auto row = transformMenu->choiceIndex();
    const std::string kind(transformMenu->choice());
    transformMenu.reset();
    if (choiceMenu == ChoiceMenu::newScene) {
        finishSwitch(newDocument(kind == "Zombie" ? "zombie" : kind == "Stool" ? "studio-stool" : "empty"));
        return;
    }
    try {
        if (choiceMenu == ChoiceMenu::uvCorners) {
            uvCorner = uvCorners.at(row);
            const auto& vertex = scene.objects.at(selected).batches.at(uvCorner.first).vertices.at(uvCorner.second);
            startInlineEdit(EditTarget::uv, {}, -1);
            if (inlineEdit)
                loadComponentValue("UV", {2, {vertex.uv[0], vertex.uv[1]}});
            status = "Tap the tile to place this corner, or edit U and V";
            return;
        }
        if (choiceMenu == ChoiceMenu::baseProperty) {
            const auto& material = scene.objects.at(selected).material;
            startInlineEdit(EditTarget::materialValue, {}, -1, -1, material);
            if (inlineEdit)
                loadComponentValue(kind, scene.materials.at(material).properties.at(kind));
            return;
        }
        if (choiceMenu == ChoiceMenu::textureSlots) {
            textureSlot = textureSlots.at(row);
            runMenuAction(source, [this] { chooseImage(); });
            return;
        }
        if (choiceMenu == ChoiceMenu::textureImages) {
            if (row == textureIds.size()) {
#ifdef __ANDROID__
                pickAndroidDocument(AndroidPicker::image);
#else
                static int code = imageDialog;
                static SDL_DialogFileFilter filters[] = {{"Texture images", "png;jpg;jpeg;ppm"}};
                SDL_ShowOpenFileDialog(dialogResult, &code, window, filters, 1, nullptr, false);
#endif
            } else
                changeMaterialProperty(textureMaterial, textureSlot, {1, {float(textureIds.at(row))}}, textureFrame);
            return;
        }
        if (choiceMenu == ChoiceMenu::material) {
            if (selected < 0)
                throw std::runtime_error("Select a mesh to assign a material");
            assignMaterial(scene.objects[selected], kind);
            status = "Assigned " + kind;
            return;
        }
        if (std::find(primitiveNames.begin(), primitiveNames.end(), kind) != primitiveNames.end()) {
            addPrimitive(kind, {1, kind == "Torus" ? .3f : 1, 1}, addParent);
            return;
        }
        if (kind == "Import FBX...") {
            importParent = addParent < 0 ? "" : scene.objects[addParent].name;
#ifdef __ANDROID__
            pickAndroidDocument(AndroidPicker::fbx);
#else
            static int code = fbxDialog;
            static const SDL_DialogFileFilter filters[] = {{"FBX scene", "fbx"}};
            SDL_ShowOpenFileDialog(dialogResult, &code, window, filters, 1, nullptr, false);
#endif
            return;
        }
        std::string name = kind;
        auto used = [&] {
            if (kind == "Material")
                return scene.materials.count(name) != 0;
            return std::any_of(scene.objects.begin(), scene.objects.end(),
                               [&](const Object& object) { return object.matchesSidecarName(name); });
        };
        for (int i = 2; used(); ++i)
            name = kind + "_" + std::to_string(i);
        if (kind == "Material") {
            addMaterial(name);
            status = "Created " + name;
            return;
        }
        if (kind == "Camera") {
            addCamera(name, addParent);
            return;
        }
        Object node;
        node.name = name;
        node.parent = addParent;
        node.poses = {identityMatrix};
        if (kind == "Spline") {
            addSpline(name, identityMatrix, {{-1.5f, 0, 0}, {-.5f, 0, -.75f}, {.5f, 0, -.75f}, {1.5f, 0, 0}},
                      addParent);
            return;
        }
        if (kind == "Spline point") {
            int root = selected;
            if (root >= 0 && isSplinePoint(scene, root))
                root = scene.objects[root].parent;
            if (root < 0 || !scene.objects[root].spline)
                throw std::runtime_error("Select a spline or one of its points");
            node.name = scene.objects[root].name + "_Point";
            while (std::any_of(scene.objects.begin(), scene.objects.end(),
                               [&](const Object& o) { return o.matchesSidecarName(node.name); }))
                node.name += "_";
            node.parent = root;
            for (size_t j = 0; j < scene.objects.size(); ++j)
                if (scene.objects[j].parent == root && isSplinePoint(scene, int(j)))
                    node.poses[0] = scene.objects[j].localPose(frame);
            node.poses[0][12] += 1;
            insertNode(std::move(node));
            return;
        }
        if (kind == "Empty") {
            insertNode(std::move(node));
            return;
        }
        auto& light = node.light.emplace();
        if (kind == "Directional")
            light.kind = LightKind::directional;
        if (kind == "Spot")
            light.kind = LightKind::spot;
        if (kind == "Area")
            light.kind = LightKind::area;
        node.poses[0][13] = 2;
        node.poses[0][14] = 2;
        addLight(std::move(node));
    } catch (const std::exception& error) {
        report(error.what());
    }
    redraw = true;
}

void EditorSession::selectMaterialKey(const std::string& name, int at, int row) {
    selectedMaterialKey = MaterialKeySelection{name, at, row};
    editSelectedKey = [&, name, at, row] { editFrameNumber(EditTarget::materialKey, at, row, name); };
}

void EditorSession::selectCameraCut(int at) {
    selectedCut = at;
    editSelectedKey = [&, at] { editFrameNumber(EditTarget::cameraCut, at); };
}

void EditorSession::moveMaterialKey(const std::string& name, int from, int to) {
    auto& keys = scene.materials.at(name).keys;
    history.record(scene.objects, -1, scene.materials);
    auto key = keys.extract(from);
    key.key() = to;
    keys.insert(std::move(key));
}

void EditorSession::moveCameraCut(int from, int to) {
    auto& cuts = scene.cameraCuts;
    history.record(scene.objects, -1, {}, cuts);
    auto key = cuts.extract(from);
    key.key() = to;
    cuts.insert(std::move(key));
}

void EditorSession::movePoseKeys(int offset) {
    auto before = scene.objects;
    KeySelection moved;
    for (int node : tracks) {
        auto& keys = scene.objects[node].animation;
        for (auto& key : keys) {
            if (!selectedKeys.count({node, key.frame}))
                continue;
            key.frame += offset;
            moved.emplace(node, key.frame);
        }
        std::sort(keys.begin(), keys.end(), [](const auto& a, const auto& b) { return a.frame < b.frame; });
    }
    selectedKeys = std::move(moved);
    history.record(std::move(before));
}

void EditorSession::setRenderRange(const RenderRange& range) {
    if (!(range == scene.renderRange)) {
        history.record(scene.objects, -1, {}, {}, scene.renderRange);
        scene.renderRange = range;
    }
    status = "Render frames " + std::to_string(scene.start + range.first) + " to " +
             std::to_string(scene.start + range.last);
    redraw = true;
}

std::pair<int, int> EditorSession::bakePair() {
    if (selected < 0 || secondarySelection.size() != 1 || editingMesh() || editStrip >= 0)
        throw std::runtime_error("Bake needs one spline and one target selected in the movie");
    int a = selected, b = secondarySelection.front().first;
    if (scene.objects[a].spline == scene.objects[b].spline)
        throw std::runtime_error("Select exactly one spline and one non-spline target");
    return scene.objects[a].spline ? std::make_pair(a, b) : std::make_pair(b, a);
}

void EditorSession::setWorldSpeed(double speed) {
    if (!(speed > 0 && speed <= 1))
        throw std::runtime_error("Enter a speed greater than 0 and at most 1");
    app.physicsSpeed = speed;
    redraw = true;
}

void EditorSession::confirmFrameEdit() {
    const auto& edit = *inlineEdit;
    int absolute;
    const int origin = edit.clipTime ? firstLocalFrame : scene.start;
    const auto parsed = std::from_chars(edit.text.data(), edit.text.data() + edit.text.size(), absolute);
    if (parsed.ec != std::errc{} || parsed.ptr != edit.text.data() + edit.text.size() || absolute < origin ||
        absolute > origin + last) {
        status = "Enter a frame from " + std::to_string(origin) + " to " + std::to_string(origin + last);
        redraw = true;
        return;
    }
    const int at = absolute - origin;
    if (at == edit.frame && edit.target != EditTarget::bakeStart && edit.target != EditTarget::bakeEnd) {
        stopInlineEdit();
        return;
    }

    switch (edit.target) {
    case EditTarget::timelineMove:
        try {
            if (!edit.moveTo(at))
                return;
        } catch (const std::exception& error) {
            report(error.what());
            return;
        }
        break;
    case EditTarget::bakeStart:
    case EditTarget::bakeEnd:
        (edit.target == EditTarget::bakeStart ? bakeRange.first : bakeRange.last) = at;
        stopInlineEdit();
        showBakeMenu();
        return;
    case EditTarget::rangeStart:
    case EditTarget::rangeEnd: {
        auto range = scene.renderRange;
        (edit.target == EditTarget::rangeStart ? range.first : range.last) = at;
        if (range.first > range.last) {
            report("Render start must be at or before render end");
            redraw = true;
            return;
        }
        stopInlineEdit();
        setRenderRange(range);
        return;
    }
    case EditTarget::poseKey:
        if (!canMovePoseKeys(scene, selectedKeys, at - edit.frame, last)) {
            status = "Keys would collide or leave the scene range";
            redraw = true;
            return;
        }
        movePoseKeys(at - edit.frame);
        break;
    case EditTarget::materialKey: {
        auto& keys = scene.materials.at(edit.material).keys;
        if (keys.count(at)) {
            report("A material key already exists at that frame");
            redraw = true;
            return;
        }
        moveMaterialKey(edit.material, edit.frame, at);
        break;
    }
    case EditTarget::cameraCut: {
        auto& cuts = scene.cameraCuts;
        if (cuts.count(at)) {
            report("A camera cut already exists at that frame");
            redraw = true;
            return;
        }
        moveCameraCut(edit.frame, at);
        break;
    }
    case EditTarget::frameRate:
    case EditTarget::resolution:
    case EditTarget::dimensions:
    case EditTarget::gridCenter:
    case EditTarget::nodeTransform:
    case EditTarget::worldSpeed:
    case EditTarget::transformStep:
    case EditTarget::uv:
    case EditTarget::clipName:
    case EditTarget::name:
    case EditTarget::lightValue:
    case EditTarget::materialValue:
        return;
    }
    stopInlineEdit();
    seek(at);
    status = "Moved to frame " + std::to_string(absolute);
}

void EditorSession::setFrameRate(const std::string& text) {
    std::istringstream input(text);
    input.imbue(std::locale::classic());
    double rate;
    if (!(input >> rate) || !(input >> std::ws).eof())
        throw std::runtime_error("Enter a frame rate in frames per second");
    history.changeFrameRate(scene, rate);
    playing = false;
    redraw = true;
}

void EditorSession::numericPadAction(bitgui::NumberPad::Action action) {
    if (action == bitgui::NumberPad::Action::cancel)
        stopInlineEdit();
    else if (action == bitgui::NumberPad::Action::accept) {
        if (inlineEdit->target == EditTarget::frameRate) {
            try {
                const auto& text = inlineEdit->pad->value();
                if (text != inlineEdit->text)
                    setFrameRate(text);
                stopInlineEdit();
            } catch (const std::exception& error) {
                report(error.what());
            }
        } else if (inlineEdit->target == EditTarget::worldSpeed) {
            const auto speed = inlineEdit->pad->number();
            if (speed && *speed > 0 && *speed <= 1) {
                if (bitgui::formatHudNumber(*speed) != inlineEdit->text)
                    setWorldSpeed(*speed);
                stopInlineEdit();
            } else
                report("Enter a speed greater than 0 and at most 1");
        } else if (inlineEdit->target == EditTarget::transformStep) {
            const auto value = inlineEdit->pad->number();
            if (value && *value > 0) {
                transformSteps.at(inlineEdit->row) = *value;
                stopInlineEdit();
            } else
                status = "Enter a positive transform step";
        } else {
            inlineEdit->text = inlineEdit->pad->value();
            confirmFrameEdit();
        }
    }
    redraw = true;
}

void EditorSession::startTimelineMove(int from, bool local, std::function<bool(int)> move) {
    startInlineEdit(EditTarget::timelineMove, {}, from);
    if (!inlineEdit)
        return;
    auto& edit = *inlineEdit;
    edit.clipTime = local;
    edit.moveTo = std::move(move);
    edit.pad.emplace(float(from + (local ? firstLocalFrame : scene.start)));
    status = local ? "Move to clip frame" : "Move to movie frame";
}

void EditorSession::renameNode(int index, const std::string& name) {
    auto& node = scene.objects.at(index);
    if (name.find_first_not_of(" \t") == std::string::npos) {
        throw std::runtime_error("Enter a node name");
    } else if (name == node.name) {
        return;
    } else if (!validNewNodeName(name)) {
        throw std::runtime_error("Node names cannot contain spaces");
    } else if (std::any_of(scene.objects.begin(), scene.objects.end(),
                           [&](const Object& other) { return &other != &node && other.matchesSidecarName(name); })) {
        throw std::runtime_error("That node name is already in use");
    } else {
        auto before = scene.objects;
        if (node.sidecarName.empty())
            node.sidecarName = node.name;
        else if (name == node.sidecarName)
            node.sidecarName.clear();
        if (nav.focus && nav.focus->node == node.name)
            nav.focus->node = name;
        auto cuts = scene.cameraCuts;
        if (scene.inspectionCamera == node.name)
            scene.inspectionCamera = name;
        if (node.isCamera())
            for (auto& cut : scene.cameraCuts)
                if (cut.second == node.name)
                    cut.second = name;
        node.name = name;
        history.record(std::move(before), index, {}, std::move(cuts));
    }
    redraw = true;
}

void EditorSession::confirmNameEdit() {
    try {
        renameNode(selected, inlineEdit->text);
        stopInlineEdit();
    } catch (const std::exception& e) {
        report(e.what());
    }
    redraw = true;
}

bool EditorSession::browseFolder(const fs::path& folder, bool setRoot) {
    try {
        bitgui::WorkspaceNavigator listing;
        listing.read(folder, [](const fs::path& item) {
            return SDL_strcasecmp(item.extension().u8string().c_str(), ".toyfix") == 0 || isFbxFile(item);
        });
        files = std::move(listing);
        navigator.emplace();
        navigator->refresh(files->model());
        if (setRoot)
            workspaceRoot = files->folder();
        fileSearch = false;
        SDL_StopTextInput(window);
        status = "Workspace: " + workspaceRoot.u8string();
        return true;
    } catch (const std::exception& error) {
        report(error.what());
        return false;
    }
}

} // namespace toyfix
