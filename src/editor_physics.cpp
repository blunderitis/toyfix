#include "editor_session.hpp"

namespace toyfix {

InteractiveSpec EditorSession::interactionSpec() {
    auto sidecar = workingScene;
    auto spec = projectScript ? projectScript->spec : InteractiveSpec::load(sidecar += ".inter");
    spec.applySceneEdits(scene);
    return spec;
}

std::string EditorSession::behavior(int node, bool showPhysics) {
    return describeBehavior(scene, node, interactionSpec(), projectScript.get(), showPhysics);
}

std::string EditorSession::shaderDetails(int node) {
    const auto& mesh = scene.objects.at(node);
    const auto directory = workingScene.parent_path();
    auto text = describeShader(scene, mesh, frame, directory);
    try {
        text += describeLooks(scene, mesh, interactionSpec(), directory, run.get());
    } catch (const std::runtime_error& error) {
        text += std::string("\nInteractive looks unavailable: ") + error.what();
    }
    return text;
}

int EditorSession::physicsTarget(const std::string& name) {
    auto it = std::find_if(scene.objects.begin(), scene.objects.end(), [&](const Object& o) { return o.name == name; });
    if (it == scene.objects.end() || it->batches.empty())
        throw std::runtime_error("Select a mesh to edit physics");
    return int(it - scene.objects.begin());
}

BodyEditor EditorSession::makeBodyEditor(const std::vector<int>& nodes) {
    const auto spec = interactionSpec();
    std::vector<BodyDraft> drafts;
    for (int node : nodes) {
        const auto& object = scene.objects.at(node);
        if (object.batches.empty())
            throw std::runtime_error("Select meshes to edit physics");
        drafts.emplace_back(node, object, spec.colliderFor(object));
    }
    const bool defaultEngine = spec.physics.empty() && !spec.explicitPhysicsEngine;
    const auto engine = physicsOverride.value_or(defaultEngine ? PhysicsEngine::bullet3 : spec.physicsEngine);
    return BodyEditor(std::move(drafts), engine == PhysicsEngine::bullet3);
}

void EditorSession::clearParent(int node) {
    auto before = scene.objects;
    clearParentAtFrame(scene, node, frame);
    history.record(std::move(before));
    status = "Cleared parent of " + scene.objects[node].name + " at the current pose";
    redraw = true;
}

void EditorSession::applyBodies(const BodyEditor& editor, bool detach, ScaleFix fix) {
    const auto current = interactionSpec();
    auto validateChange = [&](int node, const BodySettings& body) {
        body.validate();
        const auto& target = scene.objects[node];
        if (target.skin && target.skin->autoRagdoll && body.body != "none")
            throw std::runtime_error("Disable Auto Ragdoll before assigning a rigid collider");
        if (target.release && !target.skin && body.body != "switchable")
            throw std::runtime_error("Remove the release cue before changing the body type");
        if (body.body == "none")
            for (const auto& other : scene.objects)
                if (other.release && !other.release->contact.empty() &&
                    target.matchesSidecarName(other.release->contact))
                    throw std::runtime_error("Remove the contact release on " + other.name + " first");
        auto effective = current.colliderFor(scene.objects[node]);
        if (effective ? body == *effective : body.body == "none")
            return false;
        if (effective && effective->isSensor() && !body.isSensor()) {
            for (const auto& [name, rule] : current.rules) {
                std::istringstream event(rule.when);
                std::string kind, actor, sensor;
                if (event >> kind >> actor >> sensor && kind == "entered" && target.matchesSidecarName(sensor))
                    throw std::runtime_error("Interactive rule " + name + " requires this sensor");
            }
        }
        return true;
    };
    // Validate every target before changing any of them. Probe the resulting
    // world once so a failed assignment cannot leave a partial selection.
    std::vector<const BodyDraft*> changes;
    for (const auto& target : editor.selection.targets())
        if (validateChange(target.index, target.draft))
            changes.push_back(&target);
    if (changes.empty())
        return;
    const int node = editor.selection.active().index;
    auto before = scene.objects;
    try {
        for (const auto* target : changes)
            scene.objects[target->index].physics = target->draft;
        if (detach)
            clearParentAtFrame(scene, node, frame);
        if (fix != ScaleFix::none) {
            if (editor.selection.multiple() || current.colliderFor(scene.objects[node]) ||
                !applyMeshTransform(scene, node, frame, TransformPart::scale))
                throw std::runtime_error("Check the parent scale before assigning a collider");
            BodyDraft fitted(node, scene.objects[node], &editor.selection.active().draft);
            fitted.fitShape();
            fitted.draft.validate();
            scene.objects[node].physics = fitted.draft;
        }
        auto spec = interactionSpec();
        InteractivePhysics probe(physicsOverride.value_or(spec.physicsEngine), scene.objects.size(), spec.physicsSpeed);
        spec.orderedLookAt(scene);
        spec.addBodies(probe, scene, frame);
        if (projectScript)
            projectScript->validateSensors(spec);
        if (fix == ScaleFix::check) {
            // A parent, another body or a clip can still make the edit
            // invalid. Only offer a repair the physics engine accepts.
            scene.objects.swap(before);
            return;
        }
        if (fix == ScaleFix::accept)
            renderer.prepareMesh(scene.objects[node]);
    } catch (...) {
        scene.objects.swap(before);
        throw;
    }
    history.record(std::move(before));
    status = "Physics | " + editor.title();
    redraw = true;
}

bool EditorSession::offerScaleFix(BodyEditor& editor, const NonRigidCollider& error, bool detach) {
    if (error.node != size_t(selected) || editor.selection.multiple() ||
        editor.selection.active().applied.body != "none")
        return false;
    auto check = [&](bool clearParent) {
        try {
            applyBodies(editor, clearParent, ScaleFix::check);
        } catch (const std::runtime_error&) {
            return false;
        }
        editor.offerScaleFix(clearParent);
        return true;
    };
    // Keep the parent whenever possible. Detaching inherited scale
    // requires a separate, explicitly labelled choice.
    return check(detach) || (!detach && scene.objects[selected].parent >= 0 && check(true));
}

std::string EditorSession::preferenceFile(const char* name) {
    std::unique_ptr<char, decltype(&SDL_free)> dir(SDL_GetPrefPath("ToyFix", "ToyFix"), SDL_free);
    return dir ? std::string(dir.get()) + name : std::string{};
}

bool EditorSession::hasPreference(const std::string& path) {
    return !path.empty() && SDL_GetPathInfo(path.c_str(), nullptr);
}

void EditorSession::togglePreference(bool& flag, const std::string& path) {
    if (path.empty())
        status = "Cannot locate ToyFix preferences";
    else if (flag ? SDL_RemovePath(path.c_str()) : SDL_SaveFile(path.c_str(), "1", 1))
        flag = !flag;
    else
        report(std::string("Cannot save preference: ") + SDL_GetError());
    redraw = true;
}

bool EditorSession::acceptsClip(const Object& target, const AnimationClip& clip) {
    return !clip.keys.empty() && (clip.owner.empty() || target.matchesSidecarName(clip.owner));
}

void EditorSession::setTap(int source, std::optional<TapClip> tap) {
    if (interactive || editingMesh() || editStrip >= 0 || transformMode || scene.previewClip || previewSkin)
        throw std::runtime_error("Return to the movie before editing tap actions");
    auto& node = scene.objects.at(source);
    if (node.batches.empty())
        throw std::runtime_error("Tap a mesh to trigger playback");
    if (tap) {
        const auto& target = scene.objects.at(tap->target);
        auto it = scene.clips.find(tap->clip);
        if (it == scene.clips.end() || !acceptsClip(target, it->second))
            throw std::runtime_error("Choose a pose clip for " + target.name);
        if (node.tap && node.tap->target == tap->target && node.tap->clip == tap->clip)
            return;
    } else if (!node.tap)
        return;
    auto before = scene.objects;
    node.tap = tap;
    try {
        if (tap)
            interactionSpec().orderedLookAt(scene);
    } catch (...) {
        scene.objects.swap(before);
        throw;
    }
    history.record(std::move(before));
    status = tap ? "Tap " + node.name + " to play " + tap->clip + " on " + scene.objects[tap->target].name
                 : "Removed tap action on " + node.name;
    redraw = true;
}

void EditorSession::setRelease(int node, std::optional<ReleaseCue> cue) {
    if (interactive || editingMesh() || editStrip >= 0 || transformMode)
        throw std::runtime_error("Return to the movie before editing releases");
    auto& object = scene.objects.at(node);
    if (!cue && !object.release)
        return;
    auto before = scene.objects;
    try {
        if (cue) {
            auto spec = interactionSpec();
            if (cue->frame < -1 || cue->frame > scene.end - scene.start || (cue->frame == -1) != !cue->contact.empty())
                throw std::runtime_error("Choose a movie frame or a contact object");
            if (!cue->contact.empty()) {
                auto it = std::find_if(scene.objects.begin(), scene.objects.end(),
                                       [&](const Object& o) { return o.matchesSidecarName(cue->contact); });
                if (it == scene.objects.end() || &*it == &object || !spec.colliderFor(*it))
                    throw std::runtime_error("The other object needs a collider");
                cue->contact = it->bindingName();
            }
            if (object.skin) {
                auto candidates = recordCandidates(scene, workingScene, spec, physicsOverride);
                if (!object.matchesSidecarName(candidates.ragdoll))
                    throw std::runtime_error("Keep a ragdoll for this character first");
            } else {
                if (object.batches.empty())
                    throw std::runtime_error("Choose a rigid mesh or ragdoll to release");
                auto draft = makeBodyEditor({node}).selection.active().draft;
                draft.body = "switchable";
                draft.clearDynamicMotion();
                object.physics = draft;
            }
            spec = interactionSpec();
            if (physicsOverride.value_or(spec.physics.empty() ? PhysicsEngine::bullet3 : spec.physicsEngine) !=
                PhysicsEngine::bullet3)
                throw std::runtime_error("Release cues require Bullet3");
            InteractivePhysics probe(PhysicsEngine::bullet3, scene.objects.size());
            spec.orderedLookAt(scene);
            spec.addBodies(probe, scene, frame);
            if (projectScript)
                projectScript->validateSensors(spec);
        }
        object.release = cue;
    } catch (...) {
        scene.objects.swap(before);
        throw;
    }
    history.record(std::move(before));
    bodyBadgeNode = -1;
    redraw = true;
    status = !cue                   ? "Removed release cue"
             : cue->contact.empty() ? "Release " + object.name + " at frame " + std::to_string(scene.start + cue->frame)
                                    : "When " + cue->contact + " touches " + object.name + ", release " + object.name;
}

void EditorSession::runBake(bool preview) {
    try {
        auto [path, target] = bakePair();
        prepareBake(path, target, bakeRange, trackLocation, trackRotation, preview);
    } catch (const std::exception& error) {
        showBakeMenu();
        report(error.what());
    }
}

void EditorSession::showBakeMenu() {
    const auto [path, target] = bakePair();
    openToolbarMenu("Bake " + scene.objects[path].name + " to " + scene.objects[target].name,
                    {{"Start frame   " + std::to_string(scene.start + bakeRange.first),
                      [&] { editFrameNumber(EditTarget::bakeStart, bakeRange.first); }},
                     {"End frame     " + std::to_string(scene.start + bakeRange.last),
                      [&] { editFrameNumber(EditTarget::bakeEnd, bakeRange.last); }},
                     {std::string(trackLocation ? "[x] " : "[ ] ") + "Track location",
                      [&] {
                          trackLocation = !trackLocation;
                          showBakeMenu();
                      }},
                     {std::string(trackRotation ? "[x] " : "[ ] ") + "Track rotation",
                      [&] {
                          trackRotation = !trackRotation;
                          showBakeMenu();
                      }},
                     {"Preview", [&] { runBake(true); }},
                     {"Bake", [&] { runBake(false); }}});
}

void EditorSession::openBake() {
    bakePair();
    bakeRange = scene.renderRange;
    trackLocation = trackRotation = true;
    playing = false;
    showBakeMenu();
}

void EditorSession::setTracking(int owner, bool follow, int target) {
    if (interactive || editingMesh() || editStrip >= 0 || scene.previewClip || pathPreview || transformMode ||
        bodyEditor)
        throw std::runtime_error("Return to the movie before editing tracking");
    auto& tracking = scene.objects.at(owner).tracking;
    int& current = follow ? tracking.follow : tracking.lookAt;
    if (current == target)
        return;
    auto before = scene.objects;
    if (follow && target >= 0) {
        const auto pose = scene.worldPoses(frame).at(target);
        std::copy_n(pose.begin() + 12, 3, tracking.followOrigin.begin());
    }
    current = target;
    try {
        interactionSpec().orderedLookAt(scene);
    } catch (...) {
        tracking = before[owner].tracking;
        throw;
    }
    history.record(std::move(before));
    status = scene.objects[owner].name + (follow ? " | Follow Position" : " | Look At") +
             (target < 0 ? " cleared" : " | " + scene.objects[target].name);
    redraw = true;
}

void EditorSession::contactChoices(std::vector<MenuItem>& items) {
    const auto spec = interactionSpec();
    auto offer = [&](int source, int target) {
        const auto& trigger = scene.objects[source];
        const auto& body = scene.objects[target];
        if (body.batches.empty() || !spec.colliderFor(trigger))
            return;
        if (body.release && !body.release->contact.empty() && trigger.matchesSidecarName(body.release->contact))
            items.emplace_back("Remove contact release on " + body.name, [&, target] { setRelease(target, {}); });
        else {
            const std::string prefix = body.release ? "Replace cue: " : "";
            items.emplace_back(
                prefix + trigger.name + " touches " + body.name + " -> Release " + body.name,
                [&, target, contact = trigger.bindingName()] { setRelease(target, ReleaseCue{-1, contact}); });
        }
    };
    const int other = secondarySelection.front().first;
    offer(other, selected);
    offer(selected, other);
}

void EditorSession::whenMenu() {
    std::vector<MenuItem> items;
    auto offer = [&](int source, int target) {
        const auto& trigger = scene.objects.at(source);
        const auto& actor = scene.objects.at(target);
        if (trigger.batches.empty())
            return;
        if (trigger.tap) {
            const auto& current = *trigger.tap;
            items.emplace_back("Remove tap on " + trigger.name + " (" + current.clip + " on " +
                                   scene.objects.at(current.target).name + ")",
                               [&, source] { setTap(source, {}); });
        }
        for (const auto& [name, clip] : scene.clips) {
            if (!acceptsClip(actor, clip))
                continue;
            if (trigger.tap && trigger.tap->target == target && trigger.tap->clip == name)
                continue;
            items.emplace_back(std::string(trigger.tap ? "Replace tap on " : "Tap ") + trigger.name + " -> Play " +
                                   name + " on " + actor.name,
                               [&, source, target, clipName = name] { setTap(source, TapClip{target, clipName}); });
        }
    };
    if (secondarySelection.empty()) {
        offer(selected, selected);
        const auto& actor = scene.objects[selected];
        if (!hidePhysics && actor.release && !actor.release->contact.empty())
            items.emplace_back("Remove contact release on " + actor.name,
                               [&, selectedNode = selected] { setRelease(selectedNode, {}); });
    } else {
        const int other = secondarySelection.front().first;
        offer(other, selected);
        offer(selected, other);
        if (!hidePhysics)
            contactChoices(items);
    }
    if (items.empty())
        throw std::runtime_error(hidePhysics ? "Select a mesh and a node with a pose clip"
                                             : "Select a mesh and a clip owner, or a collider and a mesh to release");
    openToolbarMenu("When -> Do", std::move(items));
}

void EditorSession::releaseMenu() {
    if (selected < 0 || secondarySelection.size() > 1 || editingMesh() || editStrip >= 0)
        throw std::runtime_error("Select a target, or a target and a contact object");
    std::vector<MenuItem> items;
    if (secondarySelection.empty()) {
        int node = selected;
        auto& o = scene.objects[node];
        items.emplace_back("Release " + o.name + " at frame " + std::to_string(scene.start + frame),
                           [&, node] { setRelease(node, ReleaseCue{frame, {}}); });
        if (o.release) {
            auto cue = *o.release;
            items.emplace_back("Remove " +
                                   (cue.contact.empty() ? "frame " + std::to_string(scene.start + cue.frame)
                                                        : "contact " + cue.contact) +
                                   " release",
                               [&, node] { setRelease(node, {}); });
        }
    } else {
        contactChoices(items);
        if (items.empty())
            throw std::runtime_error("Set up the contact object's collider first");
    }
    openToolbarMenu("Release", std::move(items));
}

void EditorSession::ragdollMenu() {
    if (selected < 0 || !scene.objects[selected].skin || !secondarySelection.empty())
        throw std::runtime_error("Select one skinned character");
    std::vector<MenuItem> items{{"Test drop", [&] { startDrop(selected); }}};
    if (scene.objects[selected].skin->autoRagdoll) {
        items.emplace_back("Release cue", [this] { releaseMenu(); });
        items.emplace_back("Disable ragdoll", [&] {
            auto skin = std::make_shared<Skin>(*scene.objects[selected].skin);
            skin->autoRagdoll = false;
            history.record(scene.objects);
            scene.objects[selected].skin = std::move(skin);
            scene.objects[selected].release.reset();
        });
    }
    openToolbarMenu("Auto Ragdoll", std::move(items));
}

void EditorSession::toggleRenderView() {
    scene.previewKey.reset();
    closeClip();
    renderView = !renderView;
    scrubbing = panning = orbiting = false;
    status.clear();
    redraw = true;
}

} // namespace toyfix
