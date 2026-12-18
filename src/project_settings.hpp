#pragma once

#include <SDL3/SDL_rect.h>
#include <SDL3/SDL_video.h>
#include <array>
#include <filesystem>
#include <string_view>
#include <tuple>
#include <iosfwd>
#include <optional>

struct EditorGrid {
    struct Preset {
        const char* name;
        const char* label;
        float halfWidth, halfDepth; // Zero denotes the unbounded plane.
    };
    static constexpr Preset presets[] = {
        {"origin","Origin (infinite)",0,0}, {"room","Room 6 x 4",3,2}, {"loft","Loft 16 x 10",8,5}
    };
    static constexpr float spacing = .25f;

    bool visible = true;
    int preset = 0;
    std::array<float,3> center{};
    bool vertices = false, origins = false, intersections = false;

    const Preset& layout() const { return presets[preset]; }
    void select(std::string_view name);
    bool snaps() const { return vertices || origins || (visible && intersections); }
    bool operator!=(const EditorGrid& other) const {
        return std::tie(visible,preset,center,vertices,origins,intersections) !=
               std::tie(other.visible,other.preset,other.center,other.vertices,other.origins,other.intersections);
    }
};

struct ProjectSettings {
    std::optional<double> physicsSpeed; // Unset inherits the interaction file.
    EditorGrid grid;
    int msaaSamples = 4;
    std::optional<SDL_Rect> bounds;
    std::filesystem::path postprocessShader, projectText; // Absolute in memory, relative on disk.

    void read(std::istream& in, const std::filesystem::path& directory);
    void write(std::ostream& out, const std::filesystem::path& directory) const;
    bool changedSince(const ProjectSettings& previous) const {
        return physicsSpeed != previous.physicsSpeed || hasWindowChange(previous.bounds) ||
               msaaSamples != previous.msaaSamples || grid != previous.grid ||
               postprocessShader != previous.postprocessShader || projectText != previous.projectText;
    }
    void captureWindow(SDL_Window* window);
    bool hasWindowChange(const std::optional<SDL_Rect>& previous) const;
    void restoreWindow(SDL_Window* window) const;
};
