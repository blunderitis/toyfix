#include "project_archive.hpp"
#include "project_input.hpp"
#include <algorithm>
#include "interactive_scene.hpp"

InteractiveSpec InteractiveSpec::load(const fs::path& path, std::map<size_t, fs::path>* lookLines) {
    InteractiveSpec result;
    if (!projectExists(path)) return result;
    ProjectInput in(path);
    std::string line, section, entry;
    bool version = false, looks = false;
    std::set<std::string> sections;
    size_t lineNumber = 0;
    auto fail = [&] {
        throw std::runtime_error(path.filename().u8string() + ":" +
                                 std::to_string(lineNumber) + ": invalid interaction mapping");
    };
    if (!in) fail();
    while (std::getline(in, line)) {
        ++lineNumber;
        const auto last = line.find_last_not_of(" \r");
        if (last == std::string::npos) continue;
        line.resize(last + 1);
        const auto indent = line.find_first_not_of(' ');
        if (line[indent] == '#') continue;
        const auto colon = line.find(':', indent);
        if (colon == std::string::npos || colon == indent ||
            (colon + 1 < line.size() && line[colon + 1] != ' ') ||
            line.find_first_of("\t\0", 0, 2) != std::string::npos) fail();
        const auto key = line.substr(indent, colon - indent);
        const auto start = line.find_first_not_of(' ', colon + 1);
        const auto value = start == std::string::npos ? std::string{} : line.substr(start);
        if (key.back() == ' ' || key.find_first_of("#[]{}&*!\"'") != std::string::npos ||
            (!value.empty() && (value.find_first_of("#[]{}!\"'") != std::string::npos ||
                value.front() == '*' || value.front() == '&'))) fail();
        if (indent == 0) {
            section.clear();
            entry.clear();
            if (!sections.insert(key).second) fail();
            if (key=="record_nodes") result.recordNodes.emplace();
            if (key == "version" && value == "1") version = true;
            else if (key == "physics_engine") {
                const auto engine = parsePhysicsEngine(value);
                if (!engine) fail();
                result.physicsEngine = *engine;
                result.explicitPhysicsEngine = true;
            } else if (key == "physics_speed") {
                std::istringstream input(value);
                input.imbue(std::locale::classic());
                if (!(input >> result.physicsSpeed) || !input.eof() ||
                    !(result.physicsSpeed > 0 && result.physicsSpeed <= 1)) fail();
            }
            else if ((key == "channels" || key == "on_click" || key == "on_release" || key == "physics" ||
                      key == "material_drivers" || key == "on_start" || key == "on_contact" ||
                      key == "on_settle" || key == "record_nodes" || key == "inputs" || key == "state" || key == "rules" || key == "look_at") && value.empty()) section = key;
            else fail();
        } else if (indent == 2 && section == "look_at") {
            if (value.empty() || !result.lookAt.emplace(key, value).second) fail();
        } else if (indent == 2 && section == "record_nodes" && value == "true") {
            if (!result.recordNodes->insert(key).second) fail();
        } else if (indent == 2 && (section == "inputs" || section == "state") && !value.empty()) {
            auto& values = section == "inputs" ? result.inputs : result.state;
            if (!values.emplace(key, value).second) fail();
        } else if (indent == 2 && value.empty()) {
            entry = key;
            looks = false;
            if (section == "rules") {
                for (const auto& [name, rule] : result.rules) if (name == entry) fail();
                result.rules.emplace_back(entry, Rule{});
            } else if (section == "channels") {
                if (!result.channels.try_emplace(entry).second) fail();
            } else if (section == "physics") {
                if (!result.physics.try_emplace(entry).second) fail();
            } else if (section == "material_drivers") {
                if (!result.materialDrivers.try_emplace(entry).second) fail();
            } else if (section == "on_start") {
                if (!result.starts.try_emplace(entry).second) fail();
            } else if (section == "on_contact") {
                if (!result.contacts.try_emplace(entry).second) fail();
            } else if (section == "on_settle") {
                if (!result.settles.try_emplace(entry).second) fail();
            } else if (section == "on_click" || section == "on_release") {
                auto& bindings = section == "on_click" ? result.clicks : result.releases;
                if (!bindings.try_emplace(entry).second) fail();
            } else fail();
        } else if (indent == 4 && !entry.empty()) {
            const bool wasLooks = looks;
            looks = false;
            if (section == "rules") {
                auto& rule = result.rules.back().second;
                auto* field = key == "when" ? &rule.when : key == "if" ? &rule.condition :
                              key == "do" ? &rule.actions : nullptr;
                if (!field || !field->empty() || value.empty()) fail();
                *field = value;
            } else if (section == "channels") {
                auto& channel = result.channels.at(entry);
                if (key == "target" && channel.target.empty() && !value.empty()) channel.target = value;
                else if (key == "initial" && channel.initial.empty() && !value.empty()) channel.initial = value;
                else if (key == "looks" && value.empty() && !wasLooks && channel.looks.empty()) looks = true;
                else fail();
            } else if (section == "on_start" || section == "on_contact") {
                auto& target = (section == "on_start" ? result.starts : result.contacts).at(entry);
                if (!target.empty() || value.empty() ||
                    key != (section == "on_start" ? "play" : "target")) fail();
                target = value;
            } else if (section == "on_settle") {
                auto& settle = result.settles.at(entry);
                if (key == "aim_at" && settle.aimAt.empty() && !value.empty()) {
                    settle.aimAt = value;
                    continue;
                }
                if ((key == "duration_ms" && !settle.durationMs) || (key == "wait_ms" && !settle.waitMs)) {
                    std::istringstream input(value);
                    int ms;
                    if (!(input >> ms) || ms < (key == "wait_ms" ? 0 : 1) || ms > 60000 ||
                        !(input >> std::ws).eof()) fail();
                    if (key == "duration_ms") settle.durationMs = ms;
                    else settle.waitMs = ms;
                    continue;
                }
                if (key == "play" && settle.play.empty() && !value.empty()) settle.play = value;
                else if (key == "blend_in_ms" && !settle.blendMs) {
                    std::istringstream input(value);
                    if (!(input >> settle.blendMs) || settle.blendMs < 1 || settle.blendMs > 60000 ||
                        !(input >> std::ws).eof()) fail();
                } else fail();
            } else if (section == "material_drivers") {
                auto& driver = result.materialDrivers.at(entry);
                if (key == "clip" && driver.clip.empty() && !value.empty()) {
                    driver.clip = value;
                    continue;
                }
                if (key == "hinge" && driver.hinge.empty() && !value.empty()) {
                    driver.hinge = value;
                    continue;
                }
                std::istringstream input(value);
                input.imbue(std::locale::classic());
                if (key == "angles" && !driver.angles) {
                    std::array<float, 2> angles;
                    if (!(input >> angles[0] >> angles[1]) ||
                        !std::isfinite(angles[0]) || !std::isfinite(angles[1]) ||
                        std::abs(angles[0]) > 180 || std::abs(angles[1]) > 180 ||
                        std::abs(angles[0] - angles[1]) < .001f) fail();
                    driver.angles = angles;
                } else if (key == "frames" && !driver.frames) {
                    std::array<int, 2> frames;
                    if (!(input >> frames[0] >> frames[1]) || frames[0] >= frames[1]) fail();
                    driver.frames = frames;
                } else fail();
                if (!(input >> std::ws).eof()) fail();
            } else if (section == "physics") {
                auto& collider = result.physics.at(entry);
                using Shape = PhysicsCollider::Shape;
                std::istringstream input(value);
                input.imbue(std::locale::classic());
                auto number = [&](float low, float high) {
                    float v;
                    if (!(input >> v) || !std::isfinite(v) || v < low || v > high) fail();
                    return v;
                };
                auto vector = [&](float low, float high) -> PhysicsCollider::Vector {
                    return {number(low, high), number(low, high), number(low, high)};
                };
                if (key == "body" && collider.body.empty() && (value == "static" || value == "dynamic" || value == "kinematic" || value == "switchable")) {
                    collider.body = value;
                    continue;
                }
                if (!collider.size[0] && key == "plane" && value == "true") {
                    collider.shape = Shape::plane;
                    collider.size[0] = 1;
                    continue;
                }
                if (!collider.size[0] && key == "box") collider.size = vector(.001f, 1000);
                else if (!collider.size[0] && (key == "sphere" || key == "capsule" || key == "cylinder")) {
                    collider.shape = key == "sphere" ? Shape::sphere : key == "capsule" ? Shape::capsule : Shape::cylinder;
                    collider.size[0] = number(.001f, 1000);
                    if (key != "sphere") collider.size[1] = number(.001f, 1000);
                } else if (key == "extra_box" && !collider.extraBox) {
                    const auto size = vector(.001f, 1000);
                    collider.extraBox = PhysicsCollider::Box{size, vector(-1000, 1000)};
                } else if (key == "friction" && !collider.friction) collider.friction = number(0, 1);
                else if (key == "restitution" && !collider.restitution) collider.restitution = number(0, 1);
                else if (key == "density" && !collider.density) collider.density = number(.001f, 1000);
                else if (key == "linear_factor" && !collider.linearFactor) collider.linearFactor = vector(0, 1);
                else if (key == "angular_factor" && !collider.angularFactor) collider.angularFactor = vector(0, 1);
                else if (key == "reset_bounds" && !collider.resetBounds) collider.resetBounds = vector(.001f, 1000);
                else if (key == "angular_velocity" && !collider.angularVelocity) collider.angularVelocity = vector(-100, 100);
                else if (key == "velocity" && !collider.velocity) collider.velocity = vector(-100, 100);
                else if ((key == "push" || key == "push_local") && !collider.push) {
                    collider.push = vector(-100, 100);
                    collider.localPush = key == "push_local";
                }
                else if (key == "spin" && !collider.spin) collider.spin = vector(-100, 100);
                else if (!collider.joint && (key == "hinge" || key == "ball" || key == "slider" || key == "fixed")) {
                    using Kind = PhysicsCollider::Joint::Kind;
                    const auto kind = key == "hinge" ? Kind::hinge : key == "ball" ? Kind::ball :
                        key == "slider" ? Kind::slider : Kind::fixed;
                    collider.joint = PhysicsCollider::Joint{kind, vector(-1000, 1000)};
                    if (kind == Kind::slider) {
                        auto& limits = collider.joint->limits;
                        limits[0] = number(-1000, 0);
                        limits[1] = number(0, 1000);
                    }
                } else if (key == "ccd_radius" && !collider.ccdRadius) collider.ccdRadius = number(.001f, 1000);
                else if (key == "layers" && !collider.layers) {
                    unsigned bits;
                    if (!(input >> bits) || bits == 0 || bits > 32767) fail();
                    collider.layers = bits;
                } else if (key == "sensor" && !collider.sensorOverride && value == "true") {
                    collider.sensorOverride = true;
                    continue;
                } else fail();
                if (!(input >> std::ws).eof()) fail();
            } else {
                auto& click = (section == "on_click" ? result.clicks : result.releases).at(entry);
                if (key == "cycle" && click.cycle.empty() && !value.empty()) click.cycle = value;
                else if (key == "step" && !click.step && (value == "1" || value == "-1"))
                    click.step = value == "1" ? 1 : -1;
                else if (key == "play" && click.play.empty() && !value.empty()) click.play = value;
                else if (key == "target" && click.target.empty() && !value.empty()) click.target = value;
                else fail();
            }
        } else if (indent == 6 && looks && !value.empty()) {
            auto& list = result.channels.at(entry).looks;
            for (const auto& look : list) if (look.first == key) fail();
            const auto shader = fs::u8path(value);
            // Explicit project paths can point to shader files written by older versions.
            if (!shader.has_filename()) fail();
            if (lookLines) lookLines->emplace(lineNumber, shader);
            list.emplace_back(key, projectAsset(path.parent_path(), shader));
        } else fail();
    }
    if (!version || in.bad()) fail();
    for (const auto& [name, entry] : result.physics)
        if (entry.body.empty() || !entry.size[0]) fail();
    return result;
}

