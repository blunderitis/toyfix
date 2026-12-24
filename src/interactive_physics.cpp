#include "interactive_physics.hpp"
#include "q3.h"
#include "dynamics/q3Contact.h"
#include <btBulletDynamicsCommon.h>
#include <reactphysics3d/reactphysics3d.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <set>

namespace {
constexpr float gravityY = -9.8f;
constexpr int solverIterations = 20;

template<class Body>
Body& requireBody(Body* body) {
    if (!body) throw std::runtime_error("Physics body is unavailable");
    return *body;
}

constexpr float timestep = InteractiveStepClock::step;

q3Vec3 column(const Matrix& matrix, int index) {
    return {matrix[4 * index], matrix[4 * index + 1], matrix[4 * index + 2]};
}
using Vector = PhysicsCollider::Vector;
using Shape = PhysicsCollider::Shape;
using Joint = PhysicsCollider::Joint::Kind;
q3Vec3 toQu3e(const Vector& v) { return {v[0], v[1], v[2]}; }

}

struct InteractivePhysics::Backend {
    struct Qu3eWorld;
    struct ReactWorld;
    struct BulletWorld;

    virtual ~Backend() = default;
    virtual void add(size_t node, const Matrix& initial, bool dynamic,
                     const PhysicsCollider& collider) = 0;
    virtual void push(size_t node, const Vector& velocity, const Vector& spin) = 0;
    virtual std::optional<size_t> raycast(const Vector& from, const Vector& to) const = 0;
    unsigned hits = 0;
    std::vector<size_t> ids;
    explicit Backend(size_t nodes) : ids(nodes) {}
    virtual bool awake() const = 0;
    virtual void step() = 0;
    bool trackSolidContacts = false;
    virtual bool beganContact(size_t, size_t) const { return false; }
    virtual bool enteredSensor(size_t, size_t) const { return false; }
    virtual bool leftBounds(size_t) const { return false; }
    virtual void resetBody(size_t, const Matrix&) {
        throw std::runtime_error("Body reset requires Bullet3");
    }
    virtual void setVelocity(size_t, const Vector&) {
        throw std::runtime_error("Setting velocity during a run requires Bullet3");
    }
    virtual bool sleeping(size_t) const { return false; }
    virtual void makeKinematic(size_t) {
        throw std::runtime_error("Kinematic bodies require Bullet3");
    }
    virtual bool supportsRepose() const { return false; }
    virtual void repose(size_t, const Matrix&, const Vector&) {
        throw std::runtime_error("Changing a paused body requires Bullet3");
    }
    virtual void makeDynamic(size_t, bool) {
        throw std::runtime_error("Kinematic handoff requires Bullet3");
    }
    virtual void setKinematicPose(size_t, const Matrix&) {
        throw std::runtime_error("Kinematic bodies currently require Bullet3");
    }
    virtual Matrix pose(size_t node) const = 0;
};

struct InteractivePhysics::Backend::Qu3eWorld final : Backend, q3ContactListener {
    q3Scene world{timestep};
    std::vector<q3Body*> bodies;

    explicit Qu3eWorld(size_t nodes) : Backend(nodes), bodies(nodes) { world.SetContactListener(this); }
    ~Qu3eWorld() override { world.SetContactListener(nullptr); }

    void BeginContact(const q3ContactConstraint* contact) override {
        if (contact->A->sensor || contact->B->sensor) ++hits;
    }
    void EndContact(const q3ContactConstraint*) override {}

    void add(size_t node, const Matrix& initial, bool dynamic, const PhysicsCollider& spec) override {
        if (spec.startsKinematic()) throw std::runtime_error("Kinematic bodies currently require Bullet3");
        if (spec.shape != Shape::box || spec.joint || spec.ccdRadius ||
            spec.linearFactor || spec.angularFactor || spec.resetBounds)
            throw std::runtime_error("qu3e supports boxes without joints or CCD");
        q3BodyDef body;
        body.bodyType = dynamic ? eDynamicBody : eStaticBody;
        body.position = column(initial, 3);
        body.layers = spec.layers.value_or(1);
        ids[node] = node;
        body.userData = &ids[node];
        if (spec.angularVelocity) body.angularVelocity = toQu3e(*spec.angularVelocity);
        if (spec.velocity) body.linearVelocity = toQu3e(*spec.velocity);
        auto* created = world.CreateBody(body);
        q3Transform local;
        q3Identity(local);
        local.rotation = q3Mat3(column(initial, 0), column(initial, 1), column(initial, 2));
        auto addBox = [&](const Vector& size, const Vector& offset) {
            local.position = local.rotation * toQu3e(offset);
            q3BoxDef box;
            box.Set(local, toQu3e(size));
            box.SetFriction(spec.effectiveFriction());
            box.SetRestitution(spec.effectiveRestitution());
            box.SetDensity(spec.effectiveDensity());
            box.SetSensor(spec.isSensor());
            created->AddBox(box);
        };
        addBox(spec.size, {});
        if (spec.extraBox) addBox(spec.extraBox->size, spec.extraBox->offset);
        if (dynamic) bodies[node] = created;
    }

    void push(size_t node, const Vector& velocity, const Vector& spin) override {
        auto* body = bodies[node];
        if (body) {
            body->ApplyLinearImpulse(toQu3e(velocity) * body->GetMass());
            body->SetAngularVelocity(body->GetAngularVelocity() + toQu3e(spin));
        }
    }

    bool awake() const override {
        return std::any_of(bodies.begin(), bodies.end(), [](auto* body) { return body && body->IsAwake(); });
    }

    void step() override { world.Step(); }

    std::optional<size_t> raycast(const Vector& from, const Vector& to) const override {
        struct Query : q3QueryCallback {
            q3RaycastData ray;
            float closest;
            std::optional<size_t> hit;

            explicit Query(float distance) : closest(distance) {}
            bool ReportShape(q3Box* shape) override {
                if (ray.toi <= closest) {
                    closest = ray.toi;
                    hit = *static_cast<const size_t*>(shape->body->GetUserData());
                }
                return true;
            }
        };
        const auto delta = toQu3e(to) - toQu3e(from);
        const auto distance = q3Length(delta);
        if (distance <= 0) return std::nullopt;
        Query query(distance);
        query.ray.Set(toQu3e(from), q3Normalize(delta), distance);
        world.RayCast(&query, query.ray);
        return query.hit;
    }

    Matrix pose(size_t node) const override {
        const auto transform = requireBody(bodies.at(node)).GetTransform();
        Matrix result = identityMatrix;
        for (int col = 0; col < 3; ++col)
            for (int row = 0; row < 3; ++row)
                result[4 * col + row] = transform.rotation[col][row];
        for (int row = 0; row < 3; ++row) result[12 + row] = transform.position[row];
        return result;
    }
};

