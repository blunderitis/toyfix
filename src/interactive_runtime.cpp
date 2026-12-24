#include "interactive_runtime.hpp"
#include "project_script.hpp"
#include "app_control.hpp"
#include "interactive_scene.hpp"
#include "renderer.hpp"
#include "record_set.hpp"

#include <algorithm>
#include <cmath>

const std::string& InteractiveRun::currentLook(const std::string& name) const {
    auto it = channels.find(name);
    if (it == channels.end()) throw std::runtime_error("Unknown channel: " + name);
    return it->second.looks[it->second.active].name;
}

void InteractiveRun::cycleChannel(const std::string& name, int direction) {
    auto it = channels.find(name);
    if (it == channels.end()) throw std::runtime_error("Unknown channel: " + name);
    auto& channel = it->second;
    const auto count = channel.looks.size();
    channel.active = (channel.active + (direction > 0 ? 1 : count - 1)) % count;
    looks[channel.target] = &channel.looks[channel.active];
}

void InteractiveRun::fire(const Action& action) {
    if (!action.channel.empty()) cycleChannel(action.channel, action.step);
    if (action.clip) {
        if (!script) advanceClips();
        auto& state = playback[action.target];
        state.clip = action.clip;
        state.started = clipTime();
        state.startingPose = state.pose;
    }
}

HingeMaterialDriver InteractiveSpec::resolveMaterialDriver(const Scene& scene, const std::string& name) const {
    const auto& driver = materialDrivers.at(name);
    const auto material = scene.materials.find(name);
    const auto collider = physics.find(driver.hinge);
    auto invalid = [&materialName = name](const char* reason) {
        throw std::runtime_error("Material driver " + materialName + ": " + reason);
    };
    if (material == scene.materials.end()) invalid("material not found");
    if (material->second.shader && material->second.shader->hasBufferPasses())
        invalid("requires an Image-only shader or Phong");
    if (collider == physics.end() || collider->second.body != "dynamic" ||
        !collider->second.joint || collider->second.joint->kind != PhysicsCollider::Joint::Kind::hinge)
        invalid("requires a dynamic hinge");
    if (!driver.angles) invalid("requires angles");
    const MaterialKeys* keys = nullptr;
    std::array<int,2> indices{};
    if (!driver.clip.empty()) {
        auto clip = scene.sequence.materialClips.find(driver.clip);
        if (driver.frames || clip == scene.sequence.materialClips.end() || clip->second.material != name ||
            clip->second.keys.empty()) invalid("requires a keyed clip targeting this material");
        indices[1] = clip->second.duration();
        keys = &clip->second.keys;
    } else {
        if (!driver.frames) invalid("requires a material clip");
        const auto& frames = *driver.frames;
        if (frames[0] < scene.start || frames[1] > scene.end)
            invalid("frames must be inside the scene range");
        indices = {frames[0]-scene.start,frames[1]-scene.start};
        keys = &material->second.keys;
    }
    const auto hinge = std::find_if(scene.objects.begin(), scene.objects.end(), [&](const Object& node) {
        return !node.batches.empty() && node.matchesSidecarName(driver.hinge);
    });
    if (hinge == scene.objects.end()) invalid("hinge mesh not found");
    return {size_t(hinge - scene.objects.begin()), *driver.angles, indices, keys};
}