std::map<std::string,std::set<std::string>> InteractiveSpec::playTargets() const {
    std::map<std::string,std::set<std::string>> targets;
    for (const auto* bindings : {&clicks, &releases})
        for (const auto& [source, action] : *bindings)
            if (!action.play.empty()) targets[action.play].insert(action.target.empty() ? source : action.target);
    for (const auto& [node, clip] : starts) targets[clip].insert(node);
    for (const auto& [node, action] : settles)
        if (!action.play.empty()) targets[action.play].insert(node);
    for (const auto& rule : rules) {
        std::istringstream actions(rule.second.actions);
        for (std::string action; std::getline(actions, action, ';');) {
            std::istringstream words(action);
            std::string op, clip, node;
            if (words >> op >> clip >> node && op == "play") targets[clip].insert(node);
        }
    }
    return targets;
}

const PhysicsCollider *InteractiveSpec::colliderFor(const Object &node) const {
    auto it = physics.find(node.bindingName());
    if (it == physics.end())
        it = physics.find(node.name);
    return it == physics.end() ? nullptr : &it->second;
}

std::set<size_t> InteractiveSpec::addBodies(InteractivePhysics &simulation, const Scene &scene,
                                            int frame) const {
    if (physics.size() > maxColliders)
        throw std::runtime_error("At most 128 interactive colliders are supported");
    std::map<size_t, const PhysicsCollider *> bodies;
    std::vector<std::pair<size_t, const PhysicsCollider *>> ordered;
    for (const auto &binding : physics) {
        const auto &name = binding.first;
        const auto &collider = binding.second;
        auto it = std::find_if(scene.objects.begin(), scene.objects.end(), [&](const Object &o) {
            return o.matchesSidecarName(name) && (collider.body == "static" || !o.batches.empty());
        });
        if (it == scene.objects.end())
            throw std::runtime_error("Interaction node not found: " + name);
        const auto node = size_t(it - scene.objects.begin());
        ordered.emplace_back(node, &collider);
        if (!bodies.emplace(node, &collider).second)
            throw std::runtime_error("Multiple colliders target " + name);
    }
    std::set<size_t> ancestors;
    // Preserve the established name order when inserting bodies into the solver.
    for (const auto &[node, collider] : ordered) {
        for (int p = scene.objects[node].parent; p >= 0; p = scene.objects[p].parent) {
            auto parent = bodies.find(p);
            if (parent != bodies.end() && parent->second->body != "static")
                throw std::runtime_error("A physics collider cannot be parented to a moving body");
            ancestors.insert(p);
        }
        ancestors.insert(node);
        simulation.add(scene, node, frame, collider->body == "dynamic", *collider);
    }
    return ancestors;
}

