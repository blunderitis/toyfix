#pragma once

#include "spline.hpp"
#include "project_input.hpp"
#include "body_editor.hpp"
#include "auto_ragdoll.hpp"
#include <bitgui/viewport_bar.hpp>
#include <bitgui/transform_gizmo.hpp>
#include "viewport_gesture.hpp"
#include "app_control.hpp"
#include "live_edit.hpp"
#if defined(__linux__) && !defined(__ANDROID__)
#include "linux_scene_picker.hpp"
#endif
#include "command_line.hpp"
#ifdef _WIN32
#include "windows_crash_report.hpp"
#include "windows_scene_dialog.hpp"
#endif
#include "clip_library.hpp"
#include <bitgui/color_picker.hpp>
#include <bitgui/text_pad.hpp>
#include <bitgui/display_space.hpp>
#include <bitgui/hud_control.hpp>
#include "record_set.hpp"
#include "interactive_scene.hpp"
#include "fbx_import.hpp"
#include <bitgui/tooltips.hpp>
#include "scene_files.hpp"
#include "project_archive.hpp"
#include "project_recovery.hpp"
#include "scene_history.hpp"
#include <bitgui/workspace_navigator.hpp>
#include "node_names.hpp"
#include <bitgui/numeric_hud_menu.hpp>
#include "renderer.hpp"
#include "resize_frame.hpp"
#include "viewport_camera.hpp"
#include "viewport_edit.hpp"
#include "video_export.hpp"

#include <SDL3/SDL.h>
#include <GLES3/gl3.h>

#include <bitgui/overlay_text.hpp>
#include <bitgui/text_panel.hpp>
#include "preview_state.hpp"
#include "primitive.hpp"
#include "timeline.hpp"
#include "skin.hpp"
#include "mesh_edit.hpp"
#include "interactive_runtime.hpp"
#include "shader_inspector.hpp"

#include <algorithm>
#ifdef TOYFIX_WITH_SCHEME
#include "scheme_preview.hpp"
#include "project_script.hpp"
#include <bitgui/console.hpp>
#include <bitgui/text_edit.hpp>
#endif
#include <chrono>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstddef>
#include <exception>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <initializer_list>
#include <string_view>
#include <iterator>
#include <utility>
#include <locale>
#include <limits>
#include <sstream>
#include <set>
#include <stdexcept>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#ifdef __ANDROID__
#include "android_pairing.hpp"
static constexpr int touchSampleComplete = 7;
#endif

namespace toyfix {
constexpr SDL_MessageBoxColorScheme dialogColors{{
    {19, 21, 25},    // background
    {235, 239, 244}, // text
    {107, 129, 143}, // button border
    {43, 49, 58},    // button background
    {51, 101, 117}   // selected button
}};

constexpr int scenePickerFallback = 6, shaderPickerFallback = 7, imagePickerFallback = 8;
constexpr int sceneDialog = 1, fbxDialog = 18;
constexpr int shaderDialog = 2, postprocessDialog = 13, postprocessFallback = 14;
constexpr int imageDialog = 5;
constexpr int notesDialog = 15, notesPickerFallback = 16;
constexpr int videoDialog = 3, collectDialog = 17;

constexpr int saveAsDialog = 4;

constexpr bitgui::Color hudAccent{selectionOutlineCyan[0], selectionOutlineCyan[1], selectionOutlineCyan[2]};

class OverlayFonts {
    fs::path directory;
    fs::path current;

public:
    std::shared_ptr<bitgui::Canvas> active, system;

    std::string currentName() const { return current.filename().u8string(); }
    bool hasFont() const { return !active->font().glyphs.empty(); }

    OverlayFonts() {
        if (const char* base = SDL_GetBasePath())
            directory = fs::u8path(base) / "fonts";
        try {
            const auto preferred = directory / "helvR12.bdf";
            system = std::make_shared<bitgui::Canvas>(bitgui::BdfFont::load(preferred));
            active = system;
            current = preferred;
        } catch (const std::exception&) {
            cycle();
            if (!active)
                active = std::make_shared<bitgui::Canvas>(bitgui::BdfFont{});
        }
    }

