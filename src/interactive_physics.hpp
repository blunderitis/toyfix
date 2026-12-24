#pragma once

#include "scene.hpp"
#include "physics_engine.hpp"
#include "interactive_clock.hpp"

#include <chrono>
#include <functional>
#include <memory>
#include <stdexcept>

class btDiscreteDynamicsWorld;

struct PhysicsCollider : BodySettings {
    struct Joint {
        enum class Kind { hinge, ball, slider, fixed };
        Kind kind;
        Vector anchor;
        std::array<float, 2> limits{};
    };

    std::optional<Joint> joint;
    std::optional<Vector> spin;
    std::optional<Vector> resetBounds;
    std::optional<float> ccdRadius;
    std::optional<unsigned> layers;


};

struct HingeMaterialDriver {
    size_t hinge;
    std::array<float, 2> angles;
    std::array<int, 2> frames;
    const MaterialKeys* keys = nullptr;
    double blend(double angle) const;
};

struct NonRigidCollider : std::runtime_error {
    size_t node;
    NonRigidCollider(size_t node, const std::string& name)
        : std::runtime_error("Physics node " + name + ": colliders need a rigid transform without scale or shear"), node(node) {}
};

class InteractivePhysics {
public:
    InteractivePhysics(PhysicsEngine engine, size_t nodes, double speed = 1.0);
    ~InteractivePhysics();

    btDiscreteDynamicsWorld* bulletWorld();
    void add(const Scene& scene, size_t node, int frame, bool dynamic, const PhysicsCollider& collider);
    void push(size_t node, bool playing);
    bool hasZeroTapImpulse(size_t node) const;
    bool touching(size_t a,size_t b);
    void addLoop(const Scene& scene, size_t node, const AnimationClip& clip, int blendMs);
    void addContactHandoff(size_t source, size_t target);
    void addAimOnSettle(size_t source, size_t target, int durationMs, int waitMs);
    bool tick(const Scene& scene, bool playing, std::vector<Matrix>& offsets, bool singleStep = false,
              const std::function<bool(float)>& afterStep = {}, const std::function<bool()>& constrain = {});
    std::optional<double> animationFrame() const { return kinematicFrame; }
    bool awake() const;
    struct Take {
        int first, capacityEnd;
        std::vector<std::pair<size_t, std::vector<Matrix>>> tracks;
        std::map<std::string, RecordedMaterialDriver> materials;
        int last() const {
            return tracks.empty() ? first - 1 : first + static_cast<int>(tracks.front().second.size()) - 1;
        }
    };
    void startTake(const Scene& scene, int frame, const std::vector<Matrix>& offsets, const std::vector<size_t>& nodes,
                   const std::map<std::string, HingeMaterialDriver>& drivers);
    const Take* recordedTake() const { return take && take->last() > take->first ? &*take : nullptr; }
    bool recording() const { return take.has_value(); }
    bool takeIsFull() const { return take && take->last() == take->capacityEnd; }
    void bindRuleMotion(const Scene& scene, size_t node, int frame);
    void shiftRuleBody(size_t node, int axis, float delta, float low, float high);
    void followRuleBody(size_t node, size_t target, int axis, float distance, float low, float high);
    void resetRuleBody(size_t node);
    void setRuleVelocity(size_t node, const PhysicsCollider::Vector& velocity);
    bool enteredSensor(size_t body, size_t sensor) const;
    bool leftBounds(size_t node) const;
    bool canRepose(size_t node) const;
    void repose(size_t node, const Matrix& pose);
    void resumeClock() { clock.resume(); }
    double hingeAngleDegrees(size_t node) const;
    unsigned sensorHits() const;
    std::optional<size_t> raycast(const PhysicsCollider::Vector& from, const PhysicsCollider::Vector& to) const;

private:
    struct Binding {
        Matrix initialRotation;
        std::optional<Matrix> inverseInitial;
        PhysicsCollider::Vector push, spin;
        bool localPush = false, editable = false;
        PhysicsCollider::Vector scale{1, 1, 1};
    };
    using Clock = std::chrono::steady_clock;
    struct Backend;
    std::unique_ptr<Backend> backend;
    std::vector<std::optional<Binding>> dynamicBodies;
    struct KinematicBinding {
        size_t node;
        Matrix inverseInitialRotation;
        std::optional<Binding> handoff;
    };
    std::vector<KinematicBinding> kinematicBodies;
    std::map<size_t, Matrix> ruleKinematics;
    std::vector<std::optional<Matrix>> authoredDynamicPoses;
    struct Loop {
        const AnimationClip* clip;
        double blendMs;
        double time = 0;
        std::optional<Matrix> settledPose;
    };
    std::map<size_t, Loop> loops;
    std::vector<std::pair<size_t, size_t>> contactHandoffs;
    struct Aim {
        size_t target;
        int durationMs, waitMs;
        bool armed = false;
        std::optional<Matrix> start;
        double elapsedMs = 0;
        float turnDegrees = 0;
    };
    std::map<size_t, Aim> aims;
    void advanceAims();
    std::optional<Take> take;
    std::vector<Matrix> previousTakePoses;
    std::map<std::string, HingeMaterialDriver> takeDrivers;
    std::map<std::string, double> previousBlends;
    double takeFrame = 0;
    Matrix dynamicModel(size_t node) const;
    void captureTake(const Scene& scene, const std::vector<Matrix>& offsets);
    std::optional<double> kinematicFrame;
    InteractiveStepClock clock;
};