namespace rp = reactphysics3d;

rp::Vector3 toReact(const Vector& v) { return {v[0], v[1], v[2]}; }

struct InteractivePhysics::Backend::ReactWorld final : Backend, rp::EventListener {
    rp::PhysicsCommon common;
    rp::PhysicsWorld* world;
    std::vector<rp::RigidBody*> bodies;

    explicit ReactWorld(size_t nodes) : Backend(nodes), world(makeWorld()), bodies(nodes) { world->setEventListener(this); }
    ~ReactWorld() override { world->setEventListener(nullptr); }

    void onTrigger(const rp::OverlapCallback::CallbackData& data) override {
        for (rp::uint32 i = 0; i < data.getNbOverlappingPairs(); ++i)
            if (data.getOverlappingPair(i).getEventType() == rp::OverlapCallback::OverlapPair::EventType::OverlapStart)
                ++hits;
    }

    rp::PhysicsWorld* makeWorld() {
        rp::PhysicsWorld::WorldSettings settings;
        settings.gravity = {0, gravityY, 0};
        settings.defaultVelocitySolverNbIterations = solverIterations;
        return common.createPhysicsWorld(settings);
    }

    void add(size_t node, const Matrix& initial, bool dynamic, const PhysicsCollider& spec) override {
        if (spec.startsKinematic()) throw std::runtime_error("Kinematic bodies currently require Bullet3");
        if (spec.shape == Shape::plane || spec.shape == Shape::cylinder || spec.ccdRadius ||
            spec.linearFactor || spec.angularFactor || spec.resetBounds)
            throw std::runtime_error("Planes, cylinders, CCD, axis factors and reset bounds require Bullet3");
        const rp::Vector3 center(initial[12], initial[13], initial[14]);
        auto* body = world->createRigidBody(rp::Transform(center, rp::Quaternion::identity()));
        body->setType(dynamic ? rp::BodyType::DYNAMIC : rp::BodyType::STATIC);
        ids[node] = node;
        body->setUserData(&ids[node]);
        const rp::Matrix3x3 rotation(initial[0], initial[4], initial[8],
                                    initial[1], initial[5], initial[9],
                                    initial[2], initial[6], initial[10]);
        auto addShape = [&](rp::CollisionShape* shape, const Vector& offset) {
            auto* collider = body->addCollider(shape, rp::Transform(rotation * toReact(offset), rp::Quaternion(rotation)));
            collider->getMaterial().setFrictionCoefficient(spec.effectiveFriction());
            collider->getMaterial().setBounciness(spec.effectiveRestitution());
            collider->getMaterial().setMassDensity(spec.effectiveDensity());
            collider->setCollisionCategoryBits(spec.layers.value_or(1));
            collider->setCollideWithMaskBits(spec.layers.value_or(1));
            collider->setIsTrigger(spec.isSensor());
        };
        if (spec.shape == Shape::sphere) addShape(common.createSphereShape(spec.size[0]), {});
        else if (spec.shape == Shape::capsule) addShape(common.createCapsuleShape(spec.size[0], spec.size[1]), {});
        else addShape(common.createBoxShape(toReact(spec.size) * .5f), {});
        if (spec.extraBox) addShape(common.createBoxShape(toReact(spec.extraBox->size) * .5f), spec.extraBox->offset);
        if (dynamic) {
            body->updateMassPropertiesFromColliders();
            body->setAngularDamping(.1f);
            if (spec.angularVelocity) body->setAngularVelocity(toReact(*spec.angularVelocity));
            if (spec.velocity) body->setLinearVelocity(toReact(*spec.velocity));
            if (spec.joint) {
                auto* anchor = world->createRigidBody(rp::Transform::identity());
                anchor->setType(rp::BodyType::STATIC);
                const auto point = center + rotation * toReact(spec.joint->anchor);
                switch (spec.joint->kind) {
                case Joint::hinge: world->createJoint(rp::HingeJointInfo(anchor, body, point, {0, 0, 1})); break;
                case Joint::ball: world->createJoint(rp::BallAndSocketJointInfo(anchor, body, point)); break;
                case Joint::slider:
                    world->createJoint(rp::SliderJointInfo(anchor, body, point, {0, 1, 0}, spec.joint->limits[0], spec.joint->limits[1]));
                    break;
                case Joint::fixed: world->createJoint(rp::FixedJointInfo(anchor, body, point)); break;
                }
            }
            bodies[node] = body;
        }
    }

    void push(size_t node, const Vector& velocity, const Vector& spin) override {
        auto* body = bodies[node];
        if (body) {
            body->setIsSleeping(false);
            body->setLinearVelocity(body->getLinearVelocity() + toReact(velocity));
            body->setAngularVelocity(body->getAngularVelocity() + toReact(spin));
        }
    }

    bool awake() const override {
        return std::any_of(bodies.begin(), bodies.end(), [](auto* body) { return body && !body->isSleeping(); });
    }

    void step() override { world->update(timestep); }

    std::optional<size_t> raycast(const Vector& from, const Vector& to) const override {
        struct Query : rp::RaycastCallback {
            std::optional<size_t> hit;
            rp::decimal notifyRaycastHit(const rp::RaycastInfo& info) override {
                const auto* id = static_cast<const size_t*>(info.body->getUserData());
                if (!id) return 1;
                hit = *id;
                return info.hitFraction;
            }
        } query;
        world->raycast(rp::Ray(toReact(from), toReact(to)), &query);
        return query.hit;
    }

    Matrix pose(size_t node) const override {
        const auto& transform = requireBody(bodies.at(node)).getTransform();
        const auto rotation = transform.getOrientation().getMatrix();
        Matrix result = identityMatrix;
        for (int col = 0; col < 3; ++col)
            for (int row = 0; row < 3; ++row)
                result[4 * col + row] = static_cast<float>(rotation[row][col]);
        for (int row = 0; row < 3; ++row) result[12 + row] = static_cast<float>(transform.getPosition()[row]);
        return result;
    }
};

struct InteractivePhysics::Backend::BulletWorld final : Backend {
    struct Actor {
        std::unique_ptr<btCollisionShape> primary;
        std::unique_ptr<btBoxShape> extra;
        std::unique_ptr<btCompoundShape> compound;
        std::unique_ptr<btRigidBody> body;
        std::unique_ptr<btTypedConstraint> joint;
        float dynamicMass = 0;
    };
    struct ResetRegion { size_t node; btTransform spawn; btVector3 extent; };
    std::vector<ResetRegion> resetRegions;
    using Pair = std::pair<size_t, size_t>;
    // Bullet applies factors to impulses, but direct velocity setters bypass them.
    // Fractional factors in existing projects only attenuate forces.
    static btVector3 unlocked(Vector velocity, const btVector3& factor) {
        for (int i = 0; i < 3; ++i)
            if (factor[i] == 0) velocity[i] = 0;
        return vector(velocity);
    }
    static btVector3 vector(const Vector& v) { return {v[0], v[1], v[2]}; }

