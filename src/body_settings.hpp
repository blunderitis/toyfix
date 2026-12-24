#pragma once
#include <array>
#include <iosfwd>
#include <optional>
#include <string>

struct BodySettings {
    using Vector = std::array<float, 3>;
    enum class Shape { box, sphere, capsule, cylinder, plane };
    std::string body;
    Shape shape = Shape::box;
    Vector size{};
    struct Box {
        Vector size, offset;
        bool operator==(const Box& other) const { return size == other.size && offset == other.offset; }
    };
    std::optional<Box> extraBox;
    // An explicit removal must survive reloading a sidecar that still supplies a box.
    bool removedExtraBox = false;
    void inheritExtraBox(const BodySettings& source) {
        if (extraBox || removedExtraBox || body == "none") return;
        extraBox = source.extraBox;
        removedExtraBox = source.removedExtraBox;
    }
    // Starting motion uses world units/s and radians/s. Push is a separate click action.
    std::optional<Vector> velocity, angularVelocity, push;
    static constexpr Vector freeAxes{1, 1, 1};
    std::optional<Vector> linearFactor, angularFactor;
    void clearDynamicMotion() {
        velocity.reset();
        angularVelocity.reset();
        linearFactor.reset();
        angularFactor.reset();
    }
    void inheritDynamicMotion(const BodySettings& source) {
        if (body != "dynamic") return;
        if (!velocity) velocity = source.velocity;
        if (!angularVelocity) angularVelocity = source.angularVelocity;
        if (!linearFactor) linearFactor = source.linearFactor;
        if (!angularFactor) angularFactor = source.angularFactor;
    }
    std::optional<float> friction, restitution, density;
    float effectiveFriction() const { return friction.value_or(.65f); }
    float effectiveRestitution() const { return restitution.value_or(.12f); }
    float effectiveDensity() const { return density.value_or(1.f); }
    std::optional<bool> sensorOverride; // Unset inherits the interaction file, including for older scenes.
    bool isSensor() const { return sensorOverride.value_or(false); }
    bool supportsSensor() const { return body != "none" && body != "switchable" && shape != Shape::plane; }
    bool localPush = false;
    bool supportsPush() const { return body == "dynamic" || body == "switchable"; }
    bool startsKinematic() const { return body == "kinematic" || body == "switchable"; }
    bool operator==(const BodySettings& other) const;
    void validate() const;
    void write(std::ostream &out) const;
    static BodySettings read(std::istream &in);
};
