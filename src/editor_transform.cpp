#include "editor_session.hpp"

namespace toyfix {

void EditorSession::openMaterialHud() {
    if (selected < 0 || scene.objects[selected].batches.empty())
        status = "Select a mesh to assign a material";
    else if (scene.materials.empty())
        status = "No materials in this project";
    else if (!overlayFonts.hasFont())
        status = "No HUD font available";
    else {
        std::vector<bitgui::NumericHudMenu::Row> rows;
        for (const auto& entry : scene.materials)
            rows.emplace_back(entry.first);
        transformMenu.emplace("Assign material", std::move(rows), "Up/Down choose   Enter assign   Esc cancel");
        transformMenu->highlight(scene.objects[selected].material);
        choiceMenu = ChoiceMenu::material;
        placingClip = false;
    }
    redraw = true;
}

bool EditorSession::applyMeshEdit(Object& node, const MeshPoint& offset, char axis, float factor) {
    auto changed = node;
    if (!editMeshPoints(changed, vertexOverlay.selection, offset, axis, factor))
        return false;
    renderer.prepareMesh(changed);
    node.batches.swap(changed.batches);
    return true;
}

AnimationKey EditorSession::poseAtPlayhead() {
    if (scene.previewKey && scene.previewKey->first == selected && scene.previewKey->second.frame == frame)
        return scene.previewKey->second;
    AnimationKey key;
    if (scene.previewClip && !scene.previewClip->node.empty()) {
        const auto& p = *scene.previewClip;
        const auto& clip = scene.clips.at(p.clip);
        key = samplePoseClip(clip, frame - p.start, scene.fps);
    } else
        key = sampleAnimation(scene.objects[selected].animation, frame);
    key.frame = frame;
    return key;
}

void EditorSession::applyPose(AnimationKey key, char mode, char axis, float amount) {
    const int component = axis ? axis - 'x' : mode == 'r' ? 2 : 0;
    if (mode == 'm')
        key.translate[component] += amount;
    if (mode == 'r')
        key.rotate[component] += amount;
    if (mode == 's') {
        for (int i = 0; i < 3; ++i)
            if (!axis || i == component)
                key.scale[i] *= amount;
    }
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(key.translate[i]) || !std::isfinite(key.rotate[i]) || !std::isfinite(key.scale[i]) ||
            key.scale[i] <= 0)
            throw std::runtime_error("Pose values must be finite and scale must be positive");
    scene.previewKey = std::make_pair(selected, key);
}

void EditorSession::applyKeyboardTransform(float amount) {
    if (poseMode && !editingMesh()) {
        applyPose(poseAtPlayhead(), transformMode, rotationAxis, amount);
        return;
    }
    const bool changed =
        transformMode == 'r' ? std::remainder(amount, 360.0f) != 0 : amount != (transformMode == 's' ? 1.0f : 0.0f);
    if (!changed)
        return;
    if (selectionTransform) {
        selectionTransform->apply(scene, selectionOffset(transformMode, rotationAxis, amount), true);
        return;
    }
    auto before = (interactivePause || pendingDuplicate) ? std::vector<Object>{} : scene.objects;
    if (editingMesh()) {
        const auto node = transformTarget();
        if (node == scene.objects.end())
            throw std::runtime_error("Selected mesh no longer exists");
        MeshPoint offset{};
        if (transformMode == 'm')
            offset[rotationAxis ? rotationAxis - 'x' : 0] = amount;
        if (!applyMeshEdit(*node, offset, rotationAxis, transformMode == 's' ? amount : 1))
            return;
    } else {
        transformNode(scene, rotationNode, transformMode, rotationAxis, amount);
    }
    if (!interactivePause && !pendingDuplicate)
        history.record(std::move(before));
}

void EditorSession::storePoseKey(const std::string& clipName, AnimationKey key, bool preserveInterpolation) {
    auto& keys = scene.clips.at(clipName).keys;
    auto at = std::lower_bound(keys.begin(), keys.end(), key.frame,
                               [](const AnimationKey& existing, int frame) { return existing.frame < frame; });
    const bool replace = at != keys.end() && at->frame == key.frame;
    if (replace && preserveInterpolation)
        key.interpolation = at->interpolation;
    if (replace && *at == key)
        return;
    editPoseClip(clipName, [&](AnimationClip& data) {
        if (replace)
            *at = key;
        else
            data.keys.insert(at, key);
    });
}

void EditorSession::setKey() {
    if (selected < 0 || editingMesh()) {
        status = "Select a node to add a key";
        return;
    }
    const auto& node = scene.objects[selected];
    const auto& name = node.bindingName();
    if (name.empty() || name.find_first_of("\r\n\t") != std::string::npos) {
        status = "Node name is incompatible with animation YAML";
        return;
    }
    seek(frame);
    auto key = poseAtPlayhead();
    try {
        const auto& p = *scene.previewClip;
        if (frame < p.start)
            throw std::runtime_error("Key precedes the clip");
        key.frame = static_cast<int>(std::lround((frame - p.start) * 1000.0 / scene.fps));
        storePoseKey(p.clip, key, true);
        scene.previewKey.reset();
        poseMode = true;
        status = "Keyed " + p.clip;
    } catch (const std::exception& error) {
        report(error.what());
    }
}