    btDefaultCollisionConfiguration configuration;
    btCollisionDispatcher dispatcher{&configuration};
    btDbvtBroadphase broadphase;
    btSequentialImpulseConstraintSolver solver;
    btDiscreteDynamicsWorld world{&dispatcher, &broadphase, &solver, &configuration};
    std::vector<Actor> actors;
    std::set<Pair> contacts, startedContacts, startedSensors;
    std::set<size_t> exitedBounds;

    explicit BulletWorld(size_t nodes) : Backend(nodes), actors(nodes) {
        world.setGravity({0, gravityY, 0});
        world.getSolverInfo().m_numIterations = solverIterations;
    }

    ~BulletWorld() override {
        for (const auto& actor : actors) {
            if (actor.joint) world.removeConstraint(actor.joint.get());
            if (actor.body) world.removeRigidBody(actor.body.get());
        }
    }

    void add(size_t node, const Matrix& initial, bool dynamic, const PhysicsCollider& spec) override {
        auto& actor = actors[node];
        const auto& size = spec.size;
        constexpr float pi = 3.14159265f;
        const float sphereVolume = (4.0f / 3) * pi * size[0] * size[0] * size[0];
        const float cylinderVolume = pi * size[0] * size[0] * size[1];
        float volume = size[0] * size[1] * size[2];
        if (spec.shape == Shape::sphere) {
            actor.primary = std::make_unique<btSphereShape>(size[0]);
            volume = sphereVolume;
        } else if (spec.shape == Shape::capsule) {
            actor.primary = std::make_unique<btCapsuleShape>(size[0], size[1]);
            volume = sphereVolume + cylinderVolume;
        } else if (spec.shape == Shape::cylinder) {
            actor.primary = std::make_unique<btCylinderShape>(btVector3(size[0], size[1] * .5f, size[0]));
            volume = cylinderVolume;
        } else if (spec.shape == Shape::plane) {
            actor.primary = std::make_unique<btStaticPlaneShape>(btVector3(0, 1, 0), 0);
        } else actor.primary = std::make_unique<btBoxShape>(vector(size) * .5f);

        const btMatrix3x3 rotation(initial[0], initial[4], initial[8],
                                   initial[1], initial[5], initial[9],
                                   initial[2], initial[6], initial[10]);
        btCollisionShape* shape = actor.primary.get();
        // CCD needs a convex shape. With identity rotation a single primitive needs no wrapper.
        const bool directCcdShape = spec.ccdRadius && !spec.extraBox &&
                                    rotation == btMatrix3x3::getIdentity();
        if (spec.shape != Shape::plane && !directCcdShape && (spec.shape != Shape::sphere || spec.extraBox)) {
            actor.compound = std::make_unique<btCompoundShape>();
            actor.compound->addChildShape(btTransform(rotation), actor.primary.get());
            if (spec.extraBox) {
                const auto& extra = *spec.extraBox;
                actor.extra = std::make_unique<btBoxShape>(vector(extra.size) * .5f);
                actor.compound->addChildShape(btTransform(rotation, rotation * vector(extra.offset)), actor.extra.get());
                volume += extra.size[0] * extra.size[1] * extra.size[2];
            }
            shape = actor.compound.get();
        }
        const float density = spec.effectiveDensity();
        const float mass = dynamic ? volume * density : 0.0f;
        if (dynamic || spec.body == "switchable") actor.dynamicMass = volume * density;
        btVector3 inertia(0, 0, 0);
        if (dynamic) shape->calculateLocalInertia(mass, inertia);
        btRigidBody::btRigidBodyConstructionInfo info(mass, nullptr, shape, inertia);
        info.m_startWorldTransform.setOrigin({initial[12], initial[13], initial[14]});
        if (spec.shape == Shape::plane) info.m_startWorldTransform.setBasis(rotation);
        // Bullet multiplies the two surface coefficients at a contact.
        info.m_friction = std::sqrt(spec.effectiveFriction());
        info.m_restitution = std::sqrt(spec.effectiveRestitution());
        info.m_angularDamping = .1f;
        actor.body = std::make_unique<btRigidBody>(info);
        actor.body->setUserIndex(static_cast<int>(node));
        if (spec.startsKinematic()) {
            const auto flags = actor.body->getCollisionFlags() & ~btCollisionObject::CF_STATIC_OBJECT;
            actor.body->setCollisionFlags(flags | btCollisionObject::CF_KINEMATIC_OBJECT);
            actor.body->setActivationState(DISABLE_DEACTIVATION);
        }
        if (spec.isSensor()) actor.body->setCollisionFlags(actor.body->getCollisionFlags() | btCollisionObject::CF_NO_CONTACT_RESPONSE);
        const int layers = spec.layers.value_or(1);
        world.addRigidBody(actor.body.get(), layers, layers);
        if (spec.linearFactor) actor.body->setLinearFactor(vector(*spec.linearFactor));
        if (spec.angularFactor) actor.body->setAngularFactor(vector(*spec.angularFactor));
        if (spec.angularVelocity) actor.body->setAngularVelocity(unlocked(*spec.angularVelocity, actor.body->getAngularFactor()));
        if (spec.velocity) actor.body->setLinearVelocity(unlocked(*spec.velocity, actor.body->getLinearFactor()));
        if (spec.resetBounds)
            resetRegions.push_back({node, actor.body->getWorldTransform(), vector(*spec.resetBounds)});
        if (spec.ccdRadius) {
            actor.body->setCcdSweptSphereRadius(*spec.ccdRadius);
            actor.body->setCcdMotionThreshold(*spec.ccdRadius);
        }
        if (spec.joint) {
            const auto point = rotation * vector(spec.joint->anchor);
            auto& body = *actor.body;
            switch (spec.joint->kind) {
            case Joint::hinge:
                actor.joint = std::make_unique<btHingeConstraint>(body, point, btVector3(0, 0, 1));
                break;
            case Joint::ball:
                actor.joint = std::make_unique<btPoint2PointConstraint>(body, point);
                break;
            case Joint::slider: {
                const btQuaternion upright(btVector3(0, 0, 1), SIMD_HALF_PI);
                auto joint = std::make_unique<btSliderConstraint>(body, btTransform(upright, point), true);
                joint->setLowerLinLimit(spec.joint->limits[0]);
                joint->setUpperLinLimit(spec.joint->limits[1]);
                joint->setLowerAngLimit(0);
                joint->setUpperAngLimit(0);
                actor.joint = std::move(joint);
                break;
            }
            case Joint::fixed: {
                const btVector3 zero(0, 0, 0);
                auto joint = std::make_unique<btGeneric6DofConstraint>(body, btTransform(btQuaternion::getIdentity(), point), true);
                joint->setLinearLowerLimit(zero);
                joint->setLinearUpperLimit(zero);
                joint->setAngularLowerLimit(zero);
                joint->setAngularUpperLimit(zero);
                actor.joint = std::move(joint);
                break;
            }
            }
            world.addConstraint(actor.joint.get());
        }
    }

