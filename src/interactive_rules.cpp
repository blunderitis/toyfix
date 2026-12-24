#include "interactive_rules.hpp"
#include "app_control.hpp"

#include <SDL3/SDL.h>
#include <algorithm>
#include <cctype>
#include <limits>

namespace {
struct Words {
    explicit Words(const std::string& value) : input(value) { input.imbue(std::locale::classic()); }
    std::istringstream input;

    template<class T = std::string> T read() {
        T value{};
        if (!(input >> value)) throw std::runtime_error("Missing or invalid argument");
        return value;
    }

    float real(float low, float high) {
        const auto v = read<float>();
        if (!std::isfinite(v) || v < low || v > high) throw std::runtime_error("Number outside supported range");
        return v;
    }

    void finish() {
        if (!(input >> std::ws).eof()) throw std::runtime_error("Unexpected extra argument");
    }
};
}

unsigned interactiveInputKey(const std::string& name) {
    const auto code = SDL_GetKeyFromName(name.c_str());
    if (code == SDLK_UNKNOWN || code == SDLK_ESCAPE || code == SDLK_P ||
        (code >= SDLK_F1 && code <= SDLK_F12))
        throw std::runtime_error("Invalid or reserved Interactive key: " + name);
    return code;
}

InteractiveRules::InteractiveRules(const InteractiveSpec& spec, InteractivePhysics& physics,
                                   const Scene& scene, int frame, const FindNode& findNode, const BindClip& bindClip) {
    std::map<std::string, unsigned> namedInputs;
    for (const auto& [name, key] : spec.inputs) {
        const auto code = interactiveInputKey(key);
        if (!inputs.try_emplace(code).second)
            throw std::runtime_error("Invalid, reserved or duplicate Interactive input key: " + key);
        namedInputs.emplace(name, code);
    }
    for (const auto& [name, initial] : spec.state) {
        if (name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos)
            throw std::runtime_error("Invalid Interactive state name: " + name);
        Words words(initial);
        values.emplace(name, words.read<int>());
        words.finish();
    }
    BodyLookup body = [&](const std::string& name, std::string_view kind) {
        auto it = spec.physics.find(name);
        if (it == spec.physics.end() || (kind == "sensor" && !it->second.isSensor()) ||
            (kind != "sensor" && !kind.empty() && it->second.body != kind))
            throw std::runtime_error("Wrong collider type or unknown collider: " + name);
        return findNode(name, false);
    };

    for (const auto& [name, data] : spec.rules) {
        try {
            Rule rule;
            rule.name = name;
            compileEvent(rule, data.when, namedInputs, body, physics);
            compileCondition(rule, data.condition);
            compileActions(rule, data.actions, body, physics, scene, frame, bindClip);
            rules.push_back(std::move(rule));
        } catch (const std::exception& error) {
            throw std::runtime_error("Interactive rule " + name + " - " + error.what());
        }
    }
    evaluate();
    starting = false;
}

int& InteractiveRules::variable(const std::string& name) {
    auto it = values.find(name);
    if (it == values.end()) throw std::runtime_error("Unknown state variable: " + name);
    return it->second;
}

void InteractiveRules::compileEvent(Rule& rule, const std::string& source, const std::map<std::string, unsigned>& namedInputs, const BodyLookup& body, InteractivePhysics& physics) {
    Words event(source);
    const auto type = event.read();
    if (type == "start") rule.matches = [this] { return starting; };
    else if (type == "step") rule.matches = [this] { return !starting; };
    else if (type == "pressed" || type == "held") {
        const auto action = event.read();
        auto it = namedInputs.find(action);
        if (it == namedInputs.end()) throw std::runtime_error("Unknown input: " + action);
        auto* input = &inputs.at(it->second);
        rule.matches = [input, pressed = type == "pressed"] { return pressed ? input->pressed : input->held; };
    } else if (type == "entered") {
        const auto actor = body(event.read(), {});
        const auto sensor = body(event.read(), "sensor");
        rule.matches = [&physics, actor, sensor] { return physics.enteredSensor(actor, sensor); };
    } else if (type == "outside") {
        const auto actor = body(event.read(), "dynamic");
        rule.matches = [&physics, actor] { return physics.leftBounds(actor); };
    } else if (type == "timer") {
        const auto timer = event.read();
        rule.matches = [this, timer] { return expired.count(timer) != 0; };
    } else throw std::runtime_error("Unknown event: " + type);
    event.finish();
}

void InteractiveRules::compileCondition(Rule& rule, const std::string& source) {
    if (!source.empty()) {
        Words test(source);
        const auto* value = &variable(test.read());
        const auto comparison = test.read();
        const auto limit = test.read<int>();
        test.finish();
        if (comparison == "==") rule.condition = [value, limit] { return *value == limit; };
        else if (comparison == ">=") rule.condition = [value, limit] { return *value >= limit; };
        else throw std::runtime_error("Expected == or >=");
    }
}

