#include "timeline.hpp"
#include <bitgui/overlay_text.hpp>
#include "skin.hpp"

#include <SDL3/SDL.h>

void drawTimeline(const TimelineScale& scale, int width, int bar, int start,
                  bool playing, bitgui::Canvas& canvas,
                  const RenderRange& range, const std::map<int, std::string>& cuts,
                  const std::optional<KeyDrag>& drag, bool movie) {
    std::vector<bitgui::TimelineMarker> markers;
    if (movie) for (const auto& [frame, camera] : cuts) {
        const bool moving = drag && drag->kind == TimelineKeyKind::cameraCut && drag->frame == frame;
        markers.push_back({frame + (moving ? drag->offset : 0),
            moving ? (drag->valid ? bitgui::Color{1, .76f, .28f} : bitgui::Color{.98f, .33f, .31f})
                   : bitgui::Color{.76f, .65f, 1}});
    }
    bitgui::drawTimeline(scale, width, bar, start, playing, canvas, range.first, range.last,
                         markers, drag ? drag->snap : std::nullopt, movie);
}

void drawKeyTracks(const Scene& scene, bitgui::Canvas& canvas, const std::vector<int>& tracks,
                   const std::vector<std::string>& materialRows, const KeySelection& selection, const std::optional<KeyDrag>& drag,
                   const std::optional<MaterialKeySelection>& materialSelection, int width, int bar, const TimelineScale& scale, int scroll, int active, bool poseMode) {
    const TrackRows rows(bar, scroll, tracks.size() + materialRows.size());
    for (int i = 0; i < rows.count; ++i) {
        const auto row = static_cast<size_t>(rows.first + i);
        const bool materialRow = row >= tracks.size();
        const int node = materialRow ? -1 : tracks[row];
        const bool editing = !materialRow && poseMode && node == active;
        std::string label;
        if (!canvas.font().glyphs.empty()) {
            if (materialRow) {
                const auto& name = materialRows[row - tracks.size()];
                label = "Material: " + name;
                std::set<std::string_view> properties;
                for (const auto& key : scene.materials.at(name).keys)
                    for (const auto& property : key.second)
                        properties.insert(property.first);
                std::string_view separator = " | ";
                for (const auto property : properties) {
                    label += separator;
                    label += property;
                    separator = ", ";
                }
            } else {
                const auto& object = scene.objects[node];
                label = object.name + (editing ? " | POSE" : "");
                if (object.skinPlacement)
                    label += " | " + object.skin->clips[object.skinPlacement->clip].name +
                             (object.skinPlacement->loop ? " (loop)" : "");
            }
        }
        std::optional<std::pair<int,int>> span;
        if (!materialRow && scene.objects[node].skinPlacement) {
            const auto& placement = *scene.objects[node].skinPlacement;
            span.emplace(placement.firstFrame, placement.lastFrame);
        }
        bitgui::drawKeyRow(canvas, scale, i, bar, width, label, span, drag ? drag->snap : std::nullopt);
        auto diamond = [&](int frame, bool picked) {
            const bool moving = picked && drag &&
                drag->kind == (materialRow ? TimelineKeyKind::material : TimelineKeyKind::pose);
            const int position = frame + (moving ? drag->offset : 0);
            const auto color = moving && !drag->valid ? bitgui::Color{.98f, .33f, .31f} :
                picked ? bitgui::Color{1, .76f, .28f} : materialRow ? bitgui::Color{.76f, .65f, 1} :
                bitgui::Color{.75f, .82f, .89f};
            bitgui::drawKeyDiamond(canvas, scale, i, bar, position, color);
        };
        if (materialRow) {
            const auto& material = materialRows[row - tracks.size()];
            for (const auto& entry : scene.materials.at(material).keys)
                diamond(entry.first, materialSelection && materialSelection->material == material &&
                                     materialSelection->frame == entry.first);
        } else {
            for (const auto& key : scene.objects[node].animation)
                diamond(key.frame, selection.count({node, key.frame}) != 0);
        }
    }
}

bool updateTimelineKeyDrag(KeyDrag& drag, int x, const TimelineScale& scale, int bar,
                           const Scene& scene, const std::vector<int>& tracks,
                           const std::vector<std::string>& materialRows, int trackScroll,
                           const KeySelection& selectedKeys) {
    if (std::abs(x - drag.mouseX) < 3 && !drag.moved) return false;
    drag.moved = true;
    const int targetX = scale.x(drag.frame) + x - drag.mouseX;
    int minimum = -drag.frame, maximum = scale.last - drag.frame;
    if (drag.kind == TimelineKeyKind::pose) {
        for (const auto& [node, at] : selectedKeys) {
            minimum = std::max(minimum, -at);
            maximum = std::min(maximum, scale.last - at);
        }
    }
    drag.offset = std::clamp(scale.frameAt(targetX) - drag.frame, minimum, maximum);
    drag.snap.reset();
    int distance = playheadSnapPixels;
    auto considerSnap = [&](int candidate) {
        if (!scale.visible(candidate)) return;
        const int offset = candidate - drag.frame;
        const int pixels = std::abs(scale.x(candidate) - targetX);
        if (pixels >= distance || offset < minimum || offset > maximum) return;
        drag.offset = offset;
        drag.snap = candidate;
        distance = pixels;
    };
    const TrackRows rows(bar, trackScroll, tracks.size() + materialRows.size());
    for (int i = 0; i < rows.count; ++i) {
        const auto row = static_cast<size_t>(rows.first + i);
        if (row >= tracks.size()) {
            const auto& material = materialRows[row - tracks.size()];
            if (drag.kind == TimelineKeyKind::material && drag.material == material) continue;
            for (const auto& key : scene.materials.at(material).keys) considerSnap(key.first);
        } else {
            const int node = tracks[row];
            if (drag.kind == TimelineKeyKind::pose && node == drag.node) continue;
            for (const auto& key : scene.objects[node].animation)
                if (drag.kind != TimelineKeyKind::pose || !selectedKeys.count({node, key.frame}))
                    considerSnap(key.frame);
        }
    }
    if (drag.kind != TimelineKeyKind::cameraCut)
        for (const auto& cut : scene.cameraCuts) considerSnap(cut.first);
    const int destination = drag.frame + drag.offset;
    if (drag.kind == TimelineKeyKind::pose)
        drag.valid = canMovePoseKeys(scene, selectedKeys, drag.offset, scale.last);
    else if (drag.kind == TimelineKeyKind::material)
        drag.valid = !drag.offset || !scene.materials.at(drag.material).keys.count(destination);
    else
        drag.valid = !drag.offset || !scene.cameraCuts.count(destination);
    return true;
}