std::vector<std::pair<size_t,size_t>> InteractiveSpec::orderedLookAt(const Scene& scene) const {
    // Scene tracking and legacy interactive bindings share one dependency graph.
    std::map<size_t,size_t> legacy;
    auto find = [&](const std::string& name) {
        auto it = std::find_if(scene.objects.begin(), scene.objects.end(),
                               [&](const Object& o) { return o.matchesSidecarName(name); });
        if (it == scene.objects.end()) throw std::runtime_error("Unknown look_at node: " + name);
        return size_t(it - scene.objects.begin());
    };
    for (const auto& [owner,target] : lookAt) {
        const auto node = find(owner);
        if (scene.objects[node].tracking.lookAt < 0 && !legacy.emplace(node, find(target)).second)
            throw std::runtime_error("Duplicate look_at on " + owner);
    }
    // Check both edit orders: a later body assignment can invalidate a tap clip too.
    std::set<int> tapTargets;
    for (const auto& source : scene.objects) {
        if (!source.tap) continue;
        const int target = source.tap->target;
        if (legacy.count(target)) throw std::runtime_error("A clip and look_at cannot drive the same node");
        tapTargets.insert(target);
    }
    for (size_t i = 0; i < scene.objects.size(); ++i) {
        if (!colliderFor(scene.objects[i])) continue;
        for (int p = int(i); p >= 0; p = scene.objects[p].parent) {
            if (scene.objects[p].tracking.active() || legacy.count(p))
                throw std::runtime_error("Tracking would move the collider " + scene.objects[i].name);
            if (tapTargets.count(p))
                throw std::runtime_error("A tap clip cannot move a collider or its parent");
        }
    }
    std::vector<std::pair<size_t,size_t>> ordered;
    for (int node : scene.poseOrder(legacy))
        if (auto it = legacy.find(node); it != legacy.end()) ordered.push_back(*it);
    return ordered;
}

