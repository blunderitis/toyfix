#include "editor_session.hpp"

namespace toyfix {

void EditorSession::updateInputGeometry() {
    space = bitgui::DisplaySpace::fromWindow(window);
    width = space.width;
    height = space.height;
    logicalWidth = space.windowWidth;
    logicalHeight = space.windowHeight;
    refreshTracks();
    base = timelineBottom(width, height);
    bar = base + (interactive ? 0 : timelineBar(width, height));
    view = interactive || renderView ? fit(scene, std::max(1, width), std::max(1, height), 0)
                                     : Viewport{0, 0, std::max(1, width), std::max(1, height)};
}

int EditorSession::pixelX(float x) {
    return space.inputX(x);
}

int EditorSession::pixelY(float y) {
    return space.inputY(y);
}

bool EditorSession::changeBodyTarget(int node, bool extend) {
    if (node < 0 || node >= int(scene.objects.size()))
        return false;
    auto nodes = extend ? selectedNodes() : std::vector<int>{};
    const auto existing = std::find(nodes.begin(), nodes.end(), node);
    if (existing == nodes.end())
        nodes.push_back(node);
    else
        nodes.erase(existing);
    if (nodes.empty()) {
        bodyEditor->error = "Keep one mesh selected or close Physics";
        return false;
    }
    // Do not change the viewport selection until the open page can
    // represent every proposed target. Never skip just one silently.
    auto next = makeBodyEditor(nodes);
    if (!next.resume(*bodyEditor)) {
        bodyEditor->error = scene.objects[node].name + " | " + next.error;
        return false;
    }
    selectNode(node, false, extend);
    bodyEditor.emplace(std::move(next));
    bodyBadgeNode = -1;
    return true;
}

void EditorSession::pickBody(int x, int y) {
    if (y < bar || bodyEditor->overMenu(x, y))
        return;
    renderer.draw(frame, framebufferView(space, view), RenderPass::objectIds, nav, -1);
    const int node = Renderer::readObjectId(space.framebufferX(x), space.framebufferY(y));
    redraw = true;
    if (node < 0)
        return;
    try {
        changeBodyTarget(node, extendSelection());
    } catch (const std::exception& e) {
        bodyEditor->error = e.what();
    }
}

void EditorSession::cycleBody(int direction) {
    const int count = int(scene.objects.size());
    try {
        for (int step = 1; step < count; ++step) {
            const int node = (selected + direction * step + count) % count;
            if (!scene.objects[node].batches.empty() && changeBodyTarget(node, multiSelect))
                return;
        }
        bodyEditor->error = "No other mesh supports this page";
    } catch (const std::exception& e) {
        bodyEditor->error = e.what();
    }
}

bool EditorSession::vertexShortcut() {
    return editingMesh() && (heldModifiers & SDL_KMOD_CTRL) && !(heldModifiers & (SDL_KMOD_ALT | SDL_KMOD_GUI));
}

void EditorSession::pickViewport(int x, int y) {
    if (editingPoints()) {
        const auto world = scene.worldPoses(frame);
        const auto camera = previewCamera(scene, frame, nav, float(view.width) / view.height);
        const auto clip = compose(camera.projection, camera.view);
        const int root = pointRoot();
        int closest = -1;
        float distance = 16.f;
        for (size_t i = 0; i < world.size(); ++i) {
            if (scene.objects[i].parent != root || !isSplinePoint(scene, int(i)))
                continue;
            const auto& pose = world[i];
            auto projected = projectMeshPoint({pose[12], pose[13], pose[14]}, clip, view);
            if (!projected)
                continue;
            float d = std::hypot(projected->x - x, projected->y - y);
            if (d < distance) {
                distance = d;
                closest = int(i);
            }
        }
        if (closest >= 0) {
            selectNode(closest, false, false);
            editMode = EditMode::splinePoints;
        }
        return;
    }
    const auto pixels = framebufferView(space, view);
    renderer.draw(frame, pixels, editingMesh() ? RenderPass::vertexDepth : RenderPass::objectIds, nav,
                  editingMesh() ? selected : -1);
    if (editingMesh() && selected >= 0) {
        const auto world = scene.worldPoses(frame);
        const auto camera = previewCamera(scene, frame, nav, static_cast<float>(view.width) / view.height);
        const auto clip = compose(camera.projection, compose(camera.view, world[selected]));
        const auto point =
            pickMeshPoint(scene.objects[selected], clip, pixels, space.framebufferX(x), space.framebufferY(y),
                          float(space.pixelWidth) / width, float(space.pixelHeight) / height);
        if (point && vertexShortcut()) {
            vertexPivotCommand({*point}, (heldModifiers & SDL_KMOD_SHIFT) != 0);
        } else if (point) {
            if (!extendSelection())
                vertexOverlay.selection.clear();
            toggleVertex(*point);
        }
        redraw = true;
        return;
    }
    const int picked = Renderer::readObjectId(space.framebufferX(x), space.framebufferY(y));
    if (picked >= 0 && picked < static_cast<int>(scene.objects.size())) {
        // A hierarchy can contain an entire imported scene. Pick the visible
        // part directly. Spline handles belong to the curve outside point edit.
        const int node = isSplinePoint(scene, picked) ? scene.objects[picked].parent : picked;
        selectNode(node, false, extendSelection());
    } else {
        selectNode(-1, false, false);
    }
    status.clear();
    redraw = true;
}

void EditorSession::pickWithTool(int x, int y) {
    clearStripSelection();
    clearKeyEditTarget();
    pickViewport(x, y);
}

void EditorSession::addFbx(const fs::path& source, int parent) {
    fs::path assets;
    try {
        const auto offset = static_cast<int>(scene.objects.size());
        auto imported = importFbx(fs::absolute(source), workingScene, assets);
        if (imported.size() > static_cast<size_t>(0xffffff - offset))
            throw std::runtime_error("Scene node limit reached");
        std::set<std::string> names;
        for (const auto& object : scene.objects) {
            names.insert(object.name);
            names.insert(object.sidecarName);
        }
        auto catalog = scene.images;
        for (auto& object : imported) {
            Scene::collectImages(catalog, object);
            const auto base = object.name;
            for (int i = 2; !names.insert(object.name).second; ++i)
                object.name = base + "_" + std::to_string(i);
            object.parent = object.parent < 0 ? parent : offset + object.parent;
            renderer.prepareMesh(object);
        }
        auto before = scene.objects;
        scene.objects.reserve(scene.objects.size() + imported.size());
        scene.images.swap(catalog);
        history.record(std::move(before), -1, {}, {}, {}, {}, {}, {}, std::move(catalog));
        scene.objects.insert(scene.objects.end(), std::make_move_iterator(imported.begin()),
                             std::make_move_iterator(imported.end()));
        resetTrackSelection();
        leaveMeshEdit();
        selected = offset;
        groupSelected = true;
        status = "Imported " + source.filename().u8string();
    } catch (const std::exception& error) {
        if (!assets.empty()) {
            std::error_code ignored;
            for (fs::directory_iterator it(assets, ignored), end; !ignored && it != end; it.increment(ignored)) {
                std::error_code removeError;
                fs::remove(it->path(), removeError);
            }
            fs::remove(assets, ignored);
        }
        report(error.what());
        SDL_Log("FBX import failed: %s", error.what());
    }
    redraw = true;
}

void EditorSession::chooseWorkspaceItem(bool setRoot) {
    try {
        auto source = files->choose(*navigator, workspaceRoot, setRoot);
        if (source.empty()) {
            fileSearch = false;
            SDL_StopTextInput(window);
            status = "Workspace: " + workspaceRoot.u8string();
        } else if (!fs::is_regular_file(source)) {
            report("File unavailable: " + source.u8string());
        } else {
            closeNavigator();
            if (isFbxFile(source))
                addFbx(source, -1);
            else
                switchDocument({std::move(source)});
        }
    } catch (const std::exception& error) {
        report(error.what());
    }
    redraw = true;
}

void EditorSession::activateTrack(int node) {
    if (node == selected)
        return;
    const auto found = std::find_if(secondarySelection.begin(), secondarySelection.end(),
                                    [node](const auto& entry) { return entry.first == node; });
    if (found == secondarySelection.end())
        return;
    std::swap(selected, found->first);
    std::swap(groupSelected, found->second);
    scene.previewKey.reset();
}

} // namespace toyfix
