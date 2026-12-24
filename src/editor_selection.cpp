#include "editor_session.hpp"

namespace toyfix {

std::vector<Object>::iterator EditorSession::transformTarget() {
    return std::find_if(scene.objects.begin(), scene.objects.end(),
                        [&](const Object& object) { return object.name == rotationNode; });
}

bool EditorSession::frameSelection(Navigation& nav, bool preserveScale) {
    const float aspect = previewAspect();
    if (!editingMesh() && !secondarySelection.empty()) {
        auto nodes = secondarySelection;
        nodes.emplace_back(selected, groupSelected);
        return focusView(scene, frame, -1, true, nav, preserveScale, &nodes, aspect);
    }
    const int target = selected == scene.inspectionCameraNode() ? -1 : selected;
    return focusView(scene, frame, target, true, nav, preserveScale, nullptr, aspect);
}

void EditorSession::leaveMeshEdit() {
    editMode = EditMode::object;
    vertexOverlay = {};
    redraw = true;
}

std::vector<std::pair<int, bool>>::iterator EditorSession::secondaryNode(int node) {
    return std::find_if(secondarySelection.begin(), secondarySelection.end(),
                        [node](const auto& entry) { return entry.first == node; });
}

void EditorSession::selectNode(int node, bool group, bool extend) {
    if ((scene.previewClip || previewSkin) && (selected != node || extend))
        closeClip();
    if (extend && node < 0)
        return;
    if (!extend) {
        resetTrackSelection();
        selected = node;
        groupSelected = group;
    } else {
        selectedKeys.clear();
        clearKeyEditTarget();
        scene.previewKey.reset();
        poseMode = false;
        if (node == selected) {
            if (secondarySelection.empty()) {
                selected = -1;
                groupSelected = false;
            } else {
                std::tie(selected, groupSelected) = secondarySelection.back();
                secondarySelection.pop_back();
            }
        } else {
            const auto previous = secondaryNode(node);
            if (previous != secondarySelection.end()) {
                secondarySelection.erase(previous);
            } else {
                if (selected >= 0)
                    secondarySelection.emplace_back(selected, groupSelected);
                selected = node;
                groupSelected = group;
            }
        }
    }
    leaveMeshEdit();
    if (scene.previewClip && !scene.previewClip->node.empty())
        poseMode = true;
    status.clear();
}

void EditorSession::insertNode(Object object) {
    closeClip();
    if (!validNewNodeName(object.name))
        throw std::runtime_error("Enter a node name without spaces");
    if (scene.objects.size() >= 0xffffff)
        throw std::runtime_error("Scene node limit reached");
    if (std::any_of(scene.objects.begin(), scene.objects.end(),
                    [&](const Object& mesh) { return mesh.matchesSidecarName(object.name); }))
        throw std::runtime_error("A node already has that name");
    renderer.prepareMesh(object);
    auto before = scene.objects;
    auto catalog = scene.images;
    Scene::collectImages(catalog, object);
    scene.objects.push_back(std::move(object));
    resetTrackSelection();
    if (catalog != scene.images) {
        scene.images.swap(catalog);
        history.record(std::move(before), -1, {}, {}, {}, {}, {}, {}, std::move(catalog));
    } else
        history.record(std::move(before));
    selected = static_cast<int>(scene.objects.size()) - 1;
    groupSelected = false;
    leaveMeshEdit();
    status.clear();
    redraw = true;
}

void EditorSession::addPrimitive(std::string kind, const std::array<float, 3>& size, int parent) {
    insertNode(makePrimitive(scene, kind, parent, size));
    createdPrimitive = CreatedPrimitive{std::move(kind), size, scene.objects[selected].batches.front().gpuVertices};
}

bool EditorSession::canSizePrimitive() {
    if (!createdPrimitive || selected < 0 || !secondarySelection.empty() || groupSelected || editingMesh() ||
        editStrip >= 0)
        return false;
    const auto& batches = scene.objects.at(selected).batches;
    // A mesh edit replaces its GPU buffer. Never regenerate over hand-edited geometry.
    return batches.size() == 1 && batches.front().gpuVertices == createdPrimitive->geometry.lock();
}

void EditorSession::addSpline(const std::string& name, Matrix origin, const std::vector<SplinePoint>& points,
                              int parent) {
    auto exists = [&](const std::string& n) {
        return std::any_of(scene.objects.begin(), scene.objects.end(),
                           [&](const Object& o) { return o.matchesSidecarName(n); });
    };
    if (!validNewNodeName(name) || exists(name))
        throw std::runtime_error("Choose a unique spline name without spaces");
    if (points.size() < 2 || points.size() + scene.objects.size() + 1 > 0xffffff)
        throw std::runtime_error("Invalid spline point count");
    Object root;
    root.name = name;
    root.parent = parent;
    root.spline = true;
    root.poses = {origin};
    const int index = int(scene.objects.size());
    std::vector<Object> added{std::move(root)};
    for (const auto& pos : points) {
        Object point;
        point.name = name + "_Point_" + std::to_string(added.size());
        while (exists(point.name))
            point.name += "_";
        point.parent = index;
        point.poses = {identityMatrix};
        std::copy(pos.begin(), pos.end(), point.poses[0].begin() + 12);
        added.push_back(std::move(point));
    }
    closeClip();
    auto before = scene.objects;
    scene.objects.insert(scene.objects.end(), std::make_move_iterator(added.begin()),
                         std::make_move_iterator(added.end()));
    history.record(std::move(before));
    resetTrackSelection();
    selectNode(index, false, false);
    status = "Spline | Move its child points to shape the path";
    redraw = true;
}

Object EditorSession::captureCamera(std::string name) {
    // Resolve pan at the viewport aspect, then store the movie aspect lens.
    const float aspect = previewAspect();
    auto camera = previewCamera(scene, frame, nav, aspect);
    const float ratio = aspect > 0 ? float(scene.width) / scene.height / aspect : 1;
    for (int col = 0; col < 4; ++col)
        camera.projection[4 * col] /= ratio;
    Object node;
    node.name = std::move(name);
    node.poses = {inverseAffine(camera.view)};
    node.cameraProjections = {camera.projection};
    return node;
}

void EditorSession::addCamera(std::string name, int parent) {
    auto camera = captureCamera(std::move(name));
    camera.parent = parent;
    if (parent >= 0)
        camera.poses.front() = compose(inverseAffine(scene.worldPoses(frame).at(parent)), camera.poses.front());
    insertNode(std::move(camera));
}

void EditorSession::addLight(Object node) {
    const auto count =
        std::count_if(scene.objects.begin(), scene.objects.end(), [](const Object& o) { return o.light.has_value(); });
    if (count >= renderer.lightLimit())
        throw std::runtime_error("Scene light limit reached");
    insertNode(std::move(node));
    if (count == 0) {
        status = "Default light off | Object > Light > Intensity";
        remember("The first scene light replaces the default Phong light. If the scene looks dark, move the light or "
                 "raise Object > Light > Intensity.");
    }
}

void EditorSession::addMaterial(const std::string& name) {
    if (name.empty() || name.find_first_of("\r\n\t") != std::string::npos || scene.materials.count(name))
        throw std::runtime_error("Material name is empty or already in use");
    history.record(scene.objects, -1, scene.materials);
    scene.materials.emplace(name, Material::phong());
    redraw = true;
}

void EditorSession::assignMaterial(Object& node, const std::string& name) {
    if (node.batches.empty())
        throw std::runtime_error("Select a mesh to assign a material");
    if (!scene.materials.count(name))
        throw std::runtime_error("Unknown material: " + name);
    if (node.material == name)
        return;
    history.record(scene.objects);
    node.material = name;
    node.shaderPath.clear();
    node.shader.reset();
    redraw = true;
}

} // namespace toyfix
