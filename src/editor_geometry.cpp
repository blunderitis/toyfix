#include "editor_session.hpp"

namespace toyfix {

bool EditorSession::meshSelection() {
    if (!movieSelection())
        return false;
    const auto nodes = selectedNodes();
    return std::all_of(nodes.begin(), nodes.end(), [&](int i) { return !scene.objects[i].batches.empty(); });
}

void EditorSession::applyTransform(std::vector<int> nodes, TransformPart part, MeshPoint origin) {
    const auto spec = interactionSpec();
    for (int index : nodes)
        if (spec.colliderFor(scene.objects.at(index)))
            throw std::runtime_error("Remove the physics body on " + scene.objects[index].name +
                                     " first. Refit it afterwards.");
    // Baking a parent compensates its children. Bake their adjusted poses next.
    std::sort(nodes.begin(), nodes.end());
    auto before = scene.objects;
    std::vector<int> changed;
    try {
        for (int index : nodes)
            if (applyMeshTransform(scene, index, frame, part, origin))
                changed.push_back(index);
        if (changed.empty()) {
            status = part == TransformPart::origin ? "Origin already here" : "Transform already at its default";
            return;
        }
        for (int index : changed)
            renderer.prepareMesh(scene.objects[index]);
    } catch (...) {
        scene.objects.swap(before);
        throw;
    }
    history.record(std::move(before));
    status = part == TransformPart::origin
                 ? "Set origin of " + scene.objects[nodes.front()].name
                 : "Applied transform to " + (nodes.size() == 1 ? scene.objects[nodes.front()].name
                                                                : std::to_string(nodes.size()) + " meshes");
    redraw = true;
}

void EditorSession::setVertexPivot(int node, const MeshSelection& points, bool origin) {
    const auto& object = scene.objects.at(node);
    const auto center = meshSelectionCenter(object, points);
    finishViewGesture();
    if (origin) {
        if (editStrip >= 0 || scene.previewClip || previewSkin)
            throw std::runtime_error("Return to the movie before moving the mesh origin");
        if (object.skin)
            throw std::runtime_error("The bind skeleton depends on this mesh origin");
        applyTransform({node}, TransformPart::origin, center);
    } else {
        const auto before = nav;
        const auto pivot = vertexFocus(scene, frame, node, center, nav, previewAspect());
        const int camera = scene.inspectionCameraNode();
        if (camera >= 0)
            cameraPivots[scene.objects[camera].bindingName()] = pivot;
        else if (!(nav == before))
            history.recordView(before, nav);
        status = "Orbit pivot set";
    }
    redraw = true;
}

void EditorSession::vertexPivotCommand(const MeshSelection& points, bool origin) {
    try {
        setVertexPivot(selected, points, origin);
    } catch (const std::exception& e) {
        report(e.what());
    }
}

void EditorSession::focusSelection() {
    if (editingMesh() && !vertexOverlay.selection.empty()) {
        vertexPivotCommand(vertexOverlay.selection, false);
        return;
    }
    finishViewGesture();
    status = navigate([&](Navigation& n) { return frameSelection(n, true); }) ? "" : "No geometry to frame";
    redraw = true;
}

void EditorSession::openApplyTransform() {
    if (!meshSelection())
        throw std::runtime_error("Select meshes in Object mode on the movie timeline");
    const auto nodes = selectedNodes();
    std::vector<MenuItem> items;
    for (auto option : applyOptions) {
        std::string label = option.label;
        if (option.part == TransformPart::location || option.part == TransformPart::all)
            label += nodes.size() > 1                     ? " (reset each pivot)"
                     : scene.objects[selected].parent < 0 ? " (move pivot to world origin)"
                                                          : " (move pivot to parent origin)";
        items.emplace_back(label, [&, nodes, part = option.part] { applyTransform(nodes, part); });
    }
    playing = false;
    const auto title = nodes.size() == 1 ? scene.objects[selected].name : std::to_string(nodes.size()) + " meshes";
    openToolbarMenu("Apply Transform | " + title, std::move(items));
}

void EditorSession::duplicate(std::optional<MeshPoint> offset, bool fromToolbar) {
    if (!singleMovieMesh())
        throw std::runtime_error("Select one mesh in Object mode on the movie timeline");
    const auto spec = interactionSpec();
    const auto* body = spec.colliderFor(scene.objects[selected]);
    if (body && spec.physics.size() >= InteractiveSpec::maxColliders)
        throw std::runtime_error("At most 128 interactive colliders are supported");
    auto copy = duplicateMesh(scene, selected, frame, body);
    auto& pose = copy.poses.front();
    const MeshPoint origin{pose[12], pose[13], pose[14]};
    if (offset) {
        for (int i = 0; i < 3; ++i) {
            pose[12 + i] += (*offset)[i];
            if (!std::isfinite(pose[12 + i]))
                throw std::runtime_error("Invalid duplicate offset");
        }
    }
    renderer.prepareMesh(copy);
    finishViewGesture();
    playing = false;
    const int source = selected;
    scene.objects.push_back(std::move(copy));
    selectNode(int(scene.objects.size()) - 1, false, false);
    pendingDuplicate = PendingDuplicate{source, origin};
    if (offset) {
        finishDuplicate(true, offset);
    } else {
        beginEditorTransform(SDLK_M);
        confirmBarTransform = fromToolbar;
    }
    redraw = true;
}

void EditorSession::repeatDuplicate() {
    if (!duplicateOffset)
        throw std::runtime_error("Duplicate and move a mesh first");
    duplicate(duplicateOffset);
}

void EditorSession::chooseSplinePoint(int root, int direction) {
    const int count = int(scene.objects.size());
    for (int step = 1; step <= count; ++step) {
        int node = (selected + direction * step + count) % count;
        if (scene.objects[node].parent == root && isSplinePoint(scene, node)) {
            selectNode(node, false, false);
            editMode = EditMode::splinePoints;
            return;
        }
    }
    status = "Add a spline point first";
}

bool EditorSession::canEditVertices() {
    if (selected < 0 || !secondarySelection.empty())
        return false;
    const auto& node = scene.objects[selected];
    return node.spline || pointRoot() >= 0 || (!groupSelected && !node.batches.empty());
}

void EditorSession::stepVertex(bool next) {
    const auto points = meshPoints(scene.objects.at(selected));
    if (points.empty()) {
        vertexOverlay.cursor.reset();
        return;
    }
    auto it = points.begin();
    if (next) {
        if (vertexOverlay.cursor)
            it = points.upper_bound(*vertexOverlay.cursor);
        if (it == points.end())
            it = points.begin();
    } else {
        it = vertexOverlay.cursor ? points.lower_bound(*vertexOverlay.cursor) : points.end();
        if (it == points.begin())
            it = points.end();
        --it;
    }
    vertexOverlay.cursor = it->first;
    redraw = true;
}

void EditorSession::toggleVertex(unsigned id) {
    vertexOverlay.cursor = id;
    if (!vertexOverlay.selection.insert(id).second)
        vertexOverlay.selection.erase(id);
    redraw = true;
}

void EditorSession::selectAllVertices() {
    for (const auto& [id, point] : meshPoints(scene.objects.at(selected)))
        vertexOverlay.selection.insert(id);
    redraw = true;
}

void EditorSession::clearVertices() {
    vertexOverlay.selection.clear();
    redraw = true;
}

void EditorSession::toggleVertexMode() {
    if (transformMode)
        endTransform(false);
    scene.previewKey.reset();
    poseMode = false;
    selectedKeys.clear();
    if (editingPoints()) {
        selectNode(pointRoot(), false, false);
    } else if (editingMesh()) {
        leaveMeshEdit();
        status.clear();
    } else if (canEditVertices() && scene.objects[selected].spline) {
        chooseSplinePoint(selected, 1);
    } else if (canEditVertices() && pointRoot() >= 0) {
        editMode = EditMode::splinePoints;
        status.clear();

    } else if (canEditVertices()) {
        editMode = EditMode::vertices;
        stepVertex(true);
        status = "[ ] browse, Enter toggles, F orbit pivot, O O set origin, U edit UVs";
    } else {
        status = "Select one mesh or spline to edit its points";
    }
    redraw = true;
}

void EditorSession::deleteNodes(std::set<int> nodes) {
    if (nodes.empty())
        return;
    // A spline owns its control points. Other children retain their world transforms.
    for (size_t i = 0; i < scene.objects.size(); ++i)
        if (isSplinePoint(scene, int(i)) && nodes.count(scene.objects[i].parent))
            nodes.insert(int(i));
    for (size_t i = 0; i < scene.objects.size(); ++i) {
        const auto& cue = scene.objects[i].release;
        if (nodes.count(int(i)) || !cue || cue->contact.empty())
            continue;
        for (int removed : nodes)
            if (scene.objects[removed].matchesSidecarName(cue->contact))
                throw std::runtime_error("Remove the contact release on " + scene.objects[i].name + " first");
    }
    auto before = scene.objects;
    auto survivingName = [&](int index) {
        return index < 0 || nodes.count(index) ? std::string{} : before[index].name;
    };
    auto selection = survivingName(selected);
    auto root = editingPoints() ? survivingName(pointRoot()) : std::string{};
    try {
        for (auto it = nodes.rbegin(); it != nodes.rend(); ++it)
            removeSceneNode(scene, *it);
    } catch (...) {
        scene.objects.swap(before);
        throw;
    }
    history.recordDeletion(std::move(before), nodes, scene.recordSet, nav);
    selected = -1;
    resetTrackSelection();
    closeClip();
    clearStripSelection();
    auto find = [&](const std::string& name) -> int {
        if (!name.empty())
            for (size_t i = 0; i < scene.objects.size(); ++i)
                if (scene.objects[i].name == name)
                    return int(i);
        return -1;
    };
    if (scene.inspectionCameraNode() < 0)
        scene.inspectionCamera.clear();
    selectNode(find(selection), false, false);
    if (!root.empty()) {
        int parent = find(root);
        if (selected < 0 && parent >= 0) {
            selectNode(parent, false, false);
            chooseSplinePoint(parent, 1);
        } else
            editMode = pointRoot() == parent ? EditMode::splinePoints : EditMode::object;
    }
    status = nodes.size() == 1 ? "Deleted node" : "Deleted " + std::to_string(nodes.size()) + " nodes";
}

void EditorSession::deleteSelected() {
    if (selected < 0 || editingMesh() || editStrip >= 0 || scene.previewClip || previewSkin)
        return;
    std::set<int> nodes{selected};
    for (const auto& entry : secondarySelection)
        nodes.insert(entry.first);
    deleteNodes(std::move(nodes));
}

void EditorSession::openAddMenu(bool child) {
    if (child && (selected < 0 || !secondarySelection.empty())) {
        status = "Select one parent before adding a child";
        redraw = true;
        return;
    }
    addParent = child ? selected : -1;
    std::vector<bitgui::NumericHudMenu::Row> rows{{"Mesh", 1, false}};
    for (auto kind : primitiveNames)
        rows.emplace_back(kind, 2, true);
    rows.insert(rows.end(), {{"Import FBX...", 2, true},
                             {"Camera", 1, true},
                             {"Light", 1, false},
                             {"Point", 2, true},
                             {"Directional", 2, true},
                             {"Spot", 2, true},
                             {"Area", 2, true},
                             {"Spline", 1, true}});
    if (!child)
        rows.emplace_back("Spline point", 2, true);
    rows.emplace_back("Empty", 1, true);
    if (!child)
        rows.emplace_back("Material", 1, true);
    placingClip = false;
    choiceMenu = ChoiceMenu::add;
    transformMenu.emplace(child ? "Add child of " + scene.objects[addParent].name : "Add at root", std::move(rows));
    playing = scrubbing = panning = orbiting = false;
    redraw = true;
}

void EditorSession::advanceTicks(int steps) {
    if (!interactivePause)
        throw std::runtime_error("Pause before stepping physics");
    if (transformMode)
        endTransform(false);
    restorePausedPoses(true);
    try {
        for (int i = 0; i < steps; ++i) {
            run->tick(scene, frame, playing, true);
            if (const auto sample = run->animationFrame()) {
                frame = static_cast<int>(*sample);
                if (frame == last)
                    playing = false;
            }
        }
    } catch (...) {
        pauseCurrentRun();
        throw;
    }
    pauseCurrentRun();
    redraw = true;
}

void EditorSession::stepRun() {
    try {
        advanceTicks(1);
        status = "Stepped one physics tick";
    } catch (const std::exception& error) {
        report(error.what());
    }
}

void EditorSession::setPaused(bool pause) {
    if (!run || !run->canPause())
        throw std::runtime_error("Pause requires a Bullet3 rigid-body scene or script");
    if (pause == bool(interactivePause))
        return;
    if (transformMode)
        endTransform(false);
    if (!pause) {
        restorePausedPoses(true);
        status.clear();
    } else {
        pauseCurrentRun();
        status = hidePhysics            ? "Paused"
                 : run->physicsEngine() ? "Select a dynamic box to move, rotate, or scale"
                                        : "F8 advances one simulation step";
    }
    redraw = true;
}

void EditorSession::pauseRun() {
    try {
        setPaused(!interactivePause);
    } catch (const std::exception& error) {
        report(error.what());
    }
}

} // namespace toyfix