InteractiveRun::InteractiveRun(const Renderer& renderer, fs::path scenePath, const InteractiveSpec& spec, int frame,
                               std::optional<PhysicsEngine> engineOverride, bool record, ProjectScript* script)
    : script(script), looks(renderer.scene.objects.size()), localOffsets(looks.size(), identityMatrix) {
    auto findNode = [&](const std::string& name, bool requireMesh) {
        const auto& objects = renderer.scene.objects;
        const auto it = std::find_if(objects.begin(), objects.end(),
            [&](const Object& node) { return node.matchesSidecarName(name) && (!requireMesh || !node.batches.empty()); });
        if (it == objects.end()) throw std::runtime_error("Interaction node not found: " + name);
        return static_cast<size_t>(it - objects.begin());
    };
    for (const auto& [name, data] : spec.channels) {
        Channel channel;
        channel.target = findNode(data.target, true);
        if (looks[channel.target])
            throw std::runtime_error("Multiple interaction channels target " + data.target);
        const auto& initialName = data.initial;
        const auto initial = std::find_if(data.looks.begin(), data.looks.end(),
            [&](const auto& look) { return look.first == initialName; });
        if (initial == data.looks.end())
            throw std::runtime_error("Missing initial look for " + name);
        channel.active = static_cast<size_t>(initial - data.looks.begin());
        for (const auto& look : data.looks) {
            const Material* material = script ? &renderer.scene.materials.at(look.first) : nullptr;
            const auto& shader = material ? material->shaderPath : look.second;
            auto effect = shader.empty() ? nullptr : renderer.loadEffect(shader);
            if (effect && effect->usesFeedback())
                throw std::runtime_error("Interactive look " + look.first + " uses frame feedback");
            channel.looks.push_back({look.first, std::move(effect), material});
        }
        looks[channel.target] = &channel.looks[channel.active];
        channels.emplace(name, std::move(channel));
    }
    int generated=-1;
    for(size_t i=0;i<renderer.scene.objects.size();++i){
        const auto& o=renderer.scene.objects[i];if(!o.skin || !o.skin->autoRagdoll)continue;
        if(generated>=0)throw std::runtime_error("Choose one active ragdoll per scene");
        generated=int(i);
    }
    if (!spec.physics.empty() || generated>=0) {
        activeEngine = spec.effectiveEngine(engineOverride, generated >= 0);
        physics = std::make_unique<InteractivePhysics>(*activeEngine, looks.size(), spec.physicsSpeed);
        hasSensors = std::any_of(spec.physics.begin(), spec.physics.end(), [](const auto& entry) { return entry.second.isSensor(); });
        colliderAncestors = spec.addBodies(*physics,renderer.scene,frame);
    }
    lookAt = spec.orderedLookAt(renderer.scene);
    updateLookAt(renderer.scene, frame);
    for (const auto& [name, driver] : spec.materialDrivers) {
        const auto binding = spec.resolveMaterialDriver(renderer.scene, name);
        for (size_t i = 0; i < looks.size(); ++i)
            if (looks[i] && renderer.scene.objects[i].material == name)
                throw std::runtime_error("Material driver " + name + ": conflicts with an Interactive shader channel");
        materialDrivers.emplace(name, binding);
        materialFrames.emplace(name, MaterialFrame{double(binding.frames[0]), binding.keys});
    }
    for (const auto& [name, settle] : spec.settles) {
        if (!settle.aimAt.empty()) {
            if (activeEngine != PhysicsEngine::bullet3 || !settle.play.empty() || settle.blendMs ||
                spec.starts.count(name) || !spec.physics.count(name) || !spec.physics.count(settle.aimAt))
                throw std::runtime_error("Aim on settle requires Bullet3 physics actors: " + name);
            physics->addAimOnSettle(findNode(name, true), findNode(settle.aimAt, true),
                                    settle.durationMs, settle.waitMs.value_or(0));
        } else if (!spec.starts.count(name) || settle.durationMs || settle.waitMs) {
            throw std::runtime_error("Invalid settle action: " + name);
        }
    }
    for (const auto& [name, play] : spec.starts) {
        const auto settle = spec.settles.find(name);
        const auto clip = renderer.scene.clips.find(play);
        if (!physics || settle == spec.settles.end() || settle->second.play != play ||
            clip == renderer.scene.clips.end())
            throw std::runtime_error("Start and settle actions must reference the same loop: " + name);
        physics->addLoop(renderer.scene, findNode(name, true), clip->second, settle->second.blendMs);
    }
    for (const auto& [source, target] : spec.contacts) {
        if (!physics || !spec.physics.count(source) || !spec.starts.count(target))
            throw std::runtime_error("Contact handoff requires a physics source and a looping target");
        physics->addContactHandoff(findNode(source, true), findNode(target, true));
    }
    if (!spec.rules.empty()) {
        if (activeEngine != PhysicsEngine::bullet3)
            throw std::runtime_error("Interactive event rules currently require Bullet3");
        fixedClipClock = true;
        rules = std::make_unique<InteractiveRules>(spec, *physics, renderer.scene, frame, findNode,
            [&](const std::string& clip, const std::string& node) {
                return [this, action = bindClip(renderer.scene,clip, findNode(node, false))] { fire(action); };
            });
    } else if (!spec.inputs.empty() || !spec.state.empty()) {
        throw std::runtime_error("Interactive inputs and state require rules");
    }
    auto loadActions = [&](const auto& input, auto& output) {
        for (const auto& [name, binding] : input) {
            const auto source = findNode(name, true);
            if ((binding.cycle.empty() && binding.play.empty()) ||
                (!binding.cycle.empty() && !channels.count(binding.cycle)) ||
                (binding.cycle.empty() != (binding.step == 0)) ||
                (binding.play.empty() && !binding.target.empty()))
                throw std::runtime_error("Invalid interaction for " + name);
            Action action;
            action.channel = binding.cycle;
            action.step = binding.step;
            if (!binding.play.empty()) {
                const auto target = binding.target.empty() ? source : findNode(binding.target, false);
                const auto bound = bindClip(renderer.scene,binding.play, target);
                // Tap clips in a physics run must advance on F8 and recorded
                // ticks, even when there are no scripted rules in the scene.
                if (physics) fixedClipClock = true;
                action.clip = bound.clip;
                action.target = target;
            }
            output.emplace(source, std::move(action));
        }
    };
    loadActions(spec.clicks, pressActions);
    loadActions(spec.releases, releaseActions);
    bool recordRig=false;
    if (record) {
        const auto candidates=recordCandidates(renderer.scene,scenePath,spec,engineOverride);
        const auto selected=candidates.resolve(renderer.scene.recordSet);
        if (selected.empty()) throw std::runtime_error("Recording set is empty");
        std::vector<size_t> rigid;
        for (const auto& name:selected) {
            if (!candidates.reasons.count(name)) throw std::runtime_error("Unavailable recording target: "+name);
            if (name==candidates.ragdoll) recordRig=true;
            else rigid.push_back(findNode(name,false));
        }
        recordingCount=selected.size();
        if (!rigid.empty()) {
            if (!physics) throw std::runtime_error("Recording bodies requires an active physics world");
            physics->startTake(renderer.scene, frame, localOffsets, rigid, materialDrivers);
        }
    }
    scenePath += ".ragdoll";
    if (script) {
        if (physics && activeEngine != PhysicsEngine::bullet3)
            throw std::runtime_error("Scripted body actions require Bullet3");
        for (const auto& event : script->meshEvents) {
            auto& bindings = meshEvents[findNode(event[1], true)];
            auto& binding = event[0] == "pressed" ? bindings.press : bindings.release;
            if (!binding.empty()) throw std::runtime_error("Duplicate mouse handler for " + event[1]);
            binding = event;
        }
        script->validateSensors(spec);
        for(const auto& key:script->sensors)
            scriptSensors.push_back({findNode(key[1],true),findNode(key[2],false),key});
        for (const auto& event : script->completions) {
            auto bound = bindClip(renderer.scene, event[2], findNode(event[1], false));
            if (!completionEvents[bound.target].emplace(bound.clip, event).second)
                throw std::runtime_error("Duplicate completion handler for " + event[1]);
        }
        fixedClipClock = true;
        script->event({"start"},*this,frame);
    }
    if (generated >= 0)
        ragdoll = InteractiveRagdoll::generated(renderer.scene, generated, physics->bulletWorld(), recordRig);
    else if (!script)
        ragdoll = InteractiveRagdoll::load(renderer.scene, scenePath, spec.physics,
                                           physics ? physics->bulletWorld() : nullptr, recordRig);
    for (size_t i = 0; i < renderer.scene.objects.size(); ++i) {
        const auto &node = renderer.scene.objects[i];
        if (!node.release)
            continue;
        bool rig = ragdoll && ragdoll->nodeName() == node.name;
        const auto *collider = spec.colliderFor(node);
        if (!physics || activeEngine != PhysicsEngine::bullet3 ||
            (!rig && (!collider || collider->body != "switchable")))
            throw std::runtime_error("Release needs a Bullet3 switchable body or ragdoll: " + node.name);
        int source = -1;
        if (!node.release->contact.empty()) {
            source = int(findNode(node.release->contact, false));
            if (!spec.colliderFor(renderer.scene.objects[source]) || size_t(source) == i)
                throw std::runtime_error("Contact release needs a distinct collider");
        }
        armed.push_back({i, source, node.release->frame, rig});
    }
}