    void push(size_t node, const Vector& velocity, const Vector& spin) override {
        auto* body = actors[node].body.get();
        if (!body || body->isStaticOrKinematicObject() || !(body->getInvMass() > 0)) return;
        body->activate();
        body->applyCentralImpulse(vector(velocity) / body->getInvMass());
        body->setAngularVelocity(body->getAngularVelocity() + unlocked(spin, body->getAngularFactor()));
    }

    bool awake() const override {
        return std::any_of(actors.begin(), actors.end(), [](const Actor& actor) {
            return actor.body && !actor.body->isStaticObject() && actor.body->isActive();
        });
    }

    // A body removed from the world can still exist without a collision proxy.
    static btBroadphaseProxy& proxyFor(btRigidBody& body) {
        auto* proxy = body.getBroadphaseHandle();
        if (!proxy) throw std::runtime_error("Physics body is outside the collision world");
        return *proxy;
    }

    void makeDynamic(size_t node, bool inheritVelocity) override {
        auto& actor = actors.at(node);
        auto& body = requireBody(actor.body.get());
        const auto linear = inheritVelocity ? body.getLinearVelocity() : btVector3(0, 0, 0);
        const auto angular = inheritVelocity ? body.getAngularVelocity() : btVector3(0, 0, 0);
        const auto& proxy = proxyFor(body);
        const int group = proxy.m_collisionFilterGroup;
        const int mask = proxy.m_collisionFilterMask;
        world.removeRigidBody(&body);
        body.setCollisionFlags(body.getCollisionFlags() & ~btCollisionObject::CF_KINEMATIC_OBJECT);
        btVector3 inertia;
        body.getCollisionShape()->calculateLocalInertia(actor.dynamicMass, inertia);
        body.setMassProps(actor.dynamicMass, inertia);
        body.updateInertiaTensor();
        body.setLinearVelocity(linear);
        body.setAngularVelocity(angular);
        body.forceActivationState(ACTIVE_TAG);
        world.addRigidBody(&body, group, mask);
    }

    bool supportsRepose() const override { return true; }

    void repose(size_t node, const Matrix& pose, const Vector& scale) override {
        auto& actor = actors.at(node);
        auto& body = requireBody(actor.body.get());
        if (!actor.primary || body.isStaticOrKinematicObject() || !(body.getInvMass() > 0))
            throw std::runtime_error("Repose requires a dynamic collider");
        proxyFor(body);
        actor.primary->setLocalScaling(vector(scale));
        if (actor.compound) actor.compound->updateChildTransform(0, actor.compound->getChildTransform(0));
        const btScalar mass = 1 / body.getInvMass();
        btVector3 inertia;
        body.getCollisionShape()->calculateLocalInertia(mass, inertia);
        body.setMassProps(mass, inertia);
        resetBody(node, pose);
    }

    void resetBody(size_t node, const Matrix& pose) override {
        auto& body = requireBody(actors.at(node).body.get());
        auto& proxy = proxyFor(body);
        btTransform transform;
        transform.setFromOpenGLMatrix(pose.data());
        body.setCenterOfMassTransform(transform);
        body.setInterpolationWorldTransform(transform);
        const btVector3 zero(0, 0, 0);
        body.setLinearVelocity(zero);
        body.setAngularVelocity(zero);
        body.clearForces();
        body.activate(true);
        world.getBroadphase()->getOverlappingPairCache()->cleanProxyFromPairs(&proxy, &dispatcher);
        world.updateSingleAabb(&body);
    }

    void makeKinematic(size_t node) override {
        auto& body = requireBody(actors.at(node).body.get());
        const auto& proxy = proxyFor(body);
        const int group = proxy.m_collisionFilterGroup;
        const int mask = proxy.m_collisionFilterMask;
        world.removeRigidBody(&body);
        const btVector3 zero(0, 0, 0);
        body.setLinearVelocity(zero);
        body.setAngularVelocity(zero);
        body.setMassProps(0, zero);
        body.updateInertiaTensor();
        body.setCollisionFlags((body.getCollisionFlags() & ~btCollisionObject::CF_STATIC_OBJECT) |
                               btCollisionObject::CF_KINEMATIC_OBJECT);
        body.setInterpolationWorldTransform(body.getWorldTransform());
        body.forceActivationState(DISABLE_DEACTIVATION);
        world.addRigidBody(&body, group, mask);
    }

    bool beganContact(size_t source, size_t target) const override {
        return startedContacts.count(std::minmax(source, target)) != 0;
    }

    bool enteredSensor(size_t body, size_t sensor) const override {
        return startedSensors.count(std::minmax(body, sensor)) != 0;
    }

    bool leftBounds(size_t node) const override { return exitedBounds.count(node) != 0; }

    void setVelocity(size_t node, const Vector& velocity) override {
        auto& body = requireBody(actors.at(node).body.get());
        body.setLinearVelocity(vector(velocity) * body.getLinearFactor());
        body.activate(true);
    }

    bool sleeping(size_t node) const override {
        return requireBody(actors.at(node).body.get()).getActivationState() == ISLAND_SLEEPING;
    }

    void setKinematicPose(size_t node, const Matrix& pose) override {
        btTransform target;
        target.setFromOpenGLMatrix(pose.data());
        requireBody(actors.at(node).body.get()).setWorldTransform(target);
    }

