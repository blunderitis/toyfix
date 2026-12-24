#include "editor_session.hpp"

namespace toyfix {

const MaterialKeys& EditorSession::materialKeysForEdit(const std::string& name) {
    if (auto clip = activeMaterialClip())
        return clip->keys;
    return scene.materials.at(name).keys;
}

void EditorSession::componentHint() {
    const auto& edit = *inlineEdit;
    status = "Enter apply | Esc cancel";
    if (edit.fields->size() > 1)
        status += " | Tab next, Shift+Tab previous";
    if (edit.offersColorPicker())
        status += " | C color picker";
    if (edit.target == EditTarget::materialValue && edit.frame >= 0 && !activeMaterialClip() &&
        materialKeysForEdit(edit.material).at(edit.frame).size() > 1)
        status += " | Up/Down choose property";
}

void EditorSession::loadComponentValue(const std::string& property, const MaterialValue& value) {
    auto& edit = *inlineEdit;
    edit.property = property;
    const bool color = edit.target == EditTarget::lightValue ||
                       (edit.target == EditTarget::materialValue &&
                        (SDL_strcasestr(property.c_str(), "color") || SDL_strcasestr(property.c_str(), "tint") ||
                         SDL_strcasestr(property.c_str(), "albedo")));
    const char* labels = edit.target == EditTarget::uv                                    ? "UV"
                         : edit.target == EditTarget::dimensions && value.components == 2 ? "XZ"
                         : color                                                          ? "RGBA"
                                                                                          : "XYZW";
    std::vector<bitgui::NumberFields::Field> fields;
    for (int i = 0; i < value.components; ++i) {
        std::string label = value.components == 1 ? "Value" : std::string(1, labels[i]);
        if (edit.target == EditTarget::resolution)
            label = i == 0 ? "Width" : "Height";
        fields.emplace_back(label, value.values[i]);
    }
    const bool picker =
        value.components >= 3 && edit.target != EditTarget::dimensions && edit.target != EditTarget::gridCenter;
    edit.fields.emplace(property, std::move(fields), picker ? "Color picker (C)" : "");
    componentHint();
    redraw = true;
}

std::optional<MaterialKeySelection> EditorSession::materialKeyForEdit() {
    if (editStrip < 0 || strips.at(editStrip).source != StripSource::material)
        return {};
    const auto& name = strips.at(editStrip).name;
    const auto& keys = scene.materials.at(name).keys;
    // A movie material strip has one lane. Keyboard scrubbing can reach a
    // key without the pointer selection made by clicking its diamond.
    if (selectedMaterialKey && selectedMaterialKey->material == name && keys.count(selectedMaterialKey->frame))
        return selectedMaterialKey;
    if (keys.count(frame))
        return MaterialKeySelection{name, frame, 0};
    return {};
}

void EditorSession::editMaterialValue(const MaterialKeySelection& selection, std::string property) {
    const auto& key = materialKeysForEdit(selection.material).at(selection.frame);
    if (key.empty())
        return;
    startInlineEdit(EditTarget::materialValue, {}, selection.frame, selection.row, selection.material);
    if (inlineEdit) {
        if (property.empty())
            property = activeMaterialClip() ? activeProperty() : key.begin()->first;
        loadComponentValue(property, key.at(property));
    }
}

void EditorSession::cycleMaterialProperty(bool next) {
    const auto& edit = *inlineEdit;
    if (edit.frame < 0 || activeMaterialClip())
        return;
    const auto& key = materialKeysForEdit(edit.material).at(edit.frame);
    if (key.size() < 2)
        return;
    auto property = key.find(edit.property);
    if (next) {
        if (++property == key.end())
            property = key.begin();
    } else {
        if (property == key.begin())
            property = key.end();
        --property;
    }
    loadComponentValue(property->first, property->second);
}

std::optional<MaterialValue> EditorSession::readComponentValues(bool reportError) {
    auto& edit = *inlineEdit;
    MaterialValue value;
    value.components = static_cast<int>(edit.fields->size());
    for (int i = 0; i < value.components; ++i) {
        auto number = edit.fields->number(i);
        if (!number) {
            if (reportError) {
                report("Enter a number for " + std::string(edit.fields->label(i)));
                edit.fields->focus(i);
                redraw = true;
            }
            return {};
        }
        value.values[i] = *number;
    }
    return value;
}

void EditorSession::openColorPicker() {
    if (auto value = readComponentValues()) {
        inlineEdit->picker.emplace(bitgui::PickerValue{value->components, value->values}, scene.palette);
        status = "M HSV/RGB | Arrows adjust | Space use swatch, S store, Del clear | Enter apply";
        redraw = true;
    }
}

std::optional<Light> EditorSession::draftLight(bool reportError) {
    const auto& edit = *inlineEdit;
    if (selected < 0 || !scene.objects.at(selected).light || scene.objects[selected].name != edit.nodeName)
        return {};
    auto light = *scene.objects[selected].light;
    auto value = readComponentValues(reportError);
    if (!value)
        return {};
    if (edit.picker)
        value->values = edit.picker->value.values;
    if (value->components == 3) {
        std::copy_n(value->values.begin(), 3, light.color.begin());
        for (float channel : light.color) {
            if (channel >= 0 && channel <= 1)
                continue;
            if (reportError)
                report("Light color channels range from 0 to 1");
            return {};
        }
    } else {
        light.intensity = value->values[0];
        if (light.intensity < 0) {
            if (reportError)
                report("Light intensity must be zero or greater");
            return {};
        }
    }
    return light;
}

void EditorSession::setLight(int index, const Light& light) {
    auto& current = scene.objects.at(index).light.value();
    for (auto v : light.color)
        if (!(v >= 0 && v <= 1))
            throw std::runtime_error("Light color channels range from 0 to 1");
    if (!(light.intensity >= 0 && light.spotDegrees > 0 && light.spotDegrees < 180 && light.areaSize[0] > 0 &&
          light.areaSize[1] > 0))
        throw std::runtime_error("Invalid light parameters");
    if (current.color == light.color && current.intensity == light.intensity &&
        current.spotDegrees == light.spotDegrees && current.areaSize == light.areaSize)
        return;
    history.record(scene.objects);
    current = light;
    redraw = true;
}

void EditorSession::confirmPropertyValue() {
    auto& edit = *inlineEdit;
    if (edit.target == EditTarget::lightValue) {
        auto light = draftLight(true);
        if (!light) {
            redraw = true;
            return;
        }
        setLight(selected, *light);
        stopInlineEdit();
        return;
    }
    auto value =
        edit.picker
            ? std::optional<MaterialValue>(MaterialValue{edit.picker->value.components, edit.picker->value.values})
            : readComponentValues();
    if (!value)
        return;
    try {
        changeMaterialProperty(edit.material, edit.property, *value,
                               edit.frame < 0 ? std::nullopt : std::optional<int>(edit.frame));
    } catch (const std::exception& error) {
        report(error.what());
        return;
    }
    const auto property = edit.property;
    stopInlineEdit();
    status = "Updated " + property;
}

void EditorSession::setSwatch(size_t slot, std::optional<Swatch> color) {
    if (scene.palette.at(slot) == color)
        return;
    history.recordPalette(scene);
    scene.palette[slot] = color;
    redraw = true;
}

void EditorSession::pickerAction(bitgui::ColorPicker::Action action) {
    const auto& picker = *inlineEdit->picker;
    if (action == bitgui::ColorPicker::Action::apply)
        confirmPropertyValue();
    else if (action == bitgui::ColorPicker::Action::cancel) {
        inlineEdit->picker.reset();
        componentHint();
    } else if (action == bitgui::ColorPicker::Action::store) {
        auto color = picker.value.values;
        if (picker.value.components == 3)
            color[3] = 1;
        setSwatch(picker.slot, color);
    } else if (action == bitgui::ColorPicker::Action::clear)
        setSwatch(picker.slot, {});
}

int EditorSession::addImage(const fs::path& input) {
    auto catalog = scene.images;
    const int id = registerImagePath(catalog, input);
    if (scene.images.count(id))
        return id;
    renderer.prepareTexture(catalog.at(id));
    history.recordImages(scene);
    scene.images.swap(catalog);
    redraw = true;
    return id;
}

std::string EditorSession::imageLabel(int id) {
    if (!id)
        return "Default";
    if (id == -1)
        return "None";
    auto it = scene.images.find(id);
    return std::to_string(id) + "  " + (it == scene.images.end() ? "Missing image" : it->second.filename().u8string());
}

void EditorSession::chooseImage() {
    textureIds = {0, -1};
    for (const auto& entry : scene.images)
        textureIds.push_back(entry.first);
    std::vector<bitgui::NumericHudMenu::Row> rows;
    for (int id : textureIds)
        rows.emplace_back(imageLabel(id));
    rows.emplace_back("Register image...");
    auto& mat = scene.materials.at(textureMaterial);
    auto value = mat.properties.at(textureSlot);
    if (textureFrame && activeMaterialClip()) {
        auto keys = sampleMaterialKeys(activeMaterialClip()->keys, *textureFrame);
        if (keys.count(textureSlot))
            value = keys.at(textureSlot);
    }
    transformMenu.emplace(textureSlotLabel(mat, textureSlot), std::move(rows),
                          "Up/Down choose   Enter assign   Esc cancel");
    transformMenu->highlight(imageLabel(int(value.values[0])));
    choiceMenu = ChoiceMenu::textureImages;
    placingClip = false;
    redraw = true;
}

void EditorSession::openTextureSlots() {
    textureFrame.reset();
    if (selected < 0 || scene.objects[selected].batches.empty() ||
        !scene.materials.count(scene.objects[selected].material)) {
        status = "Assign a project material to the active mesh first";
        return;
    }
    textureMaterial = scene.objects[selected].material;
    const auto& mat = scene.materials.at(textureMaterial);
    textureSlots.clear();
    if (mat.shaderPath.empty())
        textureSlots.assign(phongMaps.begin(), phongMaps.end());
    else
        for (const auto& [name, value] : mat.properties)
            if (name.rfind("toyfixImage_", 0) == 0)
                textureSlots.push_back(name);
    if (textureSlots.empty()) {
        status = "This shader has no image inputs";
        return;
    }
    std::vector<bitgui::NumericHudMenu::Row> rows;
    for (const auto& slot : textureSlots)
        rows.emplace_back(textureSlotLabel(mat, slot) + "   " + imageLabel(int(mat.properties.at(slot).values[0])));
    transformMenu.emplace("Material textures", std::move(rows), "Up/Down choose   Enter edit   Esc cancel");
    choiceMenu = ChoiceMenu::textureSlots;
    placingClip = false;
}

void EditorSession::editClipProperty(bool insert) {
    auto& clip = *activeMaterialClip();
    const auto property = activeProperty();
    if (property.empty())
        return;
    if (scene.materials.at(clip.material).imageSlot(property)) {
        if (!insert && (!clip.keys.count(frame) || !clip.keys.at(frame).count(property))) {
            status = "Press K to key this texture slot";
            return;
        }
        textureFrame = frame;
        textureMaterial = clip.material;
        textureSlot = property;
        chooseImage();
        return;
    }
    if (!clip.keys.count(frame) || !clip.keys.at(frame).count(property)) {
        if (!insert) {
            status = "Press K to key this property";
            return;
        }
        auto value = scene.materials.at(clip.material).sampleForSceneFrame(frame).at(property);
        startInlineEdit(EditTarget::materialValue, {}, frame, propertyRow - trackScroll, clip.material);
        if (inlineEdit)
            loadComponentValue(property, value);
        return;
    }
    editMaterialValue({clip.material, frame, propertyRow - trackScroll});
}

Viewport EditorSession::uvTile(int width, int height) {
    int side = std::max(1, std::min({220, width - 24, height / 2 - 36}));
    return Viewport{(width - side) / 2, height / 2 + 22, side, side};
}

void EditorSession::setUv(int node, CornerAddress address, float u, float v) {
    if (!std::isfinite(u) || !std::isfinite(v))
        throw std::runtime_error("Expected finite U and V");
    auto changed = scene.objects.at(node);
    auto& corner = changed.batches.at(address.first).vertices.at(address.second);
    if (corner.uv[0] == u && corner.uv[1] == v)
        return;
    corner.uv[0] = u;
    corner.uv[1] = v;
    renderer.prepareMesh(changed);
    history.record(scene.objects);
    scene.objects[node] = std::move(changed);
    redraw = true;
}

void EditorSession::openDimensions() {
    if (!canSizePrimitive()) {
        status = "Select the most recently added primitive before editing its vertices";
        redraw = true;
        return;
    }
    const auto& primitive = *createdPrimitive;
    startInlineEdit(EditTarget::dimensions, {}, -1);
    if (!inlineEdit)
        return;
    const auto& size = primitive.size;
    MaterialValue dimensions{3, {size[0], size[1], size[2]}};
    if (primitive.flat())
        dimensions = MaterialValue{2, {size[0], size[2]}};
    loadComponentValue("Local dimensions", dimensions);
}

void EditorSession::setNodeTransform(int index, const NodeTransform& current, const AnimationKey& next) {
    auto& node = scene.objects.at(index);
    const auto& base = node.poses.empty() ? identityMatrix : node.poses.front();
    auto pose = current.updated(base, next);
    if (pose == base)
        return;
    // A camera or a descendant camera needs an invertible world pose.
    auto before = scene.objects;
    node.poses.assign(1, pose);
    try {
        const auto world = scene.worldPoses(frame);
        for (size_t i = 0; i < world.size(); ++i) {
            if (!std::all_of(world[i].begin(), world[i].end(), [](float v) { return std::isfinite(v); }))
                throw std::runtime_error("Transform exceeds the numeric range");
            if (scene.objects[i].isCamera())
                inverseAffine(world[i]);
        }
    } catch (...) {
        scene.objects.swap(before);
        throw;
    }
    history.record(std::move(before));
    redraw = true;
}

std::string EditorSession::transformNumber(float n) {
    // Hide roundoff from recovering angles and lengths from a float matrix.
    constexpr int displayDigits = 6;
    char buffer[32];
    auto text = std::to_chars(buffer, buffer + sizeof(buffer), n, std::chars_format::general, displayDigits);
    return std::string(buffer, text.ptr);
}

std::string EditorSession::xyz(const MeshPoint& v) {
    return transformNumber(v[0]) + ", " + transformNumber(v[1]) + ", " + transformNumber(v[2]);
}

std::string EditorSession::sizeSummary(const NodeTransform& transform, const MeshPoint& scale) {
    auto size = transform.scaledSize(scale);
    if (!size)
        return std::string{};
    return std::string(scene.objects.at(selected).skin ? "Bind size XYZ   " : "Scaled size XYZ   ") + xyz(*size);
}

std::string EditorSession::draftSize(const InlineEdit& edit) {
    if (!edit.transform || !edit.transform->meshSize)
        return std::string{};
    MeshPoint scale;
    constexpr int scaleStart = 6; // Position and rotation occupy the first two XYZ rows.
    for (int i = 0; i < 3; ++i) {
        auto n = edit.fields->number(scaleStart + i);
        if (!n || *n <= 0)
            return std::string("Scale must be positive");
        scale[i] = *n;
    }
    return sizeSummary(*edit.transform, scale);
}

void EditorSession::transformSelection(const AnimationKey& offset) {
    const auto nodes = selectedNodes();
    if (nodes.size() < 2)
        throw std::runtime_error("Select at least two objects");
    for (float scale : offset.scale)
        if (!(scale > 0))
            throw std::runtime_error("Scale must be positive");
    const bool rotate = offset.rotate != MeshPoint{};
    const bool scale = offset.scale != MeshPoint{1, 1, 1};
    for (int node : nodes) {
        const auto& object = scene.objects[node];
        if (scene.controllingTake(object, frame, 'm') || (rotate && scene.controllingTake(object, frame, 'r')) ||
            (scale && scene.controllingTake(object, frame, 's')))
            throw std::runtime_error("A take controls " + object.name + " at this frame");
    }
    SelectionTransform edit(scene, nodes, frame);
    edit.apply(scene, animationMatrix(offset));
    recordSelectionTransform(edit);
}

Material EditorSession::copyMaterial(const std::string& name) {
    auto copy = scene.materials.at(name);
    copy.placedValues.clear();
    copy.placedDrivers.clear();
    if (!copy.shaderPath.empty())
        copy.shader = renderer.loadEffect(copy.shaderPath);
    return copy;
}

void EditorSession::makeMeshMaterial() {
    auto& node = scene.objects.at(selected);
    const auto base = node.material.empty() ? node.name + "_Material" : node.material + "_Copy";
    auto name = base;
    for (int i = 2; scene.materials.count(name); ++i)
        name = base + "_" + std::to_string(i);
    auto material = node.material.empty()
                        ? Material::phong().withShader(
                              node.shaderPath, node.shaderPath.empty() ? nullptr : renderer.loadEffect(node.shaderPath))
                        : copyMaterial(node.material);
    history.record(scene.objects, -1, scene.materials);
    scene.materials.emplace(name, std::move(material));
    node.material = name;
    node.shaderPath.clear();
    node.shader.reset();
    status = "Assigned " + name;
    openMaterialProperties();
    redraw = true;
}

void EditorSession::openMaterialMenu() {
    if (selected < 0 || groupSelected || !secondarySelection.empty() || editingMesh() || editStrip >= 0 ||
        scene.objects[selected].batches.empty()) {
        status = "Select one mesh in Object mode";
        return;
    }
    const auto& node = scene.objects[selected];
    const bool named = !node.material.empty();
    const auto uses = named ? scene.materialUseCount(node.material) : 0;
    const auto& shader = named ? scene.materials.at(node.material).shaderPath : node.shaderPath;
    std::vector<MenuItem> items;
    if (!scene.materials.empty())
        items.emplace_back("Assign material...", [this] { openMaterialHud(); });
    if (!named || uses > 1)
        items.emplace_back(named ? "Make unique" : "Create material", [this] { makeMeshMaterial(); });
    if (named) {
        items.emplace_back("Properties...", [this] { openMaterialProperties(); });
        items.emplace_back("Textures...", [this] { openTextureSlots(); });
        if (!hidePhysics) {
            try {
                const auto details = interactionSpec().describeMaterialDriver(scene, node.material);
                if (!details.empty())
                    items.emplace_back("Hinge driver...", [&, details] { projectNotes.emplace(details); });
            } catch (const std::runtime_error& error) {
                // A broken interaction file must not block editing the material.
                items.emplace_back("Interaction error...",
                                   [&, message = std::string(error.what())] { projectNotes.emplace(message); });
            }
        }
    }
    items.emplace_back("Shader: " + (shader.empty() ? std::string("Phong") : shader.filename().u8string()),
                       [&] { chooseFile(window, OpenFile::materialShader); });
    items.emplace_back("Shader details...", [&, name = node.name] {
        if (selected >= 0 && scene.objects.at(selected).name == name)
            projectNotes.emplace(shaderDetails(selected));
    });
    if (!shader.empty())
        items.emplace_back("Restore Phong", [&] { assign({}); });
    auto title = named ? node.material + " (" + std::to_string(uses) + (uses == 1 ? " mesh)" : " meshes)")
                       : "Material for " + node.name;
    openToolbarMenu(title, std::move(items));
}

void EditorSession::barTransform(SDL_Keycode key) {
    beginEditorTransform(key);
    confirmBarTransform = transformMode != 0;
}

void EditorSession::keyFromBar() {
    if (poseClipOpen())
        setKey();
    else if (selected >= 0 && !editingMesh())
        showClips();
    else
        throw std::runtime_error("Select a node and open an editable pose clip");
}

void EditorSession::prepareBake(int path, int target, RenderRange range, bool location, bool rotation, bool preview) {
    if (editStrip >= 0 || interactive)
        throw std::runtime_error("Return to the movie before baking");
    auto data = sampleSplineBake(scene, path, target, range, location, rotation);
    std::string name = "Spline_Bake";
    for (int i = 2; scene.hasClip(name); ++i)
        name = "Spline_Bake_" + std::to_string(i);
    auto before = scene.sequence;
    auto clips = scene.clips;
    try {
        scene.clips.emplace(name, std::move(data.clip));
        scene.sequence.placements.push_back({name, scene.objects[target].bindingName(), range.first});
        scene.validateSequence();
    } catch (...) {
        scene.clips.swap(clips);
        std::swap(scene.sequence, before);
        throw;
    }
    if (preview) {
        scene.clips.swap(clips);
        std::swap(scene.sequence, before);
        pathPreview = PathPreview{std::move(data.previewOffsets), target, Clock::now(), {}};
        playing = false;
    } else {
        history.record(scene.objects, -1, {}, {}, {}, std::move(before), std::move(clips));
        refreshTracks();
        seek(range.first);
        status = "Baked " + name + " | " + std::to_string(range.last - range.first + 1) + " pose keys";
    }
    redraw = true;
}

} // namespace toyfix