bool canMovePoseKeys(const Scene& scene, const KeySelection& selectedKeys, int offset, int last) {
    for (const auto& [node, at] : selectedKeys) {
        const int destination = at + offset;
        if (destination < 0 || destination > last) return false;
        const auto& keys = scene.objects[node].animation;
        if (!selectedKeys.count({node, destination}) &&
            std::any_of(keys.begin(), keys.end(),
                        [destination](const auto& key) { return key.frame == destination; })) return false;
    }
    return true;
}

std::string animationLabel(const Scene& scene, const TimelineStrip& strip) {
    if (strip.source == StripSource::placed)
        return (scene.sequence.takes.count(strip.name) ? "Take: " : "Clip: ") + strip.name;
    return (strip.source == StripSource::skin ? "Clip: " : "Track: ") + strip.name;
}

std::vector<int> activeAnimationRows(const Scene& scene, const std::vector<TimelineStrip>& strips,
                                     int selected, int frame) {
    if (selected < 0 || scene.previewClip || scene.previewBaseNode >= 0 || strips.empty()) return {};
    const auto& node = scene.objects.at(selected);
    Scene::PoseSources poses;
    scene.sequencePose(node,frame,&poses);
    // A strip can still hold the last sample, or control just one channel.
    // Ask the evaluators which sources won instead of testing strip ranges.
    std::map<std::string,int> properties;
    if (!node.material.empty()) {
        const auto& material = scene.materials.at(node.material);
        if (!material.placedDrivers.empty() || !material.placedValues.empty())
            material.sampleForSceneFrame(frame,{},&properties);
    }
    auto active = [&](const TimelineStrip& strip) {
        if (frame < strip.first) return false;
        if (strip.source == StripSource::skin) return strip.index == selected && frame <= strip.last;
        if (strip.source == StripSource::pose)
            return strip.index == selected && std::find(poses.begin(),poses.end(),nullptr) != poses.end();
        if (strip.source == StripSource::material) return strip.name == node.material && properties.empty();
        const auto& p = scene.sequence.placements.at(strip.index);
        if (std::find(poses.begin(),poses.end(),&p) != poses.end()) return true;
        if (properties.empty() || !p.node.empty()) return false;
        const MaterialKeys* keys = nullptr;
        if (auto clip = scene.sequence.materialClips.find(p.clip); clip != scene.sequence.materialClips.end()) {
            if (clip->second.material == node.material) keys = &clip->second.keys;
        } else {
            const auto& drivers = scene.sequence.takes.at(p.clip)->drivers;
            if (auto it = drivers.find(node.material); it != drivers.end())
                keys = it->second.values.empty() ? &scene.materials.at(node.material).keys : &it->second.values;
        }
        if (keys) for (const auto& [name,start] : properties) {
            if (start != p.start) continue;
            for (const auto& entry : *keys) if (entry.second.count(name)) return true;
        }
        return false;
    };
    std::vector<int> rows;
    for (int i=0; i<int(strips.size()); ++i)
        if (active(strips[i])) rows.push_back(i);
    return rows;
}

std::vector<TimelineStrip> timelineStrips(const Scene& scene) {
    std::vector<TimelineStrip> rows;
    for (size_t i=0;i<scene.sequence.placements.size();++i) {
        const auto& p=scene.sequence.placements[i];
        std::string target=p.node;
        if (!target.empty()) {
            const auto node=std::find_if(scene.objects.begin(),scene.objects.end(),
                [&](const Object& object){return object.matchesSidecarName(p.node);});
            if (node!=scene.objects.end()) target=node->name;
        }
        if (auto clip = scene.sequence.materialClips.find(p.clip); clip != scene.sequence.materialClips.end())
            target = clip->second.material;
        rows.push_back({StripSource::placed, static_cast<int>(i), p.clip, p.start,
                        p.start+scene.clipDuration(p), std::move(target)});
    }
    for (size_t i=0;i<scene.objects.size();++i) {
        const auto& o=scene.objects[i];
        if (!o.animation.empty())
            rows.push_back({StripSource::pose,static_cast<int>(i),o.name,o.animation.front().frame,o.animation.back().frame});
        if (o.skinPlacement) rows.push_back({StripSource::skin,static_cast<int>(i),o.name+" / "+
            o.skin->clips[o.skinPlacement->clip].name,o.skinPlacement->firstFrame,o.skinPlacement->lastFrame});
    }
    for (const auto& [name,m]:scene.materials)
        if (!m.keys.empty()) rows.push_back({StripSource::material,-1,name,m.keys.begin()->first,m.keys.rbegin()->first});
    return rows;
}
