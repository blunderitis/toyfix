#pragma once

#include "interactive_physics.hpp"
#include "interactive_ragdoll.hpp"
#include "interactive_rules.hpp"

class Renderer;
class ProjectScript;

class InteractiveRun {
    struct Channel {
        size_t target = 0, active = 0;
        std::vector<InteractiveLook> looks;
    };
    using Clock = std::chrono::steady_clock;
    struct Action {
        std::string channel;
        int step = 0;
        const AnimationClip* clip = nullptr;
        size_t target = 0;
    };
    struct Playback {
        const AnimationClip* clip = nullptr;
        Clock::time_point started;
        AnimationKey startingPose;
        AnimationKey pose;
    };
    ProjectScript* script;
    struct ScriptSensor { size_t actor,sensor; std::vector<std::string> event; };
    std::vector<ScriptSensor> scriptSensors;
    struct MeshEvents { std::vector<std::string> press, release; };
    std::map<size_t, MeshEvents> meshEvents;
    std::map<size_t, std::map<const AnimationClip*, std::vector<std::string>>> completionEvents;
    InteractiveStepClock scriptClock;
    std::set<size_t> colliderAncestors;
    Action bindClip(const Scene& scene,const std::string& name,size_t target) const;
    std::map<std::string, HingeMaterialDriver> materialDrivers;
    std::optional<size_t> heldMesh;
    std::set<unsigned> heldScriptKeys;
    std::map<std::string, Channel> channels;
    std::map<size_t, Action> pressActions, releaseActions;
    std::map<size_t, Playback> playback;
    std::unique_ptr<InteractivePhysics> physics;
    std::unique_ptr<InteractiveRagdoll> ragdoll;
    std::unique_ptr<InteractiveRules> rules;
    std::optional<PhysicsEngine> activeEngine;

    struct ArmedRelease {size_t target; int contact,frame; bool ragdoll;};
    std::vector<ArmedRelease> armed;
    bool releaseTarget(size_t target,int frame,bool playing);
    std::vector<std::pair<size_t, size_t>> lookAt;
    bool updateLookAt(const Scene& scene, int frame);
    bool fixedClipClock = false;
    Clock::time_point simulationTime{};
    Clock::time_point clipTime() const { return fixedClipClock ? simulationTime : Clock::now(); }
    void fire(const Action& action);
    bool advanceClips(int frame = 0);

public:
    bool hasSensors = false;
    InteractiveTimers scriptTimers;
    std::vector<const InteractiveLook*> looks;
    std::vector<Matrix> localOffsets;
    MaterialFrames materialFrames;

    InteractiveRun(const Renderer& renderer, fs::path scenePath, const InteractiveSpec& spec, int frame, std::optional<PhysicsEngine> engineOverride, bool record, ProjectScript* script=nullptr);
    void cycleChannel(const std::string& name, int direction);
    const std::string& currentLook(const std::string& name) const;
    void playScriptClip(const Scene& scene,size_t target,const std::string& name) { fire(bindClip(scene,name,target)); }
    void resetScriptBody(size_t node) { physics->resetRuleBody(node); }
    void setScriptVelocity(size_t node,const PhysicsCollider::Vector& v) { physics->setRuleVelocity(node,v); }
    std::optional<PhysicsEngine> physicsEngine() const { return activeEngine; }
    std::optional<size_t> raycast(const PhysicsCollider::Vector& from, const PhysicsCollider::Vector& to) const {
        return physics ? physics->raycast(from, to) : std::nullopt;
    }
    unsigned sensorHits() const { return physics ? physics->sensorHits() : 0; }
    std::string inspectRules() const;
    bool animated() const;
    bool needsTick() const;
    enum class PressResult { normal, ragdoll, zeroPush };
    PressResult press(size_t mesh, int frame, bool playing);
    size_t recordingCount = 0;
    bool recordingTake() const { return physics && physics->recording(); }
    bool takeIsFull() const { return physics && physics->takeIsFull(); }
    const InteractivePhysics::Take* recordedTake() const {
        return physics ? physics->recordedTake() : nullptr;
    }
    bool recordingRagdoll() const { return ragdoll && ragdoll->recording(); }
    const std::string& ragdollNodeName() const { return ragdoll->nodeName(); }
    bool hasRagdoll() const { return ragdoll != nullptr; }
    size_t detachedParts() const { return ragdoll ? ragdoll->detachedParts() : 0; }
    bool ragdollActive() const { return ragdoll && ragdoll->active(); }
    const SkinPoseOverride* skinOverride() const { return ragdoll ? ragdoll->pose() : nullptr; }
    std::optional<InteractiveRagdoll::Bake> bakeRagdoll() const {
        return ragdoll ? ragdoll->bake() : std::nullopt;
    }
    void release(int frame);
    bool ruleKey(unsigned key, bool down, int frame, bool repeat = false);
    void clearRuleInput(int frame);
    std::string ruleHud(bool paused) const;
    bool canPause() const { return script || (physics && activeEngine == PhysicsEngine::bullet3 && !ragdoll); }
    bool canRepose(size_t node) const { return physics && canPause() && physics->canRepose(node); }
    void repose(size_t node, const Matrix& pose) { physics->repose(node, pose); }
    void resumeClock(std::chrono::steady_clock::duration paused);
    std::optional<double> animationFrame() const { return physics ? physics->animationFrame() : std::nullopt; }
    bool tick(const Scene& scene, int frame, bool playing, bool singleStep = false);
};

// Sample a clicked ragdoll and the moving scene colliders into timeline clips.
int bakeRagdollMovie(Scene& movie, const Renderer& renderer, const fs::path& path,
                     std::optional<PhysicsEngine> engine, const std::string& name, int triggerFrame);