InteractiveRun::Action InteractiveRun::bindClip(const Scene& scene,const std::string& name,size_t target) const {
    const auto clip = scene.clips.find(name);
    if (clip == scene.clips.end()) throw std::runtime_error("Unknown animation clip: " + name);
    if (clip->second.keys.empty()) throw std::runtime_error("Empty animation clip: " + name);
    for (const auto& binding : lookAt) if (binding.first == target)
        throw std::runtime_error("A clip and look_at cannot drive the same node");
    if (colliderAncestors.count(target)) throw std::runtime_error("An interaction clip cannot drive a physics collider");
    Action action;
    action.target = target;
    action.clip = &clip->second;
    return action;
}

std::string InteractiveRun::ruleHud(bool paused) const {
    if (!script) return rules ? rules->hud() : std::string{};
    auto text = script->diagnostic.empty() ? script->lastEvent : script->diagnostic;
    if (paused) for (const auto& [name, remaining] : scriptTimers.pending())
        text += " | " + name + " " + std::to_string(std::llround(remaining)) + " ms";
    return text;
}

std::string InteractiveRun::inspectRules() const {
    if (script) {
        std::ostringstream result;
        result << "{\"last_event\":" << jsonString(script->lastEvent) << ",\"error\":"
               << jsonString(script->diagnostic) << ",\"timers_ms\":{";
        bool first = true;
        for (const auto& [name, remaining] : scriptTimers.pending()) {
            if (!first) result << ',';
            result << jsonString(name) << ':' << std::llround(remaining);
            first = false;
        }
        result << "},\"channels\":{";
        first = true;
        for (const auto& [name, channel] : channels) {
            if (!first) result << ',';
            result << jsonString(name) << ':' << jsonString(channel.looks[channel.active].name);
            first = false;
        }
        return result.str() + "}}";
    }
    if (!rules) throw std::runtime_error("This scene has no Interactive rules");
    return rules->inspect();
}

