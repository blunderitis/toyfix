#include "project_archive.hpp"
#include "project_settings.hpp"

#include <algorithm>
#include <iomanip>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

void EditorGrid::select(std::string_view name) {
    for (int i = 0; i < int(std::size(presets)); ++i)
        if (name == presets[i].name) { preset = i; return; }
    throw std::runtime_error("Expected grid preset origin, room or loft");
}

void ProjectSettings::read(std::istream& in, const fs::path& directory) {
    int version;
    if (!(in >> version) || version != 1) throw std::runtime_error("Unsupported project settings version");
    std::string line;
    while (std::getline(in,line)) {
        std::istringstream row(line);
        std::string key;
        if (!(row >> key)) continue;
        if (key == "vertex_snap") row >> grid.vertices;
        else if (key == "origin_snap") row >> grid.origins;
        else if (key == "grid_snap") row >> grid.intersections;
        else if (key == "grid") {
            std::string name;
            row >> name >> grid.visible >> grid.center[0] >> grid.center[1] >> grid.center[2];
            grid.select(name);
        }
        else if (key == "physics_speed") {
            double speed;
            if (!(row >> speed) || !(speed > 0 && speed <= 1)) throw std::runtime_error("Invalid physics_speed");
            physicsSpeed = speed;
        } else if (key == "msaa_samples") {
            if (!(row >> msaaSamples) || msaaSamples < 0) throw std::runtime_error("Invalid msaa_samples");
        } else if (key == "window") {
            auto& rect = bounds.emplace();
            row >> rect.x >> rect.y >> rect.w >> rect.h;
        } else if (key == "project_text" || key == "postprocess_shader") {
            std::string value;
            row >> std::quoted(value);
            auto relative = fs::u8path(value);
            if (value.empty() || relative.has_root_path()) throw std::runtime_error(key + " requires a relative path");
            (key == "project_text" ? projectText : postprocessShader) = projectAsset(directory, relative);
        } else throw std::runtime_error("Unknown project setting: " + key);
        if (!row || !(row >> std::ws).eof()) throw std::runtime_error("Invalid project setting: " + key);
    }
    if (in.bad()) throw std::runtime_error("Cannot read project settings");
}

void ProjectSettings::write(std::ostream& out, const fs::path& directory) const {
    out << "SETTINGS 1\nvertex_snap " << grid.vertices << "\nmsaa_samples " << msaaSamples << '\n';
    out << "grid " << grid.layout().name << ' ' << grid.visible;
    for (float value : grid.center) out << ' ' << value;
    out << "\norigin_snap " << grid.origins << "\ngrid_snap " << grid.intersections << '\n';
    if (physicsSpeed) out << "physics_speed " << *physicsSpeed << '\n';
    if (bounds) out << "window " << bounds->x << ' ' << bounds->y << ' ' << bounds->w << ' ' << bounds->h << '\n';
    auto asset = [&](const char* key,const fs::path& file) {
        if (file.empty()) return;
        auto relative = file.lexically_relative(directory);
        if (relative.empty()) throw std::runtime_error("Cannot make " + file.u8string() + " relative to project");
        out << key << ' ' << std::quoted(relative.generic_u8string()) << '\n';
    };
    asset("project_text",projectText);
    asset("postprocess_shader",postprocessShader);
}

void ProjectSettings::captureWindow(SDL_Window* window) {
    if (SDL_GetWindowFlags(window) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED |
                                      SDL_WINDOW_FULLSCREEN))
        return;
    SDL_Rect rect{};
    if (SDL_GetWindowPosition(window, &rect.x, &rect.y) &&
        SDL_GetWindowSize(window, &rect.w, &rect.h) && rect.w > 0 && rect.h > 0)
        bounds = rect;
}

bool ProjectSettings::hasWindowChange(const std::optional<SDL_Rect>& previous) const {
    if (!previous || !bounds) return previous.has_value() != bounds.has_value();
    return !SDL_RectsEqual(&*previous, &*bounds);
}

void ProjectSettings::restoreWindow(SDL_Window* window) const {
    int count = 0;
    std::unique_ptr<SDL_DisplayID, decltype(&SDL_free)> displays(SDL_GetDisplays(&count), SDL_free);
    if (bounds && bounds->w >= 320 && bounds->h >= 240 && displays) {
        const auto& rect = *bounds;
        for (int i = 0; i < count; ++i) {
            SDL_Rect usable{};
            if (SDL_GetDisplayUsableBounds(displays.get()[i], &usable) &&
                rect.x >= usable.x && rect.y >= usable.y &&
                static_cast<long long>(rect.x) + rect.w <= static_cast<long long>(usable.x) + usable.w &&
                static_cast<long long>(rect.y) + rect.h <= static_cast<long long>(usable.y) + usable.h) {
                SDL_SetWindowSize(window, rect.w, rect.h);
                SDL_SetWindowPosition(window, rect.x, rect.y);
                SDL_SyncWindow(window);
                return;
            }
        }
    }
    SDL_Rect usable{};
    if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable) && usable.w > 0 && usable.h > 0) {
        const int w = std::min(960, usable.w), h = std::min(600, usable.h);
        SDL_SetWindowSize(window, w, h);
        SDL_SetWindowPosition(window, usable.x + (usable.w - w) / 2,
                              usable.y + (usable.h - h) / 2);
        SDL_SyncWindow(window);
    }
}