    std::string cycle() {
        if (directory.empty())
            return "No BDF fonts found";
        std::error_code error;
        std::vector<fs::path> choices;
        for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error))
            if (it->path().extension() == ".bdf")
                choices.push_back(it->path());
        std::sort(choices.begin(), choices.end());
        const auto next = std::upper_bound(choices.begin(), choices.end(), current);
        std::rotate(choices.begin(), next, choices.end());
        for (const auto& path : choices) {
            try {
                if (system && path == directory / "helvR12.bdf") {
                    active = system;
                } else {
                    auto font = bitgui::BdfFont::load(path);
                    if (system) {
                        // ToyFix's navigator and save icons live in the system font.
                        for (const auto& [code, glyph] : system->font().glyphs)
                            if (code == 0x1f4be || (code >= 0xe000 && code <= 0xe006))
                                font.glyphs.insert_or_assign(code, glyph);
                    }
                    active = std::make_shared<bitgui::Canvas>(std::move(font));
                }
                current = path;
                return "Font: " + path.filename().u8string();
            } catch (const std::exception& e) {
                SDL_Log("Cannot load %s: %s", path.u8string().c_str(), e.what());
            }
        }
        return "No usable BDF fonts found";
    }
};

struct DocumentRequest {
    fs::path path;
    bool untitled = false;
    bool chooseTemplate = false;
};

// Keep the current editor alive until the scene, GPU resources and script
// all load. ProjectScript holds a reference to this renderer's scene.
struct EditorProject {
    ProjectFiles files;
    Renderer renderer;
    std::unique_ptr<ProjectScript> script;
    std::string warning;

    explicit EditorProject(const DocumentRequest& request, bool strict = true)
        : files(request.path), renderer(Scene::load(files.scenePath())) {
        const auto language = renderer.scene.language;
        if (!request.untitled || files.packed())
            loadAssignments(renderer, assignmentsPath(files.scenePath(), language), strict);
        const auto& postprocess = renderer.scene.settings.postprocessShader;
        if (!postprocess.empty()) {
            try {
                renderer.setPostprocess(postprocess);
            } catch (const std::exception& e) {
                if (strict)
                    throw;
                warning = e.what();
            }
        }
        if (language != ProjectLanguage::legacy)
            script = std::make_unique<ProjectScript>(renderer.scene, files.scenePath());
    }
};

void showErrorBox(SDL_Window* window, const char* title, const char* message);
void postDialogResult(int code, char* ownedPath = nullptr);
void SDLCALL saveDialogResult(void* userdata, const char* const* files, int);
void SDLCALL dialogResult(void* userdata, const char* const* files, int);
void chooseNotesFile(SDL_Window* window, const fs::path& directory);
std::string readNotes(const fs::path& file);
enum class OpenFile { scene, sceneOrFbx, materialShader, postprocess };
void chooseFile(SDL_Window* window, OpenFile kind);
void must(bool condition);
Viewport fit(const Scene& scene, int width, int height, int bar);
bitgui::TreeModel navigatorModel(const Scene& scene);
Object rectangleMesh(const Camera& camera, const std::string& argument);
Object importMesh(const std::string& argument, const fs::path& destination);
void removeSceneNode(Scene& scene, int index);
void drawSnapMarker(bitgui::Canvas& canvas, const ProjectedPoint& point);
int editorSelection(const Scene& scene);
Viewport framebufferView(const bitgui::DisplaySpace& s, Viewport v);
char keyDigit(SDL_Keycode key);
bool newSceneShortcut(const SDL_KeyboardEvent& key);
DocumentRequest newDocument(std::string_view name = "empty");
} // namespace toyfix
