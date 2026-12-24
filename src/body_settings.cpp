#include "body_settings.hpp"
#include <tuple>
#include <istream>
#include <ostream>
#include <stdexcept>

bool BodySettings::operator==(const BodySettings& o) const {
    return std::tie(body,shape,size,extraBox,removedExtraBox,sensorOverride,linearFactor,angularFactor,velocity,angularVelocity,push,friction,restitution,density,localPush) ==
           std::tie(o.body,o.shape,o.size,o.extraBox,o.removedExtraBox,o.sensorOverride,o.linearFactor,o.angularFactor,o.velocity,o.angularVelocity,o.push,o.friction,o.restitution,o.density,o.localPush);
}

void BodySettings::validate() const {
    auto range = [](float v, float low, float high) {
        if (!(v >= low && v <= high))
            throw std::runtime_error("Physics value outside its supported range");
    };
    if (body != "none" && body != "static" && body != "kinematic" && body != "dynamic" &&
        body != "switchable")
        throw std::runtime_error("Unknown physics body type");
    if (shape < Shape::box || shape > Shape::plane)
        throw std::runtime_error("Unknown collision shape");
    int dimensions = shape == Shape::box ? 3 : shape == Shape::sphere ? 1 : shape == Shape::plane ? 0 : 2;
    for (int i = 0; i < dimensions; ++i)
        range(size[i], .001f, 1000);
    if (extraBox) {
        if (body == "none" || shape == Shape::plane || removedExtraBox)
            throw std::runtime_error("Extra boxes require a finite collider");
        for (float v : extraBox->size) range(v, .001f, 1000);
        for (float v : extraBox->offset) range(v, -1000, 1000);
    }
    for (const auto* motion : {&push, &velocity, &angularVelocity})
        if (*motion)
            for (float v : **motion) range(v, -100, 100);
    if (push && !supportsPush())
        throw std::runtime_error("Push needs a dynamic or switchable body");
    if (body != "dynamic" && (velocity || angularVelocity))
        throw std::runtime_error("Starting motion requires a dynamic body");
    if (body != "dynamic" && (linearFactor || angularFactor))
        throw std::runtime_error("Axis locks require a dynamic body");
    for (const auto* factors : {&linearFactor, &angularFactor})
        if (*factors) for (float v : **factors) range(v, 0, 1);
    if (isSensor() && !supportsSensor()) throw std::runtime_error("Sensors require a finite, non-switchable body");
    if (friction)
        range(*friction, 0, 1);
    if (restitution)
        range(*restitution, 0, 1);
    if (density)
        range(*density, .001f, 1000);
}

void BodySettings::write(std::ostream &out) const {
    out << body << ' ' << int(shape);
    for (float v : size)
        out << ' ' << v;
    out << ' ' << bool(push);
    if (push)
        for (float v : *push)
            out << ' ' << v;
    out << ' ' << localPush;
    for (auto v : {friction, restitution, density}) {
        out << ' ' << bool(v);
        if (v)
            out << ' ' << *v;
    }
    if (extraBox || removedExtraBox) {
        out << " @box " << bool(extraBox);
        if (extraBox) {
            for (float v : extraBox->size) out << ' ' << v;
            for (float v : extraBox->offset) out << ' ' << v;
        }
    }
    if (sensorOverride) out << " @sensor " << *sensorOverride;
    auto writeFactor = [&](const char* tag, const std::optional<Vector>& factor) {
        if (!factor) return;
        out << tag;
        for (float v : *factor) out << ' ' << v;
    };
    writeFactor(" @linear", linearFactor);
    writeFactor(" @angular", angularFactor);
    if (velocity || angularVelocity) {
        out << " @motion";
        for (const auto* vector : {&velocity, &angularVelocity}) {
            out << ' ' << vector->has_value();
            if (*vector) for (float v : **vector) out << ' ' << v;
        }
    }
}

BodySettings BodySettings::read(std::istream &in) {
    BodySettings b;
    int shape;
    bool has;
    if (!(in >> b.body >> shape))
        throw std::runtime_error("Incomplete physics body");
    b.shape = Shape(shape);
    for (auto &v : b.size)
        in >> v;
    if (in >> has && has)
        for (auto &v : b.push.emplace())
            in >> v;
    in >> b.localPush;
    for (auto *property : {&b.friction, &b.restitution, &b.density})
        if (in >> has && has)
            in >> property->emplace();
    if (!in)
        throw std::runtime_error("Incomplete physics values");
    // Older records end here. Only consume the optional tagged fields, never the next row.
    bool readMotion = false;
    while (in >> std::ws && !in.eof() && in.peek() == '@') {
        std::string tag;
        in >> tag;
        if (tag == "@box" && !b.extraBox && !b.removedExtraBox) {
            if (!(in >> has)) throw std::runtime_error("Invalid extra box");
            if (has) {
                auto& box = b.extraBox.emplace();
                for (float& v : box.size) in >> v;
                for (float& v : box.offset) in >> v;
                if (!in) throw std::runtime_error("Incomplete extra box");
            } else b.removedExtraBox = true;
            continue;
        }
        if (tag == "@sensor" && !b.sensorOverride) {
            if (!(in >> b.sensorOverride.emplace())) throw std::runtime_error("Invalid sensor value");
            continue;
        }
        if (tag == "@linear" || tag == "@angular") {
            auto& factor = tag == "@linear" ? b.linearFactor : b.angularFactor;
            if (factor) throw std::runtime_error("Repeated axis factor");
            for (float& v : factor.emplace())
                if (!(in >> v)) throw std::runtime_error("Incomplete axis factor");
            continue;
        }
        if (tag != "@motion" || readMotion) throw std::runtime_error("Invalid body setting: " + tag);
        readMotion = true;
        for (auto* vector : {&b.velocity, &b.angularVelocity}) {
            if (!(in >> has)) throw std::runtime_error("Incomplete starting motion");
            if (has) for (float& v : vector->emplace())
                if (!(in >> v)) throw std::runtime_error("Incomplete starting motion vector");
        }
    }
    b.validate();
    return b;
}