bool InteractiveRun::animated() const { return !channels.empty() || !materialDrivers.empty(); }
bool InteractiveRun::needsTick() const {
    return !armed.empty() || ragdollActive() || !scriptTimers.pending().empty() || (script && physics) || !lookAt.empty() || rules || (physics && physics->awake()) || animated() || std::any_of(playback.begin(), playback.end(),
        [](const auto& entry) { return entry.second.clip != nullptr; });
}

bool InteractiveRun::ruleKey(unsigned key, bool down, int frame, bool repeat) {
    if (!script) return rules && rules->key(key, down, repeat);
    const auto it = script->keyEvents.find(key);
    if (it == script->keyEvents.end()) return false;
    if (repeat) return true;
    const bool changed = down ? heldScriptKeys.insert(key).second : heldScriptKeys.erase(key) != 0;
    const auto& event = down ? it->second.down : it->second.up;
    if (changed && !event.empty()) script->event(event, *this, frame);
    return true;
}

void InteractiveRun::clearRuleInput(int frame) {
    if (rules) rules->clearInput();
    while (!heldScriptKeys.empty()) ruleKey(*heldScriptKeys.begin(), false, frame);
}

bool InteractiveRun::releaseTarget(size_t target,int frame,bool playing){
    if(ragdoll && ragdoll->trigger(target,frame,playing))return true;
    if(physics)physics->push(target,playing);
    return false;
}