bool EditorSession::changeSelectedKeys(bool erase) {
    if (selectedKeys.empty())
        return false;
    auto before = scene.objects;
    for (int node : tracks) {
        auto& keys = scene.objects[node].animation;
        if (erase) {
            keys.erase(std::remove_if(keys.begin(), keys.end(),
                                      [&](const auto& key) { return selectedKeys.count({node, key.frame}) != 0; }),
                       keys.end());
        } else {
            for (auto& key : keys) {
                if (!selectedKeys.count({node, key.frame}))
                    continue;
                switch (key.interpolation) {
                case KeyInterpolation::linear:
                    key.interpolation = KeyInterpolation::smooth;
                    break;
                case KeyInterpolation::smooth:
                    key.interpolation = KeyInterpolation::hold;
                    break;
                case KeyInterpolation::hold:
                    key.interpolation = KeyInterpolation::linear;
                    break;
                }
                status = key.interpolation == KeyInterpolation::linear   ? "Linear keys"
                         : key.interpolation == KeyInterpolation::smooth ? "Smooth keys"
                                                                         : "Held keys";
            }
        }
    }
    history.record(std::move(before));
    if (erase) {
        selectedKeys.clear();
        status = "Deleted pose keys";
    }
    scene.previewKey.reset();
    return true;
}

void EditorSession::finishDuplicate(bool commit, std::optional<MeshPoint> offset) {
    const auto pending = *pendingDuplicate;
    pendingDuplicate.reset();
    if (!commit) {
        scene.objects.pop_back();
        selectNode(pending.source, false, false);
        return;
    }
    // Insertion and placement are one undoable edit, including keyboard step moves.
    // Reuse the requested offset on repeats to avoid compounding rounding errors.
    if (!offset) {
        const auto& pose = scene.objects.back().poses.front();
        offset.emplace();
        for (int i = 0; i < 3; ++i)
            (*offset)[i] = pose[12 + i] - pending.origin[i];
    }
    duplicateOffset = offset;
    history.recordDuplicate(scene, pending.source);
}

void EditorSession::recordSelectionTransform(const SelectionTransform& edit) {
    if (!edit.changed(scene))
        return;
    auto before = scene.objects;
    edit.restore(before);
    history.record(std::move(before));
    redraw = true;
}

void EditorSession::endTransform(bool commit) {
    snapDrag.marker.reset();
    if (selectionTransform) {
        if (commit)
            recordSelectionTransform(*selectionTransform);
        else
            selectionTransform->restore(scene.objects);
        selectionTransform.reset();
    } else if (pendingDuplicate) {
        finishDuplicate(commit);
    } else if (dragOriginalKey) {
        if (!commit)
            scene.previewKey = poseBeforeDrag;
        dragOriginalKey.reset();
    } else if (transformDragging) {
        const auto node = transformTarget();
        if (node != scene.objects.end()) {
            if (dragOriginalMesh) {
                if (!commit)
                    node->batches.swap(dragOriginalMesh->batches);
                else if (meshDragChanged) {
                    auto before = scene.objects;
                    before[node - scene.objects.begin()].batches.swap(dragOriginalMesh->batches);
                    history.record(std::move(before));
                }
            } else if (!commit)
                node->poses.swap(dragOriginal);
            else if (!interactivePause && node->poses != dragOriginal) {
                auto before = scene.objects;
                before[node - scene.objects.begin()].poses.swap(dragOriginal);
                history.record(std::move(before));
            }
        }
    }
    gizmoDrag.reset();
    transformMode = rotationAxis = '\0';
    confirmBarTransform = false;
    transformButton = transformDragging = false;
    dragOriginal.clear();
    dragOriginalMesh.reset();
    meshDragChanged = false;
    status = scene.previewClip && poseMode && scene.previewKey ? "K to key the edited pose" : "";
    redraw = true;
}

void EditorSession::pauseCurrentRun() {
    run->clearRuleInput(frame);
    const auto world = scene.worldPoses(frame, &run->localOffsets);
    run->release(frame);
    leaveMeshEdit();
    panning = orbiting = false;
    interactivePause = Clock::now();
    for (size_t i = 0; i < scene.objects.size(); ++i) {
        if (!run->canRepose(i))
            continue;
        auto& object = scene.objects[i];
        pausedPoses.push_back({i, std::move(object.poses), world[i], run->localOffsets[i]});
        object.poses = {world[i]};
        run->localOffsets[i] = identityMatrix;
    }
    if (selected >= 0 && !run->canRepose(static_cast<size_t>(selected)))
        selected = -1;
    groupSelected = false;
    secondarySelection.clear();
}

} // namespace toyfix