void InteractiveRules::compileActions(Rule& rule, const std::string& source, const BodyLookup& body, InteractivePhysics& physics, const Scene& scene, int frame, const BindClip& bindClip) {
    std::istringstream actions(source);
    for (std::string text; std::getline(actions, text, ';');) {
        Words action(text);
        const auto op = action.read();
        if (op == "set" || op == "add") {
            auto* value = &variable(action.read());
            const auto amount = action.read<int>();
            if (op == "set") rule.actions.emplace_back([value, amount] { *value = amount; });
            else rule.actions.emplace_back([value, amount] {
                *value = static_cast<int>(std::clamp<long long>(static_cast<long long>(*value) + amount,
                    std::numeric_limits<int>::min(), std::numeric_limits<int>::max()));
            });
        } else if (op == "play") {
            const auto clip = action.read();
            const auto target = action.read();
            rule.actions.push_back(bindClip(clip, target));
        } else if (op == "after") {
            const auto timer = action.read();
            const auto milliseconds = action.real(1, 60000);
            rule.actions.emplace_back([this, timer, milliseconds] { timers.after(timer, milliseconds); });
        } else if (op == "hud") {
            std::string message;
            std::getline(action.input >> std::ws, message);
            std::vector<std::pair<std::string, const int*>> parts;
            size_t start = 0;
            for (auto dollar = message.find('$'); dollar != std::string::npos; dollar = message.find('$', start)) {
                auto end = dollar + 1;
                while (end < message.size() &&
                       (std::isalnum(static_cast<unsigned char>(message[end])) || message[end] == '_')) ++end;
                parts.emplace_back(message.substr(start, dollar - start),
                                   &variable(message.substr(dollar + 1, end - dollar - 1)));
                start = end;
            }
            parts.emplace_back(message.substr(start), nullptr);
            rule.actions.emplace_back([this, parts = std::move(parts)] { hudParts = parts; });
        } else if (op == "reset" || op == "velocity") {
            const auto actor = body(action.read(), "dynamic");
            if (op == "reset") rule.actions.emplace_back([&physics, actor] { physics.resetRuleBody(actor); });
            else {
                const PhysicsCollider::Vector v{action.real(-100, 100), action.real(-100, 100), action.real(-100, 100)};
                rule.actions.emplace_back([&physics, actor, v] { physics.setRuleVelocity(actor, v); });
            }
        } else if (op == "move" || op == "follow") {
            const auto actor = body(action.read(), "kinematic");
            const auto target = op == "follow" ? body(action.read(), {}) : actor;
            const auto axisName = action.read();
            const auto axis = std::string_view("xyz").find(axisName);
            if (axisName.size() != 1 || axis == std::string_view::npos)
                throw std::runtime_error("Expected axis x, y or z");
            const auto speed = action.real(op == "follow" ? 0 : -100, 100);
            const auto low = action.real(-10000, 10000);
            const auto high = action.real(low, 10000);
            physics.bindRuleMotion(scene, actor, frame);
            if (op == "move") rule.actions.emplace_back([this, &physics, actor, axis, speed, low, high] {
                physics.shiftRuleBody(actor, static_cast<int>(axis), speed * seconds, low, high);
            });
            else rule.actions.emplace_back([this, &physics, actor, target, axis, speed, low, high] {
                physics.followRuleBody(actor, target, static_cast<int>(axis), speed * seconds, low, high);
            });
        } else throw std::runtime_error("Unknown action: " + op);
        action.finish();
    }
    if (rule.actions.empty()) throw std::runtime_error("Rule must have a do action");
}

bool InteractiveRules::evaluate() {
    for (const auto& rule : rules)
        if (rule.matches() && (!rule.condition || rule.condition())) {
            lastRule = rule.name;
            for (const auto& action : rule.actions) action();
        }

    std::string text;
    for (const auto& [part, value] : hudParts) {
        text += part;
        if (value) text += std::to_string(*value);
    }
    if (text == display) return false;
    display = std::move(text);
    return true;
}

bool InteractiveRules::key(unsigned keycode, bool down, bool repeat) {
    auto it = inputs.find(keycode);
    if (it == inputs.end()) return false;
    auto& input = it->second;
    if (!repeat) {
        input.pressed |= down && !input.held;
        input.held = down;
    }
    return true;
}

void InteractiveRules::clearInput() {
    for (auto& [key, input] : inputs) input = {};
}

bool InteractiveRules::step(float elapsed) {
    // Rules can observe earlier writes in this tick. Restore values in place
    // because compiled conditions and HUD fields hold pointers into the map.
    std::vector<std::pair<int*, int>> previous;
    previous.reserve(values.size());
    for (auto& [name, value] : values) previous.emplace_back(&value, value);
    auto previousTimers = timers;
    auto previousHud = hudParts;
    auto previousRule = lastRule;
    seconds = elapsed;
    bool changed;
    try {
        expired = timers.advance(elapsed);
        changed = evaluate();
    } catch (...) {
        for (auto [target, value] : previous) *target = value;
        timers = std::move(previousTimers);
        hudParts = std::move(previousHud);
        lastRule = std::move(previousRule);
        clearInput();
        throw;
    }
    for (auto& [key, input] : inputs) input.pressed = false;
    return changed;
}

std::string InteractiveRules::inspect() const {
    std::ostringstream out;
    out << "{\"last_rule\":" << (lastRule.empty() ? "null" : jsonString(lastRule));
    auto fields = [&](const auto& entries, double scale) {
        bool comma = false;
        for (const auto& [name, value] : entries) {
            if (comma) out << ',';
            comma = true;
            out << jsonString(name) << ':' << std::llround(value * scale);
        }
    };
    out << ",\"state\":{";
    fields(values, 1);
    out << "},\"timers_ms\":{";
    fields(timers.pending(), 1);
    return out.str() + "}}";
}