InteractiveRun::PressResult InteractiveRun::press(size_t mesh, int frame, bool playing) {
    if (heldMesh) return PressResult::normal;
    armed.erase(std::remove_if(armed.begin(),armed.end(),[&](const auto& cue){return cue.target==mesh;}),armed.end());
    if (releaseTarget(mesh, frame, playing)) return PressResult::ragdoll;
    const auto action = pressActions.find(mesh);
    const auto events = meshEvents.find(mesh);
    if (action == pressActions.end() && !releaseActions.count(mesh) && events == meshEvents.end())
        return physics && physics->hasZeroTapImpulse(mesh) ? PressResult::zeroPush : PressResult::normal;
    heldMesh = mesh;
    if (events != meshEvents.end() && !events->second.press.empty())
        script->event(events->second.press, *this, frame);
    if (action != pressActions.end()) fire(action->second);
    return PressResult::normal;
}

void InteractiveRun::release(int frame) {
    if (!heldMesh) return;
    const auto action = releaseActions.find(*heldMesh);
    const auto events = meshEvents.find(*heldMesh);
    heldMesh.reset();
    if (events != meshEvents.end() && !events->second.release.empty())
        script->event(events->second.release, *this, frame);
    if (action != releaseActions.end()) fire(action->second);
}

void InteractiveRun::resumeClock(std::chrono::steady_clock::duration paused) {
    scriptClock.resume();
    if (physics) physics->resumeClock();
    if (!fixedClipClock) for (auto& [node, clip] : playback) clip.started += paused;
}

bool InteractiveRun::advanceClips(int frame) {
    std::vector<const ScriptWords*> completed;
    const auto now = clipTime();
    bool changed = false;
    for (auto& [target, state] : playback) {
        if (!state.clip) continue;
        const auto& clip = *state.clip;
        const double ms = std::chrono::duration<double, std::milli>(now - state.started).count();
        const double duration = clip.keys.back().frame;
        const double sampleTime = clip.loop && duration > 0 ? std::fmod(ms, duration) : ms;
        state.pose = sampleAnimation(clip.keys, sampleTime, clip.smooth,
                                     clip.fromCurrent ? &state.startingPose : nullptr);
        const auto offset = animationMatrix(state.pose);
        changed |= localOffsets[target] != offset;
        localOffsets[target] = offset;
        if (!clip.loop && ms >= duration) {
            state.clip = nullptr;
            auto node = completionEvents.find(target);
            if (node != completionEvents.end()) {
                auto handler = node->second.find(&clip);
                if (handler != node->second.end()) completed.push_back(&handler->second);
            }
        }
    }
    for (const auto* event : completed) script->event(*event, *this, frame);
    return changed || !completed.empty();
}