    void step() override {
        world.stepSimulation(timestep, 0);
        std::set<Pair> next;
        startedContacts.clear();
        startedSensors.clear();
        exitedBounds.clear();
        for (int i = 0; i < dispatcher.getNumManifolds(); ++i) {
            const auto* manifold = dispatcher.getManifoldByIndexInternal(i);
            const auto* a = manifold->getBody0();
            const auto* b = manifold->getBody1();
            const bool sensor = !a->hasContactResponse() || !b->hasContactResponse();
            if (!sensor && !trackSolidContacts) continue;

            for (int j = 0; j < manifold->getNumContacts(); ++j) {
                if (manifold->getContactPoint(j).getDistance() > 0) continue;
                const Pair pair = std::minmax(a->getUserIndex(), b->getUserIndex());
                if (next.insert(pair).second && !contacts.count(pair)) {
                    if (sensor) {
                        ++hits;
                        startedSensors.insert(pair);
                    }
                    else startedContacts.insert(pair);
                }
                break;
            }
        }
        contacts.swap(next);
        for (const auto& region : resetRegions) {
            auto& body = *actors[region.node].body;
            const auto delta = (body.getWorldTransform().getOrigin() - region.spawn.getOrigin()).absolute();
            if (delta.x() <= region.extent.x() && delta.y() <= region.extent.y() &&
                delta.z() <= region.extent.z()) continue;
            Matrix spawn;
            region.spawn.getOpenGLMatrix(spawn.data());
            resetBody(region.node, spawn);
            exitedBounds.insert(region.node);
        }
    }

    std::optional<size_t> raycast(const Vector& from, const Vector& to) const override {
        btCollisionWorld::ClosestRayResultCallback hit(vector(from), vector(to));
        hit.m_collisionFilterGroup = btBroadphaseProxy::AllFilter;
        world.rayTest(vector(from), vector(to), hit);
        if (!hit.hasHit()) return std::nullopt;
        return static_cast<size_t>(hit.m_collisionObject->getUserIndex());
    }

    Matrix pose(size_t node) const override {
        Matrix result;
        requireBody(actors.at(node).body.get()).getWorldTransform().getOpenGLMatrix(result.data());
        return result;
    }
};

btDiscreteDynamicsWorld* InteractivePhysics::bulletWorld() {
    auto* bullet = dynamic_cast<Backend::BulletWorld*>(backend.get());
    return bullet ? &bullet->world : nullptr;
}

InteractivePhysics::InteractivePhysics(PhysicsEngine engine, size_t nodes, double speed) : dynamicBodies(nodes), authoredDynamicPoses(nodes), clock(speed) {
    if (engine == PhysicsEngine::reactphysics3d) backend = std::make_unique<Backend::ReactWorld>(nodes);
    else if (engine == PhysicsEngine::bullet3) backend = std::make_unique<Backend::BulletWorld>(nodes);
    else backend = std::make_unique<Backend::Qu3eWorld>(nodes);
}

InteractivePhysics::~InteractivePhysics() = default;

bool InteractivePhysics::touching(size_t a, size_t b) {
    auto *bullet = dynamic_cast<Backend::BulletWorld *>(backend.get());
    if (!bullet)
        return false;
    auto *x = bullet->actors.at(a).body.get();
    auto *y = bullet->actors.at(b).body.get();
    if (!x || !y)
        return false;
    auto *aFilter = x->getBroadphaseHandle();
    auto *bFilter = y->getBroadphaseHandle();
    if (!aFilter || !bFilter) return false;
    if (!(aFilter->m_collisionFilterGroup & bFilter->m_collisionFilterMask) ||
        !(bFilter->m_collisionFilterGroup & aFilter->m_collisionFilterMask))
        return false;
    struct Result : btCollisionWorld::ContactResultCallback {
        bool hit = false;
        btScalar addSingleResult(btManifoldPoint &p, const btCollisionObjectWrapper *, int, int,
                                 const btCollisionObjectWrapper *, int, int) override {
            hit |= p.getDistance() <= 0;
            return 0;
        }
    } result;
    bullet->world.contactPairTest(x, y, result);
    return result.hit;
}

void InteractivePhysics::add(const Scene& scene, size_t node, int frame, bool dynamic,
                             const PhysicsCollider& collider) {
    if (node >= dynamicBodies.size()) throw std::runtime_error("Physics node outside the current run");
    const auto& object = scene.objects.at(node);
    auto fail = [&](const char* reason) {
        throw std::runtime_error("Physics node " + object.name + ": " + reason);
    };
    const bool kinematic = collider.startsKinematic();
    const bool switchable = collider.body == "switchable";
    if (collider.shape == Shape::plane && (dynamic || kinematic || collider.extraBox || collider.isSensor()))
        fail("a plane must be a static solid collider without an extra box");
    if (switchable && collider.isSensor())
        fail("switchable bodies must be solid");
    if (kinematic && (object.parent >= 0 || object.skin || object.poses.size() > 1))
        fail("kinematic bodies need a root-level rigid mesh with editable transform keys");
    if (kinematic && ((!switchable && (collider.push || collider.spin)) ||
        std::any_of(object.animation.begin(), object.animation.end(), [](const AnimationKey& key) {
            return key.scale != AnimationKey{}.scale || key.interpolation == KeyInterpolation::hold;
        })))
        fail("kinematic motion needs continuous, unscaled keys. Use a switchable body to accept pushes");
    if (dynamic && (object.parent >= 0 || object.skin))
        fail("dynamic bodies must be root-level rigid nodes");
    if (!dynamic && (collider.joint || collider.velocity || collider.angularVelocity || collider.ccdRadius))
        fail("joints, velocity and CCD require a dynamic body");
    if (!dynamic && (collider.linearFactor || collider.angularFactor || collider.resetBounds))
        fail("axis factors and reset bounds require a dynamic body");
    if (collider.ccdRadius && (collider.extraBox ||
        (collider.shape != Shape::sphere && collider.shape != Shape::cylinder) ||
        *collider.ccdRadius >= collider.size[0] ||
        (collider.shape == Shape::cylinder && *collider.ccdRadius >= collider.size[1] * .5f)))
        fail("CCD requires a single sphere or cylinder and a smaller swept radius");
    Matrix initial = identityMatrix;
    for (int index = static_cast<int>(node); index >= 0; index = scene.objects[index].parent) {
        const auto& part = scene.objects[index];
        part.validateParent(index);
        if ((!kinematic && !part.animation.empty()) || part.poses.size() > 1)
            fail("colliders need a fixed authored transform");
        initial = compose(scene.sequencePose(part, frame), initial);
    }
    const auto x = column(initial, 0), y = column(initial, 1), z = column(initial, 2);
    if (std::abs(q3Dot(x, x) - 1) > .001f || std::abs(q3Dot(y, y) - 1) > .001f ||
        std::abs(q3Dot(z, z) - 1) > .001f || std::abs(q3Dot(q3Cross(x, y), z) - 1) > .001f)
        throw NonRigidCollider(node, object.name);

    if (collider.ccdRadius && collider.shape == Shape::cylinder &&
        (x.x != 1 || x.y != 0 || x.z != 0 || y.x != 0 || y.y != 1 || y.z != 0 ||
         z.x != 0 || z.y != 0 || z.z != 1))
        fail("a cylinder using CCD needs an unrotated authored transform");
    backend->add(node, initial, dynamic, collider);
    if (kinematic) {
        auto orientation = initial;
        orientation[12] = orientation[13] = orientation[14] = 0;
        std::optional<Binding> handoff;
        if (switchable)
            handoff = Binding{orientation, std::nullopt, collider.push.value_or(Vector{}),
                              collider.spin.value_or(Vector{}), collider.localPush};
        kinematicBodies.push_back({node, inverseAffine(orientation), handoff});
        kinematicFrame = frame;
    }
    if (dynamic) {
        authoredDynamicPoses[node] = backend->pose(node);
        auto orientation = initial;
        orientation[12] = orientation[13] = orientation[14] = 0;
        dynamicBodies[node] = Binding{orientation, inverseAffine(initial),
                                     collider.push.value_or(Vector{}), collider.spin.value_or(Vector{}),
                                     collider.localPush, collider.shape == Shape::box && !collider.extraBox &&
                                         !collider.joint && !collider.isSensor()};
    }
}

