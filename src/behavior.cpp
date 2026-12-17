#include "project_script.hpp"
#include <iterator>
#include <bitgui/numeric_hud_menu.hpp>

namespace {
ScriptWords words(const std::string& text) {
    std::istringstream input(text);
    return {std::istream_iterator<std::string>(input), std::istream_iterator<std::string>()};
}

std::string join(const ScriptWords& parts) {
    std::string text;
    for (const auto& part : parts) {
        if (!text.empty()) text += " ";
        text += part;
    }
    return text;
}
}

std::string InteractiveSpec::describeMaterialDriver(const Scene& scene, const std::string& material) const {
    auto entry = materialDrivers.find(material);
    if (entry == materialDrivers.end()) return {};
    std::string text = "Interactive material | " + material + "\n";
    try {
        const auto binding = resolveMaterialDriver(scene, material);
        const auto& clip = entry->second.clip;
        text += "Hinge: " + scene.objects.at(binding.hinge).name + "\n";
        text += clip.empty() ? "Movie frames\n" : "Material clip: " + clip + "\n";
        // Clip frames are local and zero-based. Legacy drivers use absolute movie frames.
        for (size_t i = 0; i < binding.angles.size(); ++i) {
            const int frame = binding.frames[i] + (clip.empty() ? scene.start : 0);
            text += "  " + bitgui::formatHudNumber(binding.angles[i]) + " deg -> " +
                    (clip.empty() ? "movie frame " : "clip frame ") + std::to_string(frame) + "\n";
        }
    } catch (const std::runtime_error& error) {
        text += error.what();
    }
    return text;
}