bool InteractiveRun::updateLookAt(const Scene& scene, int frame) {
    bool changed = false;
    for (const auto& [node, target] : lookAt) {
        const auto world = scene.worldPoses(frame, &localOffsets);
        const auto& object = scene.objects[node];
        auto base = scene.sequencePose(object, frame);
        if (object.parent >= 0) base = compose(world[object.parent], base);
        // Native Follow Position may already have moved this legacy aiming node.
        std::copy_n(world[node].begin()+12, 3, base.begin()+12);
        const auto aim = compose(inverseAffine(base), world[target]);
        const float x = aim[12], y = aim[13], z = aim[14];
        const float horizontal = std::hypot(x, z), length = std::hypot(horizontal, y);
        if (length < 1e-6f) continue;
        // Local +Z faces the target. Keep the previous azimuth at the vertical poles.
        const float c = horizontal > 1e-6f ? z / horizontal : localOffsets[node][0];
        const float s = horizontal > 1e-6f ? x / horizontal : -localOffsets[node][2];
        const float up = y / length, flat = horizontal / length;
        const Matrix rotation{c,0,-s,0, -s*up,flat,-c*up,0, x/length,up,z/length,0, 0,0,0,1};
        changed |= rotation != localOffsets[node];
        localOffsets[node] = rotation;
    }
    return changed;
}

bool InteractiveRun::tick(const Scene& scene, int frame, bool playing, bool singleStep) {
    const bool clipsChanged = !fixedClipClock && !singleStep && advanceClips();
    std::function<bool(float)> afterStep;
    if (fixedClipClock) afterStep = [this,frame](float dt) {
        simulationTime += std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(dt));
        if (rules) {
            const bool changed = rules->step(dt);
            return advanceClips() || changed;
        }
        if (!script) return advanceClips(frame);
        const auto due = scriptTimers.advance(dt);
        const bool changed = advanceClips(frame);
        for (const auto& name : due) script->event({"timer", name}, *this, frame);
        bool fired = !due.empty();
        for (const auto& sensor:scriptSensors)
            if (physics->enteredSensor(sensor.actor,sensor.sensor)) {
                script->event(sensor.event,*this,frame);
                fired = true;
            }
        return changed || fired;
    };
    bool scriptChanged = false;
    if (script && !physics) {
        const int steps = scriptClock.steps(singleStep, needsTick());
        for (int i = 0; i < steps; ++i) scriptChanged |= afterStep(InteractiveStepClock::step);
    }
    std::function<bool()> constrain;
    if (!lookAt.empty()) constrain = [&] {
        return updateLookAt(scene, physics && physics->animationFrame() ?
                            static_cast<int>(*physics->animationFrame()) : frame);
    };
    if (!physics && (ragdoll || !armed.empty() || !materialDrivers.empty()))
        throw std::runtime_error("This interaction requires an active physics world");
    if (!armed.empty()) {
        afterStep = [&, events = std::move(afterStep)](float dt) {
            bool changed = events && events(dt);
            int at = physics->animationFrame() ? int(*physics->animationFrame()) : frame;
            for (auto it = armed.begin(); it != armed.end();) {
                bool fire = it->contact < 0 ? at >= it->frame
                            : it->ragdoll   ? ragdoll->touches(it->contact, at)
                                            : physics->touching(it->contact, it->target);
                if (fire) {
                    releaseTarget(it->target, at, playing);
                    it = armed.erase(it);
                    changed = true;
                } else
                    ++it;
            }
            return changed;
        };
    }
    if (ragdoll && (ragdollActive() || physics->awake() || afterStep)) {
        afterStep = [this, events = std::move(afterStep)](float dt) {
            const bool changed = events && events(dt);
            return ragdoll->afterPhysicsStep() || changed;
        };
    }
    const bool bodiesChanged = physics ? physics->tick(scene, playing, localOffsets, singleStep, afterStep, constrain)
                                       : constrain && constrain();
    bool materialsChanged = false;
    for (const auto& [name, driver] : materialDrivers) {
        const double angle = physics->hingeAngleDegrees(driver.hinge);
        const double t = driver.blend(angle);
        const double frame = driver.frames[0] + t * (driver.frames[1] - driver.frames[0]);
        auto& sampledFrame = materialFrames.at(name).frame;
        materialsChanged |= sampledFrame != frame;
        sampledFrame = frame;
    }
    return scriptChanged || clipsChanged || bodiesChanged || materialsChanged;
}