void InteractivePhysics::bindRuleMotion(const Scene& scene, size_t node, int frame) {
    if (ruleKinematics.count(node)) return;
    const auto body = std::find_if(kinematicBodies.begin(), kinematicBodies.end(),
                                   [node](const auto& binding) { return binding.node == node; });
    if (body == kinematicBodies.end() || body->handoff || !scene.objects[node].animation.empty())
        throw std::runtime_error("Rule motion needs a kinematic node without transform keys");
    ruleKinematics.emplace(node, inverseAffine(scene.sequencePose(scene.objects[node], frame)));
    kinematicBodies.erase(body);
    if (kinematicBodies.empty()) kinematicFrame.reset();
}

void InteractivePhysics::shiftRuleBody(size_t node, int axis, float delta, float low, float high) {
    auto pose = backend->pose(node);
    auto& value = pose[12 + axis];
    value = std::clamp(value + delta, low, high);
    backend->setKinematicPose(node, pose);
}

void InteractivePhysics::followRuleBody(size_t node, size_t target, int axis, float distance, float low, float high) {
    const float delta = backend->pose(target)[12 + axis] - backend->pose(node)[12 + axis];
    shiftRuleBody(node, axis, std::clamp(delta, -distance, distance), low, high);
}

void InteractivePhysics::resetRuleBody(size_t node) { backend->resetBody(node, authoredDynamicPoses.at(node).value()); }

void InteractivePhysics::setRuleVelocity(size_t node, const Vector& velocity) { backend->setVelocity(node, velocity); }

bool InteractivePhysics::enteredSensor(size_t body, size_t sensor) const { return backend->enteredSensor(body, sensor); }
bool InteractivePhysics::leftBounds(size_t node) const { return backend->leftBounds(node); }

void InteractivePhysics::addLoop(const Scene& scene, size_t node, const AnimationClip& clip, int blendMs) {
    const auto body = std::find_if(kinematicBodies.begin(), kinematicBodies.end(),
                                   [node](const auto& binding) { return binding.node == node; });
    const auto& object = scene.objects.at(node);
    if (body == kinematicBodies.end() || !body->handoff || !object.animation.empty() ||
        !clip.loop || clip.fromCurrent || clip.keys.size() < 2 || clip.keys.back().frame <= 0 || blendMs <= 0 ||
        std::any_of(clip.keys.begin(), clip.keys.end(), [](const auto& key) {
            return key.scale != AnimationKey{}.scale || key.interpolation == KeyInterpolation::hold;
        }))
        throw std::runtime_error("A physics loop needs a handoff body, unscaled loop keys, and a return blend");
    loops.emplace(node, Loop{&clip, static_cast<double>(blendMs)});
    if (loops.size() == kinematicBodies.size()) kinematicFrame.reset();
}

void InteractivePhysics::addContactHandoff(size_t source, size_t target) {
    if (source == target || !dynamicBodies.at(source) || !loops.count(target))
        throw std::runtime_error("Contact handoff needs a dynamic source and a looping target");
    backend->trackSolidContacts = true;
    contactHandoffs.emplace_back(source, target);
}

void InteractivePhysics::addAimOnSettle(size_t source, size_t target, int durationMs, int waitMs) {
    if (target >= dynamicBodies.size() || source == target || !canRepose(source) || durationMs <= 0)
        throw std::runtime_error("Aim on settle needs a dynamic box and a turn duration");
    const auto& binding = *dynamicBodies[source];
    if (!binding.localPush || binding.push[0] != 0 || binding.push[1] != 0 || binding.push[2] <= 0)
        throw std::runtime_error("Aim on settle needs push_local along positive Z");
    aims.emplace(source, Aim{target, durationMs, waitMs});
}

void InteractivePhysics::advanceAims() {
    for (auto& [node, aim] : aims) {
        const auto& binding = *dynamicBodies[node];
        if (!aim.start) {
            if (!aim.armed || !backend->sleeping(node)) continue;
            const auto pose = backend->pose(node);
            const auto model = compose(pose, binding.initialRotation);
            const auto target = backend->pose(aim.target);
            const float dx = target[12] - pose[12], dz = target[14] - pose[14];
            constexpr float degreesPerRadian = 57.2957795f;
            aim.turnDegrees = std::hypot(dx, dz) < .001f ? 0 :
                std::remainder((std::atan2(dx, dz) - std::atan2(model[8], model[10])) * degreesPerRadian,
                               360.0f);
            aim.start = pose;
            aim.elapsedMs = 0;
            backend->makeKinematic(node);
        }
        const double t = std::min(aim.elapsedMs / aim.durationMs, 1.0);
        auto pose = compose(axisRotation(1, aim.turnDegrees * static_cast<float>(t * t * (3 - 2 * t))),
                            *aim.start);
        std::copy(aim.start->begin() + 12, aim.start->end(), pose.begin() + 12);
        backend->setKinematicPose(node, pose);
        if (aim.elapsedMs >= aim.durationMs + aim.waitMs) {
            aim.start.reset();
            backend->makeDynamic(node, false);
            push(node, true);
        } else aim.elapsedMs += timestep * 1000;
    }
}

bool InteractivePhysics::hasZeroTapImpulse(size_t node) const {
    // A switchable body can be released without an impulse. Only bodies
    // authored as dynamic have a starting pose in authoredDynamicPoses.
    if (node >= dynamicBodies.size()) return false;
    const auto& binding = dynamicBodies[node];
    return authoredDynamicPoses[node] && binding && binding->push == Vector{} &&
           binding->spin == Vector{} && !aims.count(node);
}

