#pragma once

#include <bitgui/timeline.hpp>
#include "scene.hpp"

#include <algorithm>
#include <cmath>
#include <set>

using bitgui::TimelineScale;
using bitgui::TimelineView;
using bitgui::timelineHeight;
using bitgui::keyTrackHeight;
using bitgui::frameRulerOffset;
using bitgui::playheadSnapPixels;
using bitgui::keyTrackRowAt;
using bitgui::timelineStackHeight;
using bitgui::keyTrackBottom;
using bitgui::keyTrackCenter;
using bitgui::createTimelineMoveCursor;
using bitgui::timelineInset;
using bitgui::frameRulerHeight;

// BitGUI sizes the stack. Each draw, drag or click also checks the rows
// still available in the active ToyFix model after a selection change.
struct TrackRows {
    int first, count;

    TrackRows(int height, int scroll, size_t total) {
        first = std::clamp(scroll, 0, static_cast<int>(total));
        count = std::min(int(total) - first, capacity(height));
    }
    static int capacity(int height) {
        return height < timelineHeight ? 0 : (height - timelineHeight) / keyTrackHeight;
    }
    bool visible(int row) const { return row >= 0 && row < count; }
    std::optional<int> hit(int bar, int y) const {
        if (y >= bar) return {};
        const int row = keyTrackRowAt(bar, y);
        if (!visible(row)) return {};
        return first + row;
    }
};

using KeySelection = std::set<std::pair<int, int>>;

struct MaterialKeySelection {
    std::string material;
    int frame, row;
};

enum class TimelineKeyKind { pose, material, cameraCut };

struct KeyDrag {
    int node, frame, mouseX;
    TimelineKeyKind kind = TimelineKeyKind::pose;
    std::string material;
    int offset = 0;
    bool moved = false, valid = true;
    std::optional<int> snap;
};

inline int renderMarkerX(const TimelineScale& scale, const RenderRange& range, bool end) {
    return bitgui::renderMarkerX(scale, range.first, range.last, end);
}
void drawTimeline(const TimelineScale& scale, int width, int bar, int start,
                  bool playing, bitgui::Canvas& canvas,
                  const RenderRange& range, const std::map<int, std::string>& cuts,
                  const std::optional<KeyDrag>& drag, bool movie);
void drawKeyTracks(const Scene& scene, bitgui::Canvas& canvas, const std::vector<int>& tracks,
                   const std::vector<std::string>& materialRows, const KeySelection& selection, const std::optional<KeyDrag>& drag,
                   const std::optional<MaterialKeySelection>& materialSelection, int width, int bar, const TimelineScale& scale, int scroll, int active, bool poseMode);
bool canMovePoseKeys(const Scene& scene, const KeySelection& keys, int offset, int last);
bool updateTimelineKeyDrag(KeyDrag& drag, int x, const TimelineScale& scale, int bar,
                           const Scene& scene, const std::vector<int>& tracks,
                           const std::vector<std::string>& materialRows, int trackScroll,
                           const KeySelection& selectedKeys);

// Only the editor numbers local frames from one. Files and MCP use offsets.
inline constexpr int firstLocalFrame = 1;

enum class StripSource { pose, material, placed, skin };
struct TimelineStrip {
    StripSource source;
    int index;
    std::string name;
    int first, last;
    int displayFrame(int movieOffset) const { return firstLocalFrame + (movieOffset - first); }
    std::string target;
    std::string label() const { return target.empty() ? name : name+" / "+target; }
};
std::vector<TimelineStrip> timelineStrips(const Scene& scene);
std::vector<int> activeAnimationRows(const Scene& scene, const std::vector<TimelineStrip>& strips,
                                     int selected, int frame);
std::string animationLabel(const Scene& scene, const TimelineStrip& strip);