std::string describeBehavior(const Scene& scene, int node, const InteractiveSpec& spec,
                             const ProjectScript* script, bool showPhysics) {
    const auto& name = scene.objects.at(node).name;
    auto resolve = [&](const std::string& key) {
        if (!key.empty())
            for (const auto& object : scene.objects)
                if (object.matchesSidecarName(key)) return object.name;
        return key;
    };
    std::string incoming, outgoing;
    auto link = [&](bool source, const std::string& trigger, const std::string& target,
                    const std::string& action) {
        if (!source && target != name) return;
        auto& section = source ? outgoing : incoming;
        section += "  " + trigger + " -> " + action + "\n";
    };

    auto track = [&](const Object& owner, int target, const std::string& mode) {
        if (target < 0) return;
        const auto& driver = scene.objects.at(target).name;
        link(driver == name, driver, owner.name, mode + " on " + owner.name);
    };
    for (const auto& object : scene.objects) {
        track(object, object.tracking.lookAt, "Look At");
        track(object, object.tracking.follow, "Follow Position");
        if (!showPhysics || !object.release) continue;
        const auto& cue = *object.release;
        const auto source = resolve(cue.contact);
        link(source == name, source.empty() ? "Frame " + std::to_string(scene.start + cue.frame)
                                            : "Contact with " + source,
             object.name, "Release " + object.name);
    }
    for (auto [owner, target] : spec.orderedLookAt(scene))
        track(scene.objects[owner], int(target), "Interactive Look At");

    auto cycle = [&](bool source, const std::string& trigger, const std::string& channel, std::string step) {
        auto it = spec.channels.find(channel);
        if (it == spec.channels.end()) return;
        auto target = resolve(it->second.target);
        link(source, trigger, target, "Cycle " + channel + " (" + step + ") on " + target);
    };
    auto clicks = [&](const auto& bindings, const std::string& event) {
        for (const auto& [key, binding] : bindings) {
            auto source = resolve(key);
            auto target = binding.target.empty() ? source : resolve(binding.target);
            if (!binding.play.empty())
                link(source == name, event + source, target, "Play " + binding.play + " on " + target);
            if (!binding.cycle.empty())
                cycle(source == name, event + source, binding.cycle, std::to_string(binding.step));
        }
    };
    clicks(spec.clicks, "Tap ");
    clicks(spec.releases, "Release ");
    if (showPhysics) {
        for (const auto& [material, driver] : spec.materialDrivers) {
            const auto hinge = resolve(driver.hinge);
            if (hinge != name) continue;
            const auto response = driver.clip.empty() ? "movie frames" : driver.clip;
            for (const auto& object : scene.objects)
                if (object.material == material && !object.batches.empty())
                    link(true, hinge + " angle", object.name,
                         "Drive " + material + " " + response + " on " + object.name);
        }
        for (const auto& [key, clip] : spec.starts)
            link(false, "Start", resolve(key), "Loop " + clip + " on " + resolve(key));
        for (const auto& [key, target] : spec.contacts)
            link(resolve(key) == name, "Contact with " + resolve(key), resolve(target), "Hand off " + resolve(target));
        for (const auto& [key, settle] : spec.settles) {
            auto target = resolve(key);
            auto aim = resolve(settle.aimAt);
            link(target == name || aim == name, target + " settles", target,
                 aim.empty() ? "Play " + settle.play : "Aim at " + aim);
        }
    }

    // Only node arguments establish links. A clip, timer or input can share a node's name.
    auto rule = [&](ScriptWords event, const ScriptForms* commands, const InteractiveSpec::Rule* legacy,
                    const std::string& label) {
        if (event.empty()) return;
        const auto& kind = event.front();
        if (!showPhysics && (kind == "entered" || kind == "outside")) return;
        bool source = false;
        if (kind == "entered" || kind == "outside" || kind == "finished" ||
            (!legacy && (kind == "pressed" || kind == "released"))) {
            const size_t count = kind == "entered" ? 2 : 1;
            for (size_t i = 1; i <= count && i < event.size(); ++i) {
                event[i] = resolve(event[i]);
                if (event[i] == name) source = true;
            }
        }
        auto trigger = label;
        if (kind == "entered" && event.size() == 3)
            trigger += event[1] + " enters " + event[2];
        else if (kind == "finished" && event.size() == 3)
            trigger += event[1] + " finishes " + event[2];
        else trigger += join(event);
        if (legacy && !legacy->condition.empty()) trigger += " if " + legacy->condition;
        if (!commands) {
            link(source, trigger, "", "Scheme handler");
            return;
        }
        for (auto action : *commands) {
            if (action.size() < 2) continue;
            const auto& op = action.front();
            if (op == "cycle-channel" && action.size() == 3) {
                cycle(source, trigger, action[1], action[2]);
                continue;
            }
            bool body = op == "velocity" || op == "reset" || op == "move" || op == "follow";
            if (body && !showPhysics) continue;
            std::string target;
            bool driver = source;
            if (body || op == "play-clip" || (op == "play" && action.size() >= 3)) {
                auto& key = action[op == "play" ? 2 : 1];
                target = key = resolve(key);
                if (op == "follow" && action.size() >= 3) {
                    action[2] = resolve(action[2]);
                    driver |= action[2] == name;
                }
            }
            std::string description;
            if ((op == "play" || op == "play-clip") && action.size() == 3)
                description = "Play " + action[op == "play" ? 1 : 2] + " on " + target;
            else if (op == "velocity" && action.size() == 5) {
                std::ostringstream text;
                text.imbue(std::locale::classic());
                text << "Set " << target << " velocity";
                for (size_t i = 2; i < action.size(); ++i) {
                    std::istringstream input(action[i]);
                    input.imbue(std::locale::classic());
                    double value;
                    if (input >> value && input.eof()) text << " " << value;
                    else text << " " << action[i];
                }
                description = text.str();
            } else if (op == "after" && action.size() == 3)
                description = "Start timer " + action[1] + " (" + action[2] + " ms)";
            else description = join(action);
            link(driver, trigger, target, description);
        }
    };
    if (script) script->visitRules([&](const ScriptWords& event, const ScriptForms* commands) {
        rule(event, commands, nullptr, "");
    });
    for (const auto& [id, data] : spec.rules) {
        std::istringstream input(data.actions);
        ScriptForms actions;
        for (std::string text; std::getline(input, text, ';');) actions.push_back(words(text));
        rule(words(data.when), &actions, &data, id + ": ");
    }
    if (showPhysics) incoming += spec.describeMaterialDriver(scene, scene.objects[node].material);
    std::string result = "Behavior | " + name + "\n";
    if (!incoming.empty()) result += "\nIncoming\n" + incoming;
    if (!outgoing.empty()) result += "\nOutgoing\n" + outgoing;
    if (incoming.empty() && outgoing.empty()) result += "\nNo declared links to show.\n";
    if (scene.language == ProjectLanguage::scheme)
        result += "\nScheme actions are determined at runtime.\n";
    return result;
}