void InteractivePhysics::push(size_t node, bool playing) {
    const auto aim = aims.find(node);
    if (aim != aims.end() && aim->second.start) return;
    if (!dynamicBodies.at(node)) {
        const auto it = std::find_if(kinematicBodies.begin(), kinematicBodies.end(),
                                    [node](const auto& binding) { return binding.node == node; });
        if (it == kinematicBodies.end() || !it->handoff) return;
        const auto loop = loops.find(node);
        if (loop != loops.end() && loop->second.settledPose) return;
        backend->makeDynamic(node, playing || loop != loops.end());
        dynamicBodies[node] = *it->handoff;
        if (!loops.count(node)) kinematicBodies.erase(it);
    }
    const auto& binding = *dynamicBodies[node];
    auto velocity = binding.push;
    if (binding.localPush) {
        const auto orientation = compose(backend->pose(node), binding.initialRotation);
        for (int i = 0; i < 3; ++i)
            velocity[i] = orientation[i] * binding.push[0] + orientation[i + 4] * binding.push[1] +
                          orientation[i + 8] * binding.push[2];
    }
    backend->push(node, velocity, binding.spin);
    if (aim != aims.end()) aim->second.armed = true;
}

bool InteractivePhysics::canRepose(size_t node) const {
    const auto aim = aims.find(node);
    return backend->supportsRepose() && node < dynamicBodies.size() &&
        dynamicBodies[node] && dynamicBodies[node]->editable &&
        (aim == aims.end() || !aim->second.start);
}

void InteractivePhysics::repose(size_t node, const Matrix& pose) {
    if (!canRepose(node)) throw std::runtime_error("Cannot repose this body");
    if (!std::all_of(pose.begin(), pose.end(), [](float v) { return std::isfinite(v); }))
        throw std::runtime_error("Invalid body transform");
    auto& binding = *dynamicBodies[node];
    Vector scales{};
    Matrix rigid = pose;
    for (int col = 0; col < 3; ++col) {
        const auto index = 4 * col;
        const float scale = std::hypot(pose[index], pose[index + 1], pose[index + 2]);
        if (!(scale > 0) || !std::isfinite(scale))
            throw std::runtime_error("Invalid body scale");
        scales[col] = scale;
        for (int row = 0; row < 3; ++row) rigid[index + row] /= scale;
    }
    backend->repose(node, compose(rigid, inverseAffine(binding.initialRotation)), scales);
    binding.scale = scales;
}

bool InteractivePhysics::awake() const {
    return (take && take->last() < take->capacityEnd) ||
        backend->awake() || std::any_of(aims.begin(), aims.end(), [](const auto& entry) {
        return entry.second.armed;
    });
}

unsigned InteractivePhysics::sensorHits() const { return backend->hits; }

std::optional<size_t> InteractivePhysics::raycast(const Vector& from, const Vector& to) const {
    return backend->raycast(from, to);
}

double InteractivePhysics::hingeAngleDegrees(size_t node) const {
    const auto pose = backend->pose(node);
    constexpr double degreesPerRadian = 57.29577951308232;
    return std::atan2(pose[1], pose[0]) * degreesPerRadian;
}

double HingeMaterialDriver::blend(double angle) const {
    if (angles[0] == angles[1]) throw std::runtime_error("Hinge angle range is empty");
    return std::clamp((angle - angles[0]) / (angles[1] - angles[0]), 0.0, 1.0);
}

void InteractivePhysics::startTake(const Scene& scene, int frame, const std::vector<Matrix>& offsets, const std::vector<size_t>& nodes,
                                       const std::map<std::string, HingeMaterialDriver>& drivers) {
    if (frame >= scene.end - scene.start) throw std::runtime_error("Start recording before the last frame");
    if (nodes.empty()) throw std::runtime_error("Select a body to record");
    Take next{frame, scene.end - scene.start, {}};
    decltype(previousTakePoses) poses;
    decltype(previousBlends) blends;
    auto bindings = drivers;
    for (const auto& [name, driver] : bindings) {
        if (!driver.keys || driver.keys->empty()) throw std::runtime_error("Missing material driver keys: " + name);
        const auto blend = driver.blend(hingeAngleDegrees(driver.hinge));
        blends.emplace(name, blend);
        next.materials[name].values.emplace(0, sampleMaterialKeys(*driver.keys,
            driver.frames[0] + blend * (driver.frames[1]-driver.frames[0])));
    }
    for (const auto node : nodes) {
        const auto& object = scene.objects.at(node);
        if (object.skin || !object.animation.empty() || object.poses.size() > 1)
            throw std::runtime_error("Recording requires an unkeyed rigid actor");
        const auto pose = compose(scene.sequencePose(object, frame), offsets.at(node));
        next.tracks.emplace_back(node, std::vector<Matrix>{pose});
        poses.push_back(pose);
    }
    take = std::move(next);
    takeFrame = frame;
    previousBlends.swap(blends);
    previousTakePoses.swap(poses);
    takeDrivers.swap(bindings);
}

Matrix InteractivePhysics::dynamicModel(size_t node) const {
    const auto& binding = *dynamicBodies[node];
    auto model = compose(backend->pose(node), binding.initialRotation);
    for (int col = 0; col < 3; ++col)
        for (int row = 0; row < 3; ++row) model[4 * col + row] *= binding.scale[col];
    return model;
}

