#include "editor_session.hpp"

namespace toyfix {

void EditorSession::updateDrop(DropPreview& d) {
    Scene test = scene;
    test.objects[d.node].skin = d.skin;
    auto rig = fitRagdoll(test.objects[d.node]);
    auto poses = InteractiveRagdoll::testDrop(test, d.node, d.at, d.floorY);
    d.rig = std::move(rig);
    d.poses = std::move(poses);
    d.sample = 0;
    d.playing = true;
    d.start = Clock::now();
    d.error.clear();
}

void EditorSession::startDrop(int node) {
    if (interactive || editStrip >= 0 || editingMesh() || transformMode || !scene.objects.at(node).skin)
        throw std::runtime_error("Select a skinned character in the movie");
    DropPreview d{};
    d.node = node;
    d.at = frame;
    d.skin = std::make_shared<Skin>(*scene.objects[node].skin);
    d.previewNav = nav;
    focusView(scene, d.at, node, true, d.previewNav);
    if (d.previewNav.focus)
        d.previewNav.focus->radius *= 1.35f;
    updateDrop(d);
    drop = std::move(d);
    playing = false;
    redraw = true;
}

void EditorSession::keepDrop(bool pose) {
    if (!drop)
        throw std::runtime_error("Start Test Drop first");
    auto& d = *drop;
    for (size_t i = 0; i < scene.objects.size(); ++i)
        if (int(i) != d.node && scene.objects[i].skin && scene.objects[i].skin->autoRagdoll)
            throw std::runtime_error("Disable the other character's active ragdoll first");
    auto spec = interactionSpec();
    if (spec.colliderFor(scene.objects[d.node]))
        throw std::runtime_error("Remove the character's rigid collider before keeping the ragdoll");
    const auto existing = recordCandidates(scene, workingScene, spec, physicsOverride).ragdoll;
    if (!existing.empty() && !scene.objects[d.node].matchesSidecarName(existing))
        throw std::runtime_error("Another character already has a ragdoll");
    auto skin = std::make_shared<Skin>(*d.skin);
    auto placement = scene.objects[d.node].skinPlacement;
    if (pose) {
        size_t total = skin->bones;
        for (const auto& clip : skin->clips)
            total += clip.transforms.size();
        if (skin->clips.size() >= 128 || total > 1000000)
            throw std::runtime_error("Skin clip limit reached");
        std::string name = "Drop pose";
        for (int i = 2;
             std::any_of(skin->clips.begin(), skin->clips.end(), [&](const auto& clip) { return clip.name == name; });
             ++i)
            name = "Drop pose " + std::to_string(i);
        placement = SkinPlacement{skin->clips.size(), d.at, d.at, 0, 0, false};
        skin->clips.push_back({name, scene.fps, 1, d.poses.at(d.sample)});
    }
    skin->autoRagdoll = true;
    history.record(scene.objects);
    auto& o = scene.objects[d.node];
    o.skin = std::move(skin);
    o.skinPlacement = placement;
    drop.reset();
    redraw = true;
    status = pose ? "Kept drop pose" : "Kept ragdoll";
}

void EditorSession::setDropBone(size_t bone, bool separate) {
    auto& d = *drop;
    d.bone = int(bone);
    const bool current = d.rig.parts[d.rig.owners[bone]].bone == bone;
    if (current == separate)
        return;
    if (d.rig.parts.front().bone == bone)
        throw std::runtime_error("The root already moves independently");
    auto& mode = d.skin->skeleton[bone].mode;
    auto previous = mode;
    mode = separate ? 1 : 2;
    try {
        updateDrop(d);
    } catch (...) {
        mode = previous;
        throw;
    }
}

void EditorSession::dropAction(int action) {
    auto& d = *drop;
    if (action == 0) {
        if (d.playing)
            d.playing = false;
        else {
            if (d.sample + 1 == int(d.poses.size()))
                d.sample = 0;
            d.start = Clock::now() - std::chrono::milliseconds(d.sample * 1000 / InteractiveStepClock::stepsPerSecond);
            d.playing = true;
        }
    }
    if (action == 1 || action == 2) {
        d.playing = false;
        int n = int(d.skin->skeleton.size());
        d.bone = (d.bone + n + (action == 1 ? -1 : 1)) % n;
    }
    if (action == 3)
        setDropBone(d.bone, d.rig.parts[d.rig.owners[d.bone]].bone != size_t(d.bone));
    if (action == 4 || action == 5)
        keepDrop(action == 5);
    if (action == 6)
        drop.reset();
    redraw = true;
}

std::unique_ptr<InteractiveRun> EditorSession::makeRun(int at, bool recording) {
    return std::make_unique<InteractiveRun>(renderer, workingScene, interactionSpec(), at, physicsOverride, recording,
                                            projectScript.get());
}

void EditorSession::loadRecordSet() {
    const auto spec = interactionSpec();
    if (!recordSetLoaded) {
        if (!projectScript)
            scene.recordSet = spec.recordNodes;
        savedRecordSet = scene.recordSet;
        recordSetLoaded = true;
    }
    candidates = recordCandidates(scene, workingScene, spec, physicsOverride);
}

} // namespace toyfix