int bakeRagdollMovie(Scene& movie, const Renderer& renderer, const fs::path& path,
                     std::optional<PhysicsEngine> engine, const std::string& name, int triggerFrame) {
    const auto& scene = renderer.scene;
    auto spec = InteractiveSpec::load(fs::path(path) += ".inter");
    spec.applySceneEdits(scene);
    InteractiveRun simulation(renderer, path, spec, 0, engine, false);
    if (!simulation.hasRagdoll()) throw std::runtime_error("The scene needs a ragdoll binding");
    const auto rig = std::find_if(movie.objects.begin(), movie.objects.end(), [&](const Object& o) {
        return o.matchesSidecarName(simulation.ragdollNodeName());
    });
    if (rig == movie.objects.end() || !rig->skin)
        throw std::runtime_error("Missing skinned ragdoll target in movie");
    const auto node = static_cast<size_t>(rig - movie.objects.begin());
    const int frames = scene.end - scene.start + 1;
    auto skin = std::make_shared<Skin>(*rig->skin);
    size_t matrices = size_t(frames) * skin->bones;
    for (const auto& clip : skin->clips) {
        if (clip.name == name) throw std::runtime_error("Skin clip already exists");
        matrices += clip.transforms.size();
    }
    if (skin->clips.size() >= 128 || matrices > 1000000)
        throw std::runtime_error("Baked clip exceeds skin limits");
    SkinClip fall{name, scene.fps, frames, {}};
    fall.transforms.reserve(size_t(frames) * skin->bones);
    auto take = std::make_shared<RecordedClip>();
    std::vector<std::pair<size_t,std::vector<Matrix>*>> actors;
    for (size_t i = 0; i < scene.objects.size(); ++i) {
        const auto& o = scene.objects[i];
        const auto& id = o.bindingName();
        auto binding = spec.physics.find(id);
        if (binding != spec.physics.end() && binding->second.body != "static") {
            auto& track = take->tracks[id];
            track.reserve(frames);
            actors.emplace_back(i, &track);
        }
    }
    int tick = 0, impact = -1;
    Matrix triggerWorld = identityMatrix;
    for (int f = 0; f < frames; ++f) {
        const int due = static_cast<int>(std::lround(f * spec.physicsSpeed /
                                                      (scene.fps * InteractiveStepClock::step)));
        while (tick < due) {
            simulation.tick(scene, f, false, true);
            ++tick;
        }
        if (f == triggerFrame) {
            if (simulation.press(node, f, false) != InteractiveRun::PressResult::ragdoll) throw std::runtime_error("Ragdoll failed to start");
            triggerWorld = scene.worldPoses(f)[node];
        }
        if (impact < 0 && simulation.detachedParts()) impact = scene.start + f;
        if (const auto* pose = simulation.skinOverride()) {
            const auto toFrame = compose(inverseAffine(scene.worldPoses(f)[node]), triggerWorld);
            for (const auto& bone : pose->palette) fall.transforms.push_back(compose(toFrame, bone));
        } else {
            auto poseBefore = skinPalette(*rig, f, scene.fps);
            fall.transforms.insert(fall.transforms.end(), poseBefore.begin(), poseBefore.end());
        }
        for (auto [i, track] : actors)
            track->push_back(compose(scene.sequencePose(scene.objects[i], f), simulation.localOffsets[i]));
    }
    rig->skinPlacement = SkinPlacement{skin->clips.size(), 0, frames-1, 0, frames-1, false};
    skin->clips.push_back(std::move(fall));
    rig->skin = std::move(skin);
    if (!actors.empty()) {
        movie.sequence.takes.emplace(name, std::move(take));
        movie.sequence.placements.push_back({name, {}, 0});
    }
    movie.validateSequence();
    return impact;
}