void InteractivePhysics::captureTake(const Scene& scene, const std::vector<Matrix>& offsets) {
    const int last = scene.end - scene.start;
    if (!take || take->last() >= last) return;
    const double next = takeFrame + scene.fps * clock.movieSecondsPerStep();
    const int firstSample = take->last() + 1;
    const int lastSample = static_cast<int>(std::min(next + 1e-8, static_cast<double>(last)));
    for (size_t i = 0; i < take->tracks.size(); ++i) {
        auto& [node, track] = take->tracks[i];
        const auto current = dynamicBodies[node] ? dynamicModel(node) :
            compose(scene.sequencePose(scene.objects[node], take->first), offsets[node]);
        for (int at = firstSample; at <= lastSample; ++at) {
            const auto t = static_cast<float>(std::clamp((at - takeFrame) / (next - takeFrame), 0.0, 1.0));
            auto previous = previousTakePoses[i];
            auto target = current;
            std::array<float, 3> scale{};
            for (int col = 0; col < 3; ++col) {
                const int j = 4 * col;
                const float a = std::hypot(previous[j], previous[j+1], previous[j+2]);
                const float b = std::hypot(target[j], target[j+1], target[j+2]);
                scale[col] = a + (b - a) * t;
                for (int row = 0; row < 3; ++row) {
                    previous[j + row] /= a;
                    target[j + row] /= b;
                }
            }
            btTransform from, to;
            from.setFromOpenGLMatrix(previous.data());
            to.setFromOpenGLMatrix(target.data());
            btTransform pose(from.getRotation().slerp(to.getRotation(), t),
                             from.getOrigin().lerp(to.getOrigin(), t));
            Matrix sample;
            pose.getOpenGLMatrix(sample.data());
            for (int col = 0; col < 3; ++col)
                for (int row = 0; row < 3; ++row) sample[4 * col + row] *= scale[col];
            track.push_back(sample);
        }
        previousTakePoses[i] = current;
    }
    for (const auto& [name, driver] : takeDrivers) {
        auto& track = take->materials.at(name).values;
        auto& previous = previousBlends.at(name);
        const double current = driver.blend(hingeAngleDegrees(driver.hinge));
        for (int at = firstSample; at <= lastSample; ++at) {
            const auto t = std::clamp((at - takeFrame) / (next - takeFrame), 0.0, 1.0);
            const double blend = previous + (current - previous) * t;
            track.emplace(at-take->first, sampleMaterialKeys(*driver.keys,
                driver.frames[0] + blend * (driver.frames[1]-driver.frames[0])));
        }
        previous = current;
    }
    takeFrame = next;
}

bool InteractivePhysics::tick(const Scene& scene, bool playing, std::vector<Matrix>& offsets, bool singleStep, const std::function<bool(float)>& afterStep, const std::function<bool()>& constrain) {
    const int steps = clock.steps(singleStep, afterStep || constrain || awake() || kinematicFrame || !loops.empty());
    const auto previousHits = sensorHits();
    bool changed = false;
    const double firstFrame = kinematicFrame.value_or(0);
    const double lastFrame = scene.end - scene.start;
    const double elapsedFrames = playing ? clock.elapsedMovieSeconds() * scene.fps : 0;
    for (int step = 0; step < steps; ++step) {
        if (kinematicFrame && playing) {
            // Sample keyed colliders at the movie time of each physics tick.
            const double remaining = singleStep ? 0 : clock.movieSecondsSinceStep() +
                (steps - step - 1) * clock.movieSecondsPerStep();
            *kinematicFrame = std::clamp(firstFrame + elapsedFrames - remaining * scene.fps, firstFrame, lastFrame);
        }
        for (const auto& binding : kinematicBodies) {
            if (dynamicBodies[binding.node]) continue;
            const auto& object = scene.objects[binding.node];
            if (auto it = loops.find(binding.node); it != loops.end()) {
                auto& loop = it->second;
                const auto authored = object.localPose(0);
                const auto& clip = *loop.clip;
                const double duration = clip.keys.back().frame;
                Matrix target;
                if (loop.settledPose) {
                    const auto first = compose(authored, animationMatrix(clip.keys.front()));
                    const double t = std::min(loop.time / loop.blendMs, 1.0);
                    const float blend = static_cast<float>(t * t * (3 - 2 * t));
                    btTransform from, to;
                    from.setFromOpenGLMatrix(loop.settledPose->data());
                    to.setFromOpenGLMatrix(first.data());
                    btTransform result(from.getRotation().slerp(to.getRotation(), blend),
                                       from.getOrigin().lerp(to.getOrigin(), blend));
                    result.getOpenGLMatrix(target.data());
                    loop.time += timestep * 1000;
                    if (t >= 1) {
                        loop.settledPose.reset();
                        loop.time = 0;
                    }
                } else {
                    const auto sample = sampleAnimation(clip.keys, std::fmod(loop.time, duration), clip.smooth);
                    target = compose(authored, animationMatrix(sample));
                    loop.time = std::fmod(loop.time + timestep * 1000, duration);
                }
                backend->setKinematicPose(binding.node, compose(target, binding.inverseInitialRotation));
                offsets[binding.node] = compose(inverseAffine(authored), target);
                changed = true;
            } else if (kinematicFrame) {
                const auto& base = object.poses.empty() ? identityMatrix : object.poses.front();
                const auto target = !scene.sequence.placements.empty() ? scene.sequencePose(object, static_cast<int>(*kinematicFrame)) : object.animation.empty() ? base :
                    compose(base, animationMatrix(sampleAnimation(object.animation, *kinematicFrame)));
                // Collision shapes already include the authored starting rotation.
                backend->setKinematicPose(binding.node, compose(target, binding.inverseInitialRotation));
                offsets[binding.node] = compose(inverseAffine(scene.sequencePose(object, static_cast<int>(*kinematicFrame))),
                                                target);
            }
        }
        advanceAims();
        backend->step();
        for (const auto& [source, target] : contactHandoffs)
            if (!dynamicBodies[target] && !loops.at(target).settledPose && backend->beganContact(source, target))
                push(target, true);
        for (auto& [node, loop] : loops) {
            if (!dynamicBodies[node] || !backend->sleeping(node)) continue;
            loop.settledPose = compose(backend->pose(node), dynamicBodies[node]->initialRotation);
            offsets[node] = compose(inverseAffine(scene.objects[node].localPose(0)), *loop.settledPose);
            loop.time = 0;
            backend->makeKinematic(node);
            dynamicBodies[node].reset();
            changed = true;
        }
        if (afterStep) changed |= afterStep(timestep);
        for (const auto& [node, inverse] : ruleKinematics) {
            auto offset = identityMatrix;
            const auto pose = backend->pose(node);
            for (int row = 0; row < 3; ++row)
                offset[12 + row] = inverse[row] * pose[12] + inverse[row + 4] * pose[13] +
                                   inverse[row + 8] * pose[14] + inverse[12 + row];
            changed |= offsets[node] != offset;
            offsets[node] = offset;
        }
        for (size_t i = 0; i < dynamicBodies.size(); ++i) {
            const auto& entry = dynamicBodies[i];
            if (!entry) continue;
            const auto inverseBase = entry->inverseInitial ? *entry->inverseInitial :
                inverseAffine(scene.sequencePose(scene.objects[i], static_cast<int>(kinematicFrame.value_or(0))));
            const auto offset = compose(inverseBase, dynamicModel(i));
            changed |= offsets[i] != offset;
            offsets[i] = offset;
        }
        if (constrain) changed |= constrain();
        captureTake(scene, offsets);
    }
    if (kinematicFrame && playing) {
        *kinematicFrame = std::min(firstFrame + elapsedFrames, lastFrame);
        changed |= int(*kinematicFrame) != int(firstFrame);
    }
    changed |= previousHits != sensorHits();
    return changed;
}