void InteractiveSpec::applySceneEdits(const Scene &scene) {
    if (scene.settings.physicsSpeed) physicsSpeed = *scene.settings.physicsSpeed;
    bool firstBodies = physics.empty();
    for (const auto &node : scene.objects) {
        // Merge only into the live copy. A hand-written look cycle can share the press.
        if (node.tap) {
            auto& click = clicks[clicks.count(node.name) ? node.name : node.bindingName()];
            if (!click.play.empty())
                throw std::runtime_error("The interaction file already plays a clip on " + node.name);
            click.play = node.tap->clip;
            click.target = scene.objects.at(node.tap->target).bindingName();
        }
        if (!node.physics)
            continue;
        auto at = physics.find(node.bindingName());
        if (at == physics.end())
            at = physics.find(node.name);
        if (node.physics->body == "none") {
            if (at != physics.end())
                physics.erase(at);
        } else {
            if (at == physics.end())
                at = physics.try_emplace(node.bindingName()).first;
            // A body saved before starting motion was editable inherits the project declaration.
            auto settings = *node.physics;
            if (!settings.sensorOverride) settings.sensorOverride = at->second.sensorOverride;
            settings.inheritExtraBox(at->second);
            settings.inheritDynamicMotion(at->second);
            static_cast<BodySettings &>(at->second) = std::move(settings);
        }
    }
    if (firstBodies && !physics.empty() && !explicitPhysicsEngine)
        physicsEngine = PhysicsEngine::bullet3;
}
