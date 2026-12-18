#include "spline.hpp"
#include "project_input.hpp"
#include "body_editor.hpp"
#include "auto_ragdoll.hpp"
#include <bitgui/viewport_bar.hpp>
#include <bitgui/transform_gizmo.hpp>
#include "viewport_gesture.hpp"
#include "app_control.hpp"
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
#include <SDL3/SDL_main.h>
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

extern "C" JNIEXPORT void JNICALL
Java_dev_mandala_toyfix_ToyFixActivity_finishTouchSample(JNIEnv*, jclass) {
    SDL_Event event{};
    event.type = SDL_EVENT_USER;
    event.user.code = touchSampleComplete;
    SDL_PushEvent(&event);
}
#endif

namespace {
constexpr SDL_MessageBoxColorScheme dialogColors{{
    {19, 21, 25},     // background
    {235, 239, 244},  // text
    {107, 129, 143},  // button border
    {43, 49, 58},     // button background
    {51, 101, 117}    // selected button
}};

void showErrorBox(SDL_Window* window, const char* title, const char* message) {
    const SDL_MessageBoxButtonData ok{
        SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "OK"};
    const SDL_MessageBoxData box{SDL_MESSAGEBOX_ERROR, window, title, message, 1, &ok, &dialogColors};
    SDL_ShowMessageBox(&box, nullptr);
}

constexpr int scenePickerFallback = 6, shaderPickerFallback = 7, imagePickerFallback = 8;
constexpr int sceneDialog = 1, fbxDialog = 18;
constexpr int shaderDialog = 2, postprocessDialog = 13, postprocessFallback = 14;
constexpr int imageDialog = 5;
constexpr int notesDialog = 15, notesPickerFallback = 16;
constexpr int videoDialog = 3, collectDialog = 17;

constexpr int saveAsDialog = 4;

void postDialogResult(int code, char* ownedPath = nullptr) {
    SDL_Event event{};
    event.type = SDL_EVENT_USER;
    event.user.code = code;
    event.user.data1 = ownedPath;
    if (!SDL_PushEvent(&event)) SDL_free(ownedPath);
}

void SDLCALL saveDialogResult(void* userdata, const char* const* files, int) {
    postDialogResult(*static_cast<const int*>(userdata), files && files[0] ? SDL_strdup(files[0]) : nullptr);
}

void SDLCALL dialogResult(void* userdata, const char* const* files, int) {
    const int code = *static_cast<const int*>(userdata);
    if (!files) {
        SDL_Log("File dialog failed: %s", SDL_GetError());
#if defined(__linux__) && !defined(__ANDROID__)
        if (code == sceneDialog) postDialogResult(scenePickerFallback);
        else if (code == shaderDialog) postDialogResult(shaderPickerFallback);
        else if (code == postprocessDialog) postDialogResult(postprocessFallback);
        else if (code == imageDialog) postDialogResult(imagePickerFallback);
        else if (code == notesDialog) postDialogResult(notesPickerFallback);
#endif
        return;
    }
    if (files[0]) {
        if (auto* path = SDL_strdup(files[0])) postDialogResult(code, path);
    }
}

void chooseNotesFile(SDL_Window* window, const fs::path& directory) {
#ifdef __ANDROID__
    pickAndroidDocument(AndroidPicker::notes);
#else
    static int code = notesDialog;
    static const SDL_DialogFileFilter filter[] = {{"UTF-8 text", "txt;md"}};
    SDL_ShowOpenFileDialog(dialogResult, &code, window, filter, 1, directory.u8string().c_str(), false);
#endif
}

std::string readNotes(const fs::path& file) {
    auto text = readTextFile(file);
    if (text.empty() || text == "\xef\xbb\xbf") throw std::runtime_error("Project notes are empty");
    const char* cursor = text.data();
    size_t remaining = text.size();
    while (remaining) {
        const auto start = cursor;
        const auto ch = SDL_StepUTF8(&cursor, &remaining);
        // SDL consumes a single byte on error. A literal U+FFFD is valid UTF-8.
        if (!ch || (ch == SDL_INVALID_UNICODE_CODEPOINT && cursor == start + 1))
            throw std::runtime_error("Choose a UTF-8 text file for project notes");
    }
    return text;
}

enum class OpenFile { scene, sceneOrFbx, materialShader, postprocess };
void chooseFile(SDL_Window* window, OpenFile kind) {
    const bool postprocess = kind == OpenFile::postprocess;
    const bool shader = postprocess || kind == OpenFile::materialShader;
    const bool allowImport = kind == OpenFile::sceneOrFbx;
    static const SDL_DialogFileFilter scenes[] = {
        {"ToyFix scenes and FBX", "toyfix;fbx"}, {"ToyFix scenes", "toyfix"}, {"FBX scenes", "fbx"}
    };
    static const SDL_DialogFileFilter shaders[] = {{"ToyFX fragment shaders", "shader"}};
    // SDL's callback may run on a different thread.
    static int sceneCode = sceneDialog, shaderCode = shaderDialog, effectCode = postprocessDialog;
#ifdef __ANDROID__
    pickAndroidDocument(postprocess ? AndroidPicker::postprocess : shader ? AndroidPicker::shader : allowImport ? AndroidPicker::sceneOrFbx : AndroidPicker::scene);
    return;
#endif
#ifdef _WIN32
    if (!shader) {
        openWindowsSceneDialog(window, allowImport, dialogResult, &sceneCode);
        return;
    }
#endif
    SDL_ShowOpenFileDialog(dialogResult, postprocess ? &effectCode : shader ? &shaderCode : &sceneCode, window,
                           shader ? shaders : scenes + (allowImport ? 0 : 1),
                           !shader && allowImport ? 3 : 1, shader ? nullptr : SDL_GetBasePath(), false);
}



void must(bool condition) {
    if (!condition) throw std::runtime_error(SDL_GetError());
}

class Window {
public:
    SDL_Window* handle = nullptr;
    SDL_GLContext context = nullptr;

    void open(int width = 960, int height = 600, bool exportVideo = false, bool startHidden = false) {
        SDL_SetHint(SDL_HINT_OPENGL_ES_DRIVER, "1");
        // We handle the window close request ourselves. A second quit event
        // would immediately reopen the unsaved-changes dialog after Cancel.
        SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");
        must(SDL_Init(SDL_INIT_VIDEO));
        must(SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES));
        must(SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3));
        must(SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0));
        must(SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8));
        must(SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8));
        must(SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8));
        must(SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8));
        must(SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24));
        if (!exportVideo) must(SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8));
        SDL_WindowFlags flags = SDL_WINDOW_OPENGL;
        if (!exportVideo) flags |= SDL_WINDOW_RESIZABLE;
        if (exportVideo || startHidden) flags |= SDL_WINDOW_HIDDEN;
        handle = SDL_CreateWindow("Toyfix|Untitled", width, height, flags);
        must(handle != nullptr);
        context = SDL_GL_CreateContext(handle);
        must(context != nullptr);
        SDL_GL_SetSwapInterval(exportVideo ? 0 : 1);
    }
    ~Window() {
        if (context) SDL_GL_DestroyContext(context);
        if (handle) SDL_DestroyWindow(handle);
        SDL_Quit();
    }
};

Viewport fit(const Scene& scene, int width, int height, int bar) {
    const int area = std::max(1, height - bar);
    const double scale = std::min(static_cast<double>(width) / scene.width,
                                  static_cast<double>(area) / scene.height);
    const int w = std::max(1, static_cast<int>(scene.width * scale));
    const int h = std::max(1, static_cast<int>(scene.height * scale));
    return {(width - w) / 2, bar + (area - h) / 2, w, h};
}


namespace {
// Private-use glyphs in helvR12.bdf.
char32_t navigatorIcon(const Object& node) {
    if (node.isCamera()) return U'\uE001';
    if (node.light) {
        switch (node.light->kind) {
        case LightKind::point:       return U'\uE002';
        case LightKind::directional: return U'\uE003';
        case LightKind::spot:        return U'\uE004';
        case LightKind::area:        return U'\uE005';
        }
    }
    return node.batches.empty() ? U'\uE000' : U'\uE006';
}
}

bitgui::TreeModel navigatorModel(const Scene& scene) {
    return {scene.objects.size(), [&scene](size_t index) {
        const auto& node = scene.objects[index];
        return bitgui::TreeItem{node.name, node.parent, navigatorIcon(node)};
    }};
}

constexpr bitgui::Color hudAccent{selectionOutlineCyan[0], selectionOutlineCyan[1], selectionOutlineCyan[2]};

class OverlayFonts {
    fs::path directory;
    fs::path current;

public:
    std::shared_ptr<bitgui::Canvas> active, system;

    std::string currentName() const { return current.filename().u8string(); }
    bool hasFont() const { return !active->font().glyphs.empty(); }

    OverlayFonts() {
        if (const char* base = SDL_GetBasePath()) directory = fs::u8path(base) / "fonts";
        try {
            const auto preferred = directory / "helvR12.bdf";
            system = std::make_shared<bitgui::Canvas>(bitgui::BdfFont::load(preferred));
            active = system;
            current = preferred;
        } catch (const std::exception&) {
            cycle();
            if (!active) active = std::make_shared<bitgui::Canvas>(bitgui::BdfFont{});
        }
    }

    std::string cycle() {
        if (directory.empty()) return "No BDF fonts found";
        std::error_code error;
        std::vector<fs::path> choices;
        for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error))
            if (it->path().extension() == ".bdf") choices.push_back(it->path());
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

Object rectangleMesh(const Camera& camera, const std::string& argument) {
    std::istringstream input(argument);
    Object object;
    std::array<float, 3> center;
    float width, height;
    if (!(input >> std::quoted(object.name) >> width >> height >> center[0] >> center[1] >> center[2]) ||
        object.name.empty() || !(width > 0) || !(height > 0) ||
        !std::isfinite(width) || !std::isfinite(height) ||
        !std::all_of(center.begin(), center.end(), [](float value) { return std::isfinite(value); }))
        throw std::runtime_error("Invalid rectangle dimensions or position");

    Batch batch{};
    batch.color = {0.8f, 0.8f, 0.8f};
    const auto& view = camera.view;
    constexpr std::array<std::array<float, 2>, 4> uv{{
        {0, 0}, {1, 0}, {1, 1}, {0, 1}
    }};
    batch.faceSizes.push_back(4);
    for (const auto& corner : uv) {
        Vertex vertex{};
        for (int axis = 0; axis < 3; ++axis) {
            vertex.position[axis] = center[axis] + (corner[0] - 0.5f) * width * view[axis * 4]
                                  + (corner[1] - 0.5f) * height * view[axis * 4 + 1];
            vertex.normal[axis] = view[axis * 4 + 2];
        }
        vertex.uv[0] = corner[0];
        vertex.uv[1] = corner[1];
        vertex.point = static_cast<unsigned>(batch.vertices.size());
        batch.vertices.push_back(vertex);
    }
    object.batches.push_back(std::move(batch));
    return object;
}

Object importMesh(const std::string& argument, const fs::path& destination) {
    std::istringstream input(argument);
    std::string source, name, rename;
    if (!(input >> std::quoted(source) >> std::quoted(name) >> std::quoted(rename)))
        throw std::runtime_error("Expected a source scene, mesh name, and optional new name");
    const ProjectFiles files(fs::absolute(fs::u8path(source)));
    auto scene = Scene::load(files.scenePath());
    const auto match = std::find_if(scene.objects.begin(), scene.objects.end(),
        [&](const Object& mesh) { return mesh.name == name; });
    if (match == scene.objects.end()) throw std::runtime_error("Source mesh was not found: " + name);
    const auto index = static_cast<size_t>(match - scene.objects.begin());
    if (match->tracking.active() || match->parent >= 0 || !match->poses.empty() || !match->animation.empty()) {
        auto poses = scene.worldPoses(0);
        match->poses = {poses[index]};
        match->animation.clear();
        match->parent = -1;
    }
    match->tracking = {};
    match->sidecarName.clear();
    match->skinPlacement.reset();
    // Imported mesh geometry retains its baked batch colors and textures.
    if (files.packed()) {
        // Imported batches outlive the source archive's working folder.
        const auto root = destination.parent_path() / "mesh-assets" / newWindowId();
        std::map<fs::path,fs::path> copies;
        for (auto& batch : match->batches) {
            if (batch.texturePath.empty()) continue;
            auto [entry,added] = copies.try_emplace(batch.texturePath);
            if (added) {
                fs::create_directories(root);
                entry->second = root / fs::u8path(std::to_string(copies.size()) + "-" + batch.texturePath.filename().u8string());
                copyProjectFile(batch.texturePath,entry->second);
            }
            batch.texturePath = entry->second;
        }
    }
    match->material.clear();
    match->light.reset();
    match->cameraProjections.clear();
    match->name = rename.empty() ? importedNodeName(match->name) : std::move(rename);
    return std::move(*match);
}

void removeSceneNode(Scene& scene, int index) {
    auto& objects = scene.objects;
    if (std::any_of(scene.cameraCuts.begin(), scene.cameraCuts.end(),
                    [&](const auto& cut) { return cut.second == objects[index].name; }))
        throw std::runtime_error("Remove the camera's timeline cuts before deleting it");
    if (!objects[index].animation.empty())
        throw std::runtime_error("Remove the node's keyframes from the animation YAML before removing the node");
    const auto& removedNode=objects.at(index);
    for (const auto& p:scene.sequence.placements) {
        if ((!p.node.empty() && removedNode.matchesSidecarName(p.node)) ||
            (scene.sequence.takes.count(p.clip) && scene.sequence.takes.at(p.clip)->tracks.count(
                removedNode.bindingName())))
            throw std::runtime_error("Remove the node's clip placements before deleting it");
    }
    std::vector<std::pair<int, std::vector<Matrix>>> children;
    for (size_t i = 0; i < objects.size(); ++i) {
        const auto& node = objects[i];
        if (node.parent != index) continue;
        const auto& removed = objects[index];
        const auto count = std::max<size_t>(1, std::max(removed.poses.size(), node.poses.size()));
        std::vector<Matrix> rebased;
        rebased.reserve(count);
        for (size_t frame = 0; frame < count; ++frame) {
            const auto& base = node.poses.empty() ? identityMatrix :
                               node.poses[node.poses.size() == 1 ? 0 : frame];
            rebased.push_back(compose(removed.localPose(static_cast<int>(frame)), base));
        }
        children.emplace_back(static_cast<int>(i), std::move(rebased));
    }
    Object removed = std::move(objects[index]);
    objects.erase(objects.begin() + index);
    for (auto& node : objects) {
        if (node.tap) {
            if (node.tap->target == index) node.tap.reset();
            else if (node.tap->target > index) --node.tap->target;
        }
        if (node.release && !node.release->contact.empty() && removed.matchesSidecarName(node.release->contact))
            node.release.reset();
        if (node.parent == index) node.parent = removed.parent;
        if (node.parent > index) --node.parent;
        for (int* target : {&node.tracking.lookAt, &node.tracking.follow}) {
            if (*target == index) *target = -1;
            else if (*target > index) --*target;
        }
    }
    for (auto& [oldIndex, poses] : children) objects[oldIndex - (oldIndex > index)].poses.swap(poses);

}

void drawSnapMarker(bitgui::Canvas& canvas, const ProjectedPoint& point) {
    const int x = static_cast<int>(point.x), y = static_cast<int>(point.y);
    for (const auto& rect : {std::array<int, 4>{x - 6, y - 6, 13, 1},
                             {x - 6, y + 6, 13, 1}, {x - 6, y - 5, 1, 11},
                             {x + 6, y - 5, 1, 11}}) {
        canvas.rect(rect[0], rect[1], rect[2], rect[3], {.85f, 1, .30f});
    }
}

int editorSelection(const Scene& scene) {
    if (scene.editor.selection.empty()) return -1;
    const auto found = std::find_if(scene.objects.begin(), scene.objects.end(),
        [&](const Object& object) { return object.name == scene.editor.selection; });
    return found == scene.objects.end() ? -1 : static_cast<int>(found - scene.objects.begin());
}

Viewport framebufferView(const bitgui::DisplaySpace& s, Viewport v) {
    const int x=s.framebufferX(v.x), y=s.framebufferY(v.y);
    return {x,y,s.framebufferX(v.x+v.width)-x,s.framebufferY(v.y+v.height)-y};
}

struct DocumentRequest {
    fs::path path;
    bool untitled = false;
    bool chooseTemplate = false;
};

char keyDigit(SDL_Keycode key) {
    if (key >= SDLK_0 && key <= SDLK_9) return static_cast<char>(key);
    if (key == SDLK_KP_0) return '0';
    if (key >= SDLK_KP_1 && key <= SDLK_KP_9) return static_cast<char>('1' + key - SDLK_KP_1);
    return '\0';
}

bool newSceneShortcut(const SDL_KeyboardEvent& key) {
    const bool ctrl = (key.mod & SDL_KMOD_CTRL) != 0;
    const bool cmd = (key.mod & SDL_KMOD_GUI) != 0;
    return key.key == SDLK_N && ctrl != cmd && !(key.mod & (SDL_KMOD_SHIFT | SDL_KMOD_ALT));
}

DocumentRequest newDocument(std::string_view name = "empty") {
    const auto file = std::string(name) + ".toyfix";
    return {fs::u8path(SDL_GetBasePath()) / "templates" / file, true};
}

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
        if (!request.untitled || files.packed()) loadAssignments(renderer, assignmentsPath(files.scenePath(),language),strict);
        const auto& postprocess = renderer.scene.settings.postprocessShader;
        if (!postprocess.empty()) {
            try { renderer.setPostprocess(postprocess); }
            catch (const std::exception& e) {
                if (strict) throw;
                warning = e.what();
            }
        }
        if (language != ProjectLanguage::legacy)
            script = std::make_unique<ProjectScript>(renderer.scene,files.scenePath());
    }
};

DocumentRequest preview(SDL_Window* window, EditorProject& project, ProjectRecovery& recovery, fs::path path, bool untitled,
                 const AppControl& control, std::unique_ptr<EditorProject>& replacement,
                 std::optional<PhysicsEngine> physicsOverride, VideoExport& videoExport,
                 bool startInteractive, const CommandLine& options, OverlayFonts& overlayFonts, fs::path& workspaceRoot) {
    auto& renderer = project.renderer;
    const auto& workingScene = project.files.scenePath();
    auto& scene = renderer.scene;
    auto& app = scene.settings;
    const int last = static_cast<int>(scene.cameras.size()) - 1;
    int frame = scene.editor.frame, selected = editorSelection(scene);
    bool groupSelected = selected >= 0 && scene.editor.group;
    bool multiSelect = false;
    std::vector<std::pair<int, bool>> secondarySelection;
    std::vector<int> tracks;
    std::vector<std::string> materialRows;
    KeySelection selectedKeys;
    std::optional<KeyDrag> keyDrag;
    bool poseMode = false;
    int trackScroll = 0;
    TimelineView timelineView;
    std::optional<int> timelinePanX;
    struct RangeDrag {
        bool end;
        int mouseX;
        RenderRange preview;
        bool moved = false;
    };
    std::optional<RangeDrag> rangeDrag;
    std::optional<AnimationKey> dragOriginalKey;
    decltype(scene.previewKey) poseBeforeDrag;
    auto savedClips=scene.clips;
    auto savedMaterialClips = scene.sequence.materialClips;
    auto savedTracks = scene.animationTracks();
    auto savedMaterialTracks = scene.materialTracks();
    auto& grid = app.grid;
    app.msaaSamples = renderer.msaa.select(app.msaaSamples);
    auto sampleLabel = [](int count) { return count ? std::to_string(count) + "x" : std::string("Off"); };
    bool meshEdit = false;
    bool pointEdit = false;
    VertexEditOverlay vertexOverlay;
    std::optional<Object> dragOriginalMesh;
    bool meshDragChanged = false;
    MoveSnapDrag snapDrag;
    float dragStartX = 0, dragStartY = 0;
    SceneHistory history(ShaderEffect::resizeMovieBuffers);
    bool running = true, playing = false, scrubbing = false, redraw = true;
    bool interrupted = false;
    bool visualKeys = false, objectKeys = false;
    bool interactive = false, editPlaying = false;
    bool renderView = false, livePostprocess = false, choosingVideo = false, choosingSceneSave = false;
    std::optional<bitgui::TextPanel> projectNotes;
    std::optional<bitgui::TreeNavigator> navigator;
    std::optional<bitgui::WorkspaceNavigator> files;
#if defined(__linux__) && !defined(__ANDROID__)
    std::optional<LinuxScenePicker> scenePicker;
    int pickerResult = sceneDialog;
#endif
    bool fileSearch = false;
    auto activeTree = [&] { return files ? files->model() : navigatorModel(scene); };
    std::optional<bitgui::NumericHudMenu> transformMenu;
    static bool timelineVisible = true;
    std::string lastNavigatorNode;
    std::string lastNodeSearch;
    int lastSearchNode = -1;
    int editFrame = frame;
    std::unique_ptr<InteractiveRun> run;
    std::string viewKeys;
    std::string lastInspectionCamera;
    auto inspectCamera = [&](std::string name) {
        scene.inspectionCamera = std::move(name);
        if (!scene.inspectionCamera.empty()) lastInspectionCamera = scene.inspectionCamera;
    };
    auto cycleCamera = [&](bool next) {
        std::vector<std::string> cameras{""};
        for (const auto& node : scene.objects) if(node.isCamera()) cameras.push_back(node.name);
        int index=scene.inspectionCameraNode();
        auto current=index<0?std::string{}:scene.objects[index].name;
        size_t at=std::find(cameras.begin(),cameras.end(),current)-cameras.begin();
        inspectCamera(cameras[(at+(next?1:cameras.size()-1))%cameras.size()]);
        viewKeys.clear();
        redraw=true;
    };
    auto toggleInspectionCamera = [&] {
        if (!scene.inspectionCamera.empty()) { inspectCamera({}); return; }
        if (scene.cameraNode(lastInspectionCamera) >= 0) {
            inspectCamera(lastInspectionCamera);
            return;
        }
        const auto first = std::find_if(scene.objects.begin(), scene.objects.end(),
            [](const Object& node) { return node.isCamera(); });
        inspectCamera(first == scene.objects.end() ? std::string{} : first->name);
    };
    char transformMode = '\0';
    bool confirmBarTransform = false;
    struct PendingDuplicate {
        int source;
        MeshPoint origin;
    };
    std::optional<PendingDuplicate> pendingDuplicate;
    std::optional<MeshPoint> duplicateOffset; // Parent-space displacement for Repeat duplicate.
    std::optional<bitgui::GizmoHandle> gizmoDrag;
    SDL_MouseID gizmoPointer{};
    bitgui::GizmoPoint gizmoPrevious{};
    float gizmoAngle=0;
    bool transformButton = false, transformDragging = false;
    float dragX = 0, dragY = 0;
    std::vector<Matrix> dragOriginal;
    std::optional<SelectionTransform> selectionTransform;
    Matrix dragParentView = identityMatrix, dragProjection = identityMatrix;
    float dragClipW = 1, dragNdcX = 0, dragNdcY = 0;
    ScreenAxisDrag dragMoveAxis;
    char rotationAxis = '\0';
    std::string rotationAngle, rotationNode;
    // Keep diagnostics for this open project only. Routine prompts and
    // transient values (including pairing codes) never enter the list.
    struct Message { std::string text; bool physics; };
    std::vector<Message> messages;
    auto remember = [&](std::string text, bool physics = false) {
        constexpr size_t recentLimit = 12;
        if (text.empty()) return;
        auto found = std::find_if(messages.begin(),messages.end(),
            [&](const Message& entry){ return entry.text == text && entry.physics == physics; });
        if (found != messages.end()) messages.erase(found);
        messages.insert(messages.begin(), {std::move(text),physics});
        if (messages.size() > recentLimit) messages.pop_back();
    };
    std::string status = std::move(project.warning);
    if (recovery.recovered() && status.empty()) status = "Recovered copy | Save to choose a project file";
    remember(status);
    auto report = [&](std::string message) {
        status = std::move(message);
        remember(status);
        redraw = true;
    };
    std::string tapHint;
    static std::array<float, 3> transformSteps{.1f, 15.0f, .1f};
    enum class EditTarget { frameRate, resolution, dimensions, gridCenter, nodeTransform, worldSpeed, transformStep, timelineMove, bakeStart, bakeEnd, uv, name, clipName, rangeStart, rangeEnd, poseKey, materialKey, materialValue, lightValue, cameraCut };
    struct InlineEdit {
        std::string text;
        size_t caret;
        EditTarget target;
        int frame = 0, row = -1;
        std::string material;
        bool replaceOnInput = false;
        std::string property;
        std::optional<bitgui::NumberFields> fields;
        std::optional<NodeTransform> transform;
        std::optional<bitgui::NumberPad> pad;
        std::function<bool(int)> moveTo;
        bool clipTime = false;
        bitgui::CalloutRow padBounds;
        std::optional<bitgui::ColorPicker> picker;
        bitgui::TextPad namePad;
        std::string nodeName;
        bool offersColorPicker() const { return fields && fields->hasOption(); }
    };
    std::optional<InlineEdit> inlineEdit;
    std::function<void()> editSelectedKey;
    std::optional<MaterialKeySelection> selectedMaterialKey;
    std::optional<int> selectedCut;
    auto clearKeyEditTarget = [&] {
        if (selectedMaterialKey || selectedCut) redraw = true;
        selectedCut.reset();
        editSelectedKey = {};
        selectedMaterialKey.reset();
    };
    Navigation nav = scene.editor.navigation, editNavigation;
    bool panning = false, orbiting = false;
    SDL_Keymod heldModifiers = SDL_GetModState();
    DocumentRequest nextScene;
    std::optional<DocumentRequest> switchAfterSave;
    using Clock = std::chrono::steady_clock;
#ifdef TOYFIX_WITH_SCHEME
    SchemePreview scheme(workingScene,scene.language==ProjectLanguage::legacy);
    auto& projectScript = project.script;
    bitgui::Console console;
    std::string schemeStatus;
#endif
    auto start = Clock::now();
    auto runStart = start;
    std::optional<Clock::time_point> interactivePause;
    struct PausedPose {
        size_t node;
        std::vector<Matrix> authored;
        Matrix initial, offset;
    };
    std::vector<PausedPose> pausedPoses;
    int editSelection = -1;
    bool editGroup = false;
    std::vector<std::pair<int, bool>> editSecondary;
    int lastRunFrame = -1;
    int startFrame = 0;
    auto resetTrackSelection = [&] {
        secondarySelection.clear();
        selectedKeys.clear();
        keyDrag.reset();
        clearKeyEditTarget();
        scene.previewKey.reset();
        poseMode = false;
        trackScroll = 0;
    };
    std::vector<TimelineStrip> strips;
    int stripSelection = -1, editStrip = -1, arrangementFrame = 0;
    std::optional<SkinPlacement> previewSkin;
    int previewSkinNode = -1;
    bool placingClip = false;
    std::vector<ClipChoice> clipChoices;
    std::optional<size_t> pressedClipRow;
    std::optional<std::pair<int,int>> clipPress;
    std::optional<int> clipDrop;
    auto stripPlacement = [&](const TimelineStrip& strip) -> const ClipPlacement& {
        return strip.index < 0 ? *scene.previewClip : scene.sequence.placements.at(strip.index);
    };
    std::optional<int> stripMouseFrame, clipKeyDrag;
    int stripPreviewDelta = 0, materialDragX = 0, scrubOffset = 0;
    auto clearStripSelection = [&] {
        if (stripSelection < 0) return;
        stripSelection = -1;
        stripMouseFrame.reset();
        stripPreviewDelta = 0;
        redraw = true;
    };
    auto refreshTracks = [&] {
        strips = timelineStrips(scene);
        if (scene.previewClip) {
            const auto& clip = *scene.previewClip;
            editStrip = static_cast<int>(strips.size());
            strips.push_back({StripSource::placed, -1, clip.clip, 0, scene.clipDuration(clip)});
        }
        if (previewSkin) {
            const auto& object = scene.objects.at(previewSkinNode);
            editStrip = static_cast<int>(strips.size());
            strips.push_back({StripSource::skin, previewSkinNode, object.skin->clips[previewSkin->clip].name, 0, previewSkin->lastFrame});
        }
        if (editStrip >= static_cast<int>(strips.size())) editStrip = -1;
        if (stripSelection >= static_cast<int>(strips.size())) stripSelection = -1;
        tracks.clear();
        if (selected >= 0) tracks.push_back(selected);
        for (const auto& entry : secondarySelection) tracks.push_back(entry.first);
        std::sort(tracks.begin(), tracks.end());
        materialRows.clear();
        for (int node : tracks) {
            const auto& name = scene.objects[node].material;
            if (!name.empty() && std::find(materialRows.begin(), materialRows.end(), name) == materialRows.end())
                materialRows.push_back(name);
        }
        if (editStrip >= 0) {
            const auto& strip = strips[editStrip];
            tracks.clear();
            materialRows.clear();
            if (strip.source == StripSource::pose || strip.source == StripSource::skin) tracks.push_back(strip.index);
            if (strip.source == StripSource::material) materialRows.push_back(strip.name);
        }
    };
    int propertyRow = 0;
    auto activeMaterialClip = [&]() -> MaterialClip* {
        if (!scene.previewClip) return nullptr;
        auto it = scene.sequence.materialClips.find(scene.previewClip->clip);
        return it == scene.sequence.materialClips.end() ? nullptr : &it->second;
    };
    auto activeProperty = [&]() -> std::string {
        const auto& properties = scene.materials.at(activeMaterialClip()->material).properties;
        if (properties.empty()) return {};
        return std::next(properties.begin(), std::clamp(propertyRow,0,int(properties.size())-1))->first;
    };
    auto seek = [&](int next) {
        next = std::clamp(next, 0, last);
        if (frame != next) scene.previewKey.reset();
        frame = next;
        playing = false;
        redraw = true;
    };
    TimelineView arrangementView;
    auto closeClip = [&] {
        if (editStrip < 0) return;
        clearKeyEditTarget();
        scene.previewClip.reset();
        scene.syncSequenceMaterials();
        previewSkin.reset();
        scene.previewKey.reset();
        poseMode = playing = false;
        editStrip = -1;
        trackScroll = 0;
        timelineView = arrangementView;
        seek(arrangementFrame);
        refreshTracks();
    };
    auto openSource = [&](ClipPlacement source) {
        if (editStrip < 0) { arrangementView = timelineView; arrangementFrame = frame; }
        clearKeyEditTarget();
        propertyRow = 0;
        source.start = 0;
        previewSkin.reset();
        scene.previewClip = source;
        scene.syncSequenceMaterials();
        scene.previewKey.reset();
        for (size_t i=0; !source.node.empty() && i<scene.objects.size(); ++i)
            if (scene.objects[i].matchesSidecarName(source.node)) {
                selected=static_cast<int>(i); groupSelected=false; secondarySelection.clear();
            }
        poseMode = !source.node.empty();
        trackScroll = 0;
        timelineVisible = true;
        timelineView.first = 0;
        timelineView.span = std::min(last, std::max(static_cast<int>(scene.fps), scene.clipDuration(source)));
        refreshTracks();
        seek(0);
        status = activeMaterialClip() ? "Material clip | Up/Down property | K key | E edit | Esc movie" :
            scene.sequence.takes.count(source.clip) ? "Recorded samples | Esc returns to movie" :
            "Pose keys | K to key | Esc returns to movie";
    };
    auto openStrip = [&](int row) {
        const auto strip = strips.at(row);
        stripSelection = row;
        if (strip.source == StripSource::placed) { openSource(stripPlacement(strip)); return; }
        arrangementView = timelineView;
        arrangementFrame = frame;
        editStrip = row;
        trackScroll = 0;
        timelineView.first=strip.first;
        timelineView.span=std::max(1,strip.last-strip.first);
        if (strip.source==StripSource::pose) { selected=strip.index; poseMode=true; }
        seek(std::clamp(frame,strip.first,strip.last));
        status = strip.name + " | local time | Esc movie";
    };
    auto showClips = [&](std::string_view highlight = {}) {
        closeClip();
        std::vector<int> nodes;
        if (selected >= 0) nodes.push_back(selected);
        for (const auto& entry : secondarySelection) nodes.push_back(entry.first);
        try { clipChoices = selectionClips(scene,workingScene,nodes); }
        catch (const std::exception& error) { report(error.what()); return; }
        std::vector<bitgui::NumericHudMenu::Row> rows;
        for (const auto& choice : clipChoices)
            rows.emplace_back(clipChoiceLabel(scene,choice,nodes.size()>1));
        pressedClipRow.reset();
        if (rows.empty()) { status="Select a node to create or edit a clip"; return; }
        placingClip=true;
        timelineVisible=true;
        transformMenu.emplace("Clips",std::move(rows),"Enter open   Shift+Enter place   Esc close");
        transformMenu->highlight(highlight);
        playing=false;
        redraw=true;
    };
    RecordSet savedRecordSet, draftRecordSet;
    bool recordSetLoaded=false, recordHud=false;
    RecordCandidates candidates;
    std::vector<std::string> recordRows;
    auto interactionSpec = [&] {
        auto sidecar = workingScene;
        auto spec = projectScript ? projectScript->spec : InteractiveSpec::load(sidecar += ".inter");
        spec.applySceneEdits(scene);
        return spec;
    };
    auto behavior = [&](int node, bool showPhysics) {
        return describeBehavior(scene, node, interactionSpec(), projectScript.get(), showPhysics);
    };
    auto shaderDetails = [&](int node) {
        const auto& mesh = scene.objects.at(node);
        const auto directory = workingScene.parent_path();
        auto text = describeShader(scene, mesh, frame, directory);
        try {
            text += describeLooks(scene, mesh, interactionSpec(), directory, run.get());
        } catch (const std::runtime_error& error) {
            text += std::string("\nInteractive looks unavailable: ") + error.what();
        }
        return text;
    };
    auto physicsTarget = [&](const std::string &name) -> int {
        auto it = std::find_if(scene.objects.begin(), scene.objects.end(),
                               [&](const Object &o) { return o.name == name; });
        if (it == scene.objects.end() || it->batches.empty())
            throw std::runtime_error("Select a mesh to edit physics");
        return int(it - scene.objects.begin());
    };
    auto makeBodyEditor = [&](int node) {
        const auto spec = interactionSpec();
        const auto &object = scene.objects.at(node);
        const bool defaultEngine = spec.physics.empty() && !spec.explicitPhysicsEngine;
        const auto engine = physicsOverride.value_or(defaultEngine ? PhysicsEngine::bullet3 : spec.physicsEngine);
        return BodyEditor(object, spec.colliderFor(object), engine == PhysicsEngine::bullet3);
    };
    auto clearParent = [&](int node) {
        auto before = scene.objects;
        clearParentAtFrame(scene,node,frame);
        history.record(std::move(before));
        status = "Cleared parent of " + scene.objects[node].name + " at the current pose";
        redraw = true;
    };
    enum class ScaleFix { none, check, accept };
    auto applyBody = [&](int node, BodySettings body, bool detach = false, ScaleFix fix = ScaleFix::none) {
        body.validate();
        const auto current = interactionSpec();
        const auto& target = scene.objects[node];
        if (target.skin && target.skin->autoRagdoll && body.body != "none")
            throw std::runtime_error("Disable Auto Ragdoll before assigning a rigid collider");
        if (target.release && !target.skin && body.body != "switchable")
            throw std::runtime_error("Remove the release cue before changing the body type");
        if (body.body == "none")
            for (const auto& other : scene.objects)
                if (other.release && !other.release->contact.empty() && target.matchesSidecarName(other.release->contact))
                    throw std::runtime_error("Remove the contact release on " + other.name + " first");
        auto effective = current.colliderFor(scene.objects[node]);
        if (effective ? body == *effective : body.body == "none")
            return;
        if (effective && effective->isSensor() && !body.isSensor()) {
            for (const auto& [name, rule] : current.rules) {
                std::istringstream event(rule.when);
                std::string kind, actor, sensor;
                if (event >> kind >> actor >> sensor && kind == "entered" && target.matchesSidecarName(sensor))
                    throw std::runtime_error("Interactive rule " + name + " requires this sensor");
            }
        }
        auto before = scene.objects;
        try {
            // Parent, mesh and collider change together or roll back together.
            if (detach) clearParentAtFrame(scene,node,frame);
            if (fix != ScaleFix::none) {
                if (effective || !applyMeshTransform(scene,node,frame,TransformPart::scale))
                    throw std::runtime_error("Check the parent scale before assigning a collider");
                BodyEditor fitted(scene.objects[node], &body, current.physicsEngine == PhysicsEngine::bullet3);
                fitted.fitShape();
                body = fitted.draft;
                body.validate();
            }
            scene.objects[node].physics = body;
            auto spec = interactionSpec();
            InteractivePhysics probe(physicsOverride.value_or(spec.physicsEngine), scene.objects.size(),
                                     spec.physicsSpeed);
            spec.orderedLookAt(scene);
            spec.addBodies(probe, scene, frame);
            if (projectScript)
                projectScript->validateSensors(spec);
            if (fix == ScaleFix::check) {
                // A parent, another body or a clip can still make the edit
                // invalid. Only offer a repair the physics engine accepts.
                scene.objects.swap(before);
                return;
            }
            if (fix == ScaleFix::accept) renderer.prepareMesh(scene.objects[node]);
        } catch (...) {
            scene.objects.swap(before);
            throw;
        }
        history.record(std::move(before));
        status = "Physics | " + scene.objects[node].name + " | " + body.body;
        redraw = true;
    };
    auto offerScaleFix = [&](BodyEditor& editor, const NonRigidCollider& error, bool detach) {
        if (error.node != size_t(selected) || editor.applied.body != "none") return false;
        auto check = [&](bool clearParent) {
            try {
                applyBody(selected, editor.draft, clearParent, ScaleFix::check);
            } catch (const std::runtime_error&) {
                return false;
            }
            editor.offerScaleFix(clearParent);
            return true;
        };
        // Keep the parent whenever possible. Detaching inherited scale
        // requires a separate, explicitly labelled choice.
        return check(detach) || (!detach && scene.objects[selected].parent >= 0 && check(true));
    };
    std::optional<BodyEditor> bodyEditor;
    auto preferenceFile = [](const char* name) -> std::string {
        std::unique_ptr<char, decltype(&SDL_free)> dir(SDL_GetPrefPath("ToyFix","ToyFix"), SDL_free);
        return dir ? std::string(dir.get()) + name : std::string{};
    };
    const auto handednessFile = preferenceFile("left-handed-toolbar");
    const auto physicsHiddenFile = preferenceFile("hide-physics-controls");
    auto hasPreference = [](const std::string& path) {
        return !path.empty() && SDL_GetPathInfo(path.c_str(), nullptr);
    };
    bool leftHanded = hasPreference(handednessFile);
    bool hidePhysics = hasPreference(physicsHiddenFile);
    auto togglePreference = [&](bool& flag, const std::string& path) {
        if (path.empty()) status = "Cannot locate ToyFix preferences";
        else if (flag ? SDL_RemovePath(path.c_str()) : SDL_SaveFile(path.c_str(), "1", 1)) flag = !flag;
        else report(std::string("Cannot save preference: ") + SDL_GetError());
        redraw = true;
    };
    bitgui::CalloutRow movieBadge{}, animationBadge{}, localTimeBadge{};
    bitgui::CalloutRow bodyBadge{};
    int bodyBadgeNode = -1;
    std::string bodyBadgeText;
    bool keyboardPress = false;
    auto acceptsClip = [](const Object& target, const AnimationClip& clip) {
        return !clip.keys.empty() && (clip.owner.empty() || target.matchesSidecarName(clip.owner));
    };
    auto setTap = [&](int source, std::optional<TapClip> tap) {
        if (interactive || meshEdit || editStrip >= 0 || transformMode || scene.previewClip || previewSkin)
            throw std::runtime_error("Return to the movie before editing tap actions");
        auto& node = scene.objects.at(source);
        if (node.batches.empty()) throw std::runtime_error("Tap a mesh to trigger playback");
        if (tap) {
            const auto& target = scene.objects.at(tap->target);
            auto it = scene.clips.find(tap->clip);
            if (it == scene.clips.end() || !acceptsClip(target, it->second))
                throw std::runtime_error("Choose a pose clip for " + target.name);
            if (node.tap && node.tap->target == tap->target && node.tap->clip == tap->clip) return;
        } else if (!node.tap) return;
        auto before = scene.objects;
        node.tap = tap;
        try {
            if (tap) interactionSpec().orderedLookAt(scene);
        } catch (...) {
            scene.objects.swap(before);
            throw;
        }
        history.record(std::move(before));
        status = tap ? "Tap " + node.name + " to play " + tap->clip + " on " + scene.objects[tap->target].name
                     : "Removed tap action on " + node.name;
        redraw = true;
    };
    auto setRelease = [&](int node, std::optional<ReleaseCue> cue) {
        if (interactive || meshEdit || editStrip >= 0 || transformMode)
            throw std::runtime_error("Return to the movie before editing releases");
        auto &object = scene.objects.at(node);
        if (!cue && !object.release)
            return;
        auto before = scene.objects;
        try {
            if (cue) {
                auto spec = interactionSpec();
                if (cue->frame < -1 || cue->frame > scene.end - scene.start ||
                    (cue->frame == -1) != !cue->contact.empty())
                    throw std::runtime_error("Choose a movie frame or a contact object");
                if (!cue->contact.empty()) {
                    auto it = std::find_if(scene.objects.begin(), scene.objects.end(), [&](const Object &o) {
                        return o.matchesSidecarName(cue->contact);
                    });
                    if (it == scene.objects.end() || &*it == &object || !spec.colliderFor(*it))
                        throw std::runtime_error("The other object needs a collider");
                    cue->contact = it->bindingName();
                }
                if (object.skin) {
                    auto candidates = recordCandidates(scene, workingScene, spec, physicsOverride);
                    if (!object.matchesSidecarName(candidates.ragdoll))
                        throw std::runtime_error("Keep a ragdoll for this character first");
                } else {
                    if (object.batches.empty())
                        throw std::runtime_error("Choose a rigid mesh or ragdoll to release");
                    auto draft = makeBodyEditor(node).draft;
                    draft.body = "switchable";
                    draft.clearDynamicMotion();
                    object.physics = draft;
                }
                spec = interactionSpec();
                if (physicsOverride.value_or(spec.physics.empty()
                                                 ? PhysicsEngine::bullet3
                                                 : spec.physicsEngine) != PhysicsEngine::bullet3)
                    throw std::runtime_error("Release cues require Bullet3");
                InteractivePhysics probe(PhysicsEngine::bullet3, scene.objects.size());
                spec.orderedLookAt(scene);
                spec.addBodies(probe, scene, frame);
                if (projectScript)
                    projectScript->validateSensors(spec);
            }
            object.release = cue;
        } catch (...) {
            scene.objects.swap(before);
            throw;
        }
        history.record(std::move(before));
        bodyBadgeNode = -1;
        redraw = true;
        status = !cue ? "Removed release cue"
                 : cue->contact.empty()
                     ? "Release " + object.name + " at frame " + std::to_string(scene.start + cue->frame)
                     : "When " + cue->contact + " touches " + object.name + ", release " + object.name;
    };
    struct DropPreview {
        int node, at, bone = 0, sample = 0;
        bool playing = true;
        Clock::time_point start = Clock::now();
        std::shared_ptr<Skin> skin;
        Navigation previewNav;
        float floorY = 0;
        GeneratedRagdoll rig;
        std::vector<std::vector<Matrix>> poses;
        std::vector<std::optional<ProjectedPoint>> joints;
        std::array<bitgui::CalloutRow, 7> buttons{};
        bitgui::CalloutRow scrub{};
        bool scrubbing = false;
        std::string error;
    };
    std::optional<DropPreview> drop;
    auto updateDrop = [&](DropPreview &d) {
        Scene test = scene;
        test.objects[d.node].skin = d.skin;
        auto rig = fitRagdoll(test.objects[d.node]);
        auto poses = InteractiveRagdoll::testDrop(test, d.node, d.at, d.floorY);
        d.rig = std::move(rig);
        d.poses = std::move(poses);
        d.sample = 0;
        d.playing = true;
        d.start = Clock::now();
        d.error.clear();
    };
    auto startDrop = [&](int node) {
        if (interactive || editStrip >= 0 || meshEdit || transformMode || !scene.objects.at(node).skin)
            throw std::runtime_error("Select a skinned character in the movie");
        DropPreview d{};
        d.node = node;
        d.at = frame;
        d.skin = std::make_shared<Skin>(*scene.objects[node].skin);
        d.previewNav = nav;
        focusView(scene, d.at, node, true, d.previewNav);
        if (d.previewNav.focus)
            d.previewNav.focus->radius *= 1.35f;
        updateDrop(d);
        drop = std::move(d);
        playing = false;
        redraw = true;
    };
    auto keepDrop = [&](bool pose) {
        if (!drop)
            throw std::runtime_error("Start Test Drop first");
        auto &d = *drop;
        for (size_t i = 0; i < scene.objects.size(); ++i)
            if (int(i) != d.node && scene.objects[i].skin && scene.objects[i].skin->autoRagdoll)
                throw std::runtime_error("Disable the other character's active ragdoll first");
        auto spec = interactionSpec();
        if (spec.colliderFor(scene.objects[d.node]))
            throw std::runtime_error("Remove the character's rigid collider before keeping the ragdoll");
        const auto existing = recordCandidates(scene, workingScene, spec, physicsOverride).ragdoll;
        if (!existing.empty() && !scene.objects[d.node].matchesSidecarName(existing))
            throw std::runtime_error("Another character already has a ragdoll");
        auto skin = std::make_shared<Skin>(*d.skin);
        auto placement = scene.objects[d.node].skinPlacement;
        if (pose) {
            size_t total = skin->bones;
            for (const auto &clip : skin->clips)
                total += clip.transforms.size();
            if (skin->clips.size() >= 128 || total > 1000000)
                throw std::runtime_error("Skin clip limit reached");
            std::string name = "Drop pose";
            for (int i = 2; std::any_of(skin->clips.begin(), skin->clips.end(),
                                        [&](const auto &clip) { return clip.name == name; });
                 ++i)
                name = "Drop pose " + std::to_string(i);
            placement = SkinPlacement{skin->clips.size(), d.at, d.at, 0, 0, false};
            skin->clips.push_back({name, scene.fps, 1, d.poses.at(d.sample)});
        }
        skin->autoRagdoll = true;
        history.record(scene.objects);
        auto &o = scene.objects[d.node];
        o.skin = std::move(skin);
        o.skinPlacement = placement;
        drop.reset();
        redraw = true;
        status = pose ? "Kept drop pose" : "Kept ragdoll";
    };
    auto setDropBone = [&](size_t bone, bool separate) {
        auto &d = *drop;
        d.bone = int(bone);
        const bool current = d.rig.parts[d.rig.owners[bone]].bone == bone;
        if (current == separate)
            return;
        if (d.rig.parts.front().bone == bone)
            throw std::runtime_error("The root already moves independently");
        auto &mode = d.skin->skeleton[bone].mode;
        auto previous = mode;
        mode = separate ? 1 : 2;
        try {
            updateDrop(d);
        } catch (...) {
            mode = previous;
            throw;
        }
    };
    auto dropAction = [&](int action) {
        auto &d = *drop;
        if (action == 0) {
            if (d.playing)
                d.playing = false;
            else {
                if (d.sample + 1 == int(d.poses.size()))
                    d.sample = 0;
                d.start = Clock::now() - std::chrono::milliseconds(d.sample * 1000 / InteractiveStepClock::stepsPerSecond);
                d.playing = true;
            }
        }
        if (action == 1 || action == 2) {
            d.playing = false;
            int n = int(d.skin->skeleton.size());
            d.bone = (d.bone + n + (action == 1 ? -1 : 1)) % n;
        }
        if (action == 3)
            setDropBone(d.bone, d.rig.parts[d.rig.owners[d.bone]].bone != size_t(d.bone));
        if (action == 4 || action == 5)
            keepDrop(action == 5);
        if (action == 6)
            drop.reset();
        redraw = true;
    };
    auto makeRun = [&](int at, bool recording) {
        return std::make_unique<InteractiveRun>(renderer, workingScene, interactionSpec(), at,
                                                physicsOverride, recording, projectScript.get());
    };
    auto loadRecordSet = [&] {
        const auto spec = interactionSpec();
        if (!recordSetLoaded) {
            if(!projectScript) scene.recordSet=spec.recordNodes;
            savedRecordSet=scene.recordSet;
            recordSetLoaded=true;
        }
        candidates=recordCandidates(scene,workingScene,spec,physicsOverride);
    };
    auto applyRecordSet = [&](const RecordSet& choice) {
        if (choice) for (const auto& name:*choice)
            if (!candidates.reasons.count(name)) throw std::runtime_error("Unavailable recording target: "+name);
        if (scene.recordSet!=choice) {
            history.record(scene.objects,-1,{}, {}, {}, {}, {}, std::optional<RecordSet>(std::in_place,scene.recordSet));
            scene.recordSet=choice;
            redraw=true;
        }
    };
    auto refreshRecordRows = [&] {
        const auto enabled=candidates.resolve(draftRecordSet);
        transformMenu->setLabel(0,draftRecordSet ? "Mode: Custom" : "Mode: Automatic");
        for (size_t i=0;i<recordRows.size();++i) {
            const auto& name=recordRows[i];
            const auto reason=candidates.reasons.find(name);
            auto node=std::find_if(scene.objects.begin(),scene.objects.end(),[&](const Object& o){return o.matchesSidecarName(name);});
            transformMenu->setLabel(i+1,std::string(enabled.count(name)?"[x] ":"[ ] ")+
                (node==scene.objects.end()?name:node->name)+" - "+(reason==candidates.reasons.end()?"unavailable":reason->second));
        }
    };
    auto openRecordHud = [&] {
        loadRecordSet();
        draftRecordSet=scene.recordSet;
        recordRows.clear();
        for (const auto& entry:candidates.reasons) recordRows.push_back(entry.first);
        if (draftRecordSet) for (const auto& name:*draftRecordSet)
            if (!candidates.reasons.count(name)) recordRows.push_back(name);
        std::vector<bitgui::NumericHudMenu::Row> rows(recordRows.size()+1,bitgui::NumericHudMenu::Row(""));
        if (recordRows.empty()) rows.emplace_back(candidates.hint);
        rows.emplace_back("Apply"); rows.emplace_back("Cancel");
        placingClip=false;
        transformMenu.emplace("Recording set",std::move(rows),"Space toggle   Enter apply   Esc cancel");
        recordHud=true;
        refreshRecordRows();
        redraw=true;
    };
    auto finishRecordHud = [&](bool confirm) {
        if (confirm) applyRecordSet(draftRecordSet);
        recordHud=false; transformMenu.reset(); redraw=true;
        status=confirm?"Recording set updated":"";
    };
    auto toggleRecordRow = [&] {
        const auto row=transformMenu->choiceIndex();
        if (row==0) {
            if (draftRecordSet) draftRecordSet.reset();
            else draftRecordSet=candidates.resolve({});
        } else if (row<=recordRows.size()) {
            if (!draftRecordSet) draftRecordSet=candidates.resolve({});
            const auto& name=recordRows[row-1];
            if (!draftRecordSet->erase(name) && candidates.reasons.count(name)) draftRecordSet->insert(name);
        } else if (transformMenu->choice()=="Apply") { finishRecordHud(true); return; }
        else if (transformMenu->choice()=="Cancel") { finishRecordHud(false); return; }
        refreshRecordRows(); redraw=true;
    };
    auto localPoseKeyIndex = [&] {
        if (!scene.previewClip || scene.previewClip->node.empty()) return -1;
        const auto& keys = scene.clips.at(scene.previewClip->clip).keys;
        for (size_t i = 0; i < keys.size(); ++i)
            if (frame == int(std::lround(keys[i].frame * scene.fps / 1000))) return int(i);
        return -1;
    };
    auto removeClipPoseKey = [&](int index) {
        if (index <= 0) return;
        auto& keys = scene.clips.at(scene.previewClip->clip).keys;
        auto before = scene.clips;
        keys.erase(keys.begin()+index);
        try { scene.validateSequence(); }
        catch (...) { scene.clips.swap(before); throw; }
        history.record(scene.objects,-1,{}, {}, {}, {},std::move(before));
        scene.previewKey.reset();
        redraw = true;
    };
    auto retimeClipKey = [&](int index, int at) {
        const auto& placement = stripPlacement(strips.at(editStrip));
        auto& keys = scene.clips.at(placement.clip).keys;
        if (index <= 0 || index >= static_cast<int>(keys.size())) return false;
        const int localMs = static_cast<int>(std::lround((at - placement.start) * 1000.0 / scene.fps));
        if (at == placement.start + static_cast<int>(std::lround(keys[index].frame * scene.fps / 1000))) return true;
        if (localMs <= keys[index-1].frame || (index+1 < static_cast<int>(keys.size()) && localMs >= keys[index+1].frame)) {
            report("Keys must remain in order");
            return false;
        }
        auto previous = scene.clips;
        keys[index].frame = localMs;
        try {
            scene.validateSequence();
            history.record(scene.objects, -1, {}, {}, {}, {}, std::move(previous));
            seek(at);
        } catch (const std::exception& error) {
            scene.clips.swap(previous);
            report(error.what());
            return false;
        }
        redraw = true;
        return true;
    };
    auto moveStrip = [&](int row, int delta) {
        if (!delta || row < 0 || row >= static_cast<int>(strips.size())) return false;
        const auto strip = strips[row];
        if (strip.first+delta<0 || strip.last+delta>last) { report("Placement exceeds timeline"); return false; }
        auto oldObjects=scene.objects;
        auto oldMaterials=scene.materials;
        auto oldSequence=scene.sequence;
        if (strip.source==StripSource::placed) {
            auto& p=scene.sequence.placements[strip.index];
            p.start+=delta;
        } else if(strip.source==StripSource::pose) {
            for(auto& key:scene.objects[strip.index].animation) key.frame+=delta;
        } else if(strip.source==StripSource::skin) {
            auto& p=*scene.objects[strip.index].skinPlacement;
            p.firstFrame+=delta; p.lastFrame+=delta;
        } else {
            auto& keys=scene.materials.at(strip.name).keys;
            MaterialKeys moved;
            for(const auto& [at,value]:keys) moved.emplace(at+delta,value);
            keys.swap(moved);
        }
        try { scene.validateSequence(); }
        catch(const std::exception& error) {
            scene.objects.swap(oldObjects); scene.materials.swap(oldMaterials);
            scene.sequence=std::move(oldSequence); report(error.what()); return false;
        }
        scene.syncSequenceMaterials();
        history.record(std::move(oldObjects),-1,std::move(oldMaterials),{}, {},std::move(oldSequence));
        status="Moved "+strip.name+" to frame "+std::to_string(scene.start+strip.first+delta);
        redraw=true; return true;
    };
    auto placeClip = [&](const std::string& name, int target, int at) {
        const bool needsTarget = scene.clips.count(name) != 0;
        if (needsTarget && target<0) throw std::runtime_error("Select a target node");
        auto before=scene.sequence;
        std::string node;
        if (needsTarget) {
            const auto& o=scene.objects.at(target);
            node=o.bindingName();
        }
        scene.sequence.placements.push_back({name,node,at});
        try {scene.validateSequence();} catch(...) {scene.sequence=std::move(before);throw;}
        history.record(scene.objects,-1,scene.materials,{}, {},std::move(before));
        scene.syncSequenceMaterials();
        stripSelection=static_cast<int>(scene.sequence.placements.size())-1;
        status="Placed "+name;
        redraw=true;
    };
    auto removePlacement = [&](int index) {
        history.record(scene.objects,-1,scene.materials,{}, {},scene.sequence);
        scene.sequence.placements.erase(scene.sequence.placements.begin()+index);
        scene.syncSequenceMaterials();
        stripSelection=editStrip=-1;
        redraw=true;
    };
    auto removeSelectedPlacement = [&] {
        const auto strip = strips.at(stripSelection);
        if (strip.source == StripSource::placed) removePlacement(strip.index);
        else if (strip.source == StripSource::skin) {
            history.record(scene.objects);
            scene.objects.at(strip.index).skinPlacement.reset();
            clearStripSelection();
        }
    };
    auto togglePlayback = [&] {
        playing = !playing;
        if (playing) scene.previewKey.reset();
        if (playing && frame == last) {
            if (run && run->animationFrame()) playing = false;
            else frame = 0;
        }
        startFrame = frame;
        start = Clock::now();
        redraw = true;
    };
    auto editorState = [&] {
        return EditorState{interactive ? editFrame : editStrip >= 0 ? arrangementFrame : frame, interactive ? editNavigation : nav,
                           interactive ? (editSelection < 0 ? "" : scene.objects[editSelection].name) :
                               (selected < 0 ? "" : scene.objects[selected].name),
                           interactive ? editGroup : groupSelected};
    };
    EditorState savedEditor = editorState();
    auto savedSettings = app;
    auto isDirty = [&] {
        return recovery.recovered() || history.dirty() || !(editorState() == savedEditor) || app.changedSince(savedSettings);
    };
    std::optional<Navigation> viewBeforeGesture;
    std::optional<Clock::time_point> wheelDeadline;
    auto previewAspect = [&] {
        int width = 0, height = 0;
        must(SDL_GetWindowSizeInPixels(window, &width, &height));
        return height > 0 ? static_cast<float>(width) / height : 0.0f;
    };
    bool cameraGestureRecorded = false;
    std::map<std::string, ViewFocus> cameraPivots;
    auto navigate = [&](auto change, bool gesture = false) {
        const int camera = scene.inspectionCameraNode();
        auto update = [&](Navigation& n) {
            if (!change(n)) return false;
            // Keep a stable depth reference across pan, dolly and the first orbit.
            if (!n.focus && (n.zoom != 1 || n.x || n.y)) focusView(scene,frame,-1,false,n);
            return true;
        };
        if (camera < 0) {
            const auto before = nav;
            if (!update(nav)) return false;
            if (!interactive && !(before == nav)) {
                if (!gesture) history.recordView(before, nav);
                else if (!viewBeforeGesture) viewBeforeGesture = before;
            }
        } else {
            const auto& node = scene.objects[camera];
            if (!interactive) {
                if (const auto* take = scene.controllingTake(node,frame,'m')) {
                    status = take->clip + " controls " + node.name + " | V for the free viewport";
                    redraw = true;
                    return false;
                }
            }
            const auto name = node.bindingName();
            Navigation step;
            const auto pivot = cameraPivots.find(name);
            if (pivot != cameraPivots.end()) {
                step.focus = pivot->second;
                step.focus->framed = false;
            }
            const auto before = step;
            if (!update(step)) return false;
            if (!(step == before)) {
                if (!gesture || !cameraGestureRecorded) history.record(scene.objects);
                if (gesture) cameraGestureRecorded = true;
                applyCameraNavigation(scene, frame, camera, step, previewAspect());
                if (step.focus) {
                    const bool showPivot = step.focus->framed || (pivot != cameraPivots.end() && pivot->second.framed);
                    cameraPivots[name] = *step.focus;
                    cameraPivots[name].framed = showPivot;
                }
            }
        }
        redraw = true;
        return true;
    };
    auto finishViewGesture = [&] {
        if (viewBeforeGesture) {
            history.recordView(std::move(*viewBeforeGesture), nav);
            viewBeforeGesture.reset();
        }
        cameraGestureRecorded = false;
        wheelDeadline.reset();
    };
    auto zoomView = [&](Navigation& n, float factor, float anchorX, float anchorY, bool pinch = false) {
        const float zoom = std::clamp(n.zoom * factor, minPreviewZoom, maxPreviewZoom);
        const bool framed = n.focus && n.focus->framed;
        if (pinch || !framed) {
            // Keep the point on the pivot plane under the cursor or fingers.
            const int index = scene.inspectionCameraNode();
            const auto& lens = index < 0 ? scene.cameras[frame].projection : scene.objects[index].projectionAt(frame);
            if (!framed && lens[15] != 1) {
                anchorX += lens[8];
                anchorY += lens[9];
            }
            const float ratio = zoom / n.zoom;
            n.x = anchorX + (n.x - anchorX) * ratio;
            n.y = anchorY + (n.y - anchorY) * ratio;
        }
        n.zoom = zoom;
    };
    constexpr float zoomPerStep = 1.15f;
    auto dragView = [&](bool orbit, float dx, float dy, float ndcX, float ndcY) {
        navigate([&](Navigation& viewNav) {
            if (orbit) return orbitView(scene, frame, dx * .35f, dy * .35f, viewNav);
            viewNav.x += ndcX;
            viewNav.y -= ndcY;
            return true;
        }, true);
    };
    auto restorePausedPoses = [&](bool apply) {
        if (!interactivePause) return;
        if (apply) {
            for (const auto& entry : pausedPoses) {
                const auto& pose = scene.objects[entry.node].poses.front();
                for (int i = 0; i < 12; i += 4) {
                    const auto scale = std::hypot(pose[i], pose[i + 1], pose[i + 2]);
                    if (!std::isfinite(scale) || scale < .01f || scale > 100)
                        throw std::runtime_error("Actor scale must be between 0.01 and 100");
                }
            }
        }
        for (auto& entry : pausedPoses) {
            auto& object = scene.objects[entry.node];
            const auto pose = object.poses.front();
            object.poses.swap(entry.authored);
            if (apply && pose != entry.initial) {
                run->repose(entry.node, pose);
                run->localOffsets[entry.node] = compose(inverseAffine(scene.sequencePose(object, frame)), pose);
            } else run->localOffsets[entry.node] = entry.offset;
        }
        pausedPoses.clear();
        if (apply) {
            const auto elapsed = Clock::now() - *interactivePause;
            start += elapsed;
            runStart += elapsed;
            run->resumeClock(elapsed);
        }
        interactivePause.reset();
    };
    auto leaveInteractive = [&] {
        restorePausedPoses(false);
        selected = editSelection;
        groupSelected = editGroup;
        secondarySelection = editSecondary;
        interactive = false;
        tapHint.clear();
        run.reset();
        nav = editNavigation;
        panning = orbiting = false;
#ifdef TOYFIX_WITH_SCHEME
        scheme.event("interactive-stop", "exit");
#endif
    };
    auto exitInteractive = [&] {
        leaveInteractive();
        seek(editFrame);
        if (editPlaying) {
            playing = true;
            startFrame = frame;
            start = Clock::now();
        }
        status.clear();
        redraw = true;
    };
    auto beginViewportDrag = [&](Uint8 button) {
        const auto modifiers = heldModifiers;
        if (button == SDL_BUTTON_MIDDLE) {
            orbiting = (modifiers & SDL_KMOD_SHIFT) == 0;
            panning = !orbiting;
        } else if (button == SDL_BUTTON_LEFT && (modifiers & SDL_KMOD_ALT)) {
            orbiting = true;
            panning = false;
        } else return false;
        return true;
    };
    auto pageZoom = [&](SDL_Keycode key, SDL_Keymod modifiers, bool repeat) {
        if (repeat || (modifiers & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) return;
        navigate([&](Navigation& view) {
            zoomView(view, key == SDLK_PAGEUP ? zoomPerStep : 1 / zoomPerStep, 0, 0);
            return true;
        });
    };
    auto expireWheelGesture = [&] {
        if (wheelDeadline && Clock::now() >= *wheelDeadline) finishViewGesture();
    };
    auto selectedNodes = [&] {
        std::vector<int> nodes;
        for (auto entry : secondarySelection) nodes.push_back(entry.first);
        if (selected >= 0) nodes.push_back(selected);
        return nodes;
    };
    auto transformTarget = [&] {
        return std::find_if(scene.objects.begin(), scene.objects.end(),
            [&](const Object& object) { return object.name == rotationNode; });
    };
    auto frameSelection = [&](Navigation& nav, bool preserveScale) {
        const float aspect = previewAspect();
        if (!meshEdit && !secondarySelection.empty()) {
            auto nodes = secondarySelection;
            nodes.emplace_back(selected, groupSelected);
            return focusView(scene, frame, -1, true, nav, preserveScale, &nodes, aspect);
        }
        const int target = selected == scene.inspectionCameraNode() ? -1 : selected;
        return focusView(scene, frame, target, true, nav, preserveScale, nullptr, aspect);
    };
    auto focusSelection = [&] {
        finishViewGesture();
        status = navigate([&](Navigation& n) { return frameSelection(n, true); }) ? "" : "No geometry to frame";
        redraw = true;
    };
    auto leaveMeshEdit = [&] {
        pointEdit = false;
        meshEdit = false;
        vertexOverlay = {};
        redraw = true;
    };
    auto secondaryNode = [&](int node) {
        return std::find_if(secondarySelection.begin(), secondarySelection.end(),
                            [node](const auto& entry) { return entry.first == node; });
    };
    auto selectNode = [&](int node, bool group, bool extend) {
        if ((scene.previewClip || previewSkin) && (selected!=node || extend)) closeClip();
        if (extend && node < 0) return;
        if (!extend) {
            resetTrackSelection();
            selected = node;
            groupSelected = group;
        } else {
            selectedKeys.clear();
            clearKeyEditTarget();
            scene.previewKey.reset();
            poseMode = false;
            if (node == selected) {
                if (secondarySelection.empty()) {
                    selected = -1;
                    groupSelected = false;
                } else {
                    std::tie(selected, groupSelected) = secondarySelection.back();
                    secondarySelection.pop_back();
                }
            } else {
                const auto previous = secondaryNode(node);
                if (previous != secondarySelection.end()) {
                    secondarySelection.erase(previous);
                } else {
                    if (selected >= 0) secondarySelection.emplace_back(selected, groupSelected);
                    selected = node;
                    groupSelected = group;
                }
            }
        }
        leaveMeshEdit();
        if (scene.previewClip && !scene.previewClip->node.empty()) poseMode=true;
        status.clear();
    };
    auto insertNode = [&](Object object) {
        closeClip();
        if (!validNewNodeName(object.name))
            throw std::runtime_error("Enter a node name without spaces");
        if (scene.objects.size() >= 0xffffff)
            throw std::runtime_error("Scene node limit reached");
        if (std::any_of(scene.objects.begin(), scene.objects.end(),
            [&](const Object& mesh) { return mesh.matchesSidecarName(object.name); }))
            throw std::runtime_error("A node already has that name");
        renderer.prepareMesh(object);
        auto before = scene.objects;
        auto catalog=scene.images;
        Scene::collectImages(catalog,object);
        scene.objects.push_back(std::move(object));
        resetTrackSelection();
        if (catalog!=scene.images) {
            scene.images.swap(catalog);
            history.record(std::move(before),-1,{}, {}, {}, {}, {}, {},std::move(catalog));
        } else history.record(std::move(before));
        selected = static_cast<int>(scene.objects.size()) - 1;
        groupSelected = false;
        leaveMeshEdit();
        status.clear();
        redraw = true;
    };
    struct CreatedPrimitive {
        std::string kind;
        std::array<float,3> size;
        std::weak_ptr<GlBuffer> geometry;
        bool flat() const { return kind == "Plane" || kind == "Disc"; }
    };
    std::optional<CreatedPrimitive> createdPrimitive;
    bitgui::CalloutRow dimensionsBadge{};
    auto addPrimitive = [&](std::string kind, const std::array<float,3>& size, int parent) {
        insertNode(makePrimitive(scene,kind,parent,size));
        createdPrimitive = CreatedPrimitive{std::move(kind),size,scene.objects[selected].batches.front().gpuVertices};
    };
    auto canSizePrimitive = [&] {
        if (!createdPrimitive || selected < 0 || !secondarySelection.empty() || groupSelected || meshEdit || editStrip >= 0) return false;
        const auto& batches = scene.objects.at(selected).batches;
        // A mesh edit replaces its GPU buffer. Never regenerate over hand-edited geometry.
        return batches.size() == 1 && batches.front().gpuVertices == createdPrimitive->geometry.lock();
    };
    auto addSpline = [&](const std::string& name,Matrix origin,const std::vector<SplinePoint>& points,int parent = -1) {
        auto exists=[&](const std::string& n){return std::any_of(scene.objects.begin(),scene.objects.end(),[&](const Object& o){return o.matchesSidecarName(n);});};
        if(!validNewNodeName(name) || exists(name)) throw std::runtime_error("Choose a unique spline name without spaces");
        if(points.size()<2 || points.size()+scene.objects.size()+1>0xffffff)
            throw std::runtime_error("Invalid spline point count");
        Object root; root.name=name; root.parent=parent; root.spline=true; root.poses={origin};
        const int index=int(scene.objects.size());
        std::vector<Object> added{std::move(root)};
        for(const auto& pos:points) {
            Object point;
            point.name=name+"_Point_"+std::to_string(added.size());
            while(exists(point.name)) point.name+="_";
            point.parent=index; point.poses={identityMatrix};
            std::copy(pos.begin(),pos.end(),point.poses[0].begin()+12);
            added.push_back(std::move(point));
        }
        closeClip();
        auto before=scene.objects;
        scene.objects.insert(scene.objects.end(),std::make_move_iterator(added.begin()),std::make_move_iterator(added.end()));
        history.record(std::move(before)); resetTrackSelection(); selectNode(index,false,false);
        status="Spline | Move its child points to shape the path";
        redraw=true;
    };
    auto captureCamera = [&](std::string name) {
        // Resolve pan at the viewport aspect, then store the movie aspect lens.
        const float aspect = previewAspect();
        auto camera = previewCamera(scene,frame,nav,aspect);
        const float ratio = aspect > 0 ? float(scene.width)/scene.height/aspect : 1;
        for (int col = 0; col < 4; ++col) camera.projection[4*col] /= ratio;
        Object node;
        node.name = std::move(name);
        node.poses = {inverseAffine(camera.view)};
        node.cameraProjections = {camera.projection};
        return node;
    };
    auto addCamera = [&](std::string name, int parent = -1) {
        auto camera = captureCamera(std::move(name));
        camera.parent = parent;
        if (parent >= 0)
            camera.poses.front() = compose(inverseAffine(scene.worldPoses(frame).at(parent)),camera.poses.front());
        insertNode(std::move(camera));
    };
    auto addLight = [&](Object node) {
        const auto count = std::count_if(scene.objects.begin(), scene.objects.end(),
                                         [](const Object& o) { return o.light.has_value(); });
        if (count >= renderer.lightLimit()) throw std::runtime_error("Scene light limit reached");
        insertNode(std::move(node));
        if (count == 0) {
            status = "Default light off | Object > Light > Intensity";
            remember("The first scene light replaces the default Phong light. If the scene looks dark, move the light or raise Object > Light > Intensity.");
        }
    };
    auto addMaterial = [&](const std::string& name) {
        if (name.empty() || name.find_first_of("\r\n\t") != std::string::npos || scene.materials.count(name))
            throw std::runtime_error("Material name is empty or already in use");
        history.record(scene.objects, -1, scene.materials);
        scene.materials.emplace(name, Material::phong());
        redraw = true;
    };
    auto assignMaterial = [&](Object& node, const std::string& name) {
        if (node.batches.empty()) throw std::runtime_error("Select a mesh to assign a material");
        if (!scene.materials.count(name)) throw std::runtime_error("Unknown material: " + name);
        if (node.material == name) return;
        history.record(scene.objects);
        node.material = name;
        node.shaderPath.clear();
        node.shader.reset();
        redraw = true;
    };
    using MenuItem = std::pair<std::string,std::function<void()>>;
    std::vector<MenuItem> toolbarMenuItems;
    enum class ChoiceMenu { toolbar, videoCheck, add, newScene, material, baseProperty, msaa, textureSlots, textureImages, uvCorners };
    ChoiceMenu choiceMenu = ChoiceMenu::add;
    int addParent = -1;
    std::string importParent;
    auto openMaterialHud = [&] {
        if (selected < 0 || scene.objects[selected].batches.empty())
            status = "Select a mesh to assign a material";
        else if (scene.materials.empty()) status = "No materials in this project";
        else if (!overlayFonts.hasFont()) status = "No HUD font available";
        else {
            std::vector<bitgui::NumericHudMenu::Row> rows;
            for (const auto& entry : scene.materials) rows.emplace_back(entry.first);
            transformMenu.emplace("Assign material", std::move(rows), "Up/Down choose   Enter assign   Esc cancel");
            transformMenu->highlight(scene.objects[selected].material);
            choiceMenu = ChoiceMenu::material;
            placingClip = false;
        }
        redraw = true;
    };
    auto applyMeshEdit = [&](Object& node, const MeshPoint& offset, char axis = 0, float factor = 1) {
        auto changed = node;
        if (!editMeshPoints(changed, vertexOverlay.selection, offset, axis, factor)) return false;
        renderer.prepareMesh(changed);
        node.batches.swap(changed.batches);
        return true;
    };
    auto poseAtPlayhead = [&] {
        if (scene.previewKey && scene.previewKey->first == selected &&
            scene.previewKey->second.frame == frame) return scene.previewKey->second;
        AnimationKey key;
        if(scene.previewClip && !scene.previewClip->node.empty()) {
            const auto& p=*scene.previewClip;
            const auto& clip=scene.clips.at(p.clip);
            key=samplePoseClip(clip,frame-p.start,scene.fps);
        } else key=sampleAnimation(scene.objects[selected].animation,frame);
        key.frame = frame;
        return key;
    };
    auto applyPose = [&](AnimationKey key, char mode, char axis, float amount) {
        const int component = axis ? axis - 'x' : mode == 'r' ? 2 : 0;
        if (mode == 'm') key.translate[component] += amount;
        if (mode == 'r') key.rotate[component] += amount;
        if (mode == 's') {
            for (int i = 0; i < 3; ++i)
                if (!axis || i == component) key.scale[i] *= amount;
        }
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(key.translate[i]) || !std::isfinite(key.rotate[i]) ||
                !std::isfinite(key.scale[i]) || key.scale[i] <= 0)
                throw std::runtime_error("Pose values must be finite and scale must be positive");
        scene.previewKey = std::make_pair(selected, key);
    };
    auto applyKeyboardTransform = [&](float amount) {
        if (poseMode && !meshEdit) {
            applyPose(poseAtPlayhead(), transformMode, rotationAxis, amount);
            return;
        }
        const bool changed = transformMode == 'r' ? std::remainder(amount, 360.0f) != 0
            : amount != (transformMode == 's' ? 1.0f : 0.0f);
        if (!changed) return;
        if (selectionTransform) {
            selectionTransform->apply(scene,selectionOffset(transformMode,rotationAxis,amount),true);
            return;
        }
        auto before = (interactivePause || pendingDuplicate) ? std::vector<Object>{} : scene.objects;
        if (meshEdit) {
            const auto node = transformTarget();
            if (node == scene.objects.end()) throw std::runtime_error("Selected mesh no longer exists");
            MeshPoint offset{};
            if (transformMode == 'm') offset[rotationAxis ? rotationAxis - 'x' : 0] = amount;
            if (!applyMeshEdit(*node, offset, rotationAxis, transformMode == 's' ? amount : 1)) return;
        } else {
            transformNode(scene, rotationNode, transformMode, rotationAxis, amount);
        }
        if (!interactivePause && !pendingDuplicate) history.record(std::move(before));
    };
    auto storePoseKey = [&](const std::string& clipName, AnimationKey key, bool preserveInterpolation) {
        auto& keys = scene.clips.at(clipName).keys;
        auto at = std::lower_bound(keys.begin(), keys.end(), key.frame,
            [](const AnimationKey& existing, int frame) { return existing.frame < frame; });
        const bool replace = at != keys.end() && at->frame == key.frame;
        if (replace && preserveInterpolation) key.interpolation = at->interpolation;
        if (replace && *at == key) return;
        auto previousClips = scene.clips;
        if (replace) *at = key;
        else keys.insert(at, key);
        try {
            scene.validateSequence();
        } catch (...) {
            scene.clips.swap(previousClips);
            throw;
        }
        history.record(scene.objects, -1, {}, {}, {}, {}, std::move(previousClips));
    };
    auto setKey = [&] {
        if (selected < 0 || meshEdit) {
            status = "Select a node to add a key";
            return;
        }
        const auto& node = scene.objects[selected];
        const auto& name = node.bindingName();
        if (name.empty() || name.find_first_of("\r\n\t") != std::string::npos) {
            status = "Node name is incompatible with animation YAML";
            return;
        }
        seek(frame);
        auto key = poseAtPlayhead();
        try {
            const auto& p=*scene.previewClip;
            if(frame<p.start) throw std::runtime_error("Key precedes the clip");
            key.frame=static_cast<int>(std::lround((frame-p.start)*1000.0/scene.fps));
            storePoseKey(p.clip, key, true);
            scene.previewKey.reset();poseMode=true;
            status="Keyed "+p.clip;
        } catch(const std::exception& error) { report(error.what()); }
    };
    auto changeSelectedKeys = [&](bool erase) {
        if (selectedKeys.empty()) return false;
        auto before = scene.objects;
        for (int node : tracks) {
            auto& keys = scene.objects[node].animation;
            if (erase) {
                keys.erase(std::remove_if(keys.begin(), keys.end(), [&](const auto& key) {
                    return selectedKeys.count({node, key.frame}) != 0;
                }), keys.end());
            } else {
                for (auto& key : keys) {
                    if (!selectedKeys.count({node, key.frame})) continue;
                    switch (key.interpolation) {
                    case KeyInterpolation::linear: key.interpolation = KeyInterpolation::smooth; break;
                    case KeyInterpolation::smooth: key.interpolation = KeyInterpolation::hold; break;
                    case KeyInterpolation::hold: key.interpolation = KeyInterpolation::linear; break;
                    }
                    status = key.interpolation == KeyInterpolation::linear ? "Linear keys" :
                             key.interpolation == KeyInterpolation::smooth ? "Smooth keys" : "Held keys";
                }
            }
        }
        history.record(std::move(before));
        if (erase) { selectedKeys.clear(); status = "Deleted pose keys"; }
        scene.previewKey.reset();
        return true;
    };
    auto finishDuplicate = [&](bool commit, std::optional<MeshPoint> offset = {}) {
        const auto pending = *pendingDuplicate;
        pendingDuplicate.reset();
        if (!commit) {
            scene.objects.pop_back();
            selectNode(pending.source,false,false);
            return;
        }
        // Insertion and placement are one undoable edit, including keyboard step moves.
        // Reuse the requested offset on repeats to avoid compounding rounding errors.
        if (!offset) {
            const auto& pose = scene.objects.back().poses.front();
            offset.emplace();
            for (int i=0; i<3; ++i) (*offset)[i] = pose[12+i] - pending.origin[i];
        }
        duplicateOffset = offset;
        history.recordDuplicate(scene,pending.source);
    };
    auto recordSelectionTransform = [&](const SelectionTransform& edit) {
        if (!edit.changed(scene)) return;
        auto before = scene.objects;
        edit.restore(before);
        history.record(std::move(before));
        redraw = true;
    };
    auto endTransform = [&](bool commit) {
        snapDrag.marker.reset();
        if (selectionTransform) {
            if (commit) recordSelectionTransform(*selectionTransform);
            else selectionTransform->restore(scene.objects);
            selectionTransform.reset();
        } else if (pendingDuplicate) {
            finishDuplicate(commit);
        } else if (dragOriginalKey) {
            if (!commit) scene.previewKey = poseBeforeDrag;
            dragOriginalKey.reset();
        } else if (transformDragging) {
            const auto node = transformTarget();
            if (node != scene.objects.end()) {
                if (dragOriginalMesh) {
                    if (!commit) node->batches.swap(dragOriginalMesh->batches);
                    else if (meshDragChanged) {
                        auto before = scene.objects;
                        before[node - scene.objects.begin()].batches.swap(dragOriginalMesh->batches);
                        history.record(std::move(before));
                    }
                } else if (!commit) node->poses.swap(dragOriginal);
                else if (!interactivePause && node->poses != dragOriginal) {
                    auto before = scene.objects;
                    before[node - scene.objects.begin()].poses.swap(dragOriginal);
                    history.record(std::move(before));
                }
            }
        }
        gizmoDrag.reset();
        transformMode = rotationAxis = '\0';
        confirmBarTransform = false;
        transformButton = transformDragging = false;
        dragOriginal.clear();
        dragOriginalMesh.reset();
        meshDragChanged = false;
        status = scene.previewClip && poseMode && scene.previewKey ? "K to key the edited pose" : "";
        redraw = true;
    };
    auto pauseCurrentRun = [&] {
        run->clearRuleInput(frame);
        const auto world = scene.worldPoses(frame, &run->localOffsets);
        run->release(frame);
        leaveMeshEdit();
        panning = orbiting = false;
        interactivePause = Clock::now();
        for (size_t i = 0; i < scene.objects.size(); ++i) {
            if (!run->canRepose(i)) continue;
            auto& object = scene.objects[i];
            pausedPoses.push_back({i, std::move(object.poses), world[i], run->localOffsets[i]});
            object.poses = {world[i]};
            run->localOffsets[i] = identityMatrix;
        }
        if (selected >= 0 && !run->canRepose(static_cast<size_t>(selected))) selected = -1;
        groupSelected = false;
        secondarySelection.clear();
    };
    auto stepHistory = [&](bool redo) {
        if (pendingDuplicate) { endTransform(false); return; }
        closeClip();
        stripSelection=-1;
        if (transformMode) endTransform(false);
        auto name = selected < 0 ? std::string{} : scene.objects[selected].name;
        std::vector<std::pair<std::string, bool>> secondaryNames;
        for (const auto& [node, group] : secondarySelection)
            secondaryNames.emplace_back(scene.objects[node].name, group);
        const bool wasPoseEditing = poseMode;
        finishViewGesture();
        panning = orbiting = false;
        bool restored;
        try { restored = history.step(scene, nav, name, redo); }
        catch (const std::exception& error) { report(error.what()); return; }
        if (restored) {
            bodyBadgeNode=-1;
            resetTrackSelection();
            const auto it = std::find_if(scene.objects.begin(), scene.objects.end(),
                [&](const Object& node) { return node.name == name; });
            selected = name.empty() || it == scene.objects.end() ? -1 :
                       static_cast<int>(it - scene.objects.begin());
            if (selected < 0) {
                groupSelected = false;
                leaveMeshEdit();
            } else {
                poseMode = wasPoseEditing;
                for (const auto& entry : secondaryNames) {
                    const auto node = std::find_if(scene.objects.begin(), scene.objects.end(),
                        [&](const Object& object) { return object.name == entry.first; });
                    if (node != scene.objects.end() && node != it)
                        secondarySelection.emplace_back(static_cast<int>(node - scene.objects.begin()), entry.second);
                }
            }
            if (nav.focus && !nav.focus->node.empty() &&
                std::none_of(scene.objects.begin(), scene.objects.end(),
                    [&](const Object& node) { return node.name == nav.focus->node; }))
                nav.focus->node.clear();
            status = redo ? "Redid edit" : "Undid edit";
        } else {
            status = redo ? "Nothing to redo" : "Nothing to undo";
        }
        redraw = true;
    };
    auto usesAxisSteps = [&] {
        return rotationAxis && (transformMode == 'm' || transformMode == 'r');
    };
    auto confirmTransform = [&](bool pointer) {
        if (transformDragging || (rotationAngle.empty() && (pointer || pendingDuplicate || usesAxisSteps()))) {
            endTransform(true);
            return;
        }
        std::istringstream input(rotationAngle);
        input.imbue(std::locale::classic());
        float amount;
        if (!(input >> amount) || !input.eof() || !std::isfinite(amount)) {
            status = "Enter a numeric transform value";
            return;
        }
        try {
            applyKeyboardTransform(amount);
            endTransform(true);
        } catch (const std::exception& error) {
            report(error.what());
        }
    };
    auto transformPrompt = [&] {
        const char* label = transformMode == 'r' ? "Rotate by (deg)" : transformMode == 'm' ? "Move by (units)" : "Scale by (factor)";
        status = std::string(label) + (rotationAxis ? std::string(" ") + rotationAxis : "") +
                 ": " + rotationAngle + "_ | X/Y/Z axis";
        if (usesAxisSteps()) {
            status += transformMode == 'r' ? ", Left/Right turn, Up/Down double/halve " :
                                             ", Left/Right move, Up/Down double/halve ";
            status += bitgui::formatHudNumber(transformSteps[transformMode == 'r' ? 1 : 0]);
        }
        else status += ", Up/Down step";
        status += ", Enter apply, or left-drag";
        redraw = true;
    };
    auto projectName = [&]() -> fs::path {
        if (recovery.recovered()) return fs::u8path(path.stem().u8string() + " recovered.toyfix");
        return untitled ? fs::path("Untitled.toyfix") : path.filename();
    };
    auto chooseSceneDestination = [&] {
        if (choosingSceneSave) return;
        const auto suggested = untitled ? fs::current_path() / projectName() : path;
#ifdef __ANDROID__
        pickAndroidDocument(AndroidPicker::save,suggested.filename());
#elif defined(__linux__)
        pickerResult = saveAsDialog;
        scenePicker.emplace(window,suggested.parent_path(),std::vector<std::string>{".toyfix"},suggested.filename());
#else
        static int saveCode = saveAsDialog;
        static const SDL_DialogFileFilter filter[] = {{"ToyFix scene", "toyfix"}};
        SDL_ShowSaveFileDialog(saveDialogResult, &saveCode, window, filter, 1, suggested.u8string().c_str());
#endif
        choosingSceneSave = true;
    };
    auto prepareProject = [&](const DocumentRequest& request) -> std::unique_ptr<EditorProject> {
        try { return std::make_unique<EditorProject>(request); }
        catch (const std::exception& e) {
            remember(std::string("Open project | ") + e.what());
            showErrorBox(window, "Open project", e.what());
            redraw = true;
            return {};
        }
    };
    auto finishSwitch = [&](DocumentRequest request, std::unique_ptr<EditorProject> candidate = {}) {
        if (request.chooseTemplate) {
            choiceMenu = ChoiceMenu::newScene;
            placingClip = recordHud = false;
            transformMenu.emplace("New scene", std::vector<bitgui::NumericHudMenu::Row>{{"Empty scene"}, {"Stool"}, {"Zombie"}},
                                  "Up/Down choose   Enter open   Esc cancel");
            redraw = true;
        } else {
            if (!request.path.empty() && !candidate) {
                candidate = prepareProject(request);
                if (!candidate) return;
            }
            replacement = std::move(candidate);
            nextScene = std::move(request);
            running = false;
        }
    };
    auto updateProjectTitle = [&] {
        SDL_SetWindowTitle(window, ("Toyfix|" + projectName().stem().u8string()).c_str());
    };
    auto save = [&](fs::path destination = {}) {
        if (untitled && destination.empty()) throw std::runtime_error("Choose a project filename with Ctrl+S");
        // Save preserves the open format. Save As always makes a portable archive.
        const bool saveAs = !destination.empty();
        if (untitled && fs::exists(destination) && fs::equivalent(path, destination))
            throw std::runtime_error("Choose a filename outside the source template");
        if (!saveAs) destination = path;
        app.captureWindow(window);
        if (!saveAs && !isDirty()) {
            workspaceRoot = fs::absolute(path).parent_path();
            return;
        }
        // The worker may still be reading the current archive's working files.
        recovery.wait();
        scene.editor = editorState();
        const auto tracksToSave = scene.animationTracks();
        const auto materialTracksToSave = scene.materialTracks();
        const bool animationChanged = savedMaterialClips != scene.sequence.materialClips || savedClips != scene.clips || tracksToSave != savedTracks || materialTracksToSave != savedMaterialTracks;
        const bool recordingChanged = recordSetLoaded && scene.recordSet != savedRecordSet;
        if (saveAs || project.files.packed()) {
            const auto moved = project.files.savePacked(scene,destination,recordingChanged);
            if (!moved.paths.empty()) {
                renderer.relocateTextures(moved.paths);
                history.relocateAssets(moved);
            }
        } else
            saveSceneBundle(scene,destination,tracksToSave,animationChanged,recordingChanged);
        if (saveAs) {
            path = std::move(destination);
            scheme = SchemePreview(workingScene, scene.language == ProjectLanguage::legacy);
            untitled = false;
            updateProjectTitle();
        }
        workspaceRoot = fs::absolute(path).parent_path();
        savedRecordSet=scene.recordSet;
        savedClips = scene.clips;
        savedMaterialClips = scene.sequence.materialClips;
        savedTracks = tracksToSave;
        savedMaterialTracks = materialTracksToSave;
        savedEditor = scene.editor;
        history.markSaved();
        savedSettings = app;
        recovery.clear();
        status = "Saved " + path.filename().u8string();
        redraw = true;
    };
    auto collect = [&](const fs::path& directory) {
        Scene snapshot = scene;
        snapshot.editor = editorState();
        snapshot.settings.captureWindow(window);
        const auto output = collectProject(std::move(snapshot),workingScene,fs::absolute(directory).lexically_normal(),
                                           projectName(),
                                           recordSetLoaded && scene.recordSet != savedRecordSet);
        status = "Collected " + output.parent_path().filename().u8string() + "/" + output.filename().u8string();
        redraw = true;
        return output;
    };
    auto chooseCollectionFolder = [&] {
#ifdef __ANDROID__
        pickAndroidDocument(AndroidPicker::collect);
#elif defined(__linux__)
        pickerResult = collectDialog;
        scenePicker.emplace(window,workspaceRoot,std::vector<std::string>{});
#else
        static int code = collectDialog;
        SDL_ShowOpenFolderDialog(dialogResult,&code,window,workspaceRoot.u8string().c_str(),false);
#endif
    };
    auto requestSave = [&](bool saveAs) {
        if (untitled || saveAs) { chooseSceneDestination(); return; }
        try { save(); }
        catch (const std::exception& error) { report(error.what()); }
    };
    auto setSamples = [&](int count) {
        app.msaaSamples = renderer.msaa.select(count);
        status = "MSAA " + sampleLabel(app.msaaSamples);
        redraw = true;
    };
    auto stopInlineEdit = [&] {
        if (!inlineEdit) return;
        SDL_StopTextInput(window);
        inlineEdit.reset();
        status.clear();
        redraw = true;
    };
    auto startInlineEdit = [&](EditTarget target, std::string value, int at = 0, int row = -1,
                               std::string material = {}) {
        if (!overlayFonts.hasFont()) {
            status = "A BDF font is required for inline editing";
            redraw = true;
            return;
        }
        if (target != EditTarget::frameRate && target != EditTarget::resolution && target != EditTarget::dimensions && target != EditTarget::gridCenter && target != EditTarget::nodeTransform && target != EditTarget::worldSpeed && target != EditTarget::transformStep && target != EditTarget::timelineMove && target != EditTarget::materialValue && target != EditTarget::lightValue && target != EditTarget::uv && !SDL_StartTextInput(window)) {
            report(SDL_GetError());
            redraw = true;
            return;
        }
        const auto size = value.size();
        inlineEdit = InlineEdit{std::move(value), size, target, at, row, std::move(material),
                                target != EditTarget::name};
        if (target != EditTarget::name) playing = false;
        scrubbing = panning = orbiting = false;
        status = target == EditTarget::name ? "Rename node | Enter confirm, Esc cancel" :
            target == EditTarget::clipName ? "Name the new clip" : "Type an absolute frame | Enter confirm, Esc cancel";
        redraw = true;
    };
    auto clipSource = [&](const std::string& name, int target) -> ClipPlacement {
        if (scene.sequence.takes.count(name) || scene.sequence.materialClips.count(name)) return {name,{},0};
        if (target<0) throw std::runtime_error("Select a target node");
        const auto& node=scene.objects.at(target);
        return {name,node.bindingName(),0};
    };
    auto createClip = [&](const std::string& name, const std::string& material = std::string{}) {
        if (name.empty() || name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos)
            throw std::runtime_error("Use letters, digits, underscores or hyphens for a clip name");
        if (scene.hasClip(name)) throw std::runtime_error("Clip name already exists");
        if (!material.empty()) {
            if (!scene.materials.count(material) || scene.materials.at(material).properties.empty())
                throw std::runtime_error("Material has no editable properties");
            history.record(scene.objects,-1,{}, {}, {},scene.sequence);
            scene.sequence.materialClips.emplace(name, MaterialClip{material,{}});
            openSource({name,{},0});
            return;
        }
        auto source=clipSource(name,selected);
        AnimationClip clip;
        clip.owner=source.node;
        clip.channels=7;
        clip.keys.emplace_back();
        history.record(scene.objects,-1,{}, {}, {}, {},scene.clips);
        scene.clips.emplace(name,std::move(clip));
        openSource(source);
    };
    auto confirmClipName = [&] {
        try {
            createClip(inlineEdit->text, inlineEdit->material);
            stopInlineEdit();
        } catch (const std::exception& error) { report(error.what()); }
    };
    auto currentClipChoice = [&]() -> const ClipChoice& {
        return clipChoices.at(pressedClipRow.value_or(transformMenu->choiceIndex()));
    };
    auto chooseClip = [&](bool place, int at) {
        const auto choice=currentClipChoice();
        const auto& name=choice.name;
        transformMenu.reset();
        placingClip=false;
        pressedClipRow.reset(); clipPress.reset(); clipDrop.reset();
        try {
            if (choice.kind==ClipKind::create || choice.kind==ClipKind::createMaterial) {
                startInlineEdit(EditTarget::clipName, "", 0, -1, choice.kind==ClipKind::createMaterial ? scene.objects.at(choice.node).material : "");
                status="Name the new clip | Enter create | Esc cancel";
            } else if (choice.kind==ClipKind::skin) {
                auto skin=skinClipRange(scene,choice);
                if (place) {
                    if (at+skin.lastFrame>last) throw std::runtime_error("Character clip exceeds the movie timeline");
                    skin.firstFrame=at; skin.lastFrame+=at;
                    history.record(scene.objects);
                    scene.objects[choice.node].skinPlacement=skin;
                    refreshTracks();
                    auto placed = std::find_if(strips.begin(), strips.end(), [&](const TimelineStrip& strip) {
                        return strip.source == StripSource::skin && strip.index == choice.node;
                    });
                    if (placed != strips.end()) stripSelection = static_cast<int>(placed - strips.begin());
                    status="Placed "+name;
                } else {
                    arrangementFrame=frame; arrangementView=timelineView;
                    previewSkin=skin; previewSkinNode=choice.node; trackScroll=0;
                    timelineView.first=0; timelineView.span=std::min(last,std::max(1,skin.lastFrame));
                    refreshTracks(); seek(0); status="CLIP | "+name+" | Esc movie";
                }
            } else if (place) placeClip(name,choice.node,at);
            else openSource(clipSource(name,choice.node));
        } catch (const std::exception& error) { report(error.what()); }
        redraw=true;
    };
    auto editFrameNumber = [&](EditTarget target, int at, int row = -1, std::string material = {}) {
        startInlineEdit(target, std::to_string(scene.start + at), at, row, std::move(material));
    };
    auto changeClipKeys = [&](MaterialKeys keys) {
        auto& clip = *activeMaterialClip();
        if (keys == clip.keys) return;
        auto before = scene.sequence;
        clip.keys.swap(keys);
        try { scene.validateSequence(); }
        catch (...) { clip.keys.swap(keys); throw; }
        history.record(scene.objects,-1,{}, {}, {},std::move(before));
        scene.syncSequenceMaterials();
        redraw = true;
    };
    auto removePropertyKey = [&] {
        auto keys = activeMaterialClip()->keys;
        auto at = keys.find(frame);
        if (at == keys.end() || !at->second.erase(activeProperty())) return;
        if (at->second.empty()) keys.erase(at);
        changeClipKeys(std::move(keys));
    };
    auto retimeProperty = [&](int from, int to) {
        if (from == to) return;
        auto keys = activeMaterialClip()->keys;
        const auto property = activeProperty();
        if (to < 0 || to > last || !keys.count(from) || !keys.at(from).count(property)) return;
        if (keys[to].count(property)) throw std::runtime_error("Property already keyed at that frame");
        keys[to][property] = keys.at(from).at(property);
        keys.at(from).erase(property);
        if (keys.at(from).empty()) keys.erase(from);
        changeClipKeys(std::move(keys));
        seek(to);
    };
    auto changeMaterialProperty = [&](const std::string& name, const std::string& property,
                                      MaterialValue value, std::optional<int> at) {
        auto found = scene.materials.find(name);
        if (found == scene.materials.end()) throw std::runtime_error("Unknown material: " + name);
        auto material = found->second;
        value.image=material.imageSlot(property);
        if (value.image) validateImageId(scene.images,value.values[0]);
        if (at && activeMaterialClip()) {
            auto& clip = *activeMaterialClip();
            if (clip.material != name) throw std::runtime_error("Clip targets a different material");
            material.setProperty(property,value);
            auto keys = clip.keys;
            keys[*at][property] = value;
            changeClipKeys(std::move(keys));
            return;
        }
        material.setProperty(property, value, at);
        if (material.properties != found->second.properties || material.keys != found->second.keys) {
            history.record(scene.objects, -1, scene.materials);
            found->second = std::move(material);
            redraw = true;
        }
    };
    auto formatMaterialValue = [](const MaterialValue& value) {
        std::string formatted;
        for (int i = 0; i < value.components; ++i) {
            if (i) formatted += ", ";
            char number[32];
            const auto result = std::to_chars(number, number + sizeof(number), value.values[i]);
            formatted.append(number, result.ptr);
        }
        return formatted;
    };
    auto materialKeysForEdit = [&](const std::string& name) -> const MaterialKeys& {
        if (auto clip = activeMaterialClip()) return clip->keys;
        return scene.materials.at(name).keys;
    };
    auto componentHint = [&] {
        const auto& edit = *inlineEdit;
        status = "Enter apply | Esc cancel";
        if (edit.fields->size() > 1) status += " | Tab next, Shift+Tab previous";
        if (edit.offersColorPicker()) status += " | C color picker";
        if (edit.target == EditTarget::materialValue && edit.frame >= 0 && !activeMaterialClip() &&
            materialKeysForEdit(edit.material).at(edit.frame).size() > 1)
            status += " | Up/Down choose property";
    };
    auto loadComponentValue = [&](const std::string& property, const MaterialValue& value) {
        auto& edit = *inlineEdit;
        edit.property = property;
        const bool color = edit.target == EditTarget::lightValue ||
            (edit.target == EditTarget::materialValue && (SDL_strcasestr(property.c_str(),"color") ||
             SDL_strcasestr(property.c_str(),"tint") || SDL_strcasestr(property.c_str(),"albedo")));
        const char* labels = edit.target == EditTarget::uv ? "UV" :
            edit.target == EditTarget::dimensions && value.components == 2 ? "XZ" : color ? "RGBA" : "XYZW";
        std::vector<bitgui::NumberFields::Field> fields;
        for (int i = 0; i < value.components; ++i) {
            std::string label = value.components == 1 ? "Value" : std::string(1,labels[i]);
            if (edit.target == EditTarget::resolution) label = i == 0 ? "Width" : "Height";
            fields.emplace_back(label, value.values[i]);
        }
        const bool picker = value.components >= 3 && edit.target != EditTarget::dimensions && edit.target != EditTarget::gridCenter;
        edit.fields.emplace(property,std::move(fields),picker ? "Color picker (C)" : "");
        componentHint();
        redraw = true;
    };
    auto materialKeyForEdit = [&]() -> std::optional<MaterialKeySelection> {
        if (editStrip < 0 || strips.at(editStrip).source != StripSource::material) return {};
        const auto& name = strips.at(editStrip).name;
        const auto& keys = scene.materials.at(name).keys;
        // A movie material strip has one lane. Keyboard scrubbing can reach a
        // key without the pointer selection made by clicking its diamond.
        if (selectedMaterialKey && selectedMaterialKey->material == name && keys.count(selectedMaterialKey->frame))
            return selectedMaterialKey;
        if (keys.count(frame)) return MaterialKeySelection{name,frame,0};
        return {};
    };
    auto editMaterialValue = [&](const MaterialKeySelection& selection, std::string property = {}) {
        const auto& key = materialKeysForEdit(selection.material).at(selection.frame);
        if (key.empty()) return;
        startInlineEdit(EditTarget::materialValue, {}, selection.frame, selection.row, selection.material);
        if (inlineEdit) {
            if (property.empty()) property = activeMaterialClip() ? activeProperty() : key.begin()->first;
            loadComponentValue(property,key.at(property));
        }
    };
    auto cycleMaterialProperty = [&](bool next) {
        const auto& edit = *inlineEdit;
        if (edit.frame<0 || activeMaterialClip()) return;
        const auto& key = materialKeysForEdit(edit.material).at(edit.frame);
        if (key.size() < 2) return;
        auto property = key.find(edit.property);
        if (next) {
            if (++property == key.end()) property = key.begin();
        } else {
            if (property == key.begin()) property = key.end();
            --property;
        }
        loadComponentValue(property->first, property->second);
    };
    auto readComponentValues = [&](bool reportError = true) -> std::optional<MaterialValue> {
        auto& edit = *inlineEdit;
        MaterialValue value;
        value.components = static_cast<int>(edit.fields->size());
        for (int i = 0; i < value.components; ++i) {
            auto number = edit.fields->number(i);
            if (!number) {
                if (reportError) {
                    report("Enter a number for " + std::string(edit.fields->label(i)));
                    edit.fields->focus(i);
                    redraw = true;
                }
                return {};
            }
            value.values[i] = *number;
        }
        return value;
    };
    auto openColorPicker = [&] {
        if (auto value = readComponentValues()) {
            inlineEdit->picker.emplace(bitgui::PickerValue{value->components, value->values}, scene.palette);
            status = "M HSV/RGB | Arrows adjust | Space use swatch, S store, Del clear | Enter apply";
            redraw = true;
        }
    };
    auto draftLight = [&](bool reportError) -> std::optional<Light> {
        const auto& edit = *inlineEdit;
        if (selected < 0 || !scene.objects.at(selected).light ||
            scene.objects[selected].name != edit.nodeName) return {};
        auto light = *scene.objects[selected].light;
        auto value = readComponentValues(reportError);
        if (!value) return {};
        if (edit.picker) value->values = edit.picker->value.values;
        if (value->components == 3) {
            std::copy_n(value->values.begin(), 3, light.color.begin());
            for (float channel : light.color) {
                if (channel >= 0 && channel <= 1) continue;
                if (reportError) report("Light color channels range from 0 to 1");
                return {};
            }
        } else {
            light.intensity = value->values[0];
            if (light.intensity < 0) {
                if (reportError) report("Light intensity must be zero or greater");
                return {};
            }
        }
        return light;
    };
    auto confirmPropertyValue = [&] {
        auto& edit = *inlineEdit;
        if (edit.target == EditTarget::lightValue) {
            auto light = draftLight(true);
            if (!light) { redraw = true; return; }
            auto& current = *scene.objects[selected].light;
            if (current.color != light->color || current.intensity != light->intensity) {
                history.record(scene.objects);
                current = *light;
            }
            stopInlineEdit();
            return;
        }
        auto value = edit.picker ? std::optional<MaterialValue>(MaterialValue{edit.picker->value.components, edit.picker->value.values}) : readComponentValues();
        if (!value) return;
        try {
            changeMaterialProperty(edit.material, edit.property, *value, edit.frame<0 ? std::nullopt : std::optional<int>(edit.frame));
        } catch (const std::exception& error) {
            report(error.what());
            return;
        }
        const auto property = edit.property;
        stopInlineEdit();
        status = "Updated " + property;
    };
    auto setSwatch = [&](size_t slot, std::optional<Swatch> color) {
        if (scene.palette.at(slot)==color) return;
        history.recordPalette(scene);
        scene.palette[slot]=color;
        redraw=true;
    };
    auto pickerAction = [&](bitgui::ColorPicker::Action action) {
        const auto& picker=*inlineEdit->picker;
        if (action==bitgui::ColorPicker::Action::apply) confirmPropertyValue();
        else if (action==bitgui::ColorPicker::Action::cancel) {
            inlineEdit->picker.reset();
            componentHint();
        } else if (action==bitgui::ColorPicker::Action::store) {
            auto color=picker.value.values;
            if (picker.value.components==3) color[3]=1;
            setSwatch(picker.slot,color);
        } else if (action==bitgui::ColorPicker::Action::clear) setSwatch(picker.slot,{});
    };
    std::string textureMaterial, textureSlot;
    std::optional<int> textureFrame;
    std::vector<int> textureIds;
    std::vector<std::string> textureSlots;
    auto addImage = [&](const fs::path& input) {
        auto catalog=scene.images;
        const int id=registerImagePath(catalog,input);
        if (scene.images.count(id)) return id;
        renderer.prepareTexture(catalog.at(id));
        history.recordImages(scene);
        scene.images.swap(catalog);
        redraw=true;
        return id;
    };
    auto imageLabel = [&](int id) -> std::string {
        if (!id) return "Default";
        if (id==-1) return "None";
        auto it=scene.images.find(id);
        return std::to_string(id)+"  "+(it==scene.images.end() ? "Missing image" : it->second.filename().u8string());
    };
    auto chooseImage = [&] {
        textureIds={0,-1};
        for (const auto& entry : scene.images) textureIds.push_back(entry.first);
        std::vector<bitgui::NumericHudMenu::Row> rows;
        for (int id : textureIds) rows.emplace_back(imageLabel(id));
        rows.emplace_back("Register image...");
        auto& mat=scene.materials.at(textureMaterial);
        auto value=mat.properties.at(textureSlot);
        if (textureFrame && activeMaterialClip()) {
            auto keys=sampleMaterialKeys(activeMaterialClip()->keys,*textureFrame);
            if (keys.count(textureSlot)) value=keys.at(textureSlot);
        }
        transformMenu.emplace(textureSlotLabel(mat, textureSlot),std::move(rows),"Up/Down choose   Enter assign   Esc cancel");
        transformMenu->highlight(imageLabel(int(value.values[0])));
        choiceMenu=ChoiceMenu::textureImages;
        placingClip=false;
        redraw=true;
    };
    auto openTextureSlots = [&] {
        textureFrame.reset();
        if (selected<0 || scene.objects[selected].batches.empty() ||
            !scene.materials.count(scene.objects[selected].material)) {
            status="Assign a project material to the active mesh first"; return;
        }
        textureMaterial=scene.objects[selected].material;
        const auto& mat=scene.materials.at(textureMaterial);
        textureSlots.clear();
        if (mat.shaderPath.empty()) textureSlots.assign(phongMaps.begin(),phongMaps.end());
        else for (const auto& [name,value] : mat.properties)
            if (name.rfind("toyfixImage_",0)==0) textureSlots.push_back(name);
        if (textureSlots.empty()) { status="This shader has no image inputs"; return; }
        std::vector<bitgui::NumericHudMenu::Row> rows;
        for (const auto& slot : textureSlots)
            rows.emplace_back(textureSlotLabel(mat, slot)+"   "+imageLabel(int(mat.properties.at(slot).values[0])));
        transformMenu.emplace("Material textures",std::move(rows),"Up/Down choose   Enter edit   Esc cancel");
        choiceMenu=ChoiceMenu::textureSlots;
        placingClip=false;
    };
    auto editClipProperty = [&](bool insert) {
        auto& clip = *activeMaterialClip();
        const auto property = activeProperty();
        if (property.empty()) return;
        if (scene.materials.at(clip.material).imageSlot(property)) {
            if (!insert && (!clip.keys.count(frame) || !clip.keys.at(frame).count(property))) {
                status="Press K to key this texture slot"; return;
            }
            textureFrame=frame;
            textureMaterial=clip.material;
            textureSlot=property;
            chooseImage();
            return;
        }
        if (!clip.keys.count(frame) || !clip.keys.at(frame).count(property)) {
            if (!insert) { status="Press K to key this property"; return; }
            auto value = scene.materials.at(clip.material).sampleForSceneFrame(frame).at(property);
            startInlineEdit(EditTarget::materialValue,{},frame,propertyRow-trackScroll,clip.material);
            if (inlineEdit) loadComponentValue(property,value);
            return;
        }
        editMaterialValue({clip.material,frame,propertyRow-trackScroll});
    };
    using CornerAddress = std::pair<size_t,size_t>;
    std::vector<CornerAddress> uvCorners;
    CornerAddress uvCorner;
    auto uvTile=[](int width,int height) {
        int side=std::max(1,std::min({220,width-24,height/2-36}));
        return Viewport{(width-side)/2,height/2+22,side,side};
    };
    auto setUv = [&](int node, CornerAddress address, float u, float v) {
        if (!std::isfinite(u) || !std::isfinite(v)) throw std::runtime_error("Expected finite U and V");
        auto changed=scene.objects.at(node);
        auto& corner=changed.batches.at(address.first).vertices.at(address.second);
        if (corner.uv[0]==u && corner.uv[1]==v) return;
        corner.uv[0]=u;
        corner.uv[1]=v;
        renderer.prepareMesh(changed);
        history.record(scene.objects);
        scene.objects[node]=std::move(changed);
        redraw=true;
    };
    auto openDimensions = [&] {
        if (!canSizePrimitive()) {
            status = "Select the most recently added primitive before editing its vertices";
            redraw = true;
            return;
        }
        const auto& primitive = *createdPrimitive;
        startInlineEdit(EditTarget::dimensions, {}, -1);
        if (!inlineEdit) return;
        const auto& size = primitive.size;
        MaterialValue dimensions{3,{size[0],size[1],size[2]}};
        if (primitive.flat()) dimensions = MaterialValue{2,{size[0],size[2]}};
        loadComponentValue("Local dimensions",dimensions);
    };
    auto setNodeTransform = [&](int index, const NodeTransform& current, const AnimationKey& next) {
        auto& node = scene.objects.at(index);
        const auto& base = node.poses.empty() ? identityMatrix : node.poses.front();
        auto pose = current.updated(base,next);
        if (pose == base) return;
        // A camera or a descendant camera needs an invertible world pose.
        auto before = scene.objects;
        node.poses.assign(1,pose);
        try {
            const auto world = scene.worldPoses(frame);
            for (size_t i = 0; i < world.size(); ++i) {
                if (!std::all_of(world[i].begin(),world[i].end(),[](float v){ return std::isfinite(v); }))
                    throw std::runtime_error("Transform exceeds the numeric range");
                if (scene.objects[i].isCamera()) inverseAffine(world[i]);
            }
        } catch (...) {
            scene.objects.swap(before);
            throw;
        }
        history.record(std::move(before));
        redraw = true;
    };
    auto transformNumber = [](float n) {
        // Hide roundoff from recovering angles and lengths from a float matrix.
        constexpr int displayDigits = 6;
        char buffer[32];
        auto text = std::to_chars(buffer,buffer+sizeof(buffer),n,std::chars_format::general,displayDigits);
        return std::string(buffer,text.ptr);
    };
    auto xyz = [&](const MeshPoint& v) {
        return transformNumber(v[0]) + ", " + transformNumber(v[1]) + ", " + transformNumber(v[2]);
    };
    auto sizeSummary = [&](const NodeTransform& transform, const MeshPoint& scale) {
        auto size = transform.scaledSize(scale);
        if (!size) return std::string{};
        return std::string(scene.objects.at(selected).skin ? "Bind size XYZ   " : "Scaled size XYZ   ") + xyz(*size);
    };
    auto draftSize = [&](const InlineEdit& edit) {
        if (!edit.transform || !edit.transform->meshSize) return std::string{};
        MeshPoint scale;
        constexpr int scaleStart = 6; // Position and rotation occupy the first two XYZ rows.
        for (int i = 0; i < 3; ++i) {
            auto n = edit.fields->number(scaleStart+i);
            if (!n || *n <= 0) return std::string("Scale must be positive");
            scale[i] = *n;
        }
        return sizeSummary(*edit.transform,scale);
    };
    auto transformSelection = [&](const AnimationKey& offset) {
        const auto nodes = selectedNodes();
        if (nodes.size() < 2) throw std::runtime_error("Select at least two objects");
        for (float scale : offset.scale)
            if (!(scale > 0)) throw std::runtime_error("Scale must be positive");
        const bool rotate = offset.rotate != MeshPoint{};
        const bool scale = offset.scale != MeshPoint{1,1,1};
        for (int node : nodes) {
            const auto& object = scene.objects[node];
            if (scene.controllingTake(object,frame,'m') || (rotate && scene.controllingTake(object,frame,'r')) ||
                (scale && scene.controllingTake(object,frame,'s')))
                throw std::runtime_error("A take controls " + object.name + " at this frame");
        }
        SelectionTransform edit(scene,nodes,frame);
        edit.apply(scene,animationMatrix(offset));
        recordSelectionTransform(edit);
    };
    auto movieSelection = [&] {
        return selected >= 0 && (!groupSelected || !secondarySelection.empty()) && !meshEdit &&
               editStrip < 0 && !scene.previewClip && !previewSkin;
    };
    auto openNodeTransform = [&] {
        if (!movieSelection() || transformMode || interactive) {
            report("Select objects on the movie timeline");
            return;
        }
        playing = false;
        const auto& node = scene.objects[selected];
        const auto title = node.name + (node.parent < 0 ? " | World" : " | Parent " + scene.objects[node.parent].name);
        const bool multiple = !secondarySelection.empty();
        const auto transform = multiple ? NodeTransform{} : nodeTransform(scene,selected,frame);
        const auto& pose = transform.values;
        if (!transform.readOnly.empty()) {
            projectNotes.emplace(title + " | Read only\n\nPosition XYZ   " + xyz(pose.translate) +
                "\nRotation XYZ (deg)   " + (transform.hasRotation ? xyz(pose.rotate) : "Unavailable") +
                "\nScale XYZ   " + xyz(pose.scale) + "\n" + sizeSummary(transform,pose.scale) +
                "\n\n" + transform.readOnly);
            redraw = true;
            return;
        }
        startInlineEdit(EditTarget::nodeTransform,{},-1);
        if (!inlineEdit) return;
        auto& edit = *inlineEdit;
        edit.nodeName = node.name;
        edit.transform = transform;
        std::vector<bitgui::NumberFields::Field> fields;
        for (const auto& vector : {pose.translate, pose.rotate, pose.scale})
            for (int i = 0; i < 3; ++i) fields.emplace_back(std::string(1,"XYZ"[i]),vector[i],transformNumber(vector[i]));
        edit.fields.emplace(multiple ? "Selection | World offsets about center" : "Absolute | " + title, std::move(fields));
        edit.fields->setRows({multiple ? "Move" : "Position", "Rotation (deg)", "Scale"});
        componentHint();
    };
    auto setResolution = [&](int width, int height) {
        if (width == scene.width && height == scene.height) return;
        // The H.264 encoder pads odd sizes for 4:2:0. Keep the requested frame exact.
        if (width <= 0 || height <= 0 || width > Scene::maxMovieDimension || height > Scene::maxMovieDimension ||
            width % 2 || height % 2)
            throw std::runtime_error("Use even pixel dimensions from 2 to " + std::to_string(Scene::maxMovieDimension));
        const int oldWidth = scene.width, oldHeight = scene.height;
        history.recordResolution(scene, width, height);
        // Keep vertical framing fixed, including sampled and off-axis projections.
        const float ratio = float(double(oldWidth) * height / (double(oldHeight) * width));
        auto resizeLens = [ratio](Matrix& lens) {
            for (int col = 0; col < 4; ++col) lens[4*col] *= ratio;
        };
        for (auto& camera : scene.cameras) resizeLens(camera.projection);
        for (auto& node : scene.objects)
            for (auto& lens : node.cameraProjections) resizeLens(lens);
        scene.width = width;
        scene.height = height;
        redraw = true;
    };
    auto applyComponentEdit = [&] {
        if (inlineEdit->transform) {
            auto& edit = *inlineEdit;
            if (selected < 0 || scene.objects[selected].name != edit.nodeName) { stopInlineEdit(); return; }
            AnimationKey next;
            size_t i = 0;
            for (auto vec : {&next.translate,&next.rotate,&next.scale}) {
                for (auto& n : *vec) {
                    auto value = edit.fields->number(i);
                    if (!value || (vec == &next.scale && *value <= 0)) {
                        edit.fields->focus(i);
                        report(!value ? "Enter a finite number" : "Scale must be positive");
                        return;
                    }
                    n = *value;
                    ++i;
                }
            }
            try {
                if (secondarySelection.empty()) setNodeTransform(selected,*edit.transform,next);
                else transformSelection(next);
                stopInlineEdit();
            } catch (const std::exception& error) { report(error.what()); }
            return;
        }
        if (inlineEdit->target == EditTarget::resolution) {
            const auto value = readComponentValues();
            if (!value) return;
            try {
                for (int i = 0; i < 2; ++i) {
                    const float n = value->values[i];
                    if (n < 1 || n > Scene::maxMovieDimension || n != std::floor(n))
                        throw std::runtime_error("Enter whole pixel dimensions up to " + std::to_string(Scene::maxMovieDimension));
                }
                setResolution(int(value->values[0]), int(value->values[1]));
                stopInlineEdit();
            } catch (const std::exception& error) { report(error.what()); }
            return;
        }
        if (inlineEdit->target == EditTarget::gridCenter) {
            if (auto value = readComponentValues()) {
                std::copy_n(value->values.begin(),3,grid.center.begin());
                stopInlineEdit();
            }
            return;
        }
        if (inlineEdit->target == EditTarget::dimensions) {
            if (!canSizePrimitive()) { stopInlineEdit(); return; }
            const auto value = readComponentValues();
            if (!value) return;
            auto& primitive = *createdPrimitive;
            auto size = primitive.size;
            size[0] = value->values[0];
            size[2] = value->values[primitive.flat() ? 1 : 2];
            if (!primitive.flat()) size[1] = value->values[1];
            if (size != primitive.size) {
                try {
                    auto updated = scene.objects.at(selected);
                    auto geometry = primitiveGeometry(primitive.kind,size);
                    updated.batches.front().vertices = std::move(geometry.vertices);
                    renderer.prepareMesh(updated);
                    history.record(scene.objects);
                    scene.objects[selected] = std::move(updated);
                    primitive.size = size;
                    primitive.geometry = scene.objects[selected].batches.front().gpuVertices;
                } catch (const std::exception& e) { report(e.what()); return; }
            }
            stopInlineEdit();
            return;
        }
        if (inlineEdit->target == EditTarget::materialValue || inlineEdit->target == EditTarget::lightValue) {
            confirmPropertyValue();
        } else if (auto uv = readComponentValues()) {
            try {
                setUv(selected, uvCorner, uv->values[0], uv->values[1]);
                stopInlineEdit();
            } catch (const std::exception& error) { report(error.what()); }
        }
    };
    auto componentAction = [&](bitgui::NumberFields::Action action) {
        using Action = bitgui::NumberFields::Action;
        if (action == Action::accept) applyComponentEdit();
        else if (action == Action::cancel) stopInlineEdit();
        else if (action == Action::option) openColorPicker();
        else componentHint();
        redraw = true;
    };
    auto openUvCorners = [&] {
        if (vertexOverlay.selection.empty()) { status="Select vertices to edit UVs"; redraw=true; return; }
        uvCorners.clear();
        std::vector<bitgui::NumericHudMenu::Row> rows;
        const auto& batches=scene.objects.at(selected).batches;
        for (size_t b=0;b<batches.size();++b) {
            int face=0;
            batches[b].eachFace([&](size_t offset,int count) {
                ++face;
                for (int c=0;c<count;++c) {
                    const auto& vertex=batches[b].vertices[offset+c];
                    if (!vertexOverlay.selection.count(vertex.point)) continue;
                    uvCorners.emplace_back(b,offset+c);
                    rows.emplace_back("Batch "+std::to_string(b+1)+" face "+std::to_string(face)+" corner "+
                        std::to_string(c+1)+"   "+bitgui::formatHudNumber(vertex.uv[0])+", "+bitgui::formatHudNumber(vertex.uv[1]));
                }
            });
        }
        if (rows.empty()) return;
        choiceMenu=ChoiceMenu::uvCorners;
        placingClip=false;
        transformMenu.emplace("Vertex UVs",std::move(rows),"Up/Down choose corner   Enter edit   Esc close");
        redraw=true;
    };
    auto runMenuAction = [&](bitgui::CalloutRow source, const std::function<void()>& action) {
        try {
            if (action) action();
            if (transformMenu) transformMenu->anchorTo(source);
            if (bodyEditor) bodyEditor->menuSource = source;
        } catch (const std::exception& error) { report(error.what()); }
        redraw = true;
    };
    auto confirmObjectChoice = [&] {
        const auto source = transformMenu->selectedBounds();
        if (choiceMenu == ChoiceMenu::toolbar || choiceMenu == ChoiceMenu::videoCheck) {
            auto apply = toolbarMenuItems.at(transformMenu->choiceIndex()).second;
            transformMenu.reset();
            toolbarMenuItems.clear();
            runMenuAction(source,apply);
            return;
        }
        if (choiceMenu == ChoiceMenu::msaa) {
            setSamples(renderer.msaa.supported().at(transformMenu->choiceIndex()));
            transformMenu.reset();
            redraw = true;
            return;
        }
        const auto row=transformMenu->choiceIndex();
        const std::string kind(transformMenu->choice());
        transformMenu.reset();
        if (choiceMenu == ChoiceMenu::newScene) {
            finishSwitch(newDocument(kind == "Zombie" ? "zombie" : kind == "Stool" ? "studio-stool" : "empty"));
            return;
        }
        try {
            if (choiceMenu == ChoiceMenu::uvCorners) {
                uvCorner=uvCorners.at(row);
                const auto& vertex=scene.objects.at(selected).batches.at(uvCorner.first).vertices.at(uvCorner.second);
                startInlineEdit(EditTarget::uv,{},-1);
                if (inlineEdit) loadComponentValue("UV",{2,{vertex.uv[0],vertex.uv[1]}});
                status="Tap the tile to place this corner, or edit U and V";
                return;
            }
            if (choiceMenu == ChoiceMenu::baseProperty) {
                const auto& material=scene.objects.at(selected).material;
                startInlineEdit(EditTarget::materialValue,{},-1,-1,material);
                if(inlineEdit) loadComponentValue(kind,scene.materials.at(material).properties.at(kind));
                return;
            }
            if (choiceMenu == ChoiceMenu::textureSlots) {
                textureSlot=textureSlots.at(row);
                runMenuAction(source,chooseImage);
                return;
            }
            if (choiceMenu == ChoiceMenu::textureImages) {
                if (row==textureIds.size()) {
#ifdef __ANDROID__
                    pickAndroidDocument(AndroidPicker::image);
#else
                    static int code=imageDialog;
                    static SDL_DialogFileFilter filters[]={{"Texture images","png;jpg;jpeg;ppm"}};
                    SDL_ShowOpenFileDialog(dialogResult,&code,window,filters,1,nullptr,false);
#endif
                } else changeMaterialProperty(textureMaterial,textureSlot,{1,{float(textureIds.at(row))}},textureFrame);
                return;
            }
            if (choiceMenu == ChoiceMenu::material) {
                if (selected < 0) throw std::runtime_error("Select a mesh to assign a material");
                assignMaterial(scene.objects[selected], kind);
                status = "Assigned " + kind;
                return;
            }
            if (std::find(primitiveNames.begin(), primitiveNames.end(), kind) != primitiveNames.end()) {
                addPrimitive(kind, {1, kind == "Torus" ? .3f : 1, 1},addParent);
                return;
            }
            if (kind == "Import FBX...") {
                importParent = addParent < 0 ? "" : scene.objects[addParent].name;
#ifdef __ANDROID__
                pickAndroidDocument(AndroidPicker::fbx);
#else
                static int code = fbxDialog;
                static const SDL_DialogFileFilter filters[] = {{"FBX scene", "fbx"}};
                SDL_ShowOpenFileDialog(dialogResult, &code, window, filters, 1, nullptr, false);
#endif
                return;
            }
            std::string name = kind;
            auto used = [&] {
                if (kind == "Material") return scene.materials.count(name) != 0;
                return std::any_of(scene.objects.begin(), scene.objects.end(),
                    [&](const Object& object) { return object.matchesSidecarName(name); });
            };
            for (int i = 2; used(); ++i) name = kind + "_" + std::to_string(i);
            if (kind == "Material") { addMaterial(name); status = "Created " + name; return; }
            if (kind == "Camera") { addCamera(name,addParent); return; }
            Object node;
            node.name = name;
            node.parent = addParent;
            node.poses = {identityMatrix};
            if(kind=="Spline") {
                addSpline(name,identityMatrix,{{-1.5f,0,0},{-.5f,0,-.75f},{.5f,0,-.75f},{1.5f,0,0}},addParent);
                return;
            }
            if(kind=="Spline point") {
                int root=selected;
                if(root>=0 && isSplinePoint(scene,root)) root=scene.objects[root].parent;
                if(root<0 || !scene.objects[root].spline) throw std::runtime_error("Select a spline or one of its points");
                node.name=scene.objects[root].name+"_Point";
                while(std::any_of(scene.objects.begin(),scene.objects.end(),[&](const Object& o){return o.matchesSidecarName(node.name);})) node.name+="_";
                node.parent=root;
                for(size_t j=0;j<scene.objects.size();++j) if(scene.objects[j].parent==root && isSplinePoint(scene,int(j)))
                    node.poses[0]=scene.objects[j].localPose(frame);
                node.poses[0][12]+=1; insertNode(std::move(node)); return;
            }
            if (kind == "Empty") { insertNode(std::move(node)); return; }
            auto& light = node.light.emplace();
            if (kind == "Directional") light.kind = LightKind::directional;
            if (kind == "Spot") light.kind = LightKind::spot;
            if (kind == "Area") light.kind = LightKind::area;
            node.poses[0][13] = 2;
            node.poses[0][14] = 2;
            addLight(std::move(node));
        } catch (const std::exception& error) { report(error.what()); }
        redraw = true;
    };
    auto selectMaterialKey = [&](const std::string& name, int at, int row) {
        selectedMaterialKey = MaterialKeySelection{name, at, row};
        editSelectedKey = [&, name, at, row] {
            editFrameNumber(EditTarget::materialKey, at, row, name);
        };
    };
    auto selectCameraCut = [&](int at) {
        selectedCut = at;
        editSelectedKey = [&, at] { editFrameNumber(EditTarget::cameraCut, at); };
    };
    auto moveMaterialKey = [&](const std::string& name, int from, int to) {
        auto& keys = scene.materials.at(name).keys;
        history.record(scene.objects, -1, scene.materials);
        auto key = keys.extract(from);
        key.key() = to;
        keys.insert(std::move(key));
    };
    auto moveCameraCut = [&](int from, int to) {
        auto& cuts = scene.cameraCuts;
        history.record(scene.objects, -1, {}, cuts);
        auto key = cuts.extract(from);
        key.key() = to;
        cuts.insert(std::move(key));
    };
    auto movePoseKeys = [&](int offset) {
        auto before = scene.objects;
        KeySelection moved;
        for (int node : tracks) {
            auto& keys = scene.objects[node].animation;
            for (auto& key : keys) {
                if (!selectedKeys.count({node, key.frame})) continue;
                key.frame += offset;
                moved.emplace(node, key.frame);
            }
            std::sort(keys.begin(), keys.end(), [](const auto& a, const auto& b) { return a.frame < b.frame; });
        }
        selectedKeys = std::move(moved);
        history.record(std::move(before));
    };
    auto setRenderRange = [&](const RenderRange& range) {
        if (!(range == scene.renderRange)) {
            history.record(scene.objects, -1, {}, {}, scene.renderRange);
            scene.renderRange = range;
        }
        status = "Render frames " + std::to_string(scene.start + range.first) + " to " +
            std::to_string(scene.start + range.last);
        redraw = true;
    };
    RenderRange bakeRange{};
    bool trackLocation=true,trackRotation=true;
    std::function<void()> showBakeMenu;
    auto bakePair = [&]() -> std::pair<int,int> {
        if(selected<0 || secondarySelection.size()!=1 || meshEdit || editStrip>=0)
            throw std::runtime_error("Bake needs one spline and one target selected in the movie");
        int a=selected,b=secondarySelection.front().first;
        if(scene.objects[a].spline==scene.objects[b].spline)
            throw std::runtime_error("Select exactly one spline and one non-spline target");
        return scene.objects[a].spline?std::make_pair(a,b):std::make_pair(b,a);
    };
    struct PathPreview {
        std::vector<Matrix> offsets;
        int target;
        Clock::time_point start;
        std::optional<int> scrub;
        int localFrame(double fps) const {
            if (scrub) return *scrub;
            double seconds = std::chrono::duration<double>(Clock::now() - start).count();
            return int(std::fmod(seconds * fps, offsets.size()));
        }
        void togglePlayback(double fps) {
            if (scrub) {
                auto elapsed = std::chrono::duration<double>(*scrub / fps);
                start = Clock::now() - std::chrono::duration_cast<Clock::duration>(elapsed);
                scrub.reset();
            } else scrub = localFrame(fps);
        }
    };
    std::optional<PathPreview> pathPreview;
    auto confirmFrameEdit = [&] {
        const auto& edit = *inlineEdit;
        int absolute;
        const int origin = edit.clipTime ? firstLocalFrame : scene.start;
        const auto parsed = std::from_chars(edit.text.data(), edit.text.data() + edit.text.size(), absolute);
        if (parsed.ec != std::errc{} || parsed.ptr != edit.text.data() + edit.text.size() ||
            absolute < origin || absolute > origin+last) {
            status = "Enter a frame from " + std::to_string(origin) + " to " + std::to_string(origin+last);
            redraw = true;
            return;
        }
        const int at = absolute - origin;
        if (at == edit.frame && edit.target!=EditTarget::bakeStart && edit.target!=EditTarget::bakeEnd) { stopInlineEdit(); return; }

        switch (edit.target) {
        case EditTarget::timelineMove:
            try { if (!edit.moveTo(at)) return; }
            catch (const std::exception& error) { report(error.what()); return; }
            break;
        case EditTarget::bakeStart:
        case EditTarget::bakeEnd:
            (edit.target==EditTarget::bakeStart?bakeRange.first:bakeRange.last)=at;
            stopInlineEdit(); showBakeMenu(); return;
        case EditTarget::rangeStart:
        case EditTarget::rangeEnd: {
            auto range = scene.renderRange;
            (edit.target == EditTarget::rangeStart ? range.first : range.last) = at;
            if (range.first > range.last) {
                report("Render start must be at or before render end");
                redraw = true;
                return;
            }
            stopInlineEdit();
            setRenderRange(range);
            return;
        }
        case EditTarget::poseKey:
            if (!canMovePoseKeys(scene, selectedKeys, at - edit.frame, last)) {
                status = "Keys would collide or leave the scene range";
                redraw = true;
                return;
            }
            movePoseKeys(at - edit.frame);
            break;
        case EditTarget::materialKey: {
            auto& keys = scene.materials.at(edit.material).keys;
            if (keys.count(at)) {
                report("A material key already exists at that frame");
                redraw = true;
                return;
            }
            moveMaterialKey(edit.material, edit.frame, at);
            break;
        }
        case EditTarget::cameraCut: {
            auto& cuts = scene.cameraCuts;
            if (cuts.count(at)) {
                report("A camera cut already exists at that frame");
                redraw = true;
                return;
            }
            moveCameraCut(edit.frame, at);
            break;
        }
        case EditTarget::frameRate:
        case EditTarget::resolution:
        case EditTarget::dimensions:
        case EditTarget::gridCenter:
        case EditTarget::nodeTransform:
        case EditTarget::worldSpeed:
        case EditTarget::transformStep:
        case EditTarget::uv:
        case EditTarget::clipName:
        case EditTarget::name:
        case EditTarget::lightValue:
        case EditTarget::materialValue:
            return;
        }
        stopInlineEdit();
        seek(at);
        status = "Moved to frame " + std::to_string(absolute);
    };
    auto setFrameRate = [&](const std::string& text) {
        std::istringstream input(text);
        input.imbue(std::locale::classic());
        double rate;
        if (!(input >> rate) || !(input >> std::ws).eof())
            throw std::runtime_error("Enter a frame rate in frames per second");
        history.changeFrameRate(scene, rate);
        playing = false;
        redraw = true;
    };
    auto numericPadAction = [&](bitgui::NumberPad::Action action) {
        if (action == bitgui::NumberPad::Action::cancel) stopInlineEdit();
        else if (action == bitgui::NumberPad::Action::accept) {
            if (inlineEdit->target == EditTarget::frameRate) {
                try {
                    const auto& text = inlineEdit->pad->value();
                    if (text != inlineEdit->text) setFrameRate(text);
                    stopInlineEdit();
                } catch (const std::exception& error) { report(error.what()); }
            } else if (inlineEdit->target == EditTarget::worldSpeed) {
                const auto speed = inlineEdit->pad->number();
                if (speed && *speed > 0 && *speed <= 1) {
                    if (bitgui::formatHudNumber(*speed) != inlineEdit->text) app.physicsSpeed = *speed;
                    stopInlineEdit();
                } else report("Enter a speed greater than 0 and at most 1");
            } else if (inlineEdit->target == EditTarget::transformStep) {
                const auto value = inlineEdit->pad->number();
                if (value && *value > 0) {
                    transformSteps.at(inlineEdit->row) = *value;
                    stopInlineEdit();
                } else status = "Enter a positive transform step";
            } else {
                inlineEdit->text = inlineEdit->pad->value();
                confirmFrameEdit();
            }
        }
        redraw = true;
    };
    auto startTimelineMove = [&](int from, bool local, std::function<bool(int)> move) {
        startInlineEdit(EditTarget::timelineMove, {}, from);
        if (!inlineEdit) return;
        auto& edit = *inlineEdit;
        edit.clipTime = local;
        edit.moveTo = std::move(move);
        edit.pad.emplace(float(from+(local ? firstLocalFrame : scene.start)));
        status = local ? "Move to clip frame" : "Move to movie frame";
    };
    auto renameSelected = [&](const std::string& name) {
        auto& node = scene.objects[selected];
        if (name.find_first_not_of(" \t") == std::string::npos) {
            throw std::runtime_error("Enter a node name");
        } else if (name == node.name) {
            return;
        } else if (!validNewNodeName(name)) {
            throw std::runtime_error("Node names cannot contain spaces");
        } else if (std::any_of(scene.objects.begin(), scene.objects.end(), [&](const Object& other) {
            return &other != &node && other.matchesSidecarName(name);
        })) {
            throw std::runtime_error("That node name is already in use");
        } else {
            auto before = scene.objects;
            if (node.sidecarName.empty()) node.sidecarName = node.name;
            else if (name == node.sidecarName) node.sidecarName.clear();
            if (nav.focus && nav.focus->node == node.name) nav.focus->node = name;
            auto cuts = scene.cameraCuts;
            if (node.isCamera())
                for (auto& cut : scene.cameraCuts)
                    if (cut.second == node.name) cut.second = name;
            node.name = name;
            history.record(std::move(before), selected, {}, std::move(cuts));
        }
        redraw = true;
    };
    auto confirmNameEdit = [&] {
        try {
            renameSelected(inlineEdit->text);
            stopInlineEdit();
        } catch (const std::exception& e) { report(e.what()); }
        redraw = true;
    };
    auto browseFolder = [&](const fs::path& folder, bool setRoot) {
        try {
            bitgui::WorkspaceNavigator listing;
            listing.read(folder, [](const fs::path& item) {
                return SDL_strcasecmp(item.extension().u8string().c_str(), ".toyfix") == 0 || isFbxFile(item);
            });
            files = std::move(listing);
            navigator.emplace();
            navigator->refresh(files->model());
            if (setRoot) workspaceRoot = files->folder();
            fileSearch = false;
            SDL_StopTextInput(window);
            status = "Workspace: " + workspaceRoot.u8string();
            return true;
        } catch (const std::exception& error) {
            report(error.what());
            return false;
        }
    };
    auto openNavigator = [&](bool workspace = false) {
        if (navigator) return true;
        if (!overlayFonts.hasFont()) {
            status = "No overlay font for the scene navigator";
            redraw = true;
            return false;
        }
        if (!workspace && !SDL_HasScreenKeyboardSupport() && !SDL_StartTextInput(window)) {
            report(SDL_GetError());
            redraw = true;
            return false;
        }
        if (workspace) {
#ifdef __ANDROID__
            if (isAndroidDocument(path)) {
                pickAndroidDocument(AndroidPicker::folder);
                return true;
            }
#endif
            redraw = true;
            if (!browseFolder(workspaceRoot, false)) return false;
        } else {
            navigator.emplace();
            const auto remembered = std::find_if(scene.objects.begin(), scene.objects.end(),
                [&](const Object& object) { return object.name == lastNavigatorNode; });
            const int highlight = selected >= 0 || remembered == scene.objects.end() ? selected :
                static_cast<int>(remembered - scene.objects.begin());
            navigator->refresh(navigatorModel(scene), highlight);
        }
        objectKeys = visualKeys = false;
        viewKeys.clear();
        scrubbing = panning = orbiting = false;
        redraw = true;
        return true;
    };
    auto closeNavigator = [&] {
        if (!navigator) return;
        const int highlighted = navigator->current();
        if (!files && highlighted >= 0) lastNavigatorNode = scene.objects[highlighted].name;
        if (!files && !navigator->searchQuery().empty()) lastSearchNode = highlighted;
        files.reset();
        fileSearch = false;
        SDL_StopTextInput(window);
        navigator.reset();
        redraw = true;
    };
    auto extendSelection = [&] { return multiSelect || (heldModifiers & SDL_KMOD_SHIFT); };
    auto chooseNode = [&](bool keepOpen) {
        const int node = navigator->current();
        if (node < 0) return;
        const bool group = std::any_of(scene.objects.begin(), scene.objects.end(),
            [node](const Object& object) { return object.parent == node; });
        // Space keeps the tree open for another pick. Enter or a double tap
        // accepts the same selection and returns to the viewport.
        selectNode(node, group, keepOpen || extendSelection());
        if (!keepOpen) closeNavigator();
    };

    auto rememberNodeSearch = [&] {
        if (navigator->searchQuery().empty()) return;
        lastNodeSearch = navigator->searchQuery();
        lastSearchNode = navigator->current();
    };
    auto continueNodeSearch = [&](int direction) {
        if (lastNodeSearch.empty()) return;
        const int from = navigator && !navigator->searchQuery().empty()
            ? navigator->current() : lastSearchNode;
        if (!openNavigator()) return;
        navigator->findNext(navigatorModel(scene), lastNodeSearch, from, direction);
        lastSearchNode = navigator->current();
        redraw = true;
    };
    auto switchDocument = [&](DocumentRequest request, bool warnBeforeDiscard = true) {
        if (choosingSceneSave) return;
        std::unique_ptr<EditorProject> candidate;
        // An unreadable project must never prompt the user to discard their work.
        if (!request.path.empty()) {
            candidate = prepareProject(request);
            if (!candidate) return;
        }
        closeNavigator();
        if (transformMenu) {
            recordHud=false;
            transformMenu.reset();
            redraw = true;
        }
        rangeDrag.reset();
        timelinePanX.reset();
        stopInlineEdit();
        if (transformMode) endTransform(false);
        app.captureWindow(window);
        if (warnBeforeDiscard && isDirty()) {
            const SDL_MessageBoxButtonData buttons[] = {
                {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Save"},
                {0, 2, "Discard"},
                {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Cancel"}
            };
            const SDL_MessageBoxData box{SDL_MESSAGEBOX_WARNING, window, "Unsaved scene",
                                         "Save changes before continuing?", 3, buttons, &dialogColors};
            int choice = 0;
            if (!SDL_ShowMessageBox(&box, &choice) || choice == 0) return;
            if (choice == 2) { finishSwitch(std::move(request),std::move(candidate)); return; }
            if (untitled) {
                switchAfterSave = std::move(request);
                chooseSceneDestination();
                return;
            } else {
                try {
                    save();
                    if (request.path == path) candidate.reset();
                }
                catch (const std::exception& error) {
                    report(error.what());
                    return;
                }
            }
        }
        finishSwitch(std::move(request),std::move(candidate));
    };
    auto restartInteractive = [&] {
        const bool recording = run->recordingTake() || run->recordingRagdoll();
        if (run->recordedTake() || (run->recordingRagdoll() && run->skinOverride())) {
            const SDL_MessageBoxButtonData buttons[] = {
                {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, "Cancel"},
                {0, 1, "Restart"}
            };
            const SDL_MessageBoxData box{SDL_MESSAGEBOX_WARNING, window, "Restart Interactive run",
                                         "Discard the unbaked recording and restart?", 2, buttons, &dialogColors};
            int choice = 0;
            const auto before = Clock::now();
            const bool confirmed = SDL_ShowMessageBox(&box, &choice) && choice == 1;
            if (!interactivePause) {
                const auto elapsed = Clock::now() - before;
                start += elapsed;
                runStart += elapsed;
                run->resumeClock(elapsed);
            }
            if (!confirmed) return;
        }
        if (transformMode) endTransform(false);
        // Give the replacement run the authored data while keeping the paused run recoverable.
        for (auto& entry : pausedPoses) scene.objects[entry.node].poses.swap(entry.authored);
        try {
            auto next = makeRun(0, recording);
            run = std::move(next);
        } catch (const std::exception& error) {
            for (auto& entry : pausedPoses) scene.objects[entry.node].poses.swap(entry.authored);
            report(error.what());
            return;
        }
#ifdef TOYFIX_WITH_SCHEME
        scheme.event("interactive-start", "restart");
#endif
        pausedPoses.clear();
        interactivePause.reset();
        frame = startFrame = 0;
        playing = editPlaying;
        start = runStart = Clock::now();
        lastRunFrame = -1;
        selected = editSelection;
        groupSelected = editGroup;
        secondarySelection = editSecondary;
        panning = orbiting = false;
        tapHint.clear();
        status = "Interactive run restarted";
        redraw = true;
    };
    auto setCameraCut = [&](int at, const std::string& name) {
        if (!name.empty() &&
            std::none_of(scene.objects.begin(), scene.objects.end(), [&](const Object& node) {
                return node.name == name && node.isCamera();
            })) throw std::runtime_error("Unknown camera: " + name);
        auto cuts = scene.cameraCuts;
        if (name.empty()) cuts.erase(at);
        else cuts[at] = name;
        if (cuts == scene.cameraCuts) return;
        history.record(scene.objects, -1, {}, scene.cameraCuts);
        scene.cameraCuts.swap(cuts);
        status = name.empty() ? "Removed camera cut" : "Camera cut: " + name;
        redraw = true;
    };
    auto cutToCurrentView = [&] {
        if (scene.inspectionCameraNode() >= 0) {
            setCameraCut(frame, scene.inspectionCamera);
            return;
        }
        // Capture at movie aspect so viewport navigation after the cut cannot change the shot.
        auto camera = captureCamera("Viewport");
        if (auto cut = scene.cameraCuts.find(frame); cut != scene.cameraCuts.end()) {
            const auto& existing = scene.objects.at(scene.cameraNode(cut->second));
            if (existing.name.rfind("Viewport", 0) == 0 && existing.parent < 0 &&
                !existing.tracking.active() && existing.poses == camera.poses &&
                existing.animation.empty() && existing.cameraProjections == camera.cameraProjections &&
                scene.worldPoses(frame).at(scene.cameraNode(cut->second)) == camera.poses.front()) return;
        }
        if (scene.objects.size() >= 0xffffff) {
            report("Scene node limit reached");
            return;
        }
        for (int suffix = 2; std::any_of(scene.objects.begin(), scene.objects.end(),
                [&](const Object& o){ return o.matchesSidecarName(camera.name); }); ++suffix)
            camera.name = "Viewport_" + std::to_string(suffix);
        history.record(scene.objects, -1, {}, scene.cameraCuts);
        scene.cameraCuts[frame] = camera.name;
        status = "Camera cut: " + camera.name;
        scene.objects.push_back(std::move(camera));
    };
    auto setMaterialShader = [&](const std::string& name, const fs::path& shader) {
        auto found = scene.materials.find(name);
        if (found == scene.materials.end()) throw std::runtime_error("Unknown material: " + name);
        if (found->second.shaderPath == shader) return;
        auto next = found->second.withShader(shader, shader.empty() ? nullptr : renderer.loadEffect(shader));
        auto checkProperties = [&](const MaterialKeys& keys) {
            for (const auto& [at,values] : keys) for (const auto& [property,value] : values)
                if (!next.properties.count(property) || next.propertyComponents(property) != value.components)
                    throw std::runtime_error("Shader lacks animated property "+property+" on "+name);
        };
        for (const auto& entry : scene.sequence.materialClips)
            if (entry.second.material == name) checkProperties(entry.second.keys);
        for (const auto& entry : scene.sequence.takes)
            if (auto it = entry.second->drivers.find(name); it != entry.second->drivers.end()) checkProperties(it->second.values);
        history.record(scene.objects, -1, scene.materials);
        found->second = std::move(next);
        redraw = true;
    };
    auto applyShaderToSelection = [&](const fs::path& shader) {
        if (meshEdit) throw std::invalid_argument("Leave vertex edit mode to assign a shader");
        if (selected < 0 || groupSelected || scene.objects[selected].batches.empty())
            throw std::invalid_argument("Select a mesh to assign a shader");
        auto& object = scene.objects[selected];
        status.clear();
        if (!object.material.empty()) {
            setMaterialShader(object.material, shader);
            const auto uses = scene.materialUseCount(object.material);
            status = "Material: " + object.material + " | " + std::to_string(uses) +
                (uses == 1 ? " mesh" : " meshes");
        } else if (object.shaderPath != shader) {
            auto before = scene.objects;
            renderer.assign(object, shader);
            history.record(std::move(before));
        }
        redraw = true;
    };
    auto assign = [&](const fs::path& path) {
        try { applyShaderToSelection(path); }
        catch (const std::invalid_argument& error) {
            report(error.what());
        } catch (const std::exception& error) {
            remember(std::string("Shader | ") + error.what());
            status = "Shader error";
            redraw = true;
            showErrorBox(window, "ToyFix shader", error.what());
        }
    };

    auto advancePreview = [&] {
        if (interactivePause) return std::max(0, lastRunFrame);
        if (run && run->tick(scene, frame, playing)) redraw = true;
        const auto simulatedFrame = run ? run->animationFrame() : std::nullopt;
        if (simulatedFrame) {
            const int target = static_cast<int>(*simulatedFrame);
            redraw |= target != frame;
            frame = target;
            if (frame == last) playing = false;
        } else if (playing) {
            const double elapsed = std::chrono::duration<double>(Clock::now() - start).count();
            const double next = std::min<double>(last + 1, startFrame + elapsed * scene.fps);
            if (next >= last + 1) playing = false;
            const int target = std::min(last, static_cast<int>(next));
            redraw = redraw || target != frame || !playing;
            frame = target;
        }
        const int runFrame = run && run->animated() ? static_cast<int>(std::min(
            std::chrono::duration<double>(Clock::now() - runStart).count() * scene.fps,
            static_cast<double>(std::numeric_limits<int>::max() - 1))) : 0;
        if (run && run->animated() && runFrame != lastRunFrame) redraw = true;
        return runFrame;
    };
    auto pointRoot = [&] {
        return selected >= 0 && isSplinePoint(scene, selected) ? scene.objects[selected].parent : -1;
    };
    auto editingPoints = [&] { return pointEdit && pointRoot() >= 0; };
    auto openToolbarMenu = [&](std::string title, std::vector<MenuItem> items, bool withClose = true) {
        if (withClose) items.emplace_back("Close", nullptr);
        std::vector<bitgui::NumericHudMenu::Row> rows;
        for (const auto& item : items) rows.emplace_back(item.first);
        toolbarMenuItems = std::move(items);
        choiceMenu = ChoiceMenu::toolbar;
        placingClip = recordHud = false;
        transformMenu.emplace(title,std::move(rows),"Up/Down choose   Enter select   Esc close");
        redraw = true;
    };
    auto inspectSource = [&](int row) {
        const auto strip = strips.at(row);
        const int local = std::clamp(frame,strip.first,strip.last) - strip.first;
        openStrip(row);
        if (strip.source == StripSource::placed) {
            seek(local);
            // Scroll the selected actor into view even on a large recorded set.
            if (selected >= 0 && scene.sequence.takes.count(strip.name)) {
                const auto& tracks = scene.sequence.takes.at(strip.name)->tracks;
                const auto actor = tracks.find(scene.objects[selected].bindingName());
                if (actor != tracks.end()) trackScroll = int(std::distance(tracks.begin(),actor));
            }
        }
    };
    auto inspectAnimation = [&] {
        if (editStrip >= 0 || meshEdit) return;
        refreshTracks();
        const auto rows = activeAnimationRows(scene,strips,selected,frame);
        if (rows.empty()) {
            status = "No animation drives this object at the playhead";
            redraw = true;
        } else if (rows.size() == 1) inspectSource(rows.front());
        else {
            playing = false;
            std::vector<MenuItem> choices;
            for (int row : rows)
                choices.emplace_back(animationLabel(scene,strips[row]),[&,row]{ inspectSource(row); });
            openToolbarMenu("Driving " + scene.objects[selected].name,std::move(choices));
        }
    };
    auto warnAboutTake = [&](const ClipPlacement& source, int node) {
        playing = false;
        const auto name = source.clip;
        const int local = std::min(frame-source.start,scene.clipDuration(source));
        std::vector<MenuItem> choices;
        if (!scene.previewClip) choices.emplace_back("Inspect take", [&,name,local]{
            openSource({name,{},0});
            seek(local);
        });
        choices.emplace_back("Preview base pose", [&,node]{
            scene.previewBaseNode = node;
            redraw = true;
        });
        if (scene.previewClip) choices.emplace_back("Return to movie",closeClip);
        openToolbarMenu(name + " controls " + scene.objects[node].name,std::move(choices));
    };
    auto beginEditorTransform = [&](SDL_Keycode key) {
        if (!interactive && !meshEdit && selected >= 0) {
            const auto nodes = selectedNodes();
            for (int node : nodes) {
                auto* take = scene.controllingTake(scene.objects[node],frame,char(key));
                if (!take && nodes.size() > 1 && key != SDLK_M)
                    take = scene.controllingTake(scene.objects[node],frame,'m');
                if (take) {
                    warnAboutTake(*take,node);
                    return;
                }
            }
            if (nodes.size() > 1) {
                playing = false;
                try { selectionTransform.emplace(scene,nodes,frame); }
                catch (const std::exception& error) { report(error.what()); return; }
            }
        }
        if (editingPoints() && key != SDLK_M) {
            status = "Use Move to reposition a spline point";
        } else if (meshEdit && (vertexOverlay.selection.empty() || key == SDLK_R)) {
            status = key == SDLK_R ? "Vertex edit supports move and scale" : "Select vertices first";
        } else if (selected >= 0) {
            if (poseMode && !meshEdit) seek(frame);
            transformMode = static_cast<char>(key);
            rotationNode = scene.objects[selected].name;
            rotationAngle.clear();
            transformPrompt();
        } else {
            status = "Select a node first";
        }
        redraw = true;
    };
    auto singleObject = [&] {
        return selected >= 0 && secondarySelection.empty() && !meshEdit && !editingPoints();
    };
    auto singleMovieMesh = [&] {
        return singleObject() && !groupSelected && editStrip < 0 && !scene.previewClip && !previewSkin &&
               !scene.objects[selected].batches.empty();
    };
    struct ApplyOption { TransformPart part; const char* token; const char* label; };
    static constexpr ApplyOption applyOptions[] = {
        {TransformPart::scale, "scale", "Scale"},
        {TransformPart::rotation, "rotation", "Rotation"},
        {TransformPart::rotationScale, "rotation_scale", "Rotation and Scale"},
        {TransformPart::location, "location", "Location"},
        {TransformPart::all, "all", "All"}
    };
    auto meshSelection = [&] {
        if (!movieSelection()) return false;
        const auto nodes = selectedNodes();
        return std::all_of(nodes.begin(),nodes.end(),[&](int i){ return !scene.objects[i].batches.empty(); });
    };
    auto applyTransform = [&](std::vector<int> nodes, TransformPart part) {
        const auto spec = interactionSpec();
        for (int index : nodes)
            if (spec.colliderFor(scene.objects.at(index)))
                throw std::runtime_error("Remove the physics body on " + scene.objects[index].name + " first. Refit it afterwards.");
        // Baking a parent compensates its children. Bake their adjusted poses next.
        std::sort(nodes.begin(),nodes.end());
        auto before = scene.objects;
        std::vector<int> changed;
        try {
            for (int index : nodes)
                if (applyMeshTransform(scene,index,frame,part)) changed.push_back(index);
            if (changed.empty()) {
                status = "Transform already at its default";
                return;
            }
            for (int index : changed) renderer.prepareMesh(scene.objects[index]);
        } catch (...) {
            scene.objects.swap(before);
            throw;
        }
        history.record(std::move(before));
        status = "Applied transform to " + (nodes.size() == 1 ? scene.objects[nodes.front()].name :
                                             std::to_string(nodes.size()) + " meshes");
        redraw = true;
    };
    auto openApplyTransform = [&] {
        if (!meshSelection()) throw std::runtime_error("Select meshes in Object mode on the movie timeline");
        const auto nodes = selectedNodes();
        std::vector<MenuItem> items;
        for (auto option : applyOptions) {
            std::string label = option.label;
            if (option.part == TransformPart::location || option.part == TransformPart::all)
                label += nodes.size() > 1 ? " (reset each pivot)" : scene.objects[selected].parent < 0 ? " (move pivot to world origin)" : " (move pivot to parent origin)";
            items.emplace_back(label, [&,nodes,part=option.part]{ applyTransform(nodes,part); });
        }
        playing = false;
        const auto title = nodes.size() == 1 ? scene.objects[selected].name : std::to_string(nodes.size()) + " meshes";
        openToolbarMenu("Apply Transform | " + title, std::move(items));
    };
    auto duplicate = [&](std::optional<MeshPoint> offset, bool fromToolbar = false) {
        if (!singleMovieMesh()) throw std::runtime_error("Select one mesh in Object mode on the movie timeline");
        const auto spec = interactionSpec();
        const auto* body = spec.colliderFor(scene.objects[selected]);
        if (body && spec.physics.size() >= InteractiveSpec::maxColliders)
            throw std::runtime_error("At most 128 interactive colliders are supported");
        auto copy = duplicateMesh(scene,selected,frame,body);
        auto& pose = copy.poses.front();
        const MeshPoint origin{pose[12],pose[13],pose[14]};
        if (offset) {
            for (int i=0; i<3; ++i) {
                pose[12+i] += (*offset)[i];
                if (!std::isfinite(pose[12+i])) throw std::runtime_error("Invalid duplicate offset");
            }
        }
        renderer.prepareMesh(copy);
        finishViewGesture();
        playing = false;
        const int source = selected;
        scene.objects.push_back(std::move(copy));
        selectNode(int(scene.objects.size())-1,false,false);
        pendingDuplicate = PendingDuplicate{source,origin};
        if (offset) {
            finishDuplicate(true,offset);
        } else {
            beginEditorTransform(SDLK_M);
            confirmBarTransform = fromToolbar;
        }
        redraw = true;
    };
    auto repeatDuplicate = [&] {
        if (!duplicateOffset) throw std::runtime_error("Duplicate and move a mesh first");
        duplicate(duplicateOffset);
    };
    auto chooseSplinePoint = [&](int root, int direction) {
        const int count = int(scene.objects.size());
        for (int step = 1; step <= count; ++step) {
            int node = (selected + direction * step + count) % count;
            if (scene.objects[node].parent == root && isSplinePoint(scene, node)) {
                selectNode(node, false, false);
                pointEdit = true;
                return;
            }
        }
        status = "Add a spline point first";
    };
    auto canEditVertices = [&] {
        if (selected < 0 || !secondarySelection.empty()) return false;
        const auto& node = scene.objects[selected];
        return node.spline || pointRoot() >= 0 || (!groupSelected && !node.batches.empty());
    };
    auto stepVertex = [&](bool next) {
        const auto points = meshPoints(scene.objects.at(selected));
        if (points.empty()) { vertexOverlay.cursor.reset(); return; }
        auto it = points.begin();
        if (next) {
            if (vertexOverlay.cursor) it = points.upper_bound(*vertexOverlay.cursor);
            if (it == points.end()) it = points.begin();
        } else {
            it = vertexOverlay.cursor ? points.lower_bound(*vertexOverlay.cursor) : points.end();
            if (it == points.begin()) it = points.end();
            --it;
        }
        vertexOverlay.cursor = it->first;
        redraw = true;
    };
    auto toggleVertex = [&](unsigned id) {
        vertexOverlay.cursor = id;
        if (!vertexOverlay.selection.insert(id).second) vertexOverlay.selection.erase(id);
        redraw = true;
    };
    auto selectAllVertices = [&] {
        for (const auto& [id, point] : meshPoints(scene.objects.at(selected))) vertexOverlay.selection.insert(id);
        redraw = true;
    };
    auto clearVertices = [&] { vertexOverlay.selection.clear(); redraw = true; };
    auto toggleVertexMode = [&] {
        if (transformMode) endTransform(false);
        scene.previewKey.reset();
        poseMode = false;
        selectedKeys.clear();
        if (editingPoints()) {
            selectNode(pointRoot(), false, false);
        } else if (meshEdit) {
            leaveMeshEdit();
            status.clear();
        } else if (canEditVertices() && scene.objects[selected].spline) {
            chooseSplinePoint(selected, 1);
        } else if (canEditVertices() && pointRoot() >= 0) {
            pointEdit = true;
            status.clear();

        } else if (canEditVertices()) {
            meshEdit = true;
            stepVertex(true);
            status = "[ ] browse vertices, Enter toggles, U edits UV corners";
        } else {
            status = "Select one mesh or spline to edit its points";
        }
        redraw = true;
    };
    auto deleteNodes = [&](std::set<int> nodes) {
        if (nodes.empty()) return;
        // A spline owns its control points. Other children retain their world transforms.
        for (size_t i = 0; i < scene.objects.size(); ++i)
            if (isSplinePoint(scene, int(i)) && nodes.count(scene.objects[i].parent)) nodes.insert(int(i));
        for (size_t i = 0; i < scene.objects.size(); ++i) {
            const auto& cue = scene.objects[i].release;
            if (nodes.count(int(i)) || !cue || cue->contact.empty()) continue;
            for (int removed : nodes)
                if (scene.objects[removed].matchesSidecarName(cue->contact))
                    throw std::runtime_error("Remove the contact release on " + scene.objects[i].name + " first");
        }
        auto before = scene.objects;
        auto survivingName = [&](int index) {
            return index < 0 || nodes.count(index) ? std::string{} : before[index].name;
        };
        auto selection = survivingName(selected);
        auto root = editingPoints() ? survivingName(pointRoot()) : std::string{};
        try {
            for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) removeSceneNode(scene, *it);
        } catch (...) {
            scene.objects.swap(before);
            throw;
        }
        history.recordDeletion(std::move(before), nodes, scene.recordSet, nav);
        selected = -1;
        resetTrackSelection();
        closeClip();
        clearStripSelection();
        auto find = [&](const std::string& name) -> int {
            if (!name.empty()) for (size_t i = 0; i < scene.objects.size(); ++i)
                if (scene.objects[i].name == name) return int(i);
            return -1;
        };
        if (scene.inspectionCameraNode() < 0) scene.inspectionCamera.clear();
        selectNode(find(selection), false, false);
        if (!root.empty()) {
            int parent = find(root);
            if (selected < 0 && parent >= 0) {
                selectNode(parent, false, false);
                chooseSplinePoint(parent, 1);
            } else pointEdit = pointRoot() == parent;
        }
        status = nodes.size() == 1 ? "Deleted node" : "Deleted " + std::to_string(nodes.size()) + " nodes";
    };
    auto deleteSelected = [&] {
        if (selected < 0 || meshEdit || editStrip >= 0 || scene.previewClip || previewSkin) return;
        std::set<int> nodes{selected};
        for (const auto& entry : secondarySelection) nodes.insert(entry.first);
        deleteNodes(std::move(nodes));
    };
    auto openAddMenu = [&](bool child) {
        if (child && (selected < 0 || !secondarySelection.empty())) {
            status = "Select one parent before adding a child";
            redraw = true;
            return;
        }
        addParent = child ? selected : -1;
        std::vector<bitgui::NumericHudMenu::Row> rows{{"Mesh", 1, false}};
        for (auto kind : primitiveNames) rows.emplace_back(kind, 2, true);
        rows.insert(rows.end(), {{"Import FBX...", 2, true}, {"Camera", 1, true},
            {"Light", 1, false}, {"Point", 2, true}, {"Directional", 2, true},
            {"Spot", 2, true}, {"Area", 2, true}, {"Spline", 1, true}});
        if (!child) rows.emplace_back("Spline point", 2, true);
        rows.emplace_back("Empty", 1, true);
        if (!child) rows.emplace_back("Material", 1, true);
        placingClip=false;
        choiceMenu = ChoiceMenu::add;
        transformMenu.emplace(child ? "Add child of " + scene.objects[addParent].name : "Add at root", std::move(rows));
        playing = scrubbing = panning = orbiting = false;
        redraw = true;
    };
    auto stepRun = [&] {
        if (!interactivePause) status = "Press P to pause before stepping physics";
        else {
            try {
                if (transformMode) endTransform(false);
                restorePausedPoses(true);
                run->tick(scene, frame, playing, true);
                if (const auto sample = run->animationFrame()) {
                    frame = static_cast<int>(*sample);
                    if (frame == last) playing = false;
                }
                pauseCurrentRun();
                status = "Stepped one physics tick";
            } catch (const std::exception& error) {
                report(error.what());
            }
        }
        redraw = true;
    };
    auto pauseRun = [&] {
        if (transformMode) endTransform(false);
        try {
            if (!run || !run->canPause())
                throw std::runtime_error("Actor pause is available in Bullet3 rigid-body scenes");
            if (interactivePause) {
                restorePausedPoses(true);
                status.clear();
            } else {
                pauseCurrentRun();
                status = hidePhysics ? "Paused" : run->physicsEngine() ? "Select a dynamic box to move, rotate, or scale" : "F8 advances one simulation step";
            }
        } catch (const std::exception& error) {
            report(error.what());
        }
        redraw = true;
    };
    auto keepRecording = [&] {
        if (run->recordingTake()) {
            const auto* take = run->recordedTake();
            if (!take) status = "Let the run play before baking";
            else {
                auto recorded = std::make_shared<RecordedClip>();
                for (const auto& [node, track] : take->tracks) {
                    const auto& o = scene.objects[node];
                    recorded->tracks.emplace(o.bindingName(), track);
                }
                recorded->drivers = take->materials;
                auto before = scene.sequence;
                std::string name;
                for (int i=1;;++i) {
                    name="Take_"+std::to_string(i);
                    if (!scene.hasClip(name)) break;
                }
                const auto firstActor=static_cast<int>(take->tracks.front().first);
                scene.sequence.takes.emplace(name,recorded);
                leaveInteractive();
                history.record(scene.objects,-1,{}, {}, {},std::move(before));
                selectNode(firstActor,false,false);
                seek(editFrame);
                timelineVisible = true;
                status.clear();
                openToolbarMenu("Kept " + name, {
                    {"Place at playhead | " + std::to_string(scene.start+frame), [&,name]{
                        // Placement can fail even though recording succeeded. Keep
                        // the source selected so it can still be previewed or dragged.
                        try { placeClip(name,-1,frame); }
                        catch (const std::runtime_error& error) {
                            showClips(name);
                            status = name + " kept in library | " + error.what();
                        }
                    }},
                    {"Preview take", [&,name]{ openSource({name,{},0}); }},
                    {"Keep in library", [&,name]{ status = name + " is in the library (O, C)"; }}
                },false);

            }
            redraw = true;
        } else if (run->recordingRagdoll()) {
            try {
                auto baked = run->bakeRagdoll();
                if (!baked) throw std::runtime_error("Click " + run->ragdollNodeName() + " and let it fall before baking");
                auto& object = scene.objects[baked->node];
                history.record(scene.objects);
                object.skin = std::move(baked->skin);
                const auto name="Skin / "+object.skin->clips[baked->placement.clip].name;
                leaveInteractive();
                selectNode(static_cast<int>(baked->node), false, false);
                showClips(name);
                status = "Baked "+name;
            } catch (const std::exception& error) {
                report(error.what());
            }
            redraw = true;
        }
    };
    using Bar = bitgui::ViewportBar;
    bitgui::ViewportBarInput barInput;
    barInput.focusDoubleTap = true;
    bitgui::Tooltips tips;
    bool showControlLabels=false;
    using Button = Bar::Button;
    std::optional<Button> panel;
    struct PanelItem {
        std::string label;
        std::function<void()> action;
        std::string hint;
        PanelItem(std::string text, std::function<void()> command, std::string help = {})
            : label(std::move(text)), action(std::move(command)), hint(std::move(help)) {}
    };
    std::vector<PanelItem> panelItems;
    constexpr int minPanelWidth = 224;
    int panelChoice = 0, panelWidth = minPanelWidth, panelGroupStart = -1;
    enum class WindowPage { settings, gizmos, grid };
    WindowPage windowPage = WindowPage::settings;
    struct GridMove {
        EditorGrid before;
        SDL_MouseID pointer{};
        std::optional<MeshPoint> start;
    };
    std::optional<GridMove> gridMove;
    static std::array<bool,3> gizmoTypes{true,false,false};
    auto toggleControls = [&] {
        panel.reset();
        timelineVisible = !timelineVisible;
        if (!timelineVisible) clearStripSelection();
        scrubbing = false;
        barInput.reset();
        redraw = true;
    };
    ViewportGesture fingers;
    bool penDown = false;
    struct ToolPress { SDL_MouseID pointer; int x, y; };
    std::optional<ToolPress> toolPress;
    enum class EditorLayer { viewport, toolbarMenu, notes, modal };
    auto editorLayer = [&] {
        if (gridMove || bodyEditor || drop || pathPreview || renderView || scene.previewBaseNode >= 0 || inlineEdit || console.open
#if defined(__linux__) && !defined(__ANDROID__)
            || scenePicker
#endif
        ) return EditorLayer::modal;
        if (projectNotes) return EditorLayer::notes;
        if (navigator || transformMenu || transformMode) return EditorLayer::toolbarMenu;
        return EditorLayer::viewport;
    };
    auto canNavigateViewport = [&] {
        return !interactive && editorLayer() == EditorLayer::viewport;
    };
    auto hasToolbar = [&] {
        const auto layer = editorLayer();
        return layer == EditorLayer::viewport || layer == EditorLayer::toolbarMenu;
    };
    auto barHelp = [](Button b)->Bar::Help {
        switch(b) {
        case Button::power: return {{}, "Show or hide controls (Ctrl+T)"};
        case Button::mode: return {{}, "Switch Pick / Orbit (Alt+1 / Alt+2)"};
        case Button::multiSelect: return {{}, "Toggle multiple selection (Alt+3). Shift+click adds or removes an object or vertex."};
        case Button::zoomExtents: return {{}, "Fit the whole scene in the viewport (Home)"};
        case Button::focus: return {{}, "Set orbit and zoom pivot (F). Double-tap to deselect all."};
        case Button::gamepad: return {{}, "Interactive mode (F5 to enter, Esc to exit)"};
        case Button::save: return {{}, "Save project (Ctrl+S)"};
        case Button::project: return {{}, "Project files, notes and tools"};
        case Button::object: return {{}, "Add, duplicate and edit objects (A to add)"};
        case Button::physics: return {{}, "World settings, bodies and release cues"};
        case Button::recording: return {{}, "Choose recording targets or record an Interactive take"};
        case Button::window: return {{}, "Window and viewport settings"};
        case Button::move: return {{}, "Move selection (M)"};
        case Button::rotate: return {{}, "Rotate selection (R)"};
        case Button::scale: return {{}, "Scale selection (S)"};
        case Button::keyPose: return {{}, "Create or open a clip (O, C) or key the current pose (K)"};
        case Button::bake: return {{}, "Bake motion"};
        case Button::keep: return {{}, "Keep recording (Enter)"};
        case Button::discard: return {{}, "Discard recording (Esc)"};
        case Button::restart: return {{}, "Restart run (F7)"};
        case Button::step: return {{}, "Step physics (F8)"};
        case Button::pause: case Button::resume: return {{}, "Pause or resume the run (P)"};
        case Button::cameraLabel: return {{}, "Movie camera and cuts at the playhead (C / Shift+C)"};
        case Button::previousCamera: return {{}, "Previous camera (<)"};
        case Button::nextCamera: return {{}, "Next camera (>)"};
        case Button::vertexEdit: return {{}, "Edit mesh vertices or spline points (Tab). Skinned meshes use their bind pose."};
        default: return {};
        }
    };
    auto canTransform = [&](bool rotation) {
        return selected >= 0 && (!editingPoints() || !rotation) && (!meshEdit || (!rotation && !vertexOverlay.selection.empty()));
    };
    auto poseClipOpen = [&] { return scene.previewClip && !scene.previewClip->node.empty(); };
    auto recordingRun = [&] { return run && (run->recordingTake() || run->recordingRagdoll()); };
    auto viewportBar = [&](int width, int height) {
        const bool modal = navigator || transformMenu;
        // Preserve the Project and Object commands even on a narrow phone.
        Bar result(width, height, timelineVisible, interactive, 9, multiSelect);
        result.setMirrored(leftHanded);
        if (modal || transformMode || interactive) result.clearTools(interactive && !recordingRun() && !modal && !transformMode);
        if (!timelineVisible) return result;
        if (modal) {
            if (navigator && !files) {
                result.append(Button::left,true);
                result.append(Button::up);
                result.append(Button::down);
                result.append(Button::right);
                result.append(Button::accept,true,navigator->current() >= 0);
            } else if (transformMenu && (choiceMenu == ChoiceMenu::material || choiceMenu == ChoiceMenu::baseProperty ||
                       choiceMenu == ChoiceMenu::textureImages || choiceMenu == ChoiceMenu::uvCorners || choiceMenu == ChoiceMenu::textureSlots)) {
                result.append(Button::up,true);
                result.append(Button::down);
                result.append(Button::accept,true);
            }
            result.append(Button::cancel,true);
        } else if (transformMode) {
            for (auto [button,axis] : {std::pair{Button::axisX,'x'}, {Button::axisY,'y'}, {Button::axisZ,'z'}})
                result.append(button,axis=='x',!transformDragging,rotationAxis==axis);
            result.append(Button::accept,true);
            result.append(Button::cancel);
        } else if (timelineVisible && interactive) {
            result.append(interactivePause ? Button::resume : Button::pause,true,run && run->canPause());
            if (!hidePhysics && interactivePause) result.append(Button::step);
            result.append(Button::restart);
            result.appendTrailing(Button::project,true,true,panel == Button::project);
            if (recordingRun()) {
                result.append(Button::keep,true,run->recordingCount>0);
                result.append(Button::discard);
            }
        } else if (timelineVisible) {
            const bool dirty = isDirty();
            result.append(Button::zoomExtents);
            result.appendTrailing(Button::project, true, true, panel == Button::project);
            result.appendTrailing(Button::save, false, dirty, dirty);
            result.appendTrailing(Button::window, false, true, panel == Button::window);
            result.append(Button::object, true, true, panel == Button::object);
            result.append(Button::vertexEdit, false, canEditVertices(), meshEdit || editingPoints());
            result.append(Button::deleteObject, false, selected >= 0 && !meshEdit && stripSelection < 0 && !selectedCut && editStrip < 0 && !scene.previewClip && !previewSkin);
            if (!hidePhysics) {
                result.append(Button::physics, true, !meshEdit && editStrip < 0, panel == Button::physics);
                result.append(Button::recording, false, true, panel == Button::recording);
            }
            result.append(Button::move,true,canTransform(false));
            result.append(Button::rotate,false,canTransform(true));
            result.append(Button::scale,false,canTransform(false) && !editingPoints());
            result.append(Button::undo,true,history.canUndo());
            result.append(Button::redo,false,history.canRedo());
            const bool cameras = std::any_of(scene.objects.begin(),scene.objects.end(),[](const auto& o){return o.isCamera();});
            result.append(Button::previousCamera,true,cameras);
            result.append(Button::cameraLabel,false,editStrip < 0,panel == Button::cameraLabel);
            result.append(Button::nextCamera,false,cameras);
            result.append(Button::keyPose,true,selected>=0 && !meshEdit);
            result.append(Button::bake);
        }
        if (showControlLabels) result.reserveLabels(overlayFonts.active->font(),barInput.selecting(),barHelp);
        return result;
    };
    auto timelineBottom = [&](int width, int height) {
        if (interactive || !hasToolbar() || !timelineVisible) return 0;
        return showControlLabels ? viewportBar(width,height).occupiedHeight() : Bar::height(height);
    };
    auto timelineBar = [&](int width, int height) {
        int rows = static_cast<int>(strips.size());
        if (editStrip >= 0) {
            const auto& strip = strips[editStrip];
            rows = 1;
            if (strip.source == StripSource::placed) {
                const auto& p = stripPlacement(strip);
                if (auto clip = activeMaterialClip()) rows = static_cast<int>(scene.materials.at(clip->material).properties.size());
                else if (p.node.empty()) {
                    const auto& take = *scene.sequence.takes.at(p.clip);
                    rows = static_cast<int>(take.tracks.size() + take.propertyRowCount());
                }
            }
        }
        return timelineVisible ? timelineStackHeight(height - timelineBottom(width,height), rows, trackScroll) : 0;
    };
    enum class SettingControl {
        snap, aa, setup, labels, handedness, showPhysics, view,
        scale, rotate, move, back,
        gridSnap, originSnap, vertexSnap, resetGrid, positionGrid, moveGrid, preset, showGrid, gridBack,
        physics, timelineActions, dimensions, movieCamera, animation, localTime, firstItem
    };
    auto windowRows = [&] {
        if (windowPage == WindowPage::gizmos) return std::pair{SettingControl::scale,SettingControl::back};
        if (windowPage == WindowPage::grid) return std::pair{SettingControl::gridSnap,SettingControl::gridBack};
        return std::pair{SettingControl::snap,SettingControl::view};
    };
    bitgui::HudControlPointer<SettingControl> controlPointer;
    auto openPhysics = [&] {
        if (selected < 0 || !secondarySelection.empty() || meshEdit || editStrip >= 0 || interactive)
            throw std::runtime_error("Select one mesh in Object mode");
        bodyEditor.emplace(makeBodyEditor(physicsTarget(scene.objects[selected].name)));
        finishViewGesture();
        fingers = {};
        toolPress.reset();
        barInput.reset();
        controlPointer.cancel();
        panel.reset();
        timelinePanX.reset();
        rangeDrag.reset();
        keyDrag.reset();
        stripMouseFrame.reset();
        stripPreviewDelta = 0;
        playing = scrubbing = panning = orbiting = false;
        redraw = true;
    };
    auto openGrid = [&] {
        windowPage = WindowPage::grid;
        panel = Button::window;
        timelineVisible = true;
        status.clear();
        redraw = true;
    };
    auto gridAction = [&](SettingControl id) {
        switch (id) {
        case SettingControl::showGrid: grid.visible = !grid.visible; break;
        case SettingControl::preset:
            grid.preset = (grid.preset+1) % std::size(EditorGrid::presets);
            grid.visible = true;
            break;
        case SettingControl::moveGrid:
            panel.reset();
            finishViewGesture();
            playing = scrubbing = orbiting = panning = false;
            fingers = {};
            gridMove.emplace(GridMove{grid});
            grid.visible = true;
            status = "Drag the grid on XZ | Release to apply, Esc to cancel";
            break;
        case SettingControl::positionGrid:
            panel.reset();
            startInlineEdit(EditTarget::gridCenter,{},-1);
            if (inlineEdit) loadComponentValue("Grid center | World",{3,{grid.center[0],grid.center[1],grid.center[2]}});
            break;
        case SettingControl::resetGrid: grid.center = {}; break;
        case SettingControl::vertexSnap: grid.vertices = !grid.vertices; break;
        case SettingControl::originSnap: grid.origins = !grid.origins; break;
        case SettingControl::gridSnap:
            grid.intersections = !grid.intersections;
            if (grid.intersections) grid.visible = true;
            break;
        case SettingControl::gridBack: windowPage = WindowPage::settings; break;
        default: return;
        }
        redraw = true;
    };
    auto controlsVisible = [&] {
        return canNavigateViewport() && !keyDrag && !rangeDrag && overlayFonts.hasFont();
    };
    auto projectRunPanel = [&] {
        return interactive && panel == Button::project && editorLayer() == EditorLayer::viewport;
    };
    auto previewClose = [](int width,int height) {
        const int size = std::min({48,width,height});
        return bitgui::HudControl({width-size,height-size,size,size});
    };
    auto previewPlay = [](int width,int height) {
        const int size = std::min({48,width,height});
        const int w = std::min(width-size,96);
        return bitgui::HudControl({width-size-w,height-size,w,size});
    };
    enum class PreviewButton { play, close };
    bitgui::HudControlPointer<PreviewButton> previewPointer;
    // Each panel exposes its own commands through the same bounds for paint and input.
    enum class PanelAction { pageUp,pageDown,close,type,submit,recall,find,previous,next,open,setRoot };
    struct PanelCommand { PanelAction action; const char* label; const char* hint; };
    static const std::vector<PanelCommand> notesCommands{
        {PanelAction::pageUp,"Page up","Previous page (Page Up)"},{PanelAction::pageDown,"Page down","Next page (Page Down)"},
        {PanelAction::close,"Close","Return to the scene (F4 or Esc)"}};
    static const std::vector<PanelCommand> consoleCommands{
        {PanelAction::type,"Type","Show the keyboard"},{PanelAction::recall,"History","Recall the previous command (Up)"},
        {PanelAction::pageUp,"Page up","Scroll back through output"},{PanelAction::pageDown,"Page down","Scroll forward through output"},
        {PanelAction::submit,"Run","Submit the command (Enter)"},{PanelAction::close,"Close","Close the console (F10 or Esc)"}};
    static const std::vector<PanelCommand> workspaceCommands{
        {PanelAction::find,"Find","Type a filename filter (Ctrl+F)"},{PanelAction::previous,"Previous","Previous match (Shift+F3)"},
        {PanelAction::next,"Next","Next match (F3)"},{PanelAction::setRoot,"Set root","Use the highlighted folder as the workspace (W)"},
        {PanelAction::open,"Open","Open the highlighted entry (Enter)"}};
    static const std::vector<PanelCommand> nodeSearchCommands{
        {PanelAction::find,"Find","Type a node name (Ctrl+F)"},{PanelAction::previous,"Previous","Previous match (Shift+F3)"},
        {PanelAction::next,"Next","Next match (F3)"}};
    static const std::vector<PanelCommand> noCommands;
    auto panelCommands = [&]() -> const std::vector<PanelCommand>& {
        if (console.open) return consoleCommands;
        if (projectNotes) return notesCommands;
        if (navigator) return files ? workspaceCommands : nodeSearchCommands;
        return noCommands;
    };
    auto commandBounds = [&](int i,int count,int width,int height) {
        const int span = std::min(width,count*90);
        const int left = (width-span)/2;
        const int y = console.open ? std::max(0,height-42) :
            projectNotes ? std::max(0,projectNotes->bottom()-42) : timelineVisible ? viewportBar(width,height).occupiedHeight() : 0;
        return bitgui::CalloutRow{left+i*span/count,y,(i+1)*span/count-i*span/count,std::min(42,height-y)};
    };
    bitgui::HudControlPointer<PanelAction> panelCommandPointer;
    auto showTimelineActions = [&] {
        return timelineVisible && controlsVisible() && !panel && !meshEdit &&
            (editStrip >= 0 || stripSelection >= 0 || selectedCut.has_value());
    };
    auto timelineActionControl = [&](int width,int height) {
        return bitgui::HudControl({4,timelineBottom(width,height)+timelineBar(width,height)+2,std::min(width,116),36});
    };
    auto widget = [&](SettingControl control, int width, int height) {
        const auto bar = viewportBar(width,height);
        const auto [first,lastRow] = windowRows();
        const int rows = int(lastRow)-int(first)+1;
        const int row = std::min(std::max(48, overlayFonts.active->font().ascent + overlayFonts.active->font().descent + 14),
                                 std::max(1,(height-bar.occupiedHeight())/rows));
        const int panelWidth = windowPage == WindowPage::grid ? 224 : 180;
        return bitgui::HudControl(bar.pullUpRow(Button::window,panelWidth,row,int(control)-int(first)));
    };
    auto panelRow = [&](int index, int width, int height) {
        const auto bar = viewportBar(width,height);
        // Size the fixed commands for the longest Object menu. Changing
        // selection must never move Add, Duplicate or their neighbours.
        constexpr int objectMenuRows = 17;
        const int rows = *panel == Button::object ? objectMenuRows : std::max(1,int(panelItems.size()));
        const int rowHeight = std::min(48,std::max(1,(height-bar.occupiedHeight()-4) / rows));
        auto bounds = bar.pullUpRow(*panel, panelWidth, rowHeight, int(panelItems.size()) - 1 - index);
        if (index < panelGroupStart) bounds.y += 4;
        return bitgui::HudControl(bounds);
    };
    auto hitControl = [&](int x, int y, int width, int height) -> std::optional<SettingControl> {
        if (timelineVisible && controlsVisible() && !panel) {
            if (editStrip >= 0 && localTimeBadge.contains(x,y)) return SettingControl::localTime;
            if (editStrip < 0 && movieBadge.contains(x,y)) return SettingControl::movieCamera;
            if (editStrip < 0 && selected >= 0 && animationBadge.contains(x,y)) return SettingControl::animation;
        }
        if (showTimelineActions() && timelineActionControl(width,height).contains(x,y)) return SettingControl::timelineActions;
        if (timelineVisible && controlsVisible() && canSizePrimitive() && dimensionsBadge.contains(x,y)) return SettingControl::dimensions;
        if (!hidePhysics && timelineVisible && controlsVisible() && selected >= 0 && bodyBadgeNode == selected && bodyBadge.contains(x,y))
            return SettingControl::physics;
        if (panel == Button::window && timelineVisible && controlsVisible()) {
            const auto [first,lastRow] = windowRows();
            for (int i = int(first); i <= int(lastRow); ++i) {
                auto id = static_cast<SettingControl>(i);
                if (widget(id,width,height).contains(x,y)) return id;
            }
        }
        if (panel && panel != Button::window && timelineVisible && (controlsVisible() || projectRunPanel())) {
            for (int i = 0; i < int(panelItems.size()); ++i)
                if (panelRow(i,width,height).contains(x,y)) return SettingControl(int(SettingControl::firstItem) + i);
        }
        return {};
    };
    auto selectionGizmo = [&](int width,int height) -> std::optional<bitgui::TransformGizmo> {
        if (!timelineVisible || selected<0 || (!controlsVisible() && !gizmoDrag) ||
            (meshEdit && vertexOverlay.selection.empty()) || (!gizmoTypes[0] && !gizmoTypes[1] && !gizmoTypes[2]))
            return {};
        const auto camera=previewCamera(scene,frame,nav,float(width)/height);
        const auto world = scene.worldPoses(frame);
        auto eye = compose(camera.view,meshEdit || secondarySelection.empty() ? world[selected] :
                           selectionPivot(selectedNodes(),world));
        if (meshEdit) {
            const auto center=meshSelectionCenter(scene.objects[selected],vertexOverlay.selection);
            for (int r=0;r<3;++r) for(int c=0;c<3;++c) eye[12+r]+=eye[4*c+r]*center[c];
        }
        const auto clip=compose(camera.projection,eye);
        float w=clip[15];
        if (!(w>0) || std::abs(clip[14])>w || std::abs(clip[12])>w || std::abs(clip[13])>w) return {};
        float nx=clip[12]/w, ny=clip[13]/w;
        bitgui::GizmoPoint pivot{(1+nx)*width*.5f,(1+ny)*height*.5f};
        std::array<bitgui::GizmoPoint,3> axes{};
        for(int i=0;i<3;++i) {
            int c=4*i;
            float norm=std::hypot(eye[c],eye[c+1],eye[c+2])*std::abs(camera.projection[5]);
            if(norm>0) axes[i]={(clip[c]-nx*clip[c+3])*width/(height*norm),(clip[c+1]-ny*clip[c+3])/norm};
        }
        auto enabled=gizmoTypes;
        if(meshEdit || editingPoints()) enabled[1]=false;
        if(editingPoints()) enabled[2]=false;
        return bitgui::TransformGizmo(pivot,axes,enabled);
    };
    auto gizmoAvailable = [&](int x, int y, int width, int height, int bottom) {
        return y >= bottom && !panel && controlsVisible() && !fingers.captured() && !toolPress &&
               !controlPointer.active() && !(heldModifiers & (SDL_KMOD_SHIFT|SDL_KMOD_CTRL|SDL_KMOD_ALT|SDL_KMOD_GUI)) &&
               !hitControl(x,y,width,height);
    };
    // Hover tests reuse the last painted projection. Only a change of handle needs a redraw.
    std::optional<bitgui::TransformGizmo> visibleGizmo;
    std::pair<char,char> hoveredGizmo{};
    auto gizmoHover = [&](int width, int height, int bottom) -> std::pair<char,char> {
        auto pointer = tips.pointer();
        if (!pointer || !visibleGizmo || transformMode || orbiting || panning || scrubbing) return {};
        const auto [x,y] = *pointer;
        if (!gizmoAvailable(x,y,width,height,bottom)) return {};
        if (auto hit = visibleGizmo->pick({float(x),float(y)},bitgui::TransformGizmo::pointerRadius,float(bottom)))
            return {hit->mode,hit->axis};
        return {};
    };
    ResizeFrame resizeFrame;
    auto present = [&](int runFrame) {
        const auto space = bitgui::DisplaySpace::fromWindow(window);
        const int width = space.width, height = space.height;
        if (space.pixelWidth < 1 || space.pixelHeight < 1 || (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED))
            return;
        auto swap = [&] {
            resizeFrame.capture(space.pixelWidth, space.pixelHeight);
            must(SDL_GL_SwapWindow(window));
        };
        visibleGizmo.reset();
        hoveredGizmo = {};
        tips.begin();
        bitgui::Tooltips::Binding binding(*overlayFonts.active,tips);
        if (drop) {
            auto &d = *drop;
            if (d.playing) {
                d.sample = std::min(int(d.poses.size()) - 1,
                                    int(std::chrono::duration<double>(Clock::now() - d.start).count() * InteractiveStepClock::stepsPerSecond));
                if (d.sample + 1 == int(d.poses.size()))
                    d.playing = false;
            }
            SkinPoseOverride pose{size_t(d.node), d.poses[d.sample]};
            renderer.draw(d.at, {0, 0, space.pixelWidth, space.pixelHeight}, RenderPass::isolatedSkin, d.previewNav,
                          -1, 0, false, nullptr, 0, nullptr, {}, nullptr, nullptr, false, &pose);
            auto &c = *overlayFonts.active;
            auto camera = previewCamera(scene, d.at, d.previewNav, float(width) / height);
            if (d.previewNav.focus) {
                const auto &f = *d.previewNav.focus;
                auto screen = compose(camera.projection, camera.view);
                auto point = [&](int x, int z) {
                    return projectMeshPoint(
                        {f.point[0] + x * f.radius / 4, d.floorY, f.point[2] + z * f.radius / 4}, screen,
                        {0, 0, width, height});
                };
                for (int i = -4; i <= 4; ++i) {
                    for (int j = -4; j < 4; ++j) {
                        auto a = point(i, j), b = point(i, j + 1), u = point(j, i), v = point(j + 1, i);
                        if (a && b)
                            c.line(a->x, a->y, b->x, b->y, 1, {.22f, .28f, .3f});
                        if (u && v)
                            c.line(u->x, u->y, v->x, v->y, 1, {.22f, .28f, .3f});
                    }
                }
            }
            auto clip = compose(camera.projection, compose(camera.view, scene.worldPoses(d.at)[d.node]));
            d.joints.clear();
            for (size_t i = 0; i < d.skin->bones; ++i)
                d.joints.push_back(projectMeshPoint(d.skin->skeleton[i].pivot, compose(clip, pose.palette[i]),
                                                    {0, 0, width, height}));
            for (size_t i = 0; i < d.joints.size(); ++i)
                if (auto p = d.joints[i]) {
                    auto parent = d.skin->skeleton[i].parent;
                    if (parent >= 0 && d.joints[parent])
                        c.line(p->x, p->y, d.joints[parent]->x, d.joints[parent]->y, 1, {.3f, .62f, .72f});
                    c.tooltip(int(p->x)-10,int(p->y)-10,21,21,d.skin->skeleton[i].name);
                    int r = int(i) == d.bone ? 5 : 2;
                    c.rect(int(p->x) - r, int(p->y) - r, 2 * r, 2 * r,
                           int(i) == d.bone ? hudAccent : bitgui::Color{.9f, .7f, .25f});
                }
            const auto &bone = d.skin->skeleton[d.bone];
            bool separate = d.rig.parts[d.rig.owners[d.bone]].bone == size_t(d.bone);
            std::array<std::string, 7> labels{d.playing                             ? "Pause"
                                              : d.sample + 1 == int(d.poses.size()) ? "Replay"
                                                                                    : "Play",
                                              "< Bone",
                                              "Bone >",
                                              separate ? "Merge" : "Bend here",
                                              "Keep rig",
                                              "Keep pose",
                                              "Cancel"};
            int cols = width >= 580 ? 7 : 4, rows = (7 + cols - 1) / cols, h = std::min(40, height / 6);
            for (int i = 0; i < 7; ++i) {
                int col = i % cols;
                d.buttons[i] = {col * width / cols, (rows - 1 - i / cols) * h,
                                (col + 1) * width / cols - col * width / cols, h};
                bitgui::HudControl(d.buttons[i]).button(c, labels[i]);
            }
            d.scrub = {0, rows * h, width, h};
            bitgui::HudControl(d.scrub).slider(
                c, "Drop " + std::to_string(d.sample) + "/" + std::to_string(d.poses.size() - 1), d.sample,
                int(d.poses.size()),"Scrub the test drop (Left / Right)");
            drawCalloutColumn(c,
                              {"Test drop | " + scene.objects[d.node].name,
                               bone.name + " | " + std::to_string(d.rig.parts.size()) + " bodies", d.error},
                              width, height, 0, bitgui::CalloutAnchor::left, width - 16);
            tips.draw(c,width,height);
            renderer.flushHud(c, space);
            swap();
            return;
        }
        if(pathPreview) {
            auto& preview=*pathPreview;
            const int count=int(preview.offsets.size());
            const int local=preview.localFrame(scene.fps);
            const int at=bakeRange.first+local;
            std::vector<Matrix> offsets(scene.objects.size(),identityMatrix);
            offsets.at(preview.target)=preview.offsets[local];
            const bool camera=scene.objects[preview.target].isCamera();
            auto previous=scene.inspectionCamera;
            if(camera) scene.inspectionCamera=scene.objects[preview.target].name;
            try {
                const Viewport area=camera?fit(scene,space.pixelWidth,space.pixelHeight,0):Viewport{0,0,space.pixelWidth,space.pixelHeight};
                renderer.draw(at,area,RenderPass::scene,camera?Navigation{}:nav,-1,0,false,nullptr,0,&offsets);
            } catch(...) {scene.inspectionCamera=std::move(previous);throw;}
            scene.inspectionCamera=std::move(previous);
            auto& canvas=*overlayFonts.active;
            auto scale=TimelineScale(width,count-1,{});
            drawTimeline(scale,width,timelineHeight,scene.start+bakeRange.first,!preview.scrub,canvas,0,count-1,{},std::nullopt,false);
            drawTimelinePlayhead(canvas,scale,local,timelineHeight);
            drawCalloutColumn(canvas,{"Spline preview | Tap view or Esc to return"},width,height,timelineHeight,bitgui::CalloutAnchor::center,width-24);
            tips.draw(canvas,width,height);
            renderer.flushHud(canvas,space); swap(); return;
        }
        lastRunFrame = runFrame;
        refreshTracks();
        const int base = timelineBottom(width,height);
        const int displayBar = interactive ? 0 : timelineBar(width,height);
        const auto displayView = interactive || renderView ? fit(scene, space.pixelWidth, space.pixelHeight, 0) :
            Viewport{0, 0, space.pixelWidth, space.pixelHeight};
        const int rulerHeight = std::min(displayBar, timelineHeight);
        std::optional<SkinPoseOverride> skinAudition;
        if (previewSkin)
            skinAudition.emplace(SkinPoseOverride{static_cast<size_t>(previewSkinNode),
                skinPalette(scene.objects[previewSkinNode],frame,scene.fps,&*previewSkin)});
        Navigation displayNavigation = nav;
        const int viewedNode = scene.inspectionCameraNode();
        if (viewedNode >= 0) {
            displayNavigation = {};
            const auto& node = scene.objects[viewedNode];
            const auto pivot = cameraPivots.find(node.bindingName());
            if (pivot != cameraPivots.end()) displayNavigation.focus = pivot->second;
        }
        visibleGizmo = selectionGizmo(width,height);
        const auto lightPreview = inlineEdit && inlineEdit->target == EditTarget::lightValue ? draftLight(false) : std::nullopt;
        renderer.draw(frame, displayView, RenderPass::scene, displayNavigation, (interactive && !interactivePause) || renderView ? -1 : selected,
                      renderView ? 0 : interactivePause ? 1 : space.framebufferY(base + displayBar), groupSelected,
                      run ? &run->looks : nullptr, runFrame,
                      run ? &run->localOffsets : nullptr, {space.pixelWidth, space.pixelHeight},
                      meshEdit && !interactive && !renderView ? &vertexOverlay : nullptr,
                      interactive || renderView ? nullptr : &secondarySelection, renderView,
                      run ? run->skinOverride() : skinAudition ? &*skinAudition : nullptr, run ? &run->materialFrames : nullptr, renderView || livePostprocess, renderView && scene.renderCameraName(frame).empty(), !bodyEditor && !visibleGizmo, lightPreview ? &*lightPreview : nullptr);
        auto& canvas = *overlayFonts.active;
        auto flushHud = [&] { renderer.flushHud(canvas, space); };
        if (scene.previewBaseNode >= 0) {
            drawCalloutColumn(canvas,{"Base pose | " + scene.objects.at(scene.previewBaseNode).name +
                             " | Tap or Esc to return"},width,height,0,bitgui::CalloutAnchor::center,width-24);
            flushHud();
            swap();
            return;
        }
        const auto& movieCamera = scene.renderCameraName(frame);
        const auto viewedCamera = scene.inspectionCameraLabel();
        const bool splitCamera = !interactive && !renderView && editStrip < 0 &&
                                 !movieCamera.empty() && movieCamera != viewedCamera;
        const auto cameraLabel = "Camera: " + (renderView && !movieCamera.empty() ? movieCamera : viewedCamera);
        if (interactive) {
            if (timelineVisible && overlayFonts.hasFont()) {
                drawCalloutColumn(canvas, {cameraLabel}, width, height, displayBar, bitgui::CalloutAnchor::left, width/3);
                std::string label = interactivePause ?
                    (hidePhysics ? "PAUSED  P RESUME" : "PAUSED  P RESUME  F8 STEP  M/R/S TRANSFORM") :
                    run && run->takeIsFull() ? "TAKE FULL  ENTER KEEP  ESC CANCEL" :
                    run && (run->recordingTake() || run->recordingRagdoll()) ?
                        "RECORDING  "+std::to_string(run->recordingCount)+(run->recordingCount==1?" NODE  ":" NODES  ")+"ENTER KEEP  ESC CANCEL" : "INTERACTIVE (ESC to cancel)";
                if (!hidePhysics && run && run->hasSensors) label += "  |  Sensor hits: " + std::to_string(run->sensorHits());
                const auto text = run ? run->ruleHud(interactivePause.has_value()) : std::string{};
                using Lines = std::initializer_list<std::string_view>;
                const bool hint = !hidePhysics && !interactivePause && !tapHint.empty();
                drawCalloutColumn(canvas, text.empty() ?
                                  (hint ? Lines{label,tapHint} : Lines{label}) :
                                  (hint ? Lines{label,text,tapHint} : Lines{label,text}),
                                  width, height, displayBar, bitgui::CalloutAnchor::center, width - 24);
            }
            flushHud();
        } else {
            if (visibleGizmo) {
                hoveredGizmo = gizmoHover(width,height,base + displayBar);
                visibleGizmo->draw(canvas, base + displayBar, transformMode ? transformMode : hoveredGizmo.first,
                                   transformMode ? rotationAxis : hoveredGizmo.second);
            }
            if (transformDragging && snapDrag.marker) {
                drawSnapMarker(canvas, *snapDrag.marker);
                flushHud();
            }
            canvas.setVerticalOrigin(base);
            canvas.rect(0, 0, width, displayBar, {.12f, .15f, .19f, .5f});
            const TimelineScale scale(width, last, timelineView);
            drawTimeline(scale, width, rulerHeight, editStrip<0 ? scene.start : strips[editStrip].displayFrame(0), playing,
                         canvas,
                         rangeDrag ? rangeDrag->preview : scene.renderRange, scene.cameraCuts, keyDrag, !scene.previewClip && !previewSkin);
            if (displayBar > timelineHeight && editStrip < 0) {
                for (int i=0;i<(displayBar-timelineHeight)/keyTrackHeight;++i) {
                    const int row=trackScroll+i;
                    const auto& strip=strips.at(row);
                    const int delta=row==stripSelection ? stripPreviewDelta:0;
                    drawStripRow(canvas, strip.label(), i, displayBar,
                                 width,scale,strip.first+delta,strip.last+delta,row==stripSelection);
                }
                const int activeRow = stripSelection - trackScroll;
                if (activeRow >= 0 && activeRow < (displayBar - timelineHeight) / keyTrackHeight)
                    outlineTimelineRow(canvas, activeRow, displayBar, width);
            } else if (displayBar > timelineHeight && previewSkin) {
                const auto& strip=strips[editStrip];
                drawStripRow(canvas,"CLIP | "+strip.name,0,displayBar,width,scale,0,strip.last,true);
            } else if (displayBar > timelineHeight && strips[editStrip].source==StripSource::placed) {
                const auto& strip=strips[editStrip];
                const auto& p=stripPlacement(strip);
                auto drawTrack=[&](const std::string& name,int row,const std::vector<int>& keys) {
                    drawStripRow(canvas,name,row,displayBar,width,
                                 scale,strip.first,strip.last,true,keys);
                };
                if (auto clip = activeMaterialClip()) {
                    int row = -trackScroll;
                    for (const auto& [property,value] : scene.materials.at(clip->material).properties) {
                        if (row >= 0 && row < (displayBar-timelineHeight)/keyTrackHeight) {
                            std::vector<int> keys;
                            for (const auto& [at,values] : clip->keys) if (values.count(property)) keys.push_back(at);
                            drawStripRow(canvas,clip->material+" / "+property,
                                row,displayBar,width,scale,0,strip.last,propertyRow==row+trackScroll,keys);
                            if (propertyRow==row+trackScroll) outlineTimelineRow(canvas, row,displayBar,width);
                        }
                        ++row;
                    }
                } else if (p.node.empty()) {
                    int row=-trackScroll;
                    for(const auto& [node,samples]:scene.sequence.takes.at(p.clip)->tracks) {
                        if(row>=0 && row<(displayBar-timelineHeight)/keyTrackHeight)
                            drawTrack(strip.name+" / "+node+" | "+std::to_string(samples.size())+" samples",row,{});
                        ++row;
                    }
                    for (const auto& [material, driver] : scene.sequence.takes.at(p.clip)->drivers) {
                        auto show = [&,materialName=material](const std::string& label,size_t samples) {
                            if (row >= 0 && row < (displayBar-timelineHeight)/keyTrackHeight)
                                drawTrack(materialName+" / "+label+" | "+std::to_string(samples)+" samples",row,{});
                            ++row;
                        };
                        if (driver.values.empty()) show("driver",driver.blends.size());
                        else for (const auto& entry : driver.values.begin()->second) show(entry.first,driver.values.size());
                    }
                } else {
                    std::vector<int> keys;
                    for(const auto& key:scene.clips.at(p.clip).keys)
                        keys.push_back(p.start+static_cast<int>(std::lround(key.frame*scene.fps/1000.0)));
                    drawTrack("CLIP | "+p.clip+" | "+p.node+" | "+std::to_string(scene.clips.at(p.clip).keys.back().frame)+" ms",0,keys);
                }
            } else if (displayBar > timelineHeight)
                drawKeyTracks(scene, canvas, tracks,
                              materialRows, selectedKeys, keyDrag, selectedMaterialKey,
                              width, displayBar, scale, trackScroll,
                              selected, poseMode);
            drawTimelinePlayhead(canvas, scale, frame, displayBar);
            canvas.setVerticalOrigin(0);
            movieBadge = animationBadge = localTimeBadge = {};
            bodyBadge = {};
            dimensionsBadge = {};
            if(inlineEdit) tips.begin();
            if (!projectNotes && (timelineVisible || inlineEdit) && overlayFonts.hasFont()) {
                const int columnWidth = std::max(0, (width - 60) / 2);
                const int top = base + displayBar;
                const bool actionable = controlsVisible() && !panel;
                const bool local = editStrip >= 0;
                if (displayBar > 0 && !inlineEdit && !panel && !renderView) {
                    const int left = showTimelineActions() ? 124 : 4;
                    const auto time = local ? animationLabel(scene,strips[editStrip]) + " | " +
                        std::to_string(strips[editStrip].displayFrame(frame)) : "Movie | " + std::to_string(scene.start+frame);
                    localTimeBadge = bitgui::HudControl::readout(canvas,{left,top+2,width-left-4,height-top-2},
                        time,local ? "Local frame. Return to the movie (Esc)" : "Frame on the main timeline",
                        local,local && actionable,bitgui::CalloutAnchor::right);
                }
                constexpr int margin = 12, rowGap = 2, minButtonHeight = 32;
                bitgui::CalloutPanel cameraPanel;
                if (splitCamera) {
                    cameraPanel.bounds = bitgui::HudControl::readoutColumn(canvas,
                        {margin,top,columnWidth,height-margin-top},
                        {{"View:",viewedCamera},
                         {"Movie:",movieCamera,"Preview the movie camera and cuts (F12)",actionable ? &movieBadge : nullptr}});
                } else {
                    drawCalloutColumn(canvas,{cameraLabel},width,height,top,bitgui::CalloutAnchor::left,
                                      columnWidth,{},true,margin,nullptr,&cameraPanel);
                }
                const int selectionTop = cameraPanel.bounds.y - rowGap;
                if (scene.objects.empty() && actionable && nav.focus && nav.focus->framed) {
                    // Panning can move the orbit pivot away from the center of the viewport.
                    const auto camera = previewCamera(scene,frame,nav,float(displayView.width)/displayView.height);
                    const auto pivot = projectMeshPoint(nav.focus->point,compose(camera.projection,camera.view),
                                                        {0,0,width,height});
                    constexpr int pivotGap = 14;
                    constexpr auto label = "Orbit pivot";
                    const int labelHeight = canvas.font().ascent + canvas.font().descent;
                    const int labelWidth = bitgui::measureBdfLine(canvas.font(),label);
                    if (pivot && width >= labelWidth && pivot->y < selectionTop && pivot->y - pivotGap - labelHeight >= top) {
                        const int x = std::clamp(int(pivot->x) - labelWidth/2,0,width-labelWidth);
                        const int y = int(pivot->y) - pivotGap - labelHeight;
                        bitgui::drawBdfLine(canvas,label,x,width,y+canvas.font().descent,{.76f,.72f,.87f});
                        canvas.tooltip(x,y,labelWidth,labelHeight,"Select a node and press F to orbit around it.");
                    }
                }
                const int selectionHeight = selectionTop + margin;
                if (selected >= 0) {
                    const bool renaming = inlineEdit && inlineEdit->target == EditTarget::name;
                    const auto& active = scene.objects[selected];
                    const std::string prefix = secondarySelection.empty() ? "" :
                        std::to_string(secondarySelection.size()+1) + " selected | Active ";
                    auto name = prefix + (renaming ? inlineEdit->text : active.name);
                    if (!renaming && active.parent >= 0)
                        name += " | Parent " + scene.objects[active.parent].name;
                    using Lines = std::initializer_list<std::string_view>;
                    bitgui::CalloutPanel nodePanel{minButtonHeight};
                    if (renaming) {
                        drawCalloutColumn(canvas, {name}, width,selectionHeight,
                                          top, bitgui::CalloutAnchor::left, columnWidth,
                                          bitgui::CalloutCaret{prefix.size() + inlineEdit->caret, 0},true,margin,nullptr,&nodePanel);
                    } else {
                        std::string detail;
                        if (editingPoints()) detail = "SPLINE POINT | [ ] cycle, M move, Tab finish";
                        else if (meshEdit)
                            detail = (scene.objects[selected].skin ? "BIND POSE | " : "VERTEX EDIT | ") +
                                     (vertexOverlay.cursor ? "Vertex " + std::to_string(*vertexOverlay.cursor) + " | " : std::string{}) +
                                     std::to_string(vertexOverlay.selection.size()) + " selected";
                        else if (!scene.objects[selected].material.empty()) {
                            const auto& material = scene.objects[selected].material;
                            const auto uses = scene.materialUseCount(material);
                            detail = material + " | " + std::to_string(uses) + (uses == 1 ? " mesh" : " meshes");
                        }
                        drawCalloutColumn(canvas,detail.empty() ? Lines{name} : Lines{name,detail},
                            width,selectionHeight,top,bitgui::CalloutAnchor::left,columnWidth,{},true,margin,nullptr,&nodePanel);
                        const auto& row = nodePanel.bounds;
                        if (row.width && actionable && !local && !meshEdit && !editingPoints()) {
                            const auto rows = activeAnimationRows(scene,strips,selected,frame);
                            if (!rows.empty()) {
                                const auto& strip = strips[rows.front()];
                                auto text = animationLabel(scene,strip);
                                if (rows.size() > 1) text += " +" + std::to_string(rows.size()-1);
                                else text += " | " + std::to_string(strip.displayFrame(std::min(frame,strip.last))) +
                                             (frame > strip.last ? " held" : "");
                                constexpr int sourceHeight = 36;
                                const int y = row.y - rowGap - sourceHeight;
                                if (y >= top)
                                    animationBadge = bitgui::HudControl::readout(canvas,{margin,y,columnWidth,sourceHeight},text,
                                        "Inspect animation driving " + active.name + " (O, I)",true,true);
                            }
                        }
                        if (!hidePhysics && row.width && (controlsVisible() || bodyEditor) && !meshEdit && secondarySelection.empty() &&
                            !scene.objects[selected].batches.empty() && !scene.previewClip && editStrip < 0) {
                            if (bodyBadgeNode != selected || bodyBadgeText.empty()) {
                                bodyBadgeNode = selected;
                                try {
                                    const auto settings = makeBodyEditor(selected).draft;
                                    bodyBadgeText =
                                        settings.body == "none"
                                            ? "Physics"
                                            : settings.body + " | " +
                                                  std::array<std::string, 5>{"Box", "Sphere", "Capsule", "Cylinder",
                                                                             "Plane"}[int(settings.shape)];
                                } catch (const std::exception &) {
                                    bodyBadgeText = "Physics";
                                }
                            }
                            const int x = row.x + row.width + 4;
                            const int buttonWidth = 32 + bitgui::measureBdfLine(canvas.font(), bodyBadgeText);
                            bodyBadge = {x, row.y, std::min(buttonWidth,width-x-4), row.height};
                            bitgui::HudControl(bodyBadge).disclosure(canvas,bodyEditor ? "Physics" : bodyBadgeText,
                                                                      "Edit physics body (O, B)",bool(bodyEditor));
                        } else bodyBadgeNode = -1;
                        if (row.width && controlsVisible() && !inlineEdit && canSizePrimitive()) {
                            const int x = bodyBadge.width ? bodyBadge.x + bodyBadge.width + 4 : row.x + row.width + 4;
                            const int w = 32 + bitgui::measureBdfLine(canvas.font(),"Dimensions");
                            dimensionsBadge = x+w <= width ? bitgui::CalloutRow{x,row.y,w,row.height} :
                                bitgui::CalloutRow{std::max(0,width-w),row.y-rowGap-minButtonHeight,std::min(w,width),minButtonHeight};
                            bitgui::HudControl(dimensionsBadge).disclosure(canvas,"Dimensions","Set local mesh dimensions (O, D)");
                        }
                    }
                }
            }
            if (inlineEdit && inlineEdit->target != EditTarget::name && overlayFonts.hasFont()) {
                auto& edit = *inlineEdit;
                if (edit.target==EditTarget::uv) {
                    const auto tile = uvTile(width,height);
                    canvas.tooltip(tile.x,tile.y,tile.width,tile.height,"Position the UV corner");
                    canvas.rect(tile.x,tile.y,tile.width,tile.height,{.09f,.12f,.15f,.94f});
                    flushHud();
                    renderer.drawUvFace(space.pixelWidth,space.pixelHeight,framebufferView(space,tile),scene.objects.at(selected).batches.at(uvCorner.first),uvCorner.second);
                }
                const bool range = edit.target == EditTarget::rangeStart || edit.target == EditTarget::rangeEnd;
                const int x = (edit.frame<0 || edit.target==EditTarget::uv || edit.target==EditTarget::clipName) ? width/2-60 : range ? renderMarkerX(scale, scene.renderRange, edit.target == EditTarget::rangeEnd) :
                                      scale.x(edit.frame);
                const int y = (edit.frame<0 || edit.target==EditTarget::uv || edit.target==EditTarget::clipName) ? height/2 : base + (edit.row < 0 ? rulerHeight : keyTrackCenter(displayBar, edit.row) + 14);
                const int top = std::min(height, y + 38);
                const std::string_view label = edit.target == EditTarget::uv ? "U, V" : edit.target == EditTarget::clipName ? "New clip name" : edit.target == EditTarget::bakeStart ? "Bake start" : edit.target == EditTarget::bakeEnd ? "Bake end" : edit.target == EditTarget::rangeStart ? "Render start" :
                    edit.target == EditTarget::rangeEnd ? "Render end" :
                    edit.target == EditTarget::materialValue ? std::string_view(edit.property) : "Frame";
                if (edit.target == EditTarget::clipName || edit.pad) {
                    const int w = std::min(width, 320), row = std::min(42,height/8);
                    const int left = (width-w)/2, bottom = (height-5*row)/2;
                    if (edit.pad) {
                        edit.padBounds = {left,bottom,w,4*row};
                        bitgui::HudControl({left,bottom+4*row,w,row}).button(canvas,
                            (!edit.property.empty() ? edit.property + "   " : edit.clipTime ? "Clip frame   " : "Movie frame   ") + edit.pad->value());
                        edit.pad->draw(canvas, edit.padBounds);
                    } else {
                        const auto layout = SDL_HasScreenKeyboardSupport() ? bitgui::TextPad::Layout::native
                                                                           : bitgui::TextPad::Layout::identifier;
                        edit.namePad.draw(canvas,width,height,label,edit.text,edit.caret,"Create clip",layout);
                    }
                } else if (edit.fields) {
                    if (edit.picker) edit.picker->draw(canvas,width,height);
                    else edit.fields->draw(canvas,width,edit.target == EditTarget::uv ? height/2 : height,draftSize(edit));
                } else drawCalloutColumn(canvas, {edit.text, label}, width, top, 0,
                                  bitgui::CalloutAnchor::left, std::min(edit.target == EditTarget::materialValue ? 300 : 180,
                                                               width - 24), bitgui::CalloutCaret{edit.caret}, true, x - 28);
            }
            if (clipDrop && transformMenu && overlayFonts.hasFont()) {
                const auto& choice=currentClipChoice();
                const int duration=choice.kind==ClipKind::skin ? skinClipRange(scene,choice).lastFrame :
                    scene.clipDuration(clipSource(choice.name,choice.node));
                const int x=scale.x(*clipDrop);
                flushHud();
                canvas.rect(x,base+4,std::max(3,std::min(width,scale.x(*clipDrop+duration))-x),8,{.2f,.9f,.85f,.85f});
            }
            flushHud();
            if(navigator || transformMenu || projectNotes || bodyEditor) tips.begin();
            if (files && navigator && overlayFonts.hasFont()) {
                files->draw(*navigator, canvas, width, height, hudAccent, fileSearch);
            } else if (navigator && overlayFonts.hasFont())
                navigator->draw(canvas, width, height,
                                navigatorModel(scene), [&](int node) {
                                    return node == selected || std::any_of(secondarySelection.begin(), secondarySelection.end(),
                                        [node](const auto& entry) { return entry.first == node; });
                                }, hudAccent);
        }
        if (renderView) {
            previewPlay(width,height).toggle(canvas,playing ? "Pause" : "Play",playing,"Toggle playback (Space)");
            previewClose(width,height).closeButton(canvas,"Return to editor (Esc or F12)");
        }
        if (showTimelineActions())
            timelineActionControl(width,height).disclosure(canvas,"Timeline","Actions for this clip or key (Shift+K)");
        if (hasToolbar())
            viewportBar(width, height).draw(canvas, barInput.selecting(), hudAccent, showControlLabels,
                barHelp);
        if (panel == Button::window && timelineVisible && controlsVisible()) {
            if (windowPage == WindowPage::grid) {
                auto row = [&](SettingControl id) { return widget(id,width,height); };
                row(SettingControl::gridBack).choice(canvas,"< Window",false,true,true,"Return to window settings");
                row(SettingControl::showGrid).toggle(canvas,"Show grid",grid.visible,"Hide or show the grid (H). Hidden grids do not snap.");
                row(SettingControl::preset).disclosure(canvas,grid.layout().label,"Cycle Origin, Room and Loft (P)");
                row(SettingControl::moveGrid).disclosure(canvas,"Move grid","Drag in the XZ plane (M)");
                row(SettingControl::positionGrid).disclosure(canvas,"Grid center","Set world coordinates (E) | " + xyz(grid.center));
                row(SettingControl::resetGrid).choice(canvas,"Reset center",false,false,true,"Return to the world origin (R)");
                row(SettingControl::vertexSnap).toggle(canvas,"Snap vertices",grid.vertices,"Match a vertex to another vertex (V)");
                row(SettingControl::originSnap).toggle(canvas,"Snap origins",grid.origins,"Snap to another node's origin (O)");
                row(SettingControl::gridSnap).toggle(canvas,grid.intersections && !grid.visible ? "Grid snap paused" : "Snap grid",
                    grid.intersections,"Snap to grid intersections every 0.25 units (G)");
            } else if (windowPage == WindowPage::gizmos) {
                widget(SettingControl::back,width,height).button(canvas,"< Window");
                widget(SettingControl::move,width,height).toggle(canvas,"Move",gizmoTypes[0]);
                widget(SettingControl::rotate,width,height).toggle(canvas,"Rotate",gizmoTypes[1]);
                widget(SettingControl::scale,width,height).toggle(canvas,"Scale",gizmoTypes[2]);
            } else {
                widget(SettingControl::view,width,height).disclosure(canvas,"View","Directions, transform steps, HUD font and postprocessing (F9, V)");
                widget(SettingControl::showPhysics,width,height).toggle(canvas,"Show physics controls",!hidePhysics,"Toggle physics controls (F9, B)");
                widget(SettingControl::handedness,width,height).toggle(canvas,"Left-handed toolbar",leftHanded,"Mirror toolbar positions (F9, H)");
                widget(SettingControl::labels,width,height).toggle(canvas,"Show control labels",showControlLabels);
                widget(SettingControl::setup,width,height).button(canvas,"Gizmo setup >");
                widget(SettingControl::snap,width,height).disclosure(canvas,"Grid & snap","Grid presets, position and snap targets (F9, S)",grid.snaps());
                const auto& levels = renderer.msaa.supported();
                const auto index = std::find(levels.begin(),levels.end(),app.msaaSamples)-levels.begin();
                widget(SettingControl::aa,width,height).slider(canvas,"AA "+sampleLabel(app.msaaSamples),int(index),int(levels.size()),"Adjust antialiasing (F9, A)");
            }
        }
        if (panel && panel != Button::window && timelineVisible && (controlsVisible() || projectRunPanel())) {
            for (int i = 0; i < int(panelItems.size()); ++i) {
                const auto& item = panelItems[i];
                panelRow(i,width,height).choice(canvas,item.label,i == panelChoice,false,bool(item.action),item.hint);
            }
        }
        if (gridMove) {
            tips.begin();
            drawCalloutColumn(canvas,{status},width,height,0,bitgui::CalloutAnchor::center,width-100);
            previewClose(width,height).closeButton(canvas,"Cancel grid move (Esc)");
        }
        if (timelineVisible && (hasToolbar() || inlineEdit) && overlayFonts.hasFont()) {
            if (!status.empty())
                drawCalloutColumn(canvas,{status},width,height,0,bitgui::CalloutAnchor::right,width/2);
#ifdef TOYFIX_WITH_SCHEME
            else if (!schemeStatus.empty())
                drawCalloutColumn(canvas,{schemeStatus},width,height,0,bitgui::CalloutAnchor::right,width/2);
#endif
        }
        if (bodyEditor) {
            const auto cam = previewCamera(scene, frame, displayNavigation, float(width) / height);
            bodyEditor->layout(width, height, scene.worldPoses(frame).at(selected), cam);
            bodyEditor->draw(canvas, base + displayBar, bodyBadge);
        }
        if (transformMenu && overlayFonts.hasFont() && !(placingClip && clipDrop)) {
            transformMenu->setBottomInset(base);
            transformMenu->draw(canvas, width, height, hudAccent);
        }
        if (projectNotes && overlayFonts.hasFont())
            { tips.begin(); projectNotes->draw(canvas, width, height); }
        if (console.open && overlayFonts.hasFont()) {
            auto& consoleCanvas = overlayFonts.system ? *overlayFonts.system : canvas;
            flushHud();
            tips.begin();
            bitgui::Tooltips::Binding consoleTips(consoleCanvas,tips);
            console.draw(consoleCanvas, width, std::max(1,height-42), scene.language == ProjectLanguage::scheme ? "Plague Scheme" : "YAML");
            renderer.flushHud(consoleCanvas, space);
        } else flushHud();
#if defined(__linux__) && !defined(__ANDROID__)
        if (scenePicker) {
            tips.begin();
            scenePicker->draw(canvas, width, height);
            flushHud();
        }
#endif
        const auto& commands = panelCommands();
        for (int i=0; i<int(commands.size()); ++i) {
            const auto bounds = commandBounds(i,int(commands.size()),width,height);
            bitgui::HudControl(bounds).button(canvas,commands[i].label);
            canvas.tooltip(bounds.x,bounds.y,bounds.width,bounds.height,commands[i].hint);
        }
        tips.draw(canvas,width,height);
        flushHud();
        swap();
    };
    using DraftTiming = ProjectRecovery::Timing;
    auto updateRecovery = [&](DraftTiming timing) {
        // Never capture provisional drags, a test drop or a simulated pose.
        if (interactive || transformDragging || pendingDuplicate || keyDrag || rangeDrag ||
            gridMove || drop || pathPreview || gizmoDrag) return;
        if (!isDirty()) {
            recovery.clear();
            return;
        }
        auto error = recovery.update(scene,workingScene,untitled ? fs::path("Untitled.toyfix") : path.filename(),
                                     history.currentRevision(),editorState(),
                                     recordSetLoaded && scene.recordSet != savedRecordSet,timing);
        if (!error.empty()) report(std::move(error));
    };
    auto enterInteractive = [&](bool recording) {
        closeClip();
        objectKeys = visualKeys = false;
        viewKeys.clear();
        status.clear();
        redraw = true;
        if (recording) {
            loadRecordSet();
            if (candidates.resolve(scene.recordSet).empty()) { openRecordHud(); return; }
        }
        updateRecovery(DraftTiming::beforeRun);
        run = makeRun(0, recording);
        scene.previewKey.reset();
        poseMode = false;
        selectedKeys.clear();
        runStart = Clock::now();
        lastRunFrame = -1;
        editFrame = frame;
        editPlaying = playing;
        frame = startFrame = 0;
        start = runStart;
        editNavigation = nav;
        editSelection = selected;
        editGroup = groupSelected;
        editSecondary = secondarySelection;
        interactive = true;
        keyboardPress=false;
#ifdef TOYFIX_WITH_SCHEME
        scheme.event("interactive-start", "enter");
#endif
        scrubbing = panning = orbiting = false;
        SDL_SetCursor(SDL_GetDefaultCursor());
    };
    struct ViewDirection { const char* label; const char* keys; Matrix orientation; };
    const ViewDirection directions[] = {
        {"Front","vfr",identityMatrix},{"Back","vba",axisRotation(1,180)},
        {"Top","vto",axisRotation(0,90)},{"Bottom","vbo",axisRotation(0,-90)},
        {"Left","vle",axisRotation(1,90)},{"Right","vri",axisRotation(1,-90)}
    };
    auto alignView = [&](const Matrix& orientation) {
        auto before = nav;
        scene.inspectionCamera.clear();
        if (frameSelection(nav,false)) {
            nav.focus->framed = true;
            nav.viewOrientation = orientation;
            nav.yaw = nav.pitch = nav.x = nav.y = 0;
            history.recordView(std::move(before),nav);
            status.clear();
        } else status = "No geometry to frame";
        redraw = true;
    };
    auto resetViewport = [&] {
        scene.inspectionCamera.clear();
        auto before = std::exchange(nav,Navigation{});
        if (!(before == nav)) history.recordView(std::move(before),nav);
        status.clear();
        redraw = true;
    };
    auto openSteps = [&] {
        static constexpr const char* labels[]{"Translation","Rotation (degrees)","Scaling"};
        std::vector<MenuItem> items;
        for (int i=0; i<3; ++i) {
            items.emplace_back(std::string(labels[i])+"   "+bitgui::formatHudNumber(transformSteps[i]),[&,i]{
                startInlineEdit(EditTarget::transformStep,{},-1,i);
                if (inlineEdit) {
                    inlineEdit->property = labels[i];
                    inlineEdit->pad.emplace(transformSteps[i]);
                    status = "Enter a positive transform step";
                }
            });
        }
        playing = false;
        openToolbarMenu("Transform steps",std::move(items));
    };
    auto setEffect = [&](const fs::path& shader) {
        renderer.setPostprocess(shader); // Compile before replacing the project's working reference.
        app.postprocessShader = shader;
        livePostprocess = !shader.empty();
        status = livePostprocess ? "Postprocessing: " + shader.filename().u8string() : "Postprocessing cleared";
        redraw = true;
    };
    auto toggleEffect = [&] {
        if (app.postprocessShader.empty()) {
            if (interactive) status = "Choose a postprocessing shader in the editor first";
            else chooseFile(window,OpenFile::postprocess);
            return;
        }
        if (!livePostprocess) renderer.setPostprocess(app.postprocessShader);
        livePostprocess = !livePostprocess;
        status = livePostprocess ? "Live postprocessing on" : "Live postprocessing off";
        redraw = true;
    };
    auto openEffect = [&] {
        std::vector<MenuItem> items;
        const auto& file = app.postprocessShader;
        if (!file.empty()) items.emplace_back(livePostprocess ? "Turn live preview off" : "Turn live preview on",toggleEffect);
        items.emplace_back("Choose shader...",[&]{ chooseFile(window,OpenFile::postprocess); });
        if (!file.empty()) items.emplace_back("Clear shader",[&]{ setEffect({}); });
        openToolbarMenu("Postprocessing | " + (file.empty() ? std::string("None") : file.filename().u8string()),std::move(items));
    };
    auto openViewMenu = [&] {
        panel.reset();
        std::vector<MenuItem> items;
        for (const auto& direction : directions)
            items.emplace_back(direction.label,[&,orientation=direction.orientation]{ alignView(orientation); });
        items.emplace_back("Reset view",resetViewport);
        items.emplace_back("Transform steps...",openSteps);
        items.emplace_back("Next HUD font (" + overlayFonts.currentName() + ")",[&]{ status = overlayFonts.cycle(); });
        items.emplace_back("Postprocessing...",openEffect);
        openToolbarMenu("View",std::move(items));
    };
    auto openTimelineActions = [&] {
        std::vector<MenuItem> items;
        std::string title = "Timeline";
        playing = false;
        auto move = [&](int at, bool local, std::function<bool(int)> apply) {
            items.emplace_back(local ? "Move to clip frame..." : "Move to movie frame...",
                [&, at, local, apply]{ startTimelineMove(at, local, apply); });
        };
        if (editStrip < 0 && stripSelection >= 0) {
            const int row = stripSelection;
            const auto strip = strips.at(row);
            title = strip.label();
            items.emplace_back("Open clip", [&,row]{ openStrip(row); });
            move(strip.first,false,[&,row,strip](int to){ return moveStrip(row,to-strip.first); });
            if (strip.source == StripSource::placed || strip.source == StripSource::skin)
                items.emplace_back("Remove placement",removeSelectedPlacement);
        } else if (selectedCut && scene.cameraCuts.count(*selectedCut)) {
            const int at = *selectedCut;
            title = "Cut to " + scene.cameraCuts.at(at);
            move(at,false,[&,at](int to){
                if (scene.cameraCuts.count(to)) throw std::runtime_error("A camera cut already exists there");
                moveCameraCut(at,to); selectCameraCut(to); return true;
            });
            items.emplace_back("Remove camera cut",[&,at]{ setCameraCut(at,{}); clearKeyEditTarget(); });
        } else if (editStrip >= 0) {
            title = strips.at(editStrip).label();
            if (auto clip = activeMaterialClip()) {
                const auto prop = activeProperty();
                title += " / " + prop;
                const bool keyed = clip->keys.count(frame) && clip->keys.at(frame).count(prop);
                if (!prop.empty()) items.emplace_back(keyed ? "Edit value..." : "Add property key...",
                    [&,keyed]{ editClipProperty(!keyed); });
                if (keyed) {
                    move(frame,true,[&,from=frame](int to){ retimeProperty(from,to); return true; });
                    items.emplace_back("Remove property key",removePropertyKey);
                }
            } else if (scene.previewClip && !scene.previewClip->node.empty()) {
                const int key = localPoseKeyIndex();
                items.emplace_back(key >= 0 ? "Update pose key" : "Add pose key",setKey);
                if (key > 0) {
                    move(frame,true,[&,key](int to){ return retimeClipKey(key,to); });
                    items.emplace_back("Remove pose key",[&,key]{ removeClipPoseKey(key); });
                }
            } else if (auto selection = materialKeyForEdit()) {
                const auto key = *selection;
                for (const auto& entry : materialKeysForEdit(key.material).at(key.frame)) {
                    const auto& property = entry.first;
                    items.emplace_back("Edit " + property + "...",[&,key,property]{ editMaterialValue(key,property); });
                }
                move(key.frame,false,[&,key](int to){
                    if (scene.materials.at(key.material).keys.count(to)) throw std::runtime_error("Material key already exists there");
                    moveMaterialKey(key.material,key.frame,to); selectMaterialKey(key.material,to,key.row); return true;
                });
                items.emplace_back("Remove material key",[&,key]{
                    history.record(scene.objects,-1,scene.materials);
                    scene.materials.at(key.material).removeKey(key.frame,{});
                    clearKeyEditTarget(); closeClip();
                });
            } else if (strips.at(editStrip).source == StripSource::pose && !selectedKeys.empty()) {
                const int from = selectedKeys.count({selected,frame}) ? frame : selectedKeys.begin()->second;
                move(from,false,[&,from](int to){
                    if (!canMovePoseKeys(scene,selectedKeys,to-from,last)) throw std::runtime_error("Keys collide or exceed the timeline");
                    movePoseKeys(to-from); clearKeyEditTarget(); return true;
                });
                items.emplace_back("Cycle interpolation",[&]{ changeSelectedKeys(false); });
                items.emplace_back("Remove selected pose keys",[&]{ changeSelectedKeys(true); clearKeyEditTarget(); closeClip(); });
            }
            items.emplace_back("Return to movie",closeClip);
        }
        if (!items.empty()) openToolbarMenu(title,std::move(items));
    };
    auto openMaterialProperties = [&] {
        if(selected<0 || !scene.materials.count(scene.objects[selected].material)) {
            status="Select a mesh with a material"; return;
        }
        const auto& material=scene.materials.at(scene.objects[selected].material);
        std::vector<bitgui::NumericHudMenu::Row> rows;
        for(const auto& entry:material.properties)
            if(!material.imageSlot(entry.first)) rows.emplace_back(entry.first);
        if(rows.empty()) { status="This material has no numeric properties"; return; }
        transformMenu.emplace(scene.objects[selected].material,std::move(rows),"Up/Down choose   Enter edit   Esc cancel");
        choiceMenu=ChoiceMenu::baseProperty; placingClip=false;
    };
    auto toggleSmoothShading = [&] {
        if (selected < 0 || groupSelected || scene.objects[selected].batches.empty()) {
            status = "Select a mesh for smoothing";
        } else {
            try {
                auto before = scene.objects;
                auto changed = scene.objects[selected];
                const bool smooth = !changed.smoothShading.value_or(false);
                changed.smoothShading = smooth;
                renderer.prepareMesh(changed);
                scene.objects[selected] = std::move(changed);
                history.record(std::move(before));
                status = smooth ? "Smooth shading" : "Flat shading";
            } catch (const std::exception& error) {
                report(error.what());
            }
        }
    };
    auto copyMaterial = [&](const std::string& name) {
        auto copy = scene.materials.at(name);
        copy.placedValues.clear();
        copy.placedDrivers.clear();
        if (!copy.shaderPath.empty()) copy.shader = renderer.loadEffect(copy.shaderPath);
        return copy;
    };
    auto makeMeshMaterial = [&] {
        auto& node = scene.objects.at(selected);
        const auto base = node.material.empty() ? node.name + "_Material" : node.material + "_Copy";
        auto name = base;
        for (int i = 2; scene.materials.count(name); ++i) name = base + "_" + std::to_string(i);
        auto material = node.material.empty()
            ? Material::phong().withShader(node.shaderPath, node.shaderPath.empty() ? nullptr : renderer.loadEffect(node.shaderPath))
            : copyMaterial(node.material);
        history.record(scene.objects, -1, scene.materials);
        scene.materials.emplace(name, std::move(material));
        node.material = name;
        node.shaderPath.clear();
        node.shader.reset();
        status = "Assigned " + name;
        openMaterialProperties();
        redraw = true;
    };
    auto openMaterialMenu = [&] {
        if (selected < 0 || groupSelected || !secondarySelection.empty() || meshEdit ||
            editStrip >= 0 || scene.objects[selected].batches.empty()) {
            status = "Select one mesh in Object mode";
            return;
        }
        const auto& node = scene.objects[selected];
        const bool named = !node.material.empty();
        const auto uses = named ? scene.materialUseCount(node.material) : 0;
        const auto& shader = named ? scene.materials.at(node.material).shaderPath : node.shaderPath;
        std::vector<MenuItem> items;
        if (!scene.materials.empty()) items.emplace_back("Assign material...", openMaterialHud);
        if (!named || uses > 1) items.emplace_back(named ? "Make unique" : "Create material", makeMeshMaterial);
        if (named) {
            items.emplace_back("Properties...", openMaterialProperties);
            items.emplace_back("Textures...", openTextureSlots);
            if (!hidePhysics) {
                try {
                    const auto details = interactionSpec().describeMaterialDriver(scene, node.material);
                    if (!details.empty())
                        items.emplace_back("Hinge driver...", [&, details] { projectNotes.emplace(details); });
                } catch (const std::runtime_error& error) {
                    // A broken interaction file must not block editing the material.
                    items.emplace_back("Interaction error...", [&, message=std::string(error.what())] {
                        projectNotes.emplace(message);
                    });
                }
            }
        }
        items.emplace_back("Shader: " + (shader.empty() ? std::string("Phong") : shader.filename().u8string()),
                           [&]{ chooseFile(window, OpenFile::materialShader); });
        items.emplace_back("Shader details...", [&, name=node.name] {
            if (selected >= 0 && scene.objects.at(selected).name == name)
                projectNotes.emplace(shaderDetails(selected));
        });
        if (!shader.empty()) items.emplace_back("Restore Phong", [&]{ assign({}); });
        auto title = named ? node.material + " (" + std::to_string(uses) + (uses == 1 ? " mesh)" : " meshes)") : "Material for " + node.name;
        openToolbarMenu(title, std::move(items));
    };
    auto barTransform = [&](SDL_Keycode key) {
        beginEditorTransform(key);
        confirmBarTransform = transformMode != 0;
    };
    auto keyFromBar = [&] {
        if(poseClipOpen()) setKey();
        else if(selected>=0 && !meshEdit) showClips();
        else throw std::runtime_error("Select a node and open an editable pose clip");
    };
    auto prepareBake = [&](int path,int target,RenderRange range,bool location,bool rotation,bool preview) {
        if(editStrip>=0 || interactive) throw std::runtime_error("Return to the movie before baking");
        auto data=sampleSplineBake(scene,path,target,range,location,rotation);
        std::string name="Spline_Bake";
        for(int i=2;scene.hasClip(name);++i) name="Spline_Bake_"+std::to_string(i);
        auto before=scene.sequence;
        auto clips=scene.clips;
        try {
            scene.clips.emplace(name,std::move(data.clip));
            scene.sequence.placements.push_back({name,scene.objects[target].bindingName(),range.first});
            scene.validateSequence();
        } catch(...) {
            scene.clips.swap(clips); std::swap(scene.sequence,before); throw;
        }
        if(preview) {
            scene.clips.swap(clips); std::swap(scene.sequence,before);
            pathPreview=PathPreview{std::move(data.previewOffsets),target,Clock::now(),{}};
            playing=false;
        } else {
            history.record(scene.objects,-1,{}, {}, {},std::move(before),std::move(clips));
            refreshTracks(); seek(range.first);
            status="Baked "+name+" | "+std::to_string(range.last-range.first+1)+" pose keys";
        }
        redraw=true;
    };
    auto runBake = [&](bool preview) {
        try {
            auto [path,target] = bakePair();
            prepareBake(path,target,bakeRange,trackLocation,trackRotation,preview);
        } catch (const std::exception& error) {
            showBakeMenu();
            report(error.what());
        }
    };
    showBakeMenu=[&] {
        const auto [path,target]=bakePair();
        openToolbarMenu("Bake "+scene.objects[path].name+" to "+scene.objects[target].name,{
            {"Start frame   "+std::to_string(scene.start+bakeRange.first),[&]{editFrameNumber(EditTarget::bakeStart,bakeRange.first);}},
            {"End frame     "+std::to_string(scene.start+bakeRange.last),[&]{editFrameNumber(EditTarget::bakeEnd,bakeRange.last);}},
            {std::string(trackLocation?"[x] ":"[ ] ")+"Track location",[&]{trackLocation=!trackLocation;showBakeMenu();}},
            {std::string(trackRotation?"[x] ":"[ ] ")+"Track rotation",[&]{trackRotation=!trackRotation;showBakeMenu();}},
            {"Preview",[&]{runBake(true);}},
            {"Bake",[&]{runBake(false);}}
        });
    };
    auto openBake = [&] {
        bakePair(); bakeRange=scene.renderRange; trackLocation=trackRotation=true;
        playing=false; showBakeMenu();
    };
    auto setTracking = [&](int owner, bool follow, int target) {
        if (interactive || meshEdit || editStrip >= 0 || scene.previewClip || pathPreview || transformMode || bodyEditor)
            throw std::runtime_error("Return to the movie before editing tracking");
        auto& tracking = scene.objects.at(owner).tracking;
        int& current = follow ? tracking.follow : tracking.lookAt;
        if (current == target) return;
        auto before = scene.objects;
        if (follow && target >= 0) {
            const auto pose = scene.worldPoses(frame).at(target);
            std::copy_n(pose.begin()+12, 3, tracking.followOrigin.begin());
        }
        current = target;
        try {
            interactionSpec().orderedLookAt(scene);
        } catch (...) {
            tracking = before[owner].tracking;
            throw;
        }
        history.record(std::move(before));
        status = scene.objects[owner].name + (follow ? " | Follow Position" : " | Look At") +
                 (target < 0 ? " cleared" : " | " + scene.objects[target].name);
        redraw = true;
    };
    auto contactChoices = [&](std::vector<MenuItem>& items) {
        const auto spec = interactionSpec();
        auto offer = [&](int source, int target) {
            const auto& trigger = scene.objects[source];
            const auto& body = scene.objects[target];
            if (body.batches.empty() || !spec.colliderFor(trigger)) return;
            if (body.release && !body.release->contact.empty() && trigger.matchesSidecarName(body.release->contact))
                items.emplace_back("Remove contact release on " + body.name,
                                   [&, target] { setRelease(target, {}); });
            else {
                const std::string prefix = body.release ? "Replace cue: " : "";
                items.emplace_back(prefix + trigger.name + " touches " + body.name + " -> Release " + body.name,
                                   [&, target, contact=trigger.bindingName()] { setRelease(target, ReleaseCue{-1, contact}); });
            }
        };
        const int other = secondarySelection.front().first;
        offer(other, selected);
        offer(selected, other);
    };
    auto whenMenu = [&] {
        std::vector<MenuItem> items;
        auto offer = [&](int source, int target) {
            const auto& trigger = scene.objects.at(source);
            const auto& actor = scene.objects.at(target);
            if (trigger.batches.empty()) return;
            if (trigger.tap) {
                const auto& current = *trigger.tap;
                items.emplace_back("Remove tap on " + trigger.name + " (" + current.clip + " on " +
                                   scene.objects.at(current.target).name + ")",
                                   [&, source] { setTap(source, {}); });
            }
            for (const auto& [name, clip] : scene.clips) {
                if (!acceptsClip(actor, clip)) continue;
                if (trigger.tap && trigger.tap->target == target && trigger.tap->clip == name) continue;
                items.emplace_back(std::string(trigger.tap ? "Replace tap on " : "Tap ") + trigger.name +
                                   " -> Play " + name + " on " + actor.name,
                                   [&, source, target, clipName=name] { setTap(source, TapClip{target, clipName}); });
            }
        };
        if (secondarySelection.empty()) {
            offer(selected, selected);
            const auto& actor = scene.objects[selected];
            if (!hidePhysics && actor.release && !actor.release->contact.empty())
                items.emplace_back("Remove contact release on " + actor.name, [&, selectedNode=selected] {
                    setRelease(selectedNode, {});
                });
        } else {
            const int other = secondarySelection.front().first;
            offer(other, selected);
            offer(selected, other);
            if (!hidePhysics) contactChoices(items);
        }
        if (items.empty())
            throw std::runtime_error(hidePhysics ? "Select a mesh and a node with a pose clip"
                : "Select a mesh and a clip owner, or a collider and a mesh to release");
        openToolbarMenu("When -> Do", std::move(items));
    };
    auto releaseMenu = [&] {
        if (selected < 0 || secondarySelection.size() > 1 || meshEdit || editStrip >= 0)
            throw std::runtime_error("Select a target, or a target and a contact object");
        std::vector<MenuItem> items;
        if (secondarySelection.empty()) {
            int node = selected;
            auto &o = scene.objects[node];
            items.emplace_back("Release " + o.name + " at frame " + std::to_string(scene.start + frame),
                               [&, node] { setRelease(node, ReleaseCue{frame, {}}); });
            if (o.release) {
                auto cue = *o.release;
                items.emplace_back("Remove " +
                                       (cue.contact.empty()
                                            ? "frame " + std::to_string(scene.start + cue.frame)
                                            : "contact " + cue.contact) +
                                       " release",
                                   [&, node] { setRelease(node, {}); });
            }
        } else {
            contactChoices(items);
            if (items.empty())
                throw std::runtime_error("Set up the contact object's collider first");
        }
        openToolbarMenu("Release", std::move(items));
    };
    auto ragdollMenu = [&] {
        if (selected < 0 || !scene.objects[selected].skin || !secondarySelection.empty())
            throw std::runtime_error("Select one skinned character");
        std::vector<MenuItem> items{{"Test drop", [&] { startDrop(selected); }}};
        if (scene.objects[selected].skin->autoRagdoll) {
            items.emplace_back("Release cue", releaseMenu);
            items.emplace_back("Disable ragdoll", [&] {
                auto skin = std::make_shared<Skin>(*scene.objects[selected].skin);
                skin->autoRagdoll = false;
                history.record(scene.objects);
                scene.objects[selected].skin = std::move(skin);
                scene.objects[selected].release.reset();
            });
        }
        openToolbarMenu("Auto Ragdoll", std::move(items));
    };
#ifdef __ANDROID__
    AndroidPairing pairing;
#endif
    auto toggleRenderView = [&] {
        scene.previewKey.reset();
        closeClip();
        renderView = !renderView;
        scrubbing = panning = orbiting = false;
        status.clear();
        redraw = true;
    };
    bool exportAfterSave = false;
    auto movieNeedsSave = [&] {
        return untitled || history.dirty() || savedSettings.msaaSamples != app.msaaSamples ||
               savedSettings.postprocessShader != app.postprocessShader;
    };
    auto chooseMovieDestination = [&] {
        auto output = fs::absolute(path);
        output.replace_extension(".mp4");
#ifdef __ANDROID__
        pickAndroidDocument(AndroidPicker::video,output.filename());
#elif defined(__linux__)
        pickerResult = videoDialog;
        scenePicker.emplace(window,output.parent_path(),std::vector<std::string>{".mp4"},output.filename());
#else
        static const SDL_DialogFileFilter filter[] = {{"MP4 video", "mp4"}};
        static int code = videoDialog;
        SDL_ShowSaveFileDialog(saveDialogResult,&code,window,filter,1,output.u8string().c_str());
#endif
        choosingVideo = true;
        redraw = true;
    };
    auto saveAndExport = [&] {
        if (untitled) {
            chooseSceneDestination();
            exportAfterSave = choosingSceneSave;
        } else {
            save();
            chooseMovieDestination();
        }
    };
    auto exportSavedMovie = [&] {
        if (movieNeedsSave())
            openToolbarMenu("Save project before exporting",{{"Save and export...",saveAndExport}});
        else chooseMovieDestination();
    };
    auto prepareMovie = [&] {
        if (scene.renderCameraName(frame).empty())
            openToolbarMenu("A movie camera is needed",{{"Use current viewport",[&]{
                cutToCurrentView();
                if (!scene.renderCameraName(frame).empty()) exportSavedMovie();
            }}});
        else exportSavedMovie();
        redraw = true;
    };
    auto requestVideoExport = [&] {
        if (choosingVideo || choosingSceneSave) return;
        playing = false;
        if (videoExport.running()) {
            openToolbarMenu("An export is already running",{});
            return;
        }
        try {
            videoExport.check({scene.width, scene.height, scene.fps});
            openToolbarMenu("Checking video export...",{{"Cancel",nullptr}},false);
            choiceMenu = ChoiceMenu::videoCheck;
        } catch (const std::exception& error) { report(error.what()); }
    };
    auto toggleNotes = [&] {
        if (projectNotes) {
            projectNotes.reset();
            status.clear();
        } else {
            try {
                if (!overlayFonts.hasFont()) throw std::runtime_error("Project notes require a HUD font");
                projectNotes.emplace(app.projectText.empty() ? "This project has no notes." : readNotes(app.projectText));
                if (run) run->clearRuleInput(frame);
            } catch (const std::exception& error) { report(error.what()); }
        }
        redraw = true;
    };
    auto setNotes = [&](fs::path file) {
        if (!file.empty()) {
            file = fs::absolute(file).lexically_normal();
            if ((!untitled && !project.files.packed() && file.lexically_relative(path.parent_path()).empty()) ||
                file.u8string().find_first_of("\r\n") != std::string::npos)
                throw std::runtime_error("Choose a notes file that can be saved relative to the project");
            readNotes(file); // Keep the previous reference if the replacement cannot be read.
        }
        app.projectText = std::move(file);
        status = app.projectText.empty() ? "Notes reference cleared" : "Project notes: " + app.projectText.filename().u8string();
        redraw = true;
    };
    auto openNotesMenu = [&] {
        const auto& file = app.projectText;
        std::vector<MenuItem> items;
        if (!file.empty()) items.emplace_back("Read notes (F4)", toggleNotes);
        items.emplace_back("Choose notes file...", [&] {
            chooseNotesFile(window, app.projectText.empty() || project.files.packed() ? path.parent_path() : app.projectText.parent_path());
        });
        if (!file.empty()) items.emplace_back("Clear reference", [&] { setNotes({}); });
        openToolbarMenu("Project notes | " + (file.empty() ? std::string("None") : file.filename().u8string()), std::move(items));
    };
    auto toggleConsole = [&] {
        if (!projectScript) status = "The project console requires LANGUAGE yaml or scheme";
        else if (console.open) {
            console.open = false;
            SDL_StopTextInput(window);
        } else if (SDL_StartTextInput(window)) {
            console.open = true;
            if (run) { run->clearRuleInput(frame); run->release(frame); }
        } else report(SDL_GetError());
        redraw = true;
    };
    auto consoleKey = [&](SDL_Keycode key,SDL_Keymod modifiers) {
        console.key(key,modifiers,[&](const std::string& source) {
            auto reply = projectScript->submit(source,run.get(),frame);
            return bitgui::ConsoleReply{std::move(reply.text),reply.incomplete};
        });
    };
    auto showMessages = [&] {
        std::string text = "Recent messages";
        for (const auto& entry : messages)
            if (!hidePhysics || !entry.physics) text += "\n\n" + entry.text;
        if (text == "Recent messages") text += "\n\nNo messages for this project yet.";
        projectNotes.emplace(text);
        if (run) run->clearRuleInput(frame);
        redraw = true;
    };
    auto showHelp = [&] {
        constexpr char guideUrl[] = "https://toyfix.org/guide/";
        if (!SDL_OpenURL(guideUrl)) status = std::string("Open the guide in your browser at ") + guideUrl;
        redraw = true;
    };
    auto togglePanel = [&](Button button) {
        if (panel == button) { panel.reset(); return; }
        panelItems.clear();
        panelWidth = minPanelWidth;
        panelGroupStart = -1;
        panelChoice = 0;
        windowPage = WindowPage::settings;
        switch (button) {
        case Button::cameraLabel:
            playing = false;
            panelItems.emplace_back(scene.inspectionCameraNode() < 0 ? "Cut to viewport here" :
                "Cut to " + scene.inspectionCamera + " here",cutToCurrentView);
            if (scene.cameraCuts.count(frame))
                panelItems.emplace_back("Clear cut here",[&]{ setCameraCut(frame,{}); });
            break;
        case Button::project:
            if (!interactive) {
                panelItems = {{"New", [&]{ switchDocument({{},false,true}); }},
                              {"Open", [&]{ chooseFile(window, OpenFile::sceneOrFbx); }},
                              {"Save As (ZIP)...", [&]{ requestSave(true); }, "Save as one portable .toyfix file (Ctrl+Shift+S)"},
                              {"Collect unpacked...", chooseCollectionFolder, "Copy the scene and assets to a folder, keeping this project open"}};
#ifdef __ANDROID__
                panelItems.emplace_back("Open project folder", []{ pickAndroidDocument(AndroidPicker::folder); });
                if (pairing.available())
                    panelItems.emplace_back(pairing.token.empty() ? "Connect to ChatGPT" : "Disconnect ChatGPT", [&]{
                        if (pairing.token.empty()) status = "Pairing code: " + pairing.connect(control.mailbox());
                        else { pairing.disconnect(); status = "ChatGPT disconnected"; }
                    });
#endif
                panelItems.emplace_back("Browse workspace",[&]{ openNavigator(true); });
            }
            if (interactive) panelItems.emplace_back("Project notes", toggleNotes);
            else panelItems.emplace_back("Project notes...", openNotesMenu);
            panelItems.emplace_back("Recent messages",showMessages,"Review warnings and tips (Shift+F1)");
            panelItems.emplace_back("Help",showHelp);
            if (projectScript) panelItems.emplace_back("Script console",toggleConsole);
            if (!interactive) {
                panelItems.emplace_back("Movie settings...", [&] {
                    const auto fps = bitgui::formatHudNumber(float(scene.fps));
                    openToolbarMenu("Movie settings", {
                        {"Resolution   " + std::to_string(scene.width) + " x " + std::to_string(scene.height) + " px", [&] {
                            startInlineEdit(EditTarget::resolution, {}, -1);
                            if (inlineEdit) loadComponentValue("Resolution (px)", {2, {float(scene.width), float(scene.height)}});
                        }},
                        {"Frame rate   " + fps + " fps", [&, fps] {
                            closeClip();
                            startInlineEdit(EditTarget::frameRate, fps, -1);
                            if (!inlineEdit) return;
                            inlineEdit->property = "Frame rate (fps)";
                            inlineEdit->pad.emplace(float(scene.fps));
                            status = "Frames per second | Keys and cuts stay on their frames";
                        }}
                    });
                });
                panelItems.emplace_back("Preview render",toggleRenderView);
                panelItems.emplace_back("Export video...",requestVideoExport);
            }
            break;
        case Button::object:
            if (!meshEdit) {
                const auto space = bitgui::DisplaySpace::fromWindow(window);
                if (selected >= 0 && !viewportBar(space.width,space.height).contains(Button::keyPose))
                    panelItems.emplace_back(poseClipOpen() ? "Set pose key" : "Clips...",keyFromBar);
            }
            if (editStrip < 0 && selected >= 0 && !groupSelected && secondarySelection.empty() &&
                !scene.objects[selected].batches.empty()) {
                panelItems.emplace_back("Mesh...", [&]{
                    const bool smooth = scene.objects.at(selected).smoothShading.value_or(false);
                    std::vector<MenuItem> items;
                    if (canSizePrimitive()) items.emplace_back("Dimensions...",openDimensions);
                    if (meshEdit) {
                        items.emplace_back("Edit UV corners...", openUvCorners);
                        items.emplace_back("Select all vertices", selectAllVertices);
                        items.emplace_back("Clear vertex selection", clearVertices);
                        items.emplace_back("Previous vertex", [&]{ stepVertex(false); });
                        items.emplace_back("Next vertex", [&]{ stepVertex(true); });
                        if (vertexOverlay.cursor) {
                            const unsigned id = *vertexOverlay.cursor;
                            const auto action = vertexOverlay.selection.count(id) ? "Deselect vertex " : "Select vertex ";
                            items.emplace_back(action + std::to_string(id), [&, id]{ toggleVertex(id); });
                        }
                    } else items.emplace_back(smooth ? "Smooth shading: On" : "Smooth shading: Off", toggleSmoothShading);
                    openToolbarMenu("Mesh", std::move(items));
                });
                if (!meshEdit) panelItems.emplace_back("Material...", openMaterialMenu);
            }
            if (!meshEdit && editStrip < 0 && selected >= 0 && !groupSelected && secondarySelection.empty() && scene.objects[selected].light) {
                panelItems.emplace_back("Light...", [&] {
                    if (selected < 0 || !scene.objects.at(selected).light)
                        throw std::runtime_error("Select a light to edit its properties");
                    const auto& light = *scene.objects[selected].light;
                    MaterialValue color{3};
                    std::copy(light.color.begin(), light.color.end(), color.values.begin());
                    const MaterialValue intensity{1,{light.intensity}};
                    std::vector<MenuItem> items;
                    auto property = [&](const std::string& label, MaterialValue value) {
                        items.emplace_back(label + "   " + formatMaterialValue(value), [&,label,value] {
                            startInlineEdit(EditTarget::lightValue, {}, -1);
                            if (!inlineEdit) return;
                            inlineEdit->nodeName = scene.objects.at(selected).name;
                            loadComponentValue(label,value);
                        });
                    };
                    property("Color",color);
                    property("Intensity",intensity);
                    openToolbarMenu("Light",std::move(items));
                });
            }
            if (selected >= 0 && !meshEdit && editStrip < 0 && !scene.previewClip && !previewSkin) {
                const auto& child = scene.objects.at(selected);
                if (secondarySelection.size() <= 1)
                    panelItems.emplace_back("When -> Do...", whenMenu);
                panelItems.emplace_back("Behavior...", [&,name=child.name] {
                    if (selected < 0 || scene.objects.at(selected).name != name) return;
                    projectNotes.emplace(behavior(selected, !hidePhysics));
                    redraw = true;
                });
                if (child.parent >= 0 && secondarySelection.empty()) {
                    const auto parentName = scene.objects.at(child.parent).name;
                    panelItems.emplace_back("Parent > " + parentName, [&,childName=child.name,parentName] {
                        if (selected < 0 || scene.objects.at(selected).name != childName) return;
                        const int parent = scene.objects[selected].parent;
                        if (parent >= 0 && scene.objects.at(parent).name == parentName)
                            selectNode(parent,false,false);
                    }, "Select the parent object");
                    if (!isSplinePoint(scene,selected))
                        panelItems.emplace_back("Clear parent", [&]{ clearParent(selected); },
                                                "Keep the current world pose (Alt+P)");
                }
            }
            if (!meshEdit && editStrip < 0 && selected >= 0 && secondarySelection.size() <= 1) {
                const bool pair = !secondarySelection.empty();
                const int owner = pair ? secondarySelection.front().first : selected;
                const auto& node = scene.objects[owner];
                for (bool follow : {false, true}) {
                    int target = pair ? selected : (follow ? node.tracking.follow : node.tracking.lookAt);
                    if (target < 0) continue;
                    auto label = pair ? node.name + (follow ? " follows " : " looks at ")
                                      : std::string(follow ? "Clear Follow Position: " : "Clear Look At: ");
                    panelItems.emplace_back(label + scene.objects[target].name,
                        [&, owner, follow, pair, target]{ setTracking(owner, follow, pair ? target : -1); });
                }
            }
            if (movieSelection())
                panelItems.emplace_back("Transform...",openNodeTransform,secondarySelection.empty() ?
                    "Absolute position, rotation, scale and size (O, X)" : "Move, rotate and scale about the selection center (O, X)");
            if (meshSelection())
                panelItems.emplace_back("Apply Transform...",openApplyTransform,
                                        "Bake local transforms into each mesh and keep it in place (Ctrl+A)");
            panelGroupStart = int(panelItems.size());
            panelItems.emplace_back("Scene navigator",[&]{ openNavigator(); },"Find an object (Ctrl+F)");
            if (!meshEdit) {
                auto command = [&](std::string text, bool enabled, std::function<void()> action,
                                   std::string hint, std::string reason) {
                    panelItems.emplace_back(std::move(text),enabled ? std::move(action) : nullptr,
                                            enabled ? std::move(hint) : std::move(reason));
                };
                command("Rename",singleObject(),[&]{ startInlineEdit(EditTarget::name,scene.objects[selected].name); },
                        "Rename the active object (F2)","Select one object to rename");
                command("Repeat duplicate",singleMovieMesh() && duplicateOffset.has_value(),repeatDuplicate,
                        "Copy with the last displacement (Shift+R)",
                        duplicateOffset ? "Select one mesh on the movie timeline" : "Duplicate and move a mesh first");
                command("Duplicate",singleMovieMesh(),[&]{ duplicate(std::nullopt,true); },
                        "Copy this mesh and move it (Shift+D)","Select one mesh on the movie timeline");
                command("Add child...",singleObject(),[&]{ openAddMenu(true); },
                        "Create under the active object (Shift+A)","Select one object to use as parent");
                panelItems.emplace_back("Add object...",[&]{ openAddMenu(false); },"Create at the scene root (A)");
            }
            panelChoice = int(panelItems.size())-1;
            break;
        case Button::physics:
            panelItems.emplace_back("World settings...", [&] {
                const auto spec = interactionSpec();
                const bool generated = std::any_of(scene.objects.begin(), scene.objects.end(),
                    [](const Object& node) { return node.skin && node.skin->autoRagdoll; });
                const auto engine = spec.effectiveEngine(physicsOverride, generated);
                const auto speed = static_cast<float>(spec.physicsSpeed);
                const char* engineLabel = spec.physics.empty() && !generated ? "None (no bodies)" : physicsEngineName(engine);
                openToolbarMenu(std::string("World settings | Engine: ") + engineLabel, {
                    {"Simulation speed   " + bitgui::formatHudNumber(speed) + "x", [&,speed] {
                        startInlineEdit(EditTarget::worldSpeed, bitgui::formatHudNumber(speed), -1);
                        if (!inlineEdit) return;
                        inlineEdit->property = "Simulation speed";
                        inlineEdit->pad.emplace(speed);
                        report("Enter a speed greater than 0 and at most 1");
                    }}
                });
            });
            if (selected < 0) break;
            if (!scene.objects[selected].batches.empty() && secondarySelection.empty())
                panelItems.emplace_back("Body settings",openPhysics);
            panelItems.emplace_back("Release cue",releaseMenu);
            if (scene.objects[selected].skin && secondarySelection.empty())
                panelItems.emplace_back("Auto Ragdoll",ragdollMenu);
            break;
        case Button::recording:
            panelItems = {{"Recording set",openRecordHud},
                          {"Record Interactive take",[&]{ enterInteractive(true); }}};
            break;
        default: break;
        }
        if ((button == Button::object || button == Button::cameraLabel) && overlayFonts.active)
            for (const auto& item : panelItems)
                panelWidth = std::max(panelWidth, bitgui::measureBdfLine(overlayFonts.active->font(), item.label) + 24);
        panel = button;
    };
    auto activatePanelItem = [&](int index, int width, int height) {
        const auto& item = panelItems.at(index);
        const auto& action = item.action;
        if (!action) {
            status = item.hint;
            redraw = true;
            return;
        }
        const auto source = panelRow(index,width,height).bounds();
        panel.reset();
        runMenuAction(source,action);
    };
    auto zoomExtents = [&](Viewport view, int bottomInset) {
        finishViewGesture();
        status = navigate([&](Navigation& n) {
            return frameSceneExtents(scene, frame, n, view.width, view.height, bottomInset);
        }) ? "" : "No geometry to frame";
        redraw = true;
    };
    auto toolbarCommand = [&](Button button, Viewport view, int bottomInset) {
        switch (button) {
        case Button::window: case Button::project: case Button::object:
        case Button::cameraLabel: case Button::physics: case Button::recording: togglePanel(button); break;
        case Button::multiSelect:
            multiSelect = !multiSelect;
            if (multiSelect) barInput.select(true);
            break;
        case Button::zoomExtents: zoomExtents(view, bottomInset); break;
        case Button::save: requestSave(false); break;
        case Button::vertexEdit: toggleVertexMode(); break;
        case Button::deleteObject: deleteSelected(); break;
        case Button::move: barTransform(SDLK_M); break;
        case Button::rotate: barTransform(SDLK_R); break;
        case Button::scale: barTransform(SDLK_S); break;
        case Button::undo: stepHistory(false); break;
        case Button::redo: stepHistory(true); break;
        case Button::axisX: case Button::axisY: case Button::axisZ:
            rotationAxis = button==Button::axisX ? 'x' : button==Button::axisY ? 'y' : 'z';
            transformPrompt(); break;
        case Button::left: case Button::right: navigator->branch(activeTree(), button == Button::right); break;
        case Button::up: case Button::down:
            if (navigator) navigator->move(button == Button::up ? -1 : 1);
            else if (transformMenu) transformMenu->key(button == Button::up ? SDLK_UP : SDLK_DOWN, SDL_KMOD_NONE);
            break;
        case Button::accept:
            if (navigator) chooseNode(false);
            else if (transformMenu) confirmObjectChoice();
            else confirmTransform(true);
            break;
        case Button::cancel:
            if (navigator) closeNavigator();
            else if (recordHud) finishRecordHud(false);
            else if (transformMenu) {
                transformMenu.reset(); placingClip=false; pressedClipRow.reset(); clipPress.reset(); clipDrop.reset();
                status.clear();
            } else endTransform(false);
            break;
        case Button::previousCamera: cycleCamera(false); break;
        case Button::nextCamera: cycleCamera(true); break;
        case Button::keyPose: keyFromBar(); break;
        case Button::bake: openBake(); break;
        case Button::pause: case Button::resume: pauseRun(); break;
        case Button::step: stepRun(); break;
        case Button::restart: restartInteractive(); break;
        case Button::keep: keepRecording(); break;
        case Button::discard: exitInteractive(); break;
        default: break;
        }
        redraw=true;
    };
#ifdef TOYFIX_WITH_SCHEME
    if (startInteractive) scheme.advance();
#endif
    if (startInteractive) enterInteractive(false);
    BackgroundCheckpoint checkpoint([&] { if (running) updateRecovery(DraftTiming::suspend); });
    // EGL can acquire the resized back buffer on the first swap, including
    // when the saved bounds differ from the hidden window's initial size.
    bool repaintAfterSwap = true;
    Uint64 resizeSettlesAt = 0;

    updateProjectTitle();
    using CursorPtr = std::unique_ptr<SDL_Cursor, decltype(&SDL_DestroyCursor)>;
    CursorPtr playheadCursor(createTimelineMoveCursor(false), SDL_DestroyCursor);
    CursorPtr stripCursor(createTimelineMoveCursor(true), SDL_DestroyCursor);
    while (running) {
        if (!scene.inspectionCamera.empty() &&
            scene.inspectionCameraNode() < 0) scene.inspectionCamera.clear();
        auto state = [&] {
            auto result = previewState(scene,untitled ? fs::path{} : path,frame,playing,selected,nav,
                                       groupSelected,isDirty(),project.files.packed(),run.get(),secondarySelection);
            result.pop_back();
            result += ",\"recent_messages\":[";
            for (const auto& entry : messages) {
                if (hidePhysics && entry.physics) continue;
                if (result.back() != '[') result += ',';
                result += jsonString(entry.text);
            }
            result += ']';
            result += std::string(",\"render_view\":") + (renderView ? "true" : "false");
            result += std::string(",\"base_pose_preview\":") + (scene.previewBaseNode >= 0 ? "true" : "false");
            if (drop) {
                const auto &d = *drop;
                result += ",\"drop_preview\":{\"bone\":" + jsonString(d.skin->skeleton[d.bone].name) +
                          ",\"sample\":" + std::to_string(d.sample) +
                          ",\"bodies\":" + std::to_string(d.rig.parts.size()) + ",\"separate\":" +
                          (d.rig.parts[d.rig.owners[d.bone]].bone == size_t(d.bone) ? "true" : "false") + "}";
            }
            result += std::string(",\"ragdoll_active\":") + (run && run->ragdollActive() ? "true" : "false");
            result += ",\"release_cues\":{";
            bool firstCue = true;
            for (const auto &o : scene.objects) {
                if (!o.release)
                    continue;
                if (!firstCue)
                    result += ',';
                firstCue = false;
                result += jsonString(o.name) + ":";
                result += o.release->contact.empty()
                              ? "{\"frame\":" + std::to_string(scene.start + o.release->frame) + "}"
                              : "{\"contact\":" + jsonString(o.release->contact) + "}";
            }
            result += "}";
            if(projectScript) {
                result += std::string(",\"project_language\":")+(scene.language==ProjectLanguage::scheme?"\"scheme\"":"\"yaml\"");
                result += std::string(",\"console_open\":")+(console.open?"true":"false");
            }
            result += ",\"msaa_samples\":" + std::to_string(app.msaaSamples) + ",\"msaa_supported\":[";
            for (int count : renderer.msaa.supported()) {
                if (count) result += ',';
                result += std::to_string(count);
            }
            result += "]}";
            if (placingClip && transformMenu) {
                result.pop_back();
                result += ",\"clip_menu\":[";
                for (size_t i=0;i<clipChoices.size();++i) {
                    if (i) result+=',';
                    result+=jsonString(clipChoiceLabel(scene,clipChoices[i],!secondarySelection.empty()));
                }
                result += "],\"highlighted_clip_row\":"+std::to_string(transformMenu->choiceIndex())+"}";
            }
            return result;
        };
        control.publish(state);
        control.poll([&](const std::string& command, const std::string& argument) {
#ifdef __ANDROID__
            if (command == "paired_selection" || command == "paired_rename") {
                std::istringstream input(argument);
                std::string token, expected, name;
                long long deadline = 0;
                input >> token >> deadline;
                auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count();
                if (pairing.token.empty() || token != pairing.token || now >= deadline)
                    throw std::runtime_error("Pairing or request expired");
                if (command == "paired_rename") {
                    if (interactive || !canNavigateViewport() || meshEdit || !secondarySelection.empty() ||
                        groupSelected || selected < 0 || !(input >> std::quoted(expected) >> std::quoted(name)) ||
                        scene.objects[selected].name != expected)
                        throw std::runtime_error("Select the expected single object in Object mode first");
                    renameSelected(name);
                }
                return std::string("{\"selected\":") + (selected < 0 ? "null" : jsonString(scene.objects[selected].name)) + "}";
            }
#endif
            if (command == "get_state") return state();
            if (gridMove) throw std::runtime_error("Finish moving the grid first");
            if (command == "get_grid" || command == "set_grid") {
                if (command == "set_grid") {
                    if (!canNavigateViewport()) throw std::runtime_error("Finish the current edit first");
                    auto draft = grid;
                    std::istringstream input(argument);
                    input.imbue(std::locale::classic());
                    std::string field;
                    if (argument.empty()) throw std::runtime_error("Specify at least one grid setting");
                    while (input >> field) {
                        if (field == "preset") {
                            std::string name;
                            input >> name;
                            draft.select(name);
                        } else if (field == "center") input >> draft.center[0] >> draft.center[1] >> draft.center[2];
                        else if (field == "visible") input >> draft.visible;
                        else if (field == "vertices") input >> draft.vertices;
                        else if (field == "origins") input >> draft.origins;
                        else if (field == "intersections") input >> draft.intersections;
                        else throw std::runtime_error("Unknown grid setting");
                        if (!input) throw std::runtime_error("Invalid grid setting: " + field);
                    }
                    grid = draft;
                    redraw = true;
                }
                std::ostringstream result;
                result.imbue(std::locale::classic());
                result.precision(std::numeric_limits<float>::max_digits10);
                const auto& layout = grid.layout();
                result << std::boolalpha << "{\"preset\":" << jsonString(layout.name)
                       << ",\"center\":[" << grid.center[0] << ',' << grid.center[1] << ',' << grid.center[2]
                       << "],\"visible\":" << grid.visible << ",\"spacing\":" << grid.spacing
                       << ",\"width\":" << layout.halfWidth*2 << ",\"depth\":" << layout.halfDepth*2
                       << ",\"vertices\":" << grid.vertices << ",\"origins\":" << grid.origins
                       << ",\"intersections\":" << grid.intersections << '}';
                return result.str();
            }
            if (scene.previewBaseNode >= 0) throw std::runtime_error("Leave base pose preview before editing");
            if (pendingDuplicate) throw std::runtime_error("Confirm or cancel duplicate placement first");
            if (selectionTransform || (transformMode && (command == "duplicate_mesh" || command == "repeat_duplicate" ||
                                  command == "clear_parent" || command == "toggle_selection")))
                throw std::runtime_error("Finish the current transform first");
            if (command == "test_drop" || command == "set_drop_bone" || command == "keep_drop" ||
                command == "cancel_drop" || command == "set_release_cue") {
                if (run || pathPreview || bodyEditor || inlineEdit || transformMenu || transformMode)
                    throw std::runtime_error("Finish the current edit first");
                if (command == "set_drop_bone") {
                    if (!drop)
                        throw std::runtime_error("Start Test Drop first");
                    std::istringstream input(argument);
                    std::string name;
                    bool separate;
                    if (!(input >> std::quoted(name) >> separate))
                        throw std::runtime_error("Specify a bone and its separate setting");
                    const auto &bones = drop->skin->skeleton;
                    auto it = std::find_if(bones.begin(), bones.end(),
                                           [&](const auto &b) { return b.name == name; });
                    if (it == bones.end())
                        throw std::runtime_error("Unknown bone: " + name);
                    setDropBone(size_t(it - bones.begin()), separate);
                    redraw = true;
                } else if (command == "keep_drop") {
                    if (!drop)
                        throw std::runtime_error("Start Test Drop first");
                    int sample = std::stoi(argument);
                    if (sample < -1 || sample >= int(drop->poses.size()))
                        throw std::runtime_error("Drop sample outside preview");
                    if (sample >= 0)
                        drop->sample = sample;
                    keepDrop(sample >= 0);
                } else if (command == "cancel_drop") {
                    drop.reset();
                    redraw = true;
                } else {
                    if (drop)
                        throw std::runtime_error("Finish Test Drop first");
                    std::istringstream input(argument);
                    std::string name;
                    input >> std::quoted(name);
                    int node = physicsTarget(name);
                    if (command == "test_drop") {
                        if (hidePhysics) throw std::runtime_error("Enable Show physics controls for Test Drop");
                        startDrop(node);
                        return std::string("{\"bodies\":") + std::to_string(drop->rig.parts.size()) +
                               ",\"samples\":" + std::to_string(drop->poses.size()) + "}";
                    }
                    std::string kind, contact;
                    int at;
                    input >> kind;
                    if (kind == "clear")
                        setRelease(node, {});
                    else if (kind == "frame" && input >> at && at >= scene.start && at <= scene.end)
                        setRelease(node, ReleaseCue{at - scene.start, {}});
                    else if (kind == "contact" && input >> std::quoted(contact) && !contact.empty())
                        setRelease(node, ReleaseCue{-1, contact});
                    else
                        throw std::runtime_error("Invalid release cue");
                }
                return state();
            }
            if (drop)
                throw std::runtime_error("Finish Test Drop first");
            auto index = [&](const std::string& name) {
                const auto it = std::find_if(scene.objects.begin(), scene.objects.end(),
                                             [&](const Object& o){ return o.name == name; });
                if (it == scene.objects.end()) throw std::runtime_error("Unknown node: " + name);
                return int(it - scene.objects.begin());
            };
            if (command == "get_transform" || command == "set_transform" || command == "apply_transform" ||
                command == "transform_selection") {
                if (run || pathPreview || transformMode || meshEdit || editStrip >= 0 || scene.previewClip || previewSkin)
                    throw std::runtime_error("Inspect transforms in Object mode on the movie timeline");
                std::istringstream input(argument);
                input.imbue(std::locale::classic());
                std::string name;
                if (command != "get_transform" && (inlineEdit || transformMenu || bodyEditor || keyDrag || rangeDrag))
                    throw std::runtime_error("Finish the current edit first");
                const bool selection = command == "transform_selection";
                if (!selection && !(input >> std::quoted(name))) throw std::runtime_error("Expected a node name");
                const int target = selection ? -1 : index(name);
                auto transform = selection ? NodeTransform{} : nodeTransform(scene,target,frame);
                if (command == "apply_transform") {
                    std::string part;
                    input >> part;
                    auto option = std::find_if(std::begin(applyOptions),std::end(applyOptions),
                        [&](auto item){ return part == item.token; });
                    if (option == std::end(applyOptions) || !(input >> std::ws).eof())
                        throw std::runtime_error("Expected scale, rotation, rotation_scale, location or all");
                    applyTransform({target},option->part);
                    playing = false;
                    transform = nodeTransform(scene,target,frame);
                } else if (command == "set_transform" || selection) {
                    auto next = transform.values;
                    bool changed = false;
                    std::string field;
                    while (input >> field) {
                        auto v = field == "position" ? &next.translate : field == "rotation" ? &next.rotate :
                                 field == "scale" ? &next.scale : nullptr;
                        if (!v || !(input >> (*v)[0] >> (*v)[1] >> (*v)[2]))
                            throw std::runtime_error("Expected position, rotation or scale and three numbers");
                        changed = true;
                    }
                    if (!changed) throw std::runtime_error("Specify position, rotation or scale");
                    if (selection) {
                        transformSelection(next);
                        playing = false;
                        return state();
                    }
                    setNodeTransform(target,transform,next);
                    playing = false;
                    transform = nodeTransform(scene,target,frame);
                }
                std::ostringstream result;
                result.imbue(std::locale::classic());
                result.precision(std::numeric_limits<float>::max_digits10);
                const auto& node = scene.objects[target];
                result << "{\"name\":" << jsonString(name) << ",\"parent\":"
                       << (node.parent < 0 ? "null" : jsonString(scene.objects[node.parent].name));
                auto vector = [&](const char* key, const std::optional<MeshPoint>& value) {
                    result << ',' << jsonString(key) << ':';
                    if (!value) result << "null";
                    else result << '[' << (*value)[0] << ',' << (*value)[1] << ',' << (*value)[2] << ']';
                };
                vector("position",transform.values.translate);
                vector("rotation", transform.hasRotation ? std::optional<MeshPoint>(transform.values.rotate) : std::nullopt);
                vector("scale",transform.values.scale);
                vector("size",transform.scaledSize(transform.values.scale));
                result << ",\"read_only_reason\":" << jsonString(transform.readOnly) << '}';
                return result.str();
            }
            if (command == "set_tap_clip") {
                if (run || pathPreview || bodyEditor || inlineEdit || transformMenu || keyDrag || rangeDrag)
                    throw std::runtime_error("Finish the current edit first");
                std::istringstream input(argument);
                std::string source, target, clip;
                if (!(input >> std::quoted(source) >> std::quoted(target) >> std::quoted(clip)) ||
                    !(input >> std::ws).eof() || target.empty() != clip.empty())
                    throw std::runtime_error("Specify both a target and a clip, or omit both to clear");
                if (target.empty()) setTap(index(source), {});
                else setTap(index(source), TapClip{index(target), clip});
                return state();
            }
            if (command == "set_look_at" || command == "set_follow_position") {
                std::string owner, target;
                std::istringstream input(argument);
                if (!(input >> std::quoted(owner) >> std::quoted(target)) || !(input >> std::ws).eof())
                    throw std::runtime_error("Expected a node and a target");
                if (drop || inlineEdit || transformMenu) throw std::runtime_error("Finish the current edit first");
                setTracking(index(owner), command == "set_follow_position", target.empty() ? -1 : index(target));
                return state();
            }
            if (command == "get_shader_info" || command == "get_behavior") {
                std::istringstream input(argument);
                std::string name;
                input >> std::quoted(name);
                if (command == "get_shader_info")
                    return "{\"shader_info\":" + jsonString(shaderDetails(index(name))) + "}";
                return "{\"behavior\":" + jsonString(behavior(index(name), true)) + "}";
            }
            if (command == "get_body" || command == "set_body") {
                std::istringstream input(argument);
                std::string name;
                input >> std::quoted(name);
                int node = physicsTarget(name);
                auto editor = makeBodyEditor(node);
                auto &b = editor.draft;
                if (command == "set_body") {
                    if (bodyEditor || run || scene.previewClip || pathPreview || transformMode)
                        throw std::runtime_error("Finish the current edit before setting physics");
                    auto before = b;
                    b = BodySettings::read(input);
                    if (!b.sensorOverride && b.body != "none") b.sensorOverride = before.sensorOverride;
                    b.inheritExtraBox(before);
                    b.inheritDynamicMotion(before);
                    applyBody(node, b);
                    bodyBadgeNode = -1;
                }
                std::ostringstream result;
                result << "{\"body\":" << jsonString(b.body) << ",\"shape\":"
                       << jsonString(std::array<std::string, 5>{"box", "sphere", "capsule", "cylinder",
                                                                "plane"}[int(b.shape)])
                       << ",\"size\":[" << b.size[0] << ',' << b.size[1] << ',' << b.size[2]
                       << "],\"friction\":" << b.effectiveFriction()
                       << ",\"bounce\":" << b.effectiveRestitution()
                       << ",\"density\":" << b.effectiveDensity()
                       << ",\"sensor\":" << (b.isSensor() ? "true" : "false")
                       << ",\"local_push\":" << (b.localPush ? "true" : "false") << ",\"push\":[";
                auto push = b.push.value_or(BodySettings::Vector{});
                result << push[0] << ',' << push[1] << ',' << push[2] << ']';
                auto vector = [&](const char* key, const std::optional<BodySettings::Vector>& value) {
                    const auto v = value.value_or(BodySettings::Vector{});
                    result << ",\"" << key << "\":[" << v[0] << ',' << v[1] << ',' << v[2] << ']';
                };
                result << ",\"extra_box\":";
                if (b.extraBox) {
                    const auto& box = *b.extraBox;
                    result << '[' << box.size[0] << ',' << box.size[1] << ',' << box.size[2]
                           << ',' << box.offset[0] << ',' << box.offset[1] << ',' << box.offset[2] << ']';
                } else result << "[]";
                vector("velocity", b.velocity);
                vector("angular_velocity", b.angularVelocity);
                vector("linear_factor", b.linearFactor.value_or(BodySettings::freeAxes));
                vector("angular_factor", b.angularFactor.value_or(BodySettings::freeAxes));
                result << '}';
                return result.str();
            }
            if (bodyEditor)
                throw std::runtime_error("Close the physics editor first");
            if(pathPreview) throw std::runtime_error("Leave spline preview before editing the project");
            if (command=="eval_project") {
                if(!projectScript) throw std::runtime_error("The project has no selected language");
                auto reply=projectScript->submit(argument,run.get(),frame);
                redraw=true;
                return std::string("{\"output\":")+jsonString(reply.text)+",\"incomplete\":"+(reply.incomplete?"true}":"false}");
            }
            if (command == "inspect_rules") {
                if (!run || !interactivePause) throw std::runtime_error("Pause an Interactive run with P first");
                return run->inspectRules();
            }
            if (command=="get_record_set") {
                loadRecordSet();
                const auto& choice=recordHud ? draftRecordSet : scene.recordSet;
                const auto enabled=candidates.resolve(choice);
                std::string result=std::string("{\"mode\":")+(choice?"\"custom\"":"\"automatic\"")+",\"nodes\":[";
                bool comma=false;
                for (const auto& [node,reason]:candidates.reasons) {
                    if (std::exchange(comma,true)) result+=',';
                    result+="{\"name\":"+jsonString(node)+",\"reason\":"+jsonString(reason)+
                            ",\"enabled\":"+(enabled.count(node)?"true":"false")+"}";
                }
                return result+"]}";
            }
            if (transformMenu) throw std::runtime_error("Finish the menu choice first");
            if (inlineEdit)
                throw std::runtime_error("Finish the inline edit first");
            if (keyDrag || rangeDrag)
                throw std::runtime_error("Finish the timeline drag first");
            if (transformDragging || (meshEdit && transformMode))
                throw std::runtime_error("Finish the mouse transform first");
            if (interactive)
                throw std::runtime_error("Exit Interactive mode before issuing scene commands");
            if (command == "open_scene") {
                if (isDirty()) throw std::runtime_error("Save the current scene before opening another");
                auto candidatePath = fs::absolute(fs::u8path(argument));
                auto candidate = std::make_unique<EditorProject>(DocumentRequest{candidatePath});
                const auto& target = candidate->renderer.scene;
                const auto& editor = target.editor;
                const auto state = previewState(target, candidatePath, editor.frame,
                                                false, editorSelection(target),
                                                editor.navigation, editor.group, false, candidate->files.packed());
                finishSwitch({std::move(candidatePath)},std::move(candidate));
                return state;
            }
            if (command == "collect_project") {
                if (argument.empty()) throw std::runtime_error("Choose a destination folder");
                return std::string("{\"scene\":") + jsonString(collect(fs::u8path(argument)).u8string()) + "}";
            }
            if (command == "set_project_notes") {
                setNotes(fs::u8path(argument));
                return state();
            }
            static constexpr std::string_view clipEditorCommands[] = {
                "save_scene", "set_frame", "set_playing", "close_clip", "open_clip", "create_clip",
                "key_clip_pose", "key_material_property", "remove_material_key", "set_palette_swatch", "register_image"
            };
            if ((scene.previewClip || previewSkin) &&
                std::find(std::begin(clipEditorCommands), std::end(clipEditorCommands), command) == std::end(clipEditorCommands))
                closeClip();
            clearKeyEditTarget();
            finishViewGesture();
            if (command == "set_frame_rate") {
                setFrameRate(argument);
                return state();
            }
            if (command == "set_resolution") {
                std::istringstream input(argument);
                int width, height;
                if (!(input >> width >> height) || !(input >> std::ws).eof())
                    throw std::runtime_error("Expected width and height in pixels");
                setResolution(width, height);
                return state();
            }
            if (command == "save_scene" || command == "save_scene_as") {
                if (command == "save_scene_as") {
                    auto destination = fs::absolute(fs::u8path(argument)).lexically_normal();
                    if (SDL_strcasecmp(destination.extension().u8string().c_str(),".toyfix") != 0 ||
                        projectExists(destination))
                        throw std::runtime_error("Choose a new .toyfix filename");
                    save(destination);
                } else save();
                return state();
            }
            if (command=="set_record_set") {
                loadRecordSet();
                RecordSet choice;
                std::istringstream args(argument);
                std::string mode,name;
                args>>mode;
                if (mode=="custom") {
                    choice.emplace();
                    while (!(args>>std::ws).eof()) {
                        if (!(args>>std::quoted(name))) throw std::runtime_error("Invalid recording target");
                        choice->insert(name);
                    }
                } else if (mode!="automatic" || !(args>>std::ws).eof()) throw std::runtime_error("Expected automatic or custom");
                applyRecordSet(choice);
            } else if (command == "bake_ragdoll_take") {
                std::istringstream input(argument);
                std::string name;
                int at;
                if (!(input >> std::quoted(name) >> at) || !validNewNodeName(name) ||
                    at < scene.start || at >= scene.end || scene.hasClip(name))
                    throw std::runtime_error("Expected a new take name and a trigger frame before the movie ends");
                Scene movie = scene;
                const int impact = bakeRagdollMovie(movie, renderer, workingScene, physicsOverride, name, at-scene.start);
                history.record(scene.objects,-1,{}, {}, {},scene.sequence);
                scene.objects.swap(movie.objects);
                std::swap(scene.sequence, movie.sequence);
                playing = false;
                refreshTracks();
                redraw = true;
                return std::string("{\"breakaway_frame\":") + (impact < 0 ? "null" : std::to_string(impact)) + "}";
            } else if (command == "key_clip_pose") {
                std::istringstream input(argument);
                input.imbue(std::locale::classic());
                std::string clip;
                int local;
                AnimationKey key;
                if (!(input >> std::quoted(clip) >> local) || !scene.clips.count(clip) || local < 0 || local > last)
                    throw std::runtime_error("Expected a pose clip and a local frame inside the movie duration");
                for (auto* values : {&key.translate, &key.rotate, &key.scale})
                    for (auto& v : *values)
                        if (!(input >> v) || !std::isfinite(v) || (values == &key.scale && v <= 0))
                            throw std::runtime_error("Invalid pose transform");
                key.frame = static_cast<int>(std::lround(local*1000.0/scene.fps));
                storePoseKey(clip, key, false);
                redraw = true;
            } else if (command == "inspect_camera") {
                if (!argument.empty() && scene.cameraNode(argument) < 0)
                    throw std::runtime_error("Unknown inspection camera");
                inspectCamera(argument);
                redraw = true;
            } else if (command == "create_clip") {
                createClip(argument);
            } else if (command == "create_material_clip") {
                std::istringstream input(argument);
                std::string name,material;
                if (!(input>>std::quoted(name)>>std::quoted(material)) || material.empty()) throw std::runtime_error("Expected a clip and material");
                createClip(name,material);
            } else if (command == "open_clip") {
                if (!scene.hasClip(argument)) throw std::runtime_error("Unknown clip");
                openSource(clipSource(argument,selected));
            } else if (command == "close_clip") {
                closeClip();
            } else if (command == "place_clip") {
                std::istringstream input(argument);
                std::string name,node;
                int at;
                if(!(input>>std::quoted(name)>>std::quoted(node)>>at) || at<scene.start || at>scene.end)
                    throw std::runtime_error("Expected a clip, target and movie frame");
                int target=-1;
                for(size_t i=0;i<scene.objects.size();++i) if(scene.objects[i].name==node) target=static_cast<int>(i);
                placeClip(name,target,at-scene.start);
            } else if(command == "move_clip") {
                std::istringstream input(argument);
                int index,at;
                strips=timelineStrips(scene);
                if(!(input>>index>>at) || index<0 || index>=static_cast<int>(strips.size()) ||
                   at<scene.start || at>scene.end) throw std::runtime_error("Invalid strip index or movie frame");
                if(at-scene.start!=strips[index].first && !moveStrip(index,at-scene.start-strips[index].first))
                    throw std::runtime_error(status);
            } else if (command == "set_corner_uv" || command == "get_corner_uv") {
                std::istringstream input(argument);
                input.imbue(std::locale::classic());
                std::string name;
                size_t batch,corner;
                if (!(input>>std::quoted(name)>>batch>>corner)) throw std::runtime_error("Expected mesh, batch and corner");
                auto node=std::find_if(scene.objects.begin(),scene.objects.end(),[&](const Object& o){return o.name==name;});
                if (node==scene.objects.end()) throw std::runtime_error("Unknown mesh");
                const auto& vertex=node->batches.at(batch).vertices.at(corner);
                if (command=="get_corner_uv") return "["+bitgui::formatHudNumber(vertex.uv[0])+","+bitgui::formatHudNumber(vertex.uv[1])+"]";
                float u,v;
                if (!(input>>u>>v)) throw std::runtime_error("Expected U and V");
                setUv(int(node-scene.objects.begin()),{batch,corner},u,v);
            } else if (command == "register_image") {
                addImage(fs::u8path(argument));
            } else if (command == "set_palette_swatch") {
                std::istringstream input(argument);
                input.imbue(std::locale::classic());
                size_t slot;
                if (!(input>>slot) || slot<1 || slot>scene.palette.size()) throw std::runtime_error("Invalid palette slot");
                std::optional<Swatch> color;
                if (!(input>>std::ws).eof()) {
                    color.emplace();
                    for (float& v : *color) if (!(input>>v) || !std::isfinite(v)) throw std::runtime_error("Expected four finite RGBA values");
                    if (!(input>>std::ws).eof()) throw std::runtime_error("Unexpected palette arguments");
                }
                setSwatch(slot-1,color);
            } else if (command == "create_material") {
                addMaterial(argument);
            } else if (command == "duplicate_material") {
                std::string name, copy;
                std::istringstream values(argument);
                if (!(values >> std::quoted(name) >> std::quoted(copy)) || copy.empty() ||
                    copy.find_first_of("\r\n\t") != std::string::npos ||
                    scene.materials.count(copy) || !scene.materials.count(name))
                    throw std::runtime_error("Use an existing material and an unused name");
                auto material = copyMaterial(name);
                history.record(scene.objects, -1, scene.materials);
                scene.materials.emplace(copy, std::move(material));
                redraw = true;
            } else if (command == "assign_material") {
                std::string nodeName, name;
                std::istringstream values(argument);
                if (!(values >> std::quoted(nodeName) >> std::quoted(name)))
                    throw std::runtime_error("Unknown material");
                const auto node = std::find_if(scene.objects.begin(), scene.objects.end(),
                    [&](const Object& object) { return object.name == nodeName && !object.batches.empty(); });
                if (node == scene.objects.end()) throw std::runtime_error("Unknown mesh: " + nodeName);
                assignMaterial(*node, name);
            } else if (command == "set_material_shader") {
                std::string name, shader;
                std::istringstream values(argument);
                if (!(values >> std::quoted(name) >> std::quoted(shader)))
                    throw std::runtime_error("Expected a material and shader");
                setMaterialShader(name, shader.empty() ? fs::path{} : fs::absolute(fs::u8path(shader)));
            } else if (command == "set_material_property" || command == "key_material_property") {
                std::string name, property;
                MaterialValue value;
                int absoluteFrame = scene.start;
                std::istringstream values(argument);
                values.imbue(std::locale::classic());
                const bool keyed = command == "key_material_property";
                if (!(values >> std::quoted(name) >> property >> value.components) ||
                    value.components < 1 || value.components > 4 ||
                    property.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
                        std::string::npos)
                    throw std::runtime_error("Invalid material property");
                for (int i = 0; i < value.components; ++i)
                    if (!(values >> value.values[i]) || !std::isfinite(value.values[i]))
                        throw std::runtime_error("Invalid material property value");
                if (keyed && !activeMaterialClip()) throw std::runtime_error("Open a material clip before keying");
                if (keyed && (!(values >> absoluteFrame) || absoluteFrame < 0 || absoluteFrame > last))
                    throw std::runtime_error("Material key is outside the timeline");
                changeMaterialProperty(name, property, value,
                                       keyed ? std::optional<int>(absoluteFrame) : std::nullopt);
            } else if (command == "remove_material_key") {
                std::string name, property;
                int at;
                std::istringstream values(argument);
                if (!(values >> std::quoted(name) >> at >> std::quoted(property)) ||
                    at < 0 || at > last || !activeMaterialClip() || activeMaterialClip()->material != name)
                    throw std::runtime_error("Open the target material clip and specify a local frame");
                auto keys = activeMaterialClip()->keys;
                auto it = keys.find(at);
                if (it == keys.end() || (!property.empty() && !it->second.erase(property)))
                    throw std::runtime_error("Material key not found");
                if (property.empty() || it->second.empty()) keys.erase(it);
                changeClipKeys(std::move(keys));
                redraw = true;
            } else if (command == "add_camera" || command == "add_light") {
                Object node;
                std::istringstream values(argument);
                values.imbue(std::locale::classic());
                if (!(values >> std::quoted(node.name)) || !validNewNodeName(node.name))
                    throw std::runtime_error("Enter a node name without spaces");
                if (std::any_of(scene.objects.begin(), scene.objects.end(),
                        [&](const Object& object) { return object.matchesSidecarName(node.name); }))
                    throw std::runtime_error("Scene node name is empty or already in use");
                if (scene.objects.size() >= 0xffffff) throw std::runtime_error("Scene node limit reached");
                if (command == "add_camera") {
                    addCamera(node.name);
                } else {
                    auto& light = node.light.emplace();
                    std::string kind;
                    auto pose = identityMatrix;
                    if (!(values >> kind >> pose[12] >> pose[13] >> pose[14] >>
                          light.color[0] >> light.color[1] >> light.color[2] >> light.intensity >>
                          light.spotDegrees >> light.areaSize[0] >> light.areaSize[1]) ||
                        !std::isfinite(pose[12]) || !std::isfinite(pose[13]) || !std::isfinite(pose[14]) ||
                        !std::all_of(light.color.begin(), light.color.end(),
                            [](float v) { return std::isfinite(v) && v >= 0 && v <= 1; }) ||
                        !std::isfinite(light.intensity) || light.intensity < 0 ||
                        !(light.spotDegrees > 0 && light.spotDegrees < 180) ||
                        !std::isfinite(light.areaSize[0]) || !std::isfinite(light.areaSize[1]) ||
                        !(light.areaSize[0] > 0 && light.areaSize[1] > 0))
                        throw std::runtime_error("Invalid light parameters");
                    if (kind == "point") light.kind = LightKind::point;
                    else if (kind == "directional") light.kind = LightKind::directional;
                    else if (kind == "spot") light.kind = LightKind::spot;
                    else if (kind == "area") light.kind = LightKind::area;
                    else throw std::runtime_error("Unknown light type: " + kind);
                    node.poses.push_back(pose);
                    addLight(std::move(node));
                }
            } else if (command == "set_camera_cut") {
                int at;
                std::string name;
                std::istringstream values(argument);
                if (!(values >> at >> std::quoted(name)) || at < scene.start || at > scene.end)
                    throw std::runtime_error("Camera cut is outside the timeline");
                setCameraCut(at - scene.start, name);
            } else if (command == "set_frame") {
                const auto requested = std::stoll(argument);
                if (requested < scene.start || requested > scene.end)
                    throw std::runtime_error("Frame is outside the scene frame range");
                seek(static_cast<int>(requested - scene.start));
            } else if (command == "set_playing") {
                if (playing != (argument == "true")) togglePlayback();
            } else if (command == "select_mesh" || command == "toggle_selection") {
                selectNode(argument.empty() ? -1 : index(argument),false,command == "toggle_selection");
                redraw = true;
            } else if (command == "set_character_clip") {
                std::string name, clipName;
                SkinPlacement placement;
                std::istringstream values(argument);
                if (!(values >> std::quoted(name) >> std::quoted(clipName) >> placement.firstFrame >>
                      placement.lastFrame >> placement.firstSample >> placement.lastSample >> placement.loop) ||
                    placement.firstFrame < scene.start || placement.lastFrame > scene.end ||
                    placement.lastFrame < placement.firstFrame)
                    throw std::runtime_error("Character clip must be inside the scene frame range");
                const auto node = std::find_if(scene.objects.begin(), scene.objects.end(),
                    [&](const Object& object) { return object.name == name && object.skin; });
                if (node == scene.objects.end()) throw std::runtime_error("Unknown character: " + name);
                const auto& clips = node->skin->clips;
                const auto clip = std::find_if(clips.begin(), clips.end(),
                    [&](const SkinClip& candidate) { return candidate.name == clipName; });
                if (clip == clips.end() || placement.firstSample < 0 ||
                    placement.lastSample < placement.firstSample || placement.lastSample >= clip->samples)
                    throw std::runtime_error("Invalid character clip or source sample range");
                placement.clip = static_cast<size_t>(clip - clips.begin());
                placement.firstFrame -= scene.start;
                placement.lastFrame -= scene.start;
                history.record(scene.objects);
                node->skinPlacement = placement;
                redraw = true;
            } else if(command=="add_spline") {
                std::istringstream input(argument); std::string name; size_t count;
                if(!(input>>std::quoted(name)>>count) || count<2 || count>0xffffff) throw std::runtime_error("Expected spline name and control points");
                std::vector<SplinePoint> points;
                for(size_t i=0;i<count;++i) {
                    SplinePoint p;
                    if(!(input>>p[0]>>p[1]>>p[2]) || !std::all_of(p.begin(),p.end(),[](float v){return std::isfinite(v);}))
                        throw std::runtime_error("Invalid spline point");
                    points.push_back(p);
                }
                addSpline(name,identityMatrix,points);
            } else if(command=="bake_spline") {
                std::istringstream input(argument); std::string path,target; RenderRange range; bool loc,rot;
                if(!(input>>std::quoted(path)>>std::quoted(target)>>range.first>>range.last>>loc>>rot))
                    throw std::runtime_error("Expected spline, target, frame range and channels");
                int a=-1,b=-1;
                for(size_t i=0;i<scene.objects.size();++i) {
                    if(scene.objects[i].name==path && scene.objects[i].spline) a=int(i);
                    if(scene.objects[i].name==target && !scene.objects[i].spline) b=int(i);
                }
                if(a<0 || b<0) throw std::runtime_error("Expected one spline and one non-spline target");
                if(range.first<scene.start || range.last>scene.end || range.last<=range.first) throw std::runtime_error("Invalid bake range");
                prepareBake(a,b,{range.first-scene.start,range.last-scene.start},loc,rot,false);
            } else if (command == "duplicate_mesh") {
                std::istringstream input(argument);
                MeshPoint offset;
                if (!(input >> offset[0] >> offset[1] >> offset[2]) || !(input >> std::ws).eof())
                    throw std::runtime_error("Expected a parent-space XYZ offset");
                duplicate(offset);
            } else if (command == "repeat_duplicate") {
                repeatDuplicate();
            } else if (command == "clear_parent") {
                clearParent(index(argument));
            } else if (command == "add_primitive") {
                std::istringstream values(argument);
                std::string kind;
                std::array<float,3> size;
                if (!(values >> kind >> size[0] >> size[1] >> size[2]))
                    throw std::runtime_error("Expected primitive and X Y Z dimensions");
                std::string parent;
                if (!(values >> std::ws).eof() && (!(values >> std::quoted(parent)) || !(values >> std::ws).eof()))
                    throw std::runtime_error("Expected a parent node name");
                addPrimitive(kind, size, parent.empty() ? -1 : index(parent));
            } else if (command == "add_rectangle" || command == "add_mesh") {
                auto object = command == "add_rectangle"
                    ? rectangleMesh(scene.cameras[frame], argument) : importMesh(argument,workingScene);
                insertNode(std::move(object));
            } else if (command == "remove_mesh") {
                auto& objects = scene.objects;
                const auto mesh = std::find_if(objects.begin(), objects.end(),
                    [&](const Object& object) { return object.name == argument; });
                if (mesh == objects.end()) throw std::runtime_error("Unknown mesh: " + argument);
                const int index = static_cast<int>(mesh - objects.begin());
                deleteNodes({index});
            } else if (command == "rotate_node") {
                auto before = scene.objects;
                std::istringstream input(argument);
                input.imbue(std::locale::classic());
                std::string name;
                char axis;
                float degrees;
                if (!(input >> std::quoted(name) >> axis >> degrees) ||
                    axis < 'x' || axis > 'z' || !std::isfinite(degrees))
                    throw std::runtime_error("Expected a node name, x/y/z axis and finite degrees");
                if (const auto* take = scene.controllingTake(scene.objects.at(index(name)),frame,'r'))
                    throw std::runtime_error(take->clip + " controls rotation at this frame");
                transformNode(scene, name, 'r', axis, degrees, false);
                history.record(std::move(before));
                redraw = true;
            } else if (command == "assign_shader") {
                applyShaderToSelection(argument.empty() ? fs::path{} : fs::absolute(fs::u8path(argument)));
            } else if (command == "focus_view") {
                int node = -1;
                if (!argument.empty()) {
                    const auto object = std::find_if(scene.objects.begin(), scene.objects.end(),
                        [&](const Object& mesh) { return mesh.name == argument; });
                    if (object == scene.objects.end()) throw std::runtime_error("Unknown mesh: " + argument);
                    node = static_cast<int>(object - scene.objects.begin());
                }
                if (!navigate([&](Navigation& n) {
                    return focusView(scene, frame, node, true, n, true, nullptr, previewAspect());
                })) throw std::runtime_error("No geometry to frame");
                status.clear();
                redraw = true;
            } else if (command == "orbit_view") {
                float yaw, pitch;
                std::istringstream values(argument);
                if (!(values >> yaw >> pitch) || !std::isfinite(yaw) || !std::isfinite(pitch))
                    throw std::runtime_error("Expected finite orbit angles");
                if (!navigate([&](Navigation& n) { return orbitView(scene, frame, yaw, pitch, n); }))
                    throw std::runtime_error("No geometry to orbit");
                redraw = true;
            } else if (command == "reset_view") {
                auto before = std::exchange(nav, Navigation{});
                history.recordView(std::move(before), nav);
                redraw = true;
            } else if (command == "set_view") {
                auto next = nav;
                std::istringstream values(argument);
                if (!(values >> next.x >> next.y >> next.zoom) ||
                    !std::isfinite(next.x) || !std::isfinite(next.y) ||
                    !(next.zoom >= minPreviewZoom && next.zoom <= maxPreviewZoom))
                    throw std::runtime_error("Invalid view or zoom outside 0.0001 to 1000");
                navigate([&](Navigation& n) {
                    n.x = next.x; n.y = next.y; n.zoom = next.zoom;
                    return true;
                });
                redraw = true;
            } else {
                throw std::runtime_error("Unknown ToyFix command");
            }
            if (navigator) {
                navigator->refresh(activeTree());
                redraw = true;
            }
            return state();
        });
        if (!running) break;
        int width = 0, height = 0, logicalWidth = 0, logicalHeight = 0, bar = 0, base = 0;
        bitgui::DisplaySpace space{};
        Viewport view{};
        auto updateInputGeometry = [&] {
            space = bitgui::DisplaySpace::fromWindow(window);
            width = space.width; height = space.height;
            logicalWidth = space.windowWidth; logicalHeight = space.windowHeight;
            refreshTracks();
            base = timelineBottom(width,height);
            bar = base + (interactive ? 0 : timelineBar(width,height));
            view = interactive || renderView ? fit(scene, std::max(1, width), std::max(1, height), 0) :
                Viewport{0, 0, std::max(1, width), std::max(1, height)};
        };
        updateInputGeometry();
        auto pixelX = [&](float x) { return space.inputX(x); };
        auto pixelY = [&](float y) { return space.inputY(y); };
        auto pickViewport = [&](int x, int y) {
            if (editingPoints()) {
                const auto world = scene.worldPoses(frame);
                const auto camera = previewCamera(scene, frame, nav, float(view.width) / view.height);
                const auto clip = compose(camera.projection, camera.view);
                const int root = pointRoot();
                int closest = -1;
                float distance = 16.f;
                for (size_t i = 0; i < world.size(); ++i) {
                    if (scene.objects[i].parent != root || !isSplinePoint(scene, int(i))) continue;
                    const auto& pose = world[i];
                    auto projected = projectMeshPoint({pose[12],pose[13],pose[14]}, clip, view);
                    if (!projected) continue;
                    float d = std::hypot(projected->x - x, projected->y - y);
                    if (d < distance) { distance = d; closest = int(i); }
                }
                if (closest >= 0) {
                    selectNode(closest, false, false);
                    pointEdit = true;
                }
                return;
            }
            const auto pixels = framebufferView(space,view);
            renderer.draw(frame, pixels, meshEdit ? RenderPass::vertexDepth : RenderPass::objectIds, nav,
                          meshEdit ? selected : -1);
            if (meshEdit && selected >= 0) {
                const auto world = scene.worldPoses(frame);
                const auto camera = previewCamera(scene, frame, nav, static_cast<float>(view.width) / view.height);
                const auto clip = compose(camera.projection, compose(camera.view, world[selected]));
                const auto point = pickMeshPoint(scene.objects[selected], clip, pixels, space.framebufferX(x), space.framebufferY(y),
                    float(space.pixelWidth)/width, float(space.pixelHeight)/height);
                if (point) {
                    if (!extendSelection()) vertexOverlay.selection.clear();
                    toggleVertex(*point);
                }
                redraw = true;
                return;
            }
            const int picked = Renderer::readObjectId(space.framebufferX(x), space.framebufferY(y));
            if (picked >= 0 && picked < static_cast<int>(scene.objects.size())) {
                int next = picked;
                while (scene.objects[next].parent >= 0 && next != selected &&
                       secondaryNode(next) == secondarySelection.end())
                    next = scene.objects[next].parent;
                selectNode(next, next != picked, extendSelection());
            } else {
                selectNode(-1,false,false);
            }
            status.clear();
            redraw = true;
        };
        auto pickWithTool = [&](int x, int y) {
            clearStripSelection();
            clearKeyEditTarget();
            pickViewport(x, y);
        };
        auto addFbx = [&](const fs::path& source, int parent) {
            fs::path assets;
            try {
                const auto offset = static_cast<int>(scene.objects.size());
                auto imported = importFbx(fs::absolute(source), workingScene, assets);
                if (imported.size() > static_cast<size_t>(0xffffff - offset))
                    throw std::runtime_error("Scene node limit reached");
                std::set<std::string> names;
                for (const auto& object : scene.objects) {
                    names.insert(object.name);
                    names.insert(object.sidecarName);
                }
                auto catalog=scene.images;
                for (auto& object : imported) {
                    Scene::collectImages(catalog,object);
                    const auto base = object.name;
                    for (int i = 2; !names.insert(object.name).second; ++i)
                        object.name = base + "_" + std::to_string(i);
                    object.parent = object.parent < 0 ? parent : offset + object.parent;
                    renderer.prepareMesh(object);
                }
                auto before = scene.objects;
                scene.objects.reserve(scene.objects.size() + imported.size());
                scene.images.swap(catalog);
                history.record(std::move(before),-1,{}, {}, {}, {}, {}, {},std::move(catalog));
                scene.objects.insert(scene.objects.end(), std::make_move_iterator(imported.begin()),
                                     std::make_move_iterator(imported.end()));
                resetTrackSelection();
                leaveMeshEdit();
                selected = offset;
                groupSelected = true;
                status = "Imported " + source.filename().u8string();
            } catch (const std::exception& error) {
                if (!assets.empty()) {
                    std::error_code ignored;
                    for (fs::directory_iterator it(assets, ignored), end; !ignored && it != end;
                         it.increment(ignored)) {
                        std::error_code removeError;
                        fs::remove(it->path(), removeError);
                    }
                    fs::remove(assets, ignored);
                }
                report(error.what());
                SDL_Log("FBX import failed: %s", error.what());
            }
            redraw = true;
        };
        auto chooseWorkspaceItem = [&](bool setRoot) {
            try {
                auto source = files->choose(*navigator, workspaceRoot, setRoot);
                if (source.empty()) {
                    fileSearch = false;
                    SDL_StopTextInput(window);
                    status = "Workspace: " + workspaceRoot.u8string();
                } else if (!fs::is_regular_file(source)) {
                    report("File unavailable: " + source.u8string());
                } else {
                    closeNavigator();
                    if (isFbxFile(source)) addFbx(source, -1);
                    else switchDocument({std::move(source)});
                }
            } catch (const std::exception& error) {
                report(error.what());
            }
            redraw = true;
        };
        auto activateTrack = [&](int node) {
            if (node == selected) return;
            const auto found = std::find_if(secondarySelection.begin(), secondarySelection.end(),
                [node](const auto& entry) { return entry.first == node; });
            if (found == secondarySelection.end()) return;
            std::swap(selected, found->first);
            std::swap(groupSelected, found->second);
            scene.previewKey.reset();
        };
        auto updateRangeDrag = [&](int x) {
            auto& drag = *rangeDrag;
            const int delta = x - drag.mouseX;
            if (!drag.moved && std::abs(delta) < 3) return;
            drag.moved = true;
            const TimelineScale scale(width, last, timelineView);
            const auto& original = scene.renderRange;
            const int at = scale.frameAt(scale.x(drag.end ? original.last : original.first) + delta);
            if (drag.end) drag.preview.last = std::max(at, original.first);
            else drag.preview.first = std::min(at, original.last);
            status = "Render frames " + std::to_string(scene.start + drag.preview.first) + " to " +
                std::to_string(scene.start + drag.preview.last);
            redraw = true;
        };
        auto updateKeyDrag = [&](int x) {
            if (updateTimelineKeyDrag(*keyDrag, x, TimelineScale(width, last, timelineView), bar-base,
                                      scene, tracks, materialRows, trackScroll, selectedKeys)) {
                if (keyDrag->kind == TimelineKeyKind::pose) clearKeyEditTarget();
                redraw = true;
            }
        };
        auto finishKeyDrag = [&] {
            const auto drag = *keyDrag;
            keyDrag.reset();
            redraw = true;
            if (!drag.moved || !drag.offset) return;
            if (!drag.valid) {
                report("A key already exists at the destination");
                return;
            }
            const int at = drag.frame + drag.offset;
            if (drag.kind == TimelineKeyKind::material) {
                moveMaterialKey(drag.material, drag.frame, at);
                selectMaterialKey(drag.material, at, selectedMaterialKey->row);
                status = "Moved material key | E edit value";
            } else if (drag.kind == TimelineKeyKind::cameraCut) {
                moveCameraCut(drag.frame, at);
                selectCameraCut(at);
                status = "Moved camera cut";
            } else {
                movePoseKeys(drag.offset);
                status = "Moved pose keys";
            }
            seek(at);
        };
        auto stripDragDelta = [&](int x) {
            if (stripSelection < 0 || stripSelection >= static_cast<int>(strips.size())) return 0;
            const auto& strip = strips[stripSelection];
            const int delta = TimelineScale(width, last, timelineView).frameAt(x) - *stripMouseFrame;
            return std::clamp(delta, -strip.first, last - strip.last);
        };
        auto hitsPlayhead = [&](const TimelineScale& scale, int x) {
            return scale.visible(frame) && std::abs(x - scale.x(frame)) <= playheadSnapPixels;
        };
        auto scrub = [&](int x) {
            const TimelineScale scale(width, last, timelineView);
            scrubOffset = hitsPlayhead(scale,x) ? scale.x(frame)-x : 0;
            seek(scale.frameAt(x+scrubOffset));
        };
        auto timelineAcceptsPointer = [&] {
            return canNavigateViewport() || (!interactive && editorLayer() == EditorLayer::notes);
        };
        auto overTimelinePlayhead = [&](int x, int y) {
            return timelineAcceptsPointer() && y >= base && y < bar && (!projectNotes || y < projectNotes->bottom()) &&
                hitsPlayhead(TimelineScale(width, last, timelineView), x);
        };
        auto overMovableRow = [&](int y) {
            return editStrip < 0 && y >= base+timelineHeight && y < bar &&
                   trackScroll + keyTrackRowAt(bar, y) < static_cast<int>(strips.size());
        };
        auto updateCursor = [&] {
            if (SDL_GetMouseFocus() != window) return;
            float mouseX, mouseY;
            SDL_GetMouseState(&mouseX, &mouseY);
            const int x = pixelX(mouseX), y = pixelY(mouseY);
            const bool overPlayhead = overTimelinePlayhead(x, y);
            const bool available = timelineAcceptsPointer() && !hitControl(x,y,width,height) &&
                                   !rangeDrag && !keyDrag && !timelinePanX && !panning && !orbiting;
            auto* cursor = SDL_GetDefaultCursor();
            if (available) {
                if (stripMouseFrame && stripCursor) cursor = stripCursor.get();
                else if ((scrubbing || overPlayhead) && playheadCursor) cursor = playheadCursor.get();
                else if (!projectNotes && overMovableRow(y) && stripCursor) cursor = stripCursor.get();
            }
            if (SDL_GetCursor() != cursor) SDL_SetCursor(cursor);
        };

        auto runTouchNavigation = [&] {
            return interactive && options.mouseCamera && editorLayer() == EditorLayer::viewport;
        };
        auto pressRunNode = [&](size_t node) {
            tapHint.clear();
            try {
                const auto result = run->press(node, frame, playing);
                if (result == InteractiveRun::PressResult::ragdoll) playing = false;
                if (!hidePhysics && result == InteractiveRun::PressResult::zeroPush) {
                    status.clear();
                    tapHint = scene.objects[node].name + " | Push is zero. Set X, Y or Z in Physics > Push.";
                    remember(tapHint, true);
                }
            } catch (const std::exception& error) { report(error.what()); }
            redraw = true;
        };
        auto pressRunObject = [&](int x, int y) {
            renderer.draw(frame, framebufferView(space,view), RenderPass::objectIds, nav, -1, 0, false, nullptr, 0,
                          &run->localOffsets, {}, nullptr, nullptr, false, run->skinOverride());
            const int picked = Renderer::readObjectId(space.framebufferX(x), space.framebufferY(y));
            if (interactivePause) {
                if (hidePhysics) return;
                if (picked >= 0 && run->canRepose(static_cast<size_t>(picked)))
                    selectNode(picked, false, false);
                else selectNode(-1, false, false);
            } else if (picked >= 0) pressRunNode(size_t(picked));
            else tapHint.clear();
        };
        auto applyFingerMotion = [&](const std::optional<ViewportGesture::Motion>& motion) {
            if (motion && (canNavigateViewport() || runTouchNavigation()) && !penDown) {
                const float dx = motion->to.x - motion->from.x;
                const float dy = motion->to.y - motion->from.y;
                if (!motion->orbit) {
                    const float anchorX = 2 * motion->from.x / width - 1;
                    const float anchorY = 1 - 2 * motion->from.y / height;
                    navigate([&](Navigation& n) {
                        zoomView(n, motion->scale, anchorX, anchorY, true);
                        n.x += 2*dx/width;
                        n.y -= 2*dy/height;
                        return true;
                    }, true);
                } else if ((interactive ? !fingers.tapPending() : !barInput.selecting()) && (dx || dy)) {
                    dragView(true, dx, dy, 0, 0);
                }
            }
        };
        bool resizePaint = false;
        SDL_Event event;
        const Uint64 now = SDL_GetTicks();
        const int paintDelay = resizeSettlesAt > now ? static_cast<int>(resizeSettlesAt - now) : 0;
        int waitMs = drop || pathPreview ? 16 : playing && !interactivePause ? 5 :
            (redraw ? paintDelay : (run && !interactivePause && run->needsTick() ? 16 : 100));
#ifdef TOYFIX_WITH_SCHEME
        if (scheme.active()) waitMs = std::min(waitMs, 16);
#endif
        if (fingers.pendingPair()) waitMs = std::min(waitMs, ViewportGesture::pairWaitMs);
        if (SDL_WaitEventTimeout(&event, paintDelay ? waitMs : tips.waitTime(waitMs))) {
            updateInputGeometry();
            do {
#ifdef __ANDROID__
                // SDL's Android backend sends QUIT from Activity.onDestroy().
                // The window token is already invalid for a save dialog.
                if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_TERMINATING) {
                    interrupted = true;
                    updateRecovery(DraftTiming::suspend);
                    running = false;
                    break;
                }
#endif
                if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
                    fingers = {};
                    penDown = false;
                }
                if (event.type == SDL_EVENT_PEN_DOWN) penDown = true;
                if (event.type == SDL_EVENT_PEN_UP) penDown = false;
                if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP)
                    heldModifiers = event.key.mod;
                redraw |= tips.observe(event,space);
                if (gridMove) {
                    auto cancel = [&] {
                        grid = gridMove->before;
                        gridMove.reset();
                        status.clear();
                        redraw = true;
                    };
                    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST || event.type == SDL_EVENT_FINGER_CANCELED ||
                        event.type == SDL_EVENT_WINDOW_RESIZED || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
                        cancel();
                    else if (event.type >= SDL_EVENT_KEY_DOWN && event.type < SDL_EVENT_USER) {
                        // SDL synthesizes the primary mouse stream for pen and touch.
                        const bool motion = event.type == SDL_EVENT_MOUSE_MOTION;
                        const bool down = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
                        const bool up = event.type == SDL_EVENT_MOUSE_BUTTON_UP;
                        if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE) cancel();
                        else if (motion || ((up || down) && event.button.button == SDL_BUTTON_LEFT)) {
                            const int x = pixelX(motion ? event.motion.x : event.button.x);
                            const int y = pixelY(motion ? event.motion.y : event.button.y);
                            const auto pointer = motion ? event.motion.which : event.button.which;
                            if (down && previewClose(width,height).contains(x,y)) cancel();
                            else if (down || (gridMove->start && pointer == gridMove->pointer)) {
                                const auto camera = previewCamera(scene,frame,nav,float(view.width)/view.height);
                                auto hit = y >= bar ? gridHit(grid,camera,view,x+.5f,y+.5f) : std::nullopt;
                                if (down && !gridMove->start) {
                                    gridMove->pointer = pointer;
                                    gridMove->start = hit;
                                    if (!hit) status = "Drag on the grid | Esc to cancel and change the view";
                                } else if (hit && gridMove->start && pointer == gridMove->pointer) {
                                    for (int i : {0,2}) grid.center[i] = gridMove->before.center[i] + (*hit)[i] - (*gridMove->start)[i];
                                    status = "Grid center | " + xyz(grid.center);
                                }
                                if (up) { gridMove.reset(); status.clear(); }
                                redraw = true;
                            }
                        }
                        continue;
                    }
                }
                if (drop && event.type >= SDL_EVENT_KEY_DOWN && event.type < SDL_EVENT_USER) {
                    try {
                        int action = -1;
                        if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
                            switch (event.key.key) {
                            case SDLK_SPACE:
                                action = 0;
                                break;
                            case SDLK_LEFTBRACKET:
                                action = 1;
                                break;
                            case SDLK_RIGHTBRACKET:
                                action = 2;
                                break;
                            case SDLK_B:
                                action = 3;
                                break;
                            case SDLK_RETURN:
                            case SDLK_KP_ENTER:
                                action = event.key.mod & SDL_KMOD_SHIFT ? 5 : 4;
                                break;
                            case SDLK_ESCAPE:
                                action = 6;
                                break;
                            case SDLK_LEFT:
                            case SDLK_RIGHT:
                                drop->playing = false;
                                drop->sample =
                                    std::clamp(drop->sample + (event.key.key == SDLK_LEFT ? -1 : 1), 0,
                                               int(drop->poses.size()) - 1);
                                break;
                            }
                        }
                        bool touch = event.type == SDL_EVENT_FINGER_DOWN &&
                                     event.tfinger.touchID != SDL_MOUSE_TOUCHID &&
                                     event.tfinger.touchID != SDL_PEN_TOUCHID;
                        const bool mouse = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN &&
                                           event.button.button == SDL_BUTTON_LEFT &&
                                           event.button.which != SDL_TOUCH_MOUSEID;
                        if (event.type == SDL_EVENT_MOUSE_BUTTON_UP || event.type == SDL_EVENT_FINGER_UP)
                            drop->scrubbing = false;
                        if (drop->scrubbing &&
                            (event.type == SDL_EVENT_MOUSE_MOTION || event.type == SDL_EVENT_FINGER_MOTION)) {
                            int x = event.type == SDL_EVENT_MOUSE_MOTION ? pixelX(event.motion.x)
                                                                         : int(event.tfinger.x * width);
                            drop->sample =
                                bitgui::HudControl(drop->scrub).sliderIndex(x, int(drop->poses.size()));
                        }
                        if (touch || mouse) {
                            int x = touch ? int(event.tfinger.x * width) : pixelX(event.button.x),
                                y = touch ? height - 1 - int(event.tfinger.y * height)
                                          : pixelY(event.button.y);
                            if (drop->scrub.contains(x, y)) {
                                drop->playing = false;
                                drop->scrubbing = true;
                                drop->sample =
                                    bitgui::HudControl(drop->scrub).sliderIndex(x, int(drop->poses.size()));
                                redraw = true;
                                continue;
                            }
                            for (int i = 0; i < 7; ++i)
                                if (drop->buttons[i].contains(x, y))
                                    action = i;
                            if (action < 0) {
                                float best = 18;
                                for (size_t i = 0; i < drop->joints.size(); ++i)
                                    if (auto p = drop->joints[i]) {
                                        float dist = std::hypot(p->x - x, p->y - y);
                                        if (dist < best) {
                                            best = dist;
                                            drop->bone = int(i);
                                            drop->playing = false;
                                        }
                                    }
                            }
                        }
                        if (action >= 0)
                            dropAction(action);
                    } catch (const std::exception &e) {
                        if (drop)
                            drop->error = e.what();
                    }
                    redraw = true;
                    continue;
                }
                if (bodyEditor) {
                    const auto action = bodyEditor->handleInput(event, space);
                    if (action == BodyEditor::Action::close) {
                        bodyEditor.reset();
                        bodyBadgeNode = -1;
                    } else if (action && !bodyEditor->dragging() && !(bodyEditor->draft == bodyEditor->applied)) {
                        const bool retry = action == BodyEditor::Action::applyScale;
                        const bool detach = retry ? bodyEditor->retryDetach : action == BodyEditor::Action::clearParent;
                        try {
                            applyBody(selected, bodyEditor->draft, detach, retry ? ScaleFix::accept : ScaleFix::none);
                            if (retry) {
                                const auto source = bodyEditor->menuSource;
                                bodyEditor.emplace(makeBodyEditor(selected));
                                bodyEditor->menuSource = source;
                            } else {
                                if (detach) bodyEditor->parentCleared();
                                bodyEditor->applied = bodyEditor->draft;
                            }
                        } catch (const NonRigidCollider& e) {
                            if (retry || !offerScaleFix(*bodyEditor, e, detach)) {
                                bodyEditor->revert();
                                bodyEditor->error = e.what();
                            }
                        } catch (const std::exception &e) {
                            bodyEditor->revert();
                            bodyEditor->error = e.what();
                        }
                    }
                    if (action) {
                        if (bodyEditor && !bodyEditor->error.empty())
                            remember(bodyEditor->name + " | " + bodyEditor->error, true);
                        redraw = true;
                        continue;
                    }
                }
                if (scene.previewBaseNode >= 0 && event.type >= SDL_EVENT_KEY_DOWN && event.type < SDL_EVENT_USER) {
                    if ((event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE) ||
                        (event.type == SDL_EVENT_MOUSE_BUTTON_UP && event.button.button == SDL_BUTTON_LEFT)) {
                        scene.previewBaseNode = -1;
                        redraw = true;
                    }
                    continue;
                }
                if(pathPreview) {
                    const bool down=event.type==SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button==SDL_BUTTON_LEFT;
                    const bool motion=event.type==SDL_EVENT_MOUSE_MOTION && (event.motion.state&SDL_BUTTON_LMASK);
                    const bool touch = event.type == SDL_EVENT_FINGER_DOWN || event.type == SDL_EVENT_FINGER_MOTION;
                    const int y = touch ? height - 1 - int(event.tfinger.y * height) :
                                  down ? pixelY(event.button.y) : motion ? pixelY(event.motion.y) : height;
                    if ((touch || down || motion) && y < timelineHeight) {
                        int x = touch ? int(event.tfinger.x * width) : pixelX(down ? event.button.x : event.motion.x);
                        if (x < timelineInset && (down || event.type == SDL_EVENT_FINGER_DOWN)) pathPreview->togglePlayback(scene.fps);
                        else if (x >= timelineInset) pathPreview->scrub=TimelineScale(width,int(pathPreview->offsets.size())-1,{}).frameAt(x);
                        redraw=true;continue;
                    }
                    if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_SPACE && !event.key.repeat) {
                        pathPreview->togglePlayback(scene.fps); redraw=true; continue;
                    }
                    if(down || event.type==SDL_EVENT_FINGER_DOWN || (event.type==SDL_EVENT_KEY_DOWN && event.key.key==SDLK_ESCAPE)) {
                        pathPreview.reset();showBakeMenu();redraw=true;continue;
                    }
                    if(event.type>=SDL_EVENT_KEY_DOWN && event.type<SDL_EVENT_USER) continue;
                }
                const auto& commands = panelCommands();
                if (commands.empty() || event.type == SDL_EVENT_WINDOW_FOCUS_LOST) panelCommandPointer.cancel();
                if (!commands.empty() && (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP ||
                                          event.type == SDL_EVENT_MOUSE_MOTION)) {
                    const bool motion = event.type == SDL_EVENT_MOUSE_MOTION;
                    const int x = pixelX(motion ? event.motion.x : event.button.x);
                    const int y = pixelY(motion ? event.motion.y : event.button.y);
                    std::optional<PanelAction> hit;
                    for (int i=0; i<int(commands.size()); ++i)
                        if (commandBounds(i,int(commands.size()),width,height).contains(x,y)) hit = commands[i].action;
                    if (auto action = panelCommandPointer.update(event,hit)) {
                        if (action->activate) {
                            switch (action->target) {
                            case PanelAction::pageUp: case PanelAction::pageDown: {
                                const auto key = action->target == PanelAction::pageUp ? SDLK_PAGEUP : SDLK_PAGEDOWN;
                                if (projectNotes) projectNotes->key(key); else consoleKey(key,SDL_KMOD_NONE);
                                break;
                            }
                            case PanelAction::close: if (console.open) toggleConsole(); else toggleNotes(); break;
                            case PanelAction::type: SDL_StartTextInput(window); break;
                            case PanelAction::submit: consoleKey(SDLK_RETURN,SDL_KMOD_NONE); break;
                            case PanelAction::recall: consoleKey(SDLK_UP,SDL_KMOD_NONE); break;
                            case PanelAction::find: fileSearch = SDL_StartTextInput(window) && files.has_value(); break;
                            case PanelAction::previous: case PanelAction::next: {
                                const int direction = action->target == PanelAction::next ? 1 : -1;
                                if (files) navigator->findNext(activeTree(),navigator->searchQuery(),navigator->current(),direction);
                                else continueNodeSearch(direction);
                                break;
                            }
                            case PanelAction::setRoot: case PanelAction::open:
                                chooseWorkspaceItem(action->target == PanelAction::setRoot); break;
                            }
                            redraw = true;
                        }
                        continue;
                    }
                }
                if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST || !renderView) previewPointer.cancel();
                if (renderView && (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP ||
                                   event.type == SDL_EVENT_MOUSE_MOTION)) {
                    const bool motion = event.type == SDL_EVENT_MOUSE_MOTION;
                    const int x = pixelX(motion ? event.motion.x : event.button.x);
                    const int y = pixelY(motion ? event.motion.y : event.button.y);
                    std::optional<PreviewButton> hit;
                    if (previewClose(width,height).contains(x,y)) hit = PreviewButton::close;
                    else if (previewPlay(width,height).contains(x,y)) hit = PreviewButton::play;
                    if (auto action = previewPointer.update(event,hit)) {
                        if (action->activate) {
                            if (action->target == PreviewButton::play) togglePlayback();
                            else toggleRenderView();
                        }
                        continue;
                    }
                }
                expireWheelGesture();
                if (panel && (event.type == SDL_EVENT_WINDOW_FOCUS_LOST || (!controlsVisible() && !projectRunPanel()) || !viewportBar(width,height).contains(*panel))) {
                    panel.reset();
                    redraw = true;
                }
                if (gizmoDrag && (event.type==SDL_EVENT_WINDOW_FOCUS_LOST ||
                    (event.type==SDL_EVENT_FINGER_CANCELED && gizmoPointer==SDL_TOUCH_MOUSEID))) endTransform(false);
                if (panel == Button::window && windowPage == WindowPage::grid && event.type == SDL_EVENT_KEY_DOWN &&
                    !(event.key.mod & (SDL_KMOD_CTRL|SDL_KMOD_ALT|SDL_KMOD_GUI))) {
                    std::optional<SettingControl> target;
                    switch (event.key.key) {
                    case SDLK_H: target = SettingControl::showGrid; break;
                    case SDLK_P: target = SettingControl::preset; break;
                    case SDLK_M: target = SettingControl::moveGrid; break;
                    case SDLK_E: target = SettingControl::positionGrid; break;
                    case SDLK_R: target = SettingControl::resetGrid; break;
                    case SDLK_V: target = SettingControl::vertexSnap; break;
                    case SDLK_O: target = SettingControl::originSnap; break;
                    case SDLK_G: target = SettingControl::gridSnap; break;
                    }
                    if (target) {
                        if (!event.key.repeat) gridAction(*target);
                        continue;
                    }
                }
                if (panel == Button::window && windowPage == WindowPage::gizmos && event.type==SDL_EVENT_KEY_DOWN) {
                    const auto key = event.key.key;
                    if (key == SDLK_M || key == SDLK_R || key == SDLK_S) {
                        auto& enabled = gizmoTypes[key == SDLK_M ? 0 : key == SDLK_R ? 1 : 2];
                        if (!event.key.repeat) enabled = !enabled;
                        redraw=true; continue;
                    }
                }
                if (panel && event.type == SDL_EVENT_KEY_DOWN) {
                    if (panel != Button::window) {
                        if (event.key.key == SDLK_LEFT || event.key.key == SDLK_RIGHT) {
                            constexpr Button sections[]{Button::object, Button::physics, Button::recording, Button::cameraLabel, Button::project};
                            constexpr int sectionCount = int(std::size(sections));
                            int index = int(std::find(std::begin(sections), std::end(sections), *panel) - sections);
                            const auto bar = viewportBar(width,height);
                            do {
                                const bool forward = (event.key.key == SDLK_RIGHT) != leftHanded;
                                index = (index + (forward ? 1 : sectionCount-1)) % sectionCount;
                                const auto bounds = bar.pullUpRow(sections[index],1,1,0);
                                if (bar.contains(sections[index]) && bar.hit(bounds.x,0) == sections[index]) break;
                            } while (sections[index] != *panel);
                            if (sections[index] != *panel) togglePanel(sections[index]);
                            redraw = true;
                            continue;
                        }
                        const int count = int(panelItems.size());
                        if (event.key.key == SDLK_UP || event.key.key == SDLK_DOWN) {
                            const int direction = event.key.key == SDLK_UP ? count-1 : 1;
                            for (int i = 0; i < count; ++i) {
                                panelChoice = (panelChoice + direction) % count;
                                if (panelItems[panelChoice].action) break;
                            }
                            redraw = true;
                            continue;
                        }
                        if (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER) {
                            if (!event.key.repeat) activatePanelItem(panelChoice,width,height);
                            continue;
                        }
                    }
                    panel.reset();
                    redraw = true;
                    if (event.key.key == SDLK_ESCAPE) continue;
                }
                if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST || !hasToolbar()) {
                    barInput.reset();
                } else if (!gizmoDrag && (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP ||
                           event.type == SDL_EVENT_MOUSE_MOTION || (event.type >= SDL_EVENT_FINGER_DOWN &&
                           event.type <= SDL_EVENT_FINGER_CANCELED))) {
                    int x = 0, y = 0;
                    const auto bottomBar = viewportBar(width, height);
                    if (panel && (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_FINGER_DOWN)) {
                        const bool touch = event.type == SDL_EVENT_FINGER_DOWN;
                        const int px = touch ? int(event.tfinger.x * width) : pixelX(event.button.x);
                        const int py = touch ? height - 1 - int(event.tfinger.y * height) : pixelY(event.button.y);
                        if (!hitControl(px,py,width,height) && bottomBar.hit(px,py) != panel) {
                            panel.reset();
                            redraw = true;
                        }
                    }
                    if (auto action = barInput.update(event, space, bottomBar, x, y)) {
                        using Action = bitgui::ViewportBarInput::Action;
                        if (*action == Action::toggleControls) {
                            toggleControls();
                            updateInputGeometry();
                        } else if (*action == Action::toggleInteractive) {
                            if (interactive) exitInteractive();
                            else {
                                try { enterInteractive(false); }
                                catch (const std::exception& error) { report(error.what()); }
                            }
                            updateInputGeometry();
                        } else if (*action == Action::command) {
                            try { toolbarCommand(*bottomBar.hit(x, y), view, bar); }
                            catch (const std::exception& error) { report(error.what()); }
                            updateInputGeometry();
                        } else if (*action == Action::clearSelection) {
                            clearStripSelection();
                            selectNode(-1, false, false);
                        } else if (*action == Action::focus) {
                            focusSelection();
                        }
                        redraw = true;
                        continue;
                    }
                }
                if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST || (!controlsVisible() && !projectRunPanel())) controlPointer.cancel();
                if (event.type == SDL_EVENT_MOUSE_MOTION || event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                    event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                    const bool motion = event.type == SDL_EVENT_MOUSE_MOTION;
                    const int x = pixelX(motion ? event.motion.x : event.button.x);
                    const int y = pixelY(motion ? event.motion.y : event.button.y);
                    auto hit = motion ? std::nullopt : hitControl(x,y,width,height);
                    if (fingers.captured() || toolPress) hit.reset();
                    if (auto action = controlPointer.update(event,hit)) {
                        if (action->target >= SettingControl::firstItem) {
                            if (action->activate && panel && panel != Button::window)
                                activatePanelItem(int(action->target) - int(SettingControl::firstItem),width,height);
                        } else if (action->target == SettingControl::aa) {
                            const auto& levels = renderer.msaa.supported();
                            const auto slider = widget(SettingControl::aa,width,height);
                            const int samples = levels[slider.sliderIndex(x,int(levels.size()))];
                            if (samples != app.msaaSamples) setSamples(samples);
                        } else if (action->activate && action->target >= SettingControl::gridSnap && action->target <= SettingControl::gridBack) {
                            gridAction(action->target);
                        } else if (action->activate) {
                            switch(action->target) {
                            case SettingControl::movieCamera: toggleRenderView(); break;
                            case SettingControl::animation: runMenuAction(animationBadge,inspectAnimation); break;
                            case SettingControl::localTime: closeClip(); status.clear(); break;
                            case SettingControl::dimensions: openDimensions(); break;
                            case SettingControl::timelineActions: runMenuAction(timelineActionControl(width,height).bounds(),openTimelineActions); break;
                            case SettingControl::physics:
                                try { openPhysics(); }
                                catch (const std::exception& e) { report(e.what()); }
                                break;
                            case SettingControl::snap: openGrid(); break;
                            case SettingControl::showPhysics: togglePreference(hidePhysics, physicsHiddenFile); break;
                            case SettingControl::handedness: togglePreference(leftHanded, handednessFile); break;
                            case SettingControl::labels: showControlLabels=!showControlLabels; break;
                            case SettingControl::view: runMenuAction(widget(action->target,width,height).bounds(),openViewMenu); break;
                            case SettingControl::setup: windowPage=WindowPage::gizmos; break;
                            case SettingControl::back: windowPage=WindowPage::settings; break;
                            case SettingControl::move: case SettingControl::rotate: case SettingControl::scale: {
                                auto& enabled=gizmoTypes[int(SettingControl::move)-int(action->target)];
                                enabled=!enabled; break;
                            }
                            default: break;
                            }
                            redraw=true;
                        }
                        continue;
                    }
                }
#ifdef __ANDROID__
                if (event.type == SDL_EVENT_USER && event.user.code == touchSampleComplete) {
                    applyFingerMotion(fingers.flushPair(SDL_GetTicks(), true));
                    continue;
                }
#endif
                auto hitGizmo = [&](int x,int y,bool touch) -> std::optional<bitgui::GizmoHandle> {
                    if (!gizmoAvailable(x,y,width,height,bar)) return {};
                    using Gizmo = bitgui::TransformGizmo;
                    if (auto shape = selectionGizmo(width,height))
                        return shape->pick({float(x),float(y)},touch ? Gizmo::fingerRadius : Gizmo::pointerRadius,float(bar));
                    return {};
                };
                if (event.type==SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button==SDL_BUTTON_LEFT && !transformMode) {
                    const int x=pixelX(event.button.x),y=pixelY(event.button.y);
                    if (auto handle=hitGizmo(x,y,event.button.which==SDL_TOUCH_MOUSEID)) {
                        finishViewGesture();
                        beginEditorTransform(handle->mode);
                        if(transformMode) {
                            gizmoDrag=handle; gizmoPointer=event.button.which;
                            rotationAxis=handle->axis; transformPrompt();
                            transformButton=true; dragX=dragY=gizmoAngle=0;
                            dragStartX=x+.5f; dragStartY=y+.5f;
                            gizmoPrevious={dragStartX,dragStartY};
                        }
                        continue;
                    }
                }
                if (gizmoDrag && ((event.type==SDL_EVENT_MOUSE_MOTION && event.motion.which!=gizmoPointer) ||
                    ((event.type==SDL_EVENT_MOUSE_BUTTON_DOWN || event.type==SDL_EVENT_MOUSE_BUTTON_UP) &&
                     event.button.which!=gizmoPointer))) continue;
                const auto acceptsFinger = [&](int x, int y) {
                    return (canNavigateViewport() || runTouchNavigation()) && !toolPress && !penDown && !controlPointer.active() && !hitControl(x,y,width,height) && y >= bar && !hitGizmo(x,y,true) &&
                           !(heldModifiers & (SDL_KMOD_SHIFT | SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI));
                };
                // SDL also sends mouse events for the first finger. Keep those
                // for widgets and editing tools, but let viewport taps wait for lift.
                if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.which == SDL_TOUCH_MOUSEID &&
                    (fingers.captured() || (fingers.empty() && acceptsFinger(pixelX(event.button.x), pixelY(event.button.y)))))
                    continue;
                if (fingers.captured() &&
                    ((event.type == SDL_EVENT_MOUSE_MOTION && event.motion.which == SDL_TOUCH_MOUSEID) ||
                     (event.type == SDL_EVENT_MOUSE_BUTTON_UP && event.button.which == SDL_TOUCH_MOUSEID)))
                    continue;
                if (event.type == SDL_EVENT_FINGER_DOWN || event.type == SDL_EVENT_FINGER_MOTION ||
                    event.type == SDL_EVENT_FINGER_UP || event.type == SDL_EVENT_FINGER_CANCELED) {
                    const auto& finger = event.tfinger;
                    if (finger.touchID == SDL_PEN_TOUCHID || finger.touchID == SDL_MOUSE_TOUCHID) continue;
                    const ViewportGesture::Contact id{finger.touchID, finger.fingerID};
                    const ViewportGesture::Point point{finger.x * width, finger.y * height};
                    const int x = static_cast<int>(point.x), y = height - 1 - static_cast<int>(point.y);
                    if (event.type == SDL_EVENT_FINGER_DOWN) {
                        fingers.down(id, point, acceptsFinger(x, y), interactive || barInput.selecting());
                    } else if (event.type == SDL_EVENT_FINGER_MOTION) {
                        applyFingerMotion(fingers.move(id, point, 8.f, SDL_GetTicks()));
                    } else {
                        if (event.type == SDL_EVENT_FINGER_UP) applyFingerMotion(fingers.flushPair(SDL_GetTicks(), true));
                        const bool captured = fingers.captured();
                        if (fingers.up(id) && event.type == SDL_EVENT_FINGER_UP &&
                            acceptsFinger(x, y) && (interactive || barInput.selecting())) {
                            if (interactive) {
                                if (run && x >= view.x && x < view.x+view.width && y >= view.y && y < view.y+view.height) {
                                    pressRunObject(x,y);
                                    run->release(frame);
                                    redraw=true;
                                }
                            } else pickWithTool(x, y);
                        }
                        if (captured && fingers.empty()) finishViewGesture();
                    }
                    continue;
                }
                if (toolPress && (!canNavigateViewport() || event.type == SDL_EVENT_WINDOW_FOCUS_LOST)) {
                    finishViewGesture();
                    toolPress.reset();
                }
#if defined(__linux__) && !defined(__ANDROID__)
                if (scenePicker && LinuxScenePicker::handles(event)) {
                    auto chosen = scenePicker->input(event);
                    if (chosen) {
                        scenePicker.reset();
                        if (!chosen->empty() || pickerResult == videoDialog || pickerResult == saveAsDialog) postDialogResult(pickerResult, SDL_strdup(chosen->c_str()));
                    }
                    redraw = true;
                    continue;
                }
#endif
                if (event.type==SDL_EVENT_KEY_DOWN && event.key.key==SDLK_F10 && !event.key.repeat &&
                    !inlineEdit && !navigator && !transformMenu && !transformMode && !projectNotes) {
                    toggleConsole();
                    redraw=true; continue;
                }
                if(console.open) {
                    if(event.type==SDL_EVENT_TEXT_INPUT) { console.append(event.text.text); redraw=true; continue; }
                    if(event.type==SDL_EVENT_KEY_DOWN && event.key.key!=SDLK_F8) {
                        if(event.key.key==SDLK_ESCAPE) toggleConsole();
                        else consoleKey(event.key.key,event.key.mod);
                        redraw=true; continue;
                    }
                    if(event.type==SDL_EVENT_MOUSE_WHEEL) { console.scroll(event.wheel.y>0?1:-1); redraw=true;continue; }
                    if(event.type==SDL_EVENT_MOUSE_BUTTON_DOWN || event.type==SDL_EVENT_MOUSE_BUTTON_UP || event.type==SDL_EVENT_MOUSE_MOTION) continue;
                }
#ifdef TOYFIX_WITH_SCHEME
                if (event.type == SDL_EVENT_KEY_UP ||
                    (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat)) {
                    scheme.event(event.type == SDL_EVENT_KEY_DOWN ? "key-down" : "key-up",
                               SDL_GetKeyName(event.key.key));
                }
#endif
                if (toolPress && event.type == SDL_EVENT_MOUSE_BUTTON_UP &&
                    event.button.which == toolPress->pointer && event.button.button == SDL_BUTTON_LEFT) {
                    finishViewGesture();
                    toolPress.reset();
                    continue;
                }
                if (toolPress && event.type == SDL_EVENT_MOUSE_MOTION && event.motion.which == toolPress->pointer) {
                    const int x = pixelX(event.motion.x), y = pixelY(event.motion.y);
                    const int dx = x - std::exchange(toolPress->x, x);
                    const int dy = std::exchange(toolPress->y, y) - y;
                    if (!barInput.selecting() && (dx || dy)) {
                        dragView(true, dx, dy, 0, 0);
                    }
                    continue;
                }
                // SDL gives pen and touch their own synthetic mouse IDs. Keep a second
                // pointer from selecting a mesh or ending the active pen stroke.
                if (toolPress && (event.type == SDL_EVENT_MOUSE_MOTION ||
                                  event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                                  event.type == SDL_EVENT_MOUSE_BUTTON_UP)) continue;
                if (canNavigateViewport() && !toolPress && event.type == SDL_EVENT_KEY_DOWN &&
                    (event.key.mod & SDL_KMOD_ALT) &&
                    !(event.key.mod & (SDL_KMOD_SHIFT | SDL_KMOD_CTRL | SDL_KMOD_GUI))) {
                    const auto key = event.key.key;
                    if (key == SDLK_3) {
                        if (!event.key.repeat) toolbarCommand(Button::multiSelect,view,bar);
                        continue;
                    }
                    if (key >= SDLK_1 && key <= SDLK_2) {
                        barInput.select(key == SDLK_1);
                        redraw = true;
                        continue;
                    }
                    const int dx = (key == SDLK_RIGHT) - (key == SDLK_LEFT);
                    const int dy = (key == SDLK_DOWN) - (key == SDLK_UP);
                    if ((dx || dy) && !barInput.selecting()) {
                        dragView(true, 16.f*dx, 16.f*dy, 0, 0);
                        finishViewGesture();
                        continue;
                    }
                }
                if (canNavigateViewport() && event.type == SDL_EVENT_MOUSE_BUTTON_DOWN &&
                    event.button.button == SDL_BUTTON_LEFT && !toolPress) {
                    const int x = pixelX(event.button.x), y = pixelY(event.button.y);
                    if (!barInput.selecting() && y >= bar && !(heldModifiers & (SDL_KMOD_SHIFT | SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
                        finishViewGesture();
                        toolPress = ToolPress{event.button.which, x, y};
                        continue;
                    }
                }
                // A movie-row click will select its target again after HUD hit testing.
                if (!transformMenu && !inlineEdit && (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                    (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE)))
                    clearStripSelection();
                if (projectNotes) {
                    if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                        if (event.button.button == SDL_BUTTON_LEFT) {
                            if (event.type == SDL_EVENT_MOUSE_BUTTON_UP) scrubbing = false;
                            else if (!interactive && overTimelinePlayhead(pixelX(event.button.x), pixelY(event.button.y))) {
                                scrubbing = true;
                                scrub(pixelX(event.button.x));
                            }
                        }
                        continue;
                    }
                    if (event.type == SDL_EVENT_MOUSE_MOTION) {
                        if (scrubbing) seek(TimelineScale(width,last,timelineView).frameAt(pixelX(event.motion.x)+scrubOffset));
                        continue;
                    }
                }
                switch (event.type) {
                case SDL_EVENT_QUIT:
                case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                    switchDocument({}, !options.disableSaveWarning);
                    break;
                case SDL_EVENT_WINDOW_MOVED:
                case SDL_EVENT_WINDOW_RESTORED:
                    app.captureWindow(window);
                    redraw = true;
                    break;
                case SDL_EVENT_WINDOW_RESIZED:
                    app.captureWindow(window);
                    [[fallthrough]];
                case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                    resizeSettlesAt = SDL_GetTicks() + 120;
                    [[fallthrough]];
                case SDL_EVENT_WINDOW_EXPOSED:
                case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
#ifdef __ANDROID__
                case SDL_EVENT_DID_ENTER_FOREGROUND:
#endif
                    resizePaint = true;
                    repaintAfterSwap = true;
                    updateInputGeometry();
                    redraw = true;
                    break;
                case SDL_EVENT_DROP_BEGIN:
                case SDL_EVENT_DROP_COMPLETE:
                    break;
                case SDL_EVENT_DROP_FILE:
                    if (navigator || transformMenu || interactive || inlineEdit) break;
                    finishViewGesture();
                    if (event.drop.data) {
                        auto path = fs::absolute(fs::u8path(event.drop.data));
                        if (path.extension() == ".toyfix") {
                            switchDocument({std::move(path)});
                        } else if (isFbxFile(path)) {
                            addFbx(path, -1);
                        } else {
                            assign(path);
                        }
                    }
                    break;
                case SDL_EVENT_USER: {
                    finishViewGesture();
                    auto* data = static_cast<char*>(event.user.data1);
                    auto chosen = data ? fs::u8path(data) : fs::path{};
                    SDL_free(data);
#if defined(__linux__) && !defined(__ANDROID__)
                    if (event.user.code == scenePickerFallback || event.user.code == shaderPickerFallback || event.user.code == postprocessFallback ||
                        event.user.code == imagePickerFallback || event.user.code == notesPickerFallback) {
                        try {
                            if (scenePicker) break;
                            std::vector<std::string> extensions;
                            if (event.user.code == shaderPickerFallback || event.user.code == postprocessFallback) {
                                pickerResult = event.user.code == postprocessFallback ? postprocessDialog : shaderDialog;
                                extensions = {".shader"};
                            } else if (event.user.code == notesPickerFallback) {
                                pickerResult = notesDialog;
                                extensions = {".txt", ".md"};
                            } else if (event.user.code == imagePickerFallback) {
                                pickerResult = imageDialog;
                                extensions = {".png", ".jpg", ".jpeg", ".ppm"};
                            } else {
                                pickerResult = sceneDialog;
                                extensions = {".toyfix", ".fbx"};
                            }
                            scenePicker.emplace(window, workspaceRoot, std::move(extensions));
                        } catch (const std::exception& error) { report(error.what()); }
                        redraw = true;
                        break;
                    }
#endif
                    if (event.user.code == collectDialog) {
                        if (!chosen.empty() && !interactive) {
                            try { collect(chosen); }
                            catch (const std::exception& e) { remember(std::string("Collect project | ") + e.what()); showErrorBox(window,"Collect project",e.what()); }
                            redraw = true;
                        }
                        break;
                    }
                    if (event.user.code == saveAsDialog) {
                        if (!choosingSceneSave) break;
                        choosingSceneSave = false;
                        const bool resumeExport = std::exchange(exportAfterSave,false);
                        auto request = std::exchange(switchAfterSave, std::nullopt);
                        if (chosen.empty()) break;
                        try {
                            if (SDL_strcasecmp(chosen.extension().u8string().c_str(), ".toyfix") != 0) {
                                chosen += ".toyfix";
                                if (fs::exists(chosen))
                                    throw std::runtime_error("Choose the full .toyfix filename to confirm replacement");
                            }
                            save(fs::absolute(chosen).lexically_normal());
                            if (request) {
                                finishSwitch(std::move(*request));
                            } else if (resumeExport) chooseMovieDestination();
                        } catch (const std::exception& error) { report(error.what()); }
                        redraw = true;
                        break;
                    }
                    if (event.user.code == videoDialog) {
                        if (!choosingVideo) break;
                        choosingVideo = false;
                        if (chosen.empty()) break;
                        try {
                            if (movieNeedsSave()) throw std::runtime_error("Scene changed. Choose Export video again to save it.");
#ifndef __ANDROID__
                            if (SDL_strcasecmp(chosen.extension().u8string().c_str(), ".mp4") != 0) {
                                chosen += ".mp4";
                                if (fs::exists(chosen))
                                    throw std::runtime_error("Choose the full .mp4 filename to confirm replacement");
                            }
#endif
                            videoExport.start(path, chosen);
                            status = "Exporting video";
                        } catch (const std::exception& error) {
                            report(error.what());
                        }
                        redraw = true;
                        break;
                    }
                    auto path = std::move(chosen);
                    if (navigator || transformMenu || interactive || inlineEdit) break;
                    if (event.user.code == imageDialog) {
                        try {
                            addImage(path);
                            chooseImage();
                        } catch (const std::exception& error) { report(error.what()); }
                    } else if (event.user.code == sceneDialog || event.user.code == fbxDialog) {
                        if (path.empty()) break;
                        if (isFbxFile(path)) {
                            int parent = -1;
                            if (event.user.code == fbxDialog && !importParent.empty()) {
                                const auto it = std::find_if(scene.objects.begin(),scene.objects.end(),
                                    [&](const Object& o){ return o.name == importParent; });
                                if (it == scene.objects.end()) { status = "Import parent no longer exists"; redraw = true; break; }
                                parent = int(it-scene.objects.begin());
                            }
                            addFbx(path, parent);
                        } else {
                            switchDocument({std::move(path)});
                        }
                    } else if (event.user.code == notesDialog) {
                        try { setNotes(path); }
                        catch (const std::exception& error) { report(error.what()); }
                    } else if (event.user.code == postprocessDialog) {
                        try { setEffect(fs::absolute(path).lexically_normal()); }
                        catch (const std::exception& error) { report(error.what()); }
                    } else if (event.user.code == shaderDialog) {
                        assign(path);
                    }
                    break;
                }
                case SDL_EVENT_TEXT_INPUT:
                    if (navigator && event.text.text && (files ? fileSearch : std::string_view(event.text.text) != " ")) {
                        navigator->append(activeTree(), event.text.text);
                        if (!files) rememberNodeSearch();
                        redraw = true;
                    } else if (inlineEdit && (inlineEdit->target == EditTarget::name || inlineEdit->target == EditTarget::clipName) && event.text.text) {
                        const std::string_view input(event.text.text);
                        if (input.find_first_of("\r\n\t") == std::string_view::npos) {
                            inlineEdit->text.insert(inlineEdit->caret, input);
                            inlineEdit->caret += input.size();
                            redraw = true;
                        }
                    }
                    break;
                case SDL_EVENT_KEY_UP:
                    if(keyboardPress && event.key.key==SDLK_RETURN) {
                        keyboardPress=false; if(run)run->release(frame); redraw=true; break;
                    }
                    if (run && run->ruleKey(event.key.key, false, frame)) redraw = true;
                    break;
                case SDL_EVENT_KEY_DOWN: {
                    if (!event.key.repeat) finishViewGesture();
                    const auto key = event.key.key;
                    if (projectNotes) {
                        if (!event.key.repeat && (key == SDLK_F4 || key == SDLK_ESCAPE)) {
                            toggleNotes();
                        } else if (projectNotes->key(key)) redraw = true;
                        break;
                    }
                    if (key == SDLK_F4 && !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_SHIFT | SDL_KMOD_GUI))) {
                        if (!event.key.repeat && !navigator && !transformMenu && !inlineEdit && !transformMode &&
                            !SDL_GetMouseState(nullptr, nullptr)) {
                            toggleNotes();
                        }
                        break;
                    }
                    const bool findNode = key == SDLK_F &&
                        (event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) &&
                        !(event.key.mod & SDL_KMOD_ALT);
                    const bool repeatFind = key == SDLK_F3 &&
                        !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI));
                    const int findDirection = event.key.mod & SDL_KMOD_SHIFT ? -1 : 1;
                    if (navigator) {
                        if (files && findNode) {
                            fileSearch = SDL_StartTextInput(window);
                            redraw = true;
                            break;
                        }
                        if (files && !fileSearch && key == SDLK_W && !event.key.repeat) {
                            chooseWorkspaceItem(true);
                            break;
                        }
                        if (repeatFind && files) {
                            navigator->findNext(activeTree(), navigator->searchQuery(), navigator->current(), findDirection);
                            redraw = true;
                            break;
                        }
                        if (repeatFind) { continueNodeSearch(findDirection); break; }
                        switch (key) {
                        case SDLK_ESCAPE:
                            if (files && fileSearch) {
                                fileSearch = false;
                                SDL_StopTextInput(window);
                            } else closeNavigator();
                            break;
                        case SDLK_BACKSPACE:
                            if (!files || fileSearch) {
                                navigator->backspace(activeTree());
                                if (!files) rememberNodeSearch();
                                break;
                            }
                            [[fallthrough]];
                        case SDLK_LEFT:
                            if (files) {
                                const auto folder = files->folder();
                                if (folder != folder.root_path()) browseFolder(folder.parent_path(), folder == workspaceRoot);
                            } else navigator->branch(activeTree(), false);
                            break;
                        case SDLK_UP: navigator->move(-1); break;
                        case SDLK_DOWN: navigator->move(1); break;
                        case SDLK_RIGHT:
                            if (files) {
                                const int i = navigator->current();
                                if (i >= 0 && files->at(i).directory && !event.key.repeat) chooseWorkspaceItem(false);
                            } else navigator->branch(activeTree(), true);
                            break;
                        case SDLK_SPACE:
                        case SDLK_RETURN:
                        case SDLK_KP_ENTER: {
                            if (files) {
                                if (key != SDLK_SPACE && !event.key.repeat) chooseWorkspaceItem(false);
                                break;
                            }
                            if (!event.key.repeat) chooseNode(key == SDLK_SPACE);
                            break;
                        }
                        }
                        redraw = true;
                        break;
                    }
                    if (keyDrag || rangeDrag || timelinePanX) {
                        if (key == SDLK_ESCAPE) {
                            keyDrag.reset();
                            rangeDrag.reset();
                            timelinePanX.reset();
                            status.clear();
                            redraw = true;
                        }
                        break;
                    }
                    if (recordHud && transformMenu) {
                        try {
                            if (key==SDLK_ESCAPE) finishRecordHud(false);
                            else if (!event.key.repeat && (key==SDLK_RETURN || key==SDLK_KP_ENTER))
                                finishRecordHud(transformMenu->choice()!="Cancel");
                            else if (!event.key.repeat && key==SDLK_SPACE) toggleRecordRow();
                            else transformMenu->key(key,event.key.mod);
                        } catch (const std::exception& error) { report(error.what()); }
                        redraw=true; break;
                    }
                    if (transformMenu) {
                        if (key == SDLK_ESCAPE) {
                            if (!event.key.repeat) {
                                transformMenu.reset(); placingClip=false; pressedClipRow.reset(); clipPress.reset(); clipDrop.reset();
                                status.clear();
                            }
                        } else if (transformMenu->choosing() && (key == SDLK_RETURN || key == SDLK_KP_ENTER)) {
                            if (!event.key.repeat) {
                                if (placingClip) chooseClip(event.key.mod & SDL_KMOD_SHIFT, frame);
                                else confirmObjectChoice();
                            }
                        } else {
                            transformMenu->key(key, event.key.mod);
                        }
                        redraw = true;
                        break;
                    }
                    if (key == SDLK_K && (event.key.mod & SDL_KMOD_SHIFT) &&
                        !(event.key.mod & (SDL_KMOD_CTRL|SDL_KMOD_ALT|SDL_KMOD_GUI)) && showTimelineActions()) {
                        if (!event.key.repeat) openTimelineActions();
                        break;
                    }
                    if(!interactive && !renderView && !inlineEdit && !transformMode && !navigator && !meshEdit) {
                        if (editStrip < 0 && stripSelection >= 0 && (key == SDLK_RETURN || key == SDLK_KP_ENTER)) {
                            if (!event.key.repeat) openStrip(stripSelection);
                            break;
                        }
                        if(key==SDLK_ESCAPE && editStrip>=0) {
                            closeClip(); status.clear(); break;
                        }
                        const bool retiming = (key==SDLK_LEFT || key==SDLK_RIGHT) && (event.key.mod & SDL_KMOD_SHIFT);
                        if (auto clip = activeMaterialClip(); clip && !(event.key.mod & (SDL_KMOD_CTRL|SDL_KMOD_ALT|SDL_KMOD_GUI)) &&
                            (retiming || key==SDLK_UP || key==SDLK_DOWN || key==SDLK_K || key==SDLK_E || key==SDLK_DELETE)) {
                            try {
                                if (key == SDLK_UP || key == SDLK_DOWN) {
                                    const int count = static_cast<int>(scene.materials.at(clip->material).properties.size());
                                    propertyRow = std::clamp(propertyRow+(key==SDLK_DOWN?1:-1),0,std::max(0,count-1));
                                    const int visible = std::max(1,(bar-base-timelineHeight)/keyTrackHeight);
                                    trackScroll = std::clamp(trackScroll,propertyRow-visible+1,propertyRow);
                                } else if (key == SDLK_K || key == SDLK_E) {
                                    if (!event.key.repeat) editClipProperty(key==SDLK_K);
                                } else if (key == SDLK_DELETE) {
                                    removePropertyKey();
                                } else if (retiming)
                                    retimeProperty(frame,frame+(key==SDLK_LEFT?-1:1));
                            } catch (const std::exception& error) { report(error.what()); }
                            redraw=true; break;
                        }
                        if (editStrip >= 0 && strips[editStrip].source == StripSource::placed &&
                            (key == SDLK_LEFT || key == SDLK_RIGHT) && (event.key.mod & SDL_KMOD_SHIFT)) {
                            const auto& placement = stripPlacement(strips[editStrip]);
                            if (!placement.node.empty()) {
                                const auto& keys = scene.clips.at(placement.clip).keys;
                                for (size_t i = 1; i < keys.size(); ++i)
                                    if (frame == placement.start + static_cast<int>(std::lround(keys[i].frame * scene.fps / 1000))) {
                                        retimeClipKey(static_cast<int>(i), frame + (key == SDLK_LEFT ? -1 : 1));
                                        break;
                                    }
                            }
                            break;
                        }
                        if(editStrip<0 && bar>base+timelineHeight && !strips.empty() && (key==SDLK_UP || key==SDLK_DOWN) && !(event.key.mod & (SDL_KMOD_CTRL|SDL_KMOD_SHIFT|SDL_KMOD_ALT|SDL_KMOD_GUI))) {
                            stripSelection=std::clamp(stripSelection+(key==SDLK_DOWN?1:-1),0,static_cast<int>(strips.size())-1);
                            const int visibleRows = (bar - base - timelineHeight) / keyTrackHeight;
                            trackScroll = std::clamp(trackScroll, stripSelection-visibleRows+1, stripSelection);
                            status=strips[stripSelection].name;redraw=true;break;
                        }
                        if(editStrip<0 && stripSelection>=0 && (key==SDLK_LEFT || key==SDLK_RIGHT) && (event.key.mod&SDL_KMOD_SHIFT)) {
                            moveStrip(stripSelection,key==SDLK_LEFT?-1:1);break;
                        }
                    }
                    if (inlineEdit && inlineEdit->pad) {
                        numericPadAction(inlineEdit->pad->key(key));
                        break;
                    }
                    if (inlineEdit && inlineEdit->picker) {
                        pickerAction(inlineEdit->picker->key(key));
                        redraw=true; break;
                    }
                    if (inlineEdit && inlineEdit->fields) {
                        if (event.key.repeat && (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_ESCAPE)) break;
                        if ((key == SDLK_UP || key == SDLK_DOWN) && inlineEdit->target == EditTarget::materialValue) {
                            if (!event.key.repeat) cycleMaterialProperty(key == SDLK_DOWN);
                        } else if (key == SDLK_C && inlineEdit->offersColorPicker() &&
                                   !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
                            openColorPicker();
                        } else componentAction(inlineEdit->fields->key(key,event.key.mod));
                        break;
                    }
                    if (inlineEdit) {
                        auto& text = inlineEdit->text;
                        auto& caret = inlineEdit->caret;
                        if (inlineEdit->target != EditTarget::name && inlineEdit->target != EditTarget::clipName) {
                            char digit = keyDigit(key);
                            if (key == SDLK_MINUS || key == SDLK_KP_MINUS) digit = '-';
                            if (digit && !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
                                if (std::exchange(inlineEdit->replaceOnInput, false)) {
                                    text.clear();
                                    caret = 0;
                                }
                                text.insert(caret++, 1, digit);
                                redraw = true;
                                break;
                            }
                        }
                        if (key == SDLK_ESCAPE) {
                            const bool baking = inlineEdit->target == EditTarget::bakeStart || inlineEdit->target == EditTarget::bakeEnd;
                            stopInlineEdit();
                            if (baking) showBakeMenu();
                        } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                            if (!event.key.repeat) {
                                if (inlineEdit->target == EditTarget::clipName) {
                                    confirmClipName();
                                } else if (inlineEdit->target == EditTarget::name) confirmNameEdit();
                                else confirmFrameEdit();
                            }
                        } else {
                            if (bitgui::editTextKey(text, caret, key))
                                inlineEdit->replaceOnInput = false;
                            redraw = true;
                        }
                        break;
                    }
                    if (key == SDLK_E && !objectKeys && !transformMode && !interactive &&
                        !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
                        if (auto selection = materialKeyForEdit()) {
                            if (!event.key.repeat) editMaterialValue(*selection);
                            break;
                        }
                    }
                    if (editSelectedKey && (key == SDLK_LSHIFT || key == SDLK_RSHIFT)) break;
                    if (editSelectedKey && !meshEdit) {
                        if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                            if (!event.key.repeat) {
                                auto edit = std::move(editSelectedKey);
                                clearKeyEditTarget();
                                edit();
                            }
                            break;
                        }
                        clearKeyEditTarget();
                    }
                    if (key == SDLK_F1) {
                        if (!event.key.repeat) {
                            if (event.key.mod & SDL_KMOD_SHIFT) showMessages();
                            else showHelp();
                        }
                        break;
                    }
                    const auto shortcutMods = event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI | SDL_KMOD_SHIFT);
                    if (!transformMode && key == SDLK_F9 && !shortcutMods) {
                        if (!event.key.repeat) {
                            visualKeys = true;
                            objectKeys = false;
                            viewKeys.clear();
                            status = "Viewport settings | V view, F font, S grid & snap, A antialiasing, G gizmos, L control labels, H handedness, B physics controls, P postprocessing";
                            redraw = true;
                        }
                        break;
                    }
                    if (visualKeys) {
                        if (event.key.repeat) break;
                        visualKeys = false;
                        status.clear();
                        redraw = true;
                        if (key == SDLK_V && !shortcutMods && !interactive && !renderView) { openViewMenu(); break; }
                        if (key == SDLK_B && !shortcutMods) { togglePreference(hidePhysics, physicsHiddenFile); break; }
                        if (key == SDLK_H && !shortcutMods) { togglePreference(leftHanded, handednessFile); break; }
                        if (key == SDLK_L && !shortcutMods) { showControlLabels=!showControlLabels; break; }
                        if (key == SDLK_G && !shortcutMods) {
                            timelineVisible=true;
                            windowPage=WindowPage::gizmos;
                            panel=Button::window;
                            status="Gizmos | M move, R rotate, S scale";
                            break;
                        }
                        if (key == SDLK_F && !shortcutMods) {
                            status = overlayFonts.cycle();
                            break;
                        }
                        if (key == SDLK_A && !shortcutMods) {
                            if (!overlayFonts.hasFont()) { status = "No HUD font available"; break; }
                            std::vector<bitgui::NumericHudMenu::Row> rows;
                            for (int count : renderer.msaa.supported()) rows.emplace_back(sampleLabel(count));
                            transformMenu.emplace("MSAA", std::move(rows), "Up/Down choose   Enter apply   Esc cancel");
                            transformMenu->highlight(sampleLabel(app.msaaSamples));
                            choiceMenu = ChoiceMenu::msaa;
                            placingClip = recordHud = false;
                            break;
                        }
                        if (key == SDLK_S && !shortcutMods) {
                            if (!interactive && !renderView) openGrid();
                            break;
                        }
                        if (key == SDLK_P && !shortcutMods) {
                            try { toggleEffect(); }
                            catch (const std::exception& error) {
                                report(error.what());
                            }
                            break;
                        }
                        if (key == SDLK_ESCAPE) break;
                    }
                    const bool shiftOnly = (shortcutMods & SDL_KMOD_SHIFT) && !(shortcutMods & ~SDL_KMOD_SHIFT);
                    if (!transformMode && !(shortcutMods & ~SDL_KMOD_SHIFT)) {
                        const auto symbol = SDL_GetKeyFromScancode(event.key.scancode, event.key.mod, false);
                        if (symbol == SDLK_LESS || symbol == SDLK_GREATER) {
                            if (!event.key.repeat) {
                                cycleCamera(symbol==SDLK_GREATER);
                            }
                            break;
                        }
                        if (key == SDLK_V && !shortcutMods && !event.key.repeat) {
                            toggleInspectionCamera();
                            redraw = true;
                            if (renderView || interactive) break;
                        }
                    }
                    if (!transformMode && key == SDLK_T && (event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI))) {
                        if (!event.key.repeat) {
                            toggleControls();
                            updateInputGeometry();
                        }
                        break;
                    }
                    if (interactive && run && !event.key.repeat && !shortcutMods && key == SDLK_F7) {
                        restartInteractive();
                        break;
                    }
                    if (!hidePhysics && interactive && run && !event.key.repeat && !shortcutMods && key == SDLK_F8) {
                        stepRun();
                        break;
                    }
                    if (interactive && !event.key.repeat && key == SDLK_P && !shortcutMods) {
                        pauseRun();
                        break;
                    }
                    if (interactive && !(interactivePause && transformMode)) {
                        const bool confirmRecording=!shortcutMods && (key==SDLK_RETURN || key==SDLK_KP_ENTER) &&
                            run && run->recordingCount;
                        if (!confirmRecording && !interactivePause && !shortcutMods && run && run->ruleKey(key, true, frame, event.key.repeat)) {
                            redraw = true;
                            break;
                        }
                        if (!hidePhysics && interactivePause && !event.key.repeat && !shortcutMods &&
                            (key == SDLK_M || key == SDLK_R || key == SDLK_S)) {
                            if (selected >= 0 && run->canRepose(static_cast<size_t>(selected))) {
                                transformMode = static_cast<char>(key);
                                rotationNode = scene.objects[selected].name;
                                rotationAngle.clear();
                                transformPrompt();
                            } else status = "Select a dynamic box first";
                            redraw = true;
                            break;
                        }
                        if (!event.key.repeat && key == SDLK_ESCAPE) {
                            exitInteractive();
                        } else if (key == SDLK_PAGEUP || key == SDLK_PAGEDOWN) {
                            pageZoom(key, event.key.mod, event.key.repeat);
                        } else if (!event.key.repeat && key == SDLK_SPACE && !interactivePause && (!run || !run->skinOverride())) {
                            togglePlayback();
                        } else if (!event.key.repeat && confirmRecording) keepRecording();
                        else if (!event.key.repeat && key == SDLK_RETURN && !shortcutMods &&
                                 !interactivePause && run && selected >= 0) {
                            keyboardPress = true;
                            pressRunNode(size_t(selected));
                        }
                        break;
                    }
                    if (!transformMode && !renderView && (findNode || repeatFind)) {
                        if (!event.key.repeat) {
                            if (repeatFind) continueNodeSearch(findDirection);
                            else openNavigator();
                        }
                        break;
                    }
                    if (!transformMode && key == SDLK_F12) {
                        if (!event.key.repeat && !shortcutMods) {
                            toggleRenderView();
                        } else if (!event.key.repeat && (shortcutMods & SDL_KMOD_SHIFT) &&
                                   !(shortcutMods & ~SDL_KMOD_SHIFT)) requestVideoExport();
                        break;
                    }
                    if (renderView) {
                        if (event.key.repeat && (key == SDLK_SPACE || key == SDLK_ESCAPE)) break;
                        switch (key) {
                        case SDLK_ESCAPE: toggleRenderView(); break;
                        case SDLK_SPACE: togglePlayback(); break;
                        case SDLK_LEFT: seek(frame - 1); break;
                        case SDLK_RIGHT: seek(frame + 1); break;
                        case SDLK_HOME: seek(0); break;
                        case SDLK_END: seek(last); break;
                        }
                        break;
                    }
                    if (!transformMode && !meshEdit && !editingPoints() &&
                        ((shiftOnly && (key == SDLK_D || key == SDLK_R)) ||
                         (key == SDLK_P && (shortcutMods & SDL_KMOD_ALT) && !(shortcutMods & ~SDL_KMOD_ALT)))) {
                        if (event.key.repeat) break;
                        try {
                            if (key == SDLK_D) duplicate(std::nullopt);
                            else if (key == SDLK_R) repeatDuplicate();
                            else if (!singleObject() || editStrip >= 0 || scene.previewClip || previewSkin)
                                throw std::runtime_error("Select one child on the movie timeline");
                            else clearParent(selected);
                        } catch (const std::exception& e) { report(e.what()); }
                        redraw = true;
                        break;
                    }
                    if (!transformMode && key == SDLK_F2) {
                        if (event.key.repeat) break;
                        objectKeys = visualKeys = false;
                        viewKeys.clear();
                        if (selected < 0) {
                            status = "Select a node to rename";
                        } else {
                            startInlineEdit(EditTarget::name, scene.objects[selected].name);
                        }
                        redraw = true;
                        break;
                    }
                    if (!hidePhysics && !transformMode && !renderView && key==SDLK_F6 && !shortcutMods && !event.key.repeat) {
                        try { openRecordHud(); } catch(const std::exception& error) { report(error.what()); }
                        redraw=true; break;
                    }
                    if (!transformMode && key == SDLK_F5 && (!shortcutMods || (shiftOnly && !hidePhysics))) {
                        if (!event.key.repeat) {
                            try { enterInteractive(shiftOnly); }
                            catch (const std::exception& error) { report(error.what()); }
                        }
                        break;
                    }
                    if (!transformMode && newSceneShortcut(event.key)) {
                        if (!event.key.repeat) switchDocument({{}, false, true});
                        break;
                    }
                    if (!transformMode && !(shortcutMods & SDL_KMOD_ALT) && key == SDLK_O &&
                        (event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI))) {
                        if (!event.key.repeat) {
                            objectKeys = visualKeys = false;
                            viewKeys.clear();
                            if (shortcutMods & SDL_KMOD_SHIFT) openNavigator(true);
                            else chooseFile(window, OpenFile::sceneOrFbx);
                        }
                        break;
                    }
                    if (key==SDLK_APPLICATION && !shortcutMods && !transformMode && !event.key.repeat) {
                        timelineVisible = true;
                        togglePanel(Button::project);
                        redraw = true;
                        break;
                    }
                    if (objectKeys) {
                        if (event.key.repeat) break;
                        objectKeys = false;
                        status.clear();
                        redraw = true;
                        if (key == SDLK_ESCAPE) break;
                        if (key == SDLK_X && !shortcutMods) {
                            try { openNodeTransform(); }
                            catch (const std::exception& e) { report(e.what()); }
                            break;
                        }
                        if (key == SDLK_D && !shortcutMods) { openDimensions(); break; }
                        if (key == SDLK_U && !shortcutMods) { openMaterialMenu(); break; }
                        if (key == SDLK_I && !shortcutMods) { inspectAnimation(); break; }
                        if (key == SDLK_C && !shortcutMods) {
                            showClips();
                            break;
                        }
                        if ((key == SDLK_R || key == SDLK_L) && !shortcutMods) {
                            if (hidePhysics) break;
                            try{if(key==SDLK_R)ragdollMenu();else releaseMenu();}catch(const std::exception& e){report(e.what());}break;
                        }
                        if (key == SDLK_B && !shortcutMods) {
                            if (hidePhysics) break;
                            try {
                                openPhysics();
                            } catch (const std::exception &e) {
                                report(e.what());
                            }
                            break;
                        }
                        if (key == SDLK_E && !shortcutMods) {
                            openMaterialProperties();
                            break;
                        }
                        if (key == SDLK_T && !shortcutMods) { openTextureSlots(); break; }
                        if (key == SDLK_M && !shortcutMods) { openMaterialHud(); break; }
                        if (key == SDLK_A && !shortcutMods) {
                            if (selected >= 0 && !groupSelected && !scene.objects[selected].batches.empty())
                                chooseFile(window, OpenFile::materialShader);
                            else status = "Select a mesh to assign a shader";
                            break;
                        }
                        if (key == SDLK_P && !shortcutMods) {
                            assign({});
                            break;
                        }
                        if (key == SDLK_S && !shortcutMods) {
                            toggleSmoothShading();
                            break;
                        }
                    }
                    if (meshEdit && selected >= 0 && !transformMode && !shortcutMods) {
                        if (key == SDLK_LEFTBRACKET || key == SDLK_RIGHTBRACKET) {
                            stepVertex(key == SDLK_RIGHTBRACKET);
                            break;
                        }
                        if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                            if (!event.key.repeat && vertexOverlay.cursor) toggleVertex(*vertexOverlay.cursor);
                            break;
                        }
                    }
                    if (meshEdit && selected>=0 && key==SDLK_U && !shortcutMods && !transformMode) {
                        openUvCorners(); break;
                    }
                    if (editingPoints() && !transformMode && !shortcutMods &&
                        (key == SDLK_LEFTBRACKET || key == SDLK_RIGHTBRACKET)) {
                        chooseSplinePoint(pointRoot(), key == SDLK_LEFTBRACKET ? -1 : 1);
                        break;
                    }
                    if (key == SDLK_TAB && !event.key.repeat) {
                        toggleVertexMode();
                        break;
                    }
                    if ((event.key.mod & SDL_KMOD_CTRL) && (key == SDLK_Z || key == SDLK_Y)) {
                        if (!event.key.repeat) {
                            viewKeys.clear();
                            visualKeys = false;
                            stepHistory(key == SDLK_Y || (event.key.mod & SDL_KMOD_SHIFT));
                        }
                        break;
                    }
                    if (transformMode) {
                        if (key == SDLK_ESCAPE) {
                            endTransform(false);
                        } else if (confirmBarTransform && transformDragging && key == SDLK_RETURN) {
                            endTransform(true);
                        } else if (!transformDragging) {
                            if (key == SDLK_X || key == SDLK_Y || key == SDLK_Z) {
                                rotationAxis = static_cast<char>(key);
                                transformPrompt();
                            } else if (usesAxisSteps() &&
                                       (key == SDLK_UP || key == SDLK_DOWN || key == SDLK_LEFT || key == SDLK_RIGHT)) {
                                const bool rotating = transformMode == 'r';
                                auto& step = transformSteps[rotating ? 1 : 0];
                                try {
                                    if (key == SDLK_UP || key == SDLK_DOWN) {
                                        const auto next = std::ldexp(step, key == SDLK_UP ? 1 : -1);
                                        if (std::isfinite(next) && next > 0) step = next;
                                    } else {
                                        const bool positive = rotating ? key == SDLK_LEFT : key == SDLK_RIGHT;
                                        applyKeyboardTransform(positive ? step : -step);
                                    }
                                    transformPrompt();
                                } catch (const std::exception& error) {
                                    report(error.what());
                                }
                            } else if (key == SDLK_UP || key == SDLK_DOWN) {
                                const int type = transformMode == 'm' ? 0 : transformMode == 'r' ? 1 : 2;
                                float amount = type == 2 ? 1.0f : 0.0f;
                                if (!rotationAngle.empty()) {
                                    std::istringstream input(rotationAngle);
                                    input.imbue(std::locale::classic());
                                    if (!(input >> std::noskipws >> amount) || !input.eof()) break;
                                }
                                const float value = amount + (key == SDLK_UP ? transformSteps[type] : -transformSteps[type]);
                                if (std::isfinite(value) && (type != 2 || value > 0)) rotationAngle = bitgui::formatHudNumber(value);
                                transformPrompt();
                            } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
                                confirmTransform(false);
                            } else {
                                char digit = keyDigit(key);
                                if (digit && rotationAngle.size() < 24) rotationAngle += digit;
                                else if ((key == SDLK_MINUS || key == SDLK_KP_MINUS) && !event.key.repeat) {
                                    if (!rotationAngle.empty() && rotationAngle.front() == '-')
                                        rotationAngle.erase(0, 1);
                                    else rotationAngle.insert(0, 1, '-');
                                } else if (key == SDLK_PERIOD || key == SDLK_KP_PERIOD || key == SDLK_KP_DECIMAL) {
                                    if (rotationAngle.find('.') == std::string::npos) rotationAngle += '.';
                                } else if (key == SDLK_BACKSPACE && !rotationAngle.empty()) {
                                    rotationAngle.pop_back();
                                }
                                transformPrompt();
                            }
                            redraw = true;
                        }
                        break;
                    }
                    if (!viewKeys.empty() && event.key.repeat) break;
                    if (key == SDLK_V && !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
                        if (!event.key.repeat) viewKeys = "v";
                        break;
                    }
                    if (!viewKeys.empty()) {
                        if (key >= SDLK_A && key <= SDLK_Z)
                            viewKeys += static_cast<char>(key);
                        else
                            viewKeys.clear();
                        if (viewKeys == "vf" || viewKeys == "vb" || viewKeys == "vt" ||
                            viewKeys == "vl" || viewKeys == "vr") break;

                        const bool cancel = key == SDLK_ESCAPE;
                        if (viewKeys == "vre") {
                            viewKeys.clear();
                            resetViewport();
                            break;
                        }
                        auto direction = std::find_if(std::begin(directions),std::end(directions),
                            [&](const ViewDirection& d){ return viewKeys == d.keys; });
                        viewKeys.clear();
                        if (cancel) break;
                        if (direction != std::end(directions)) {
                            alignView(direction->orientation);
                            break;
                        }
                    }
                    switch (key) {
                    case SDLK_ESCAPE:
                        if (!event.key.repeat) selectNode(-1, false, false);
                        break;
                    case SDLK_I:
                        if (!event.key.repeat && overlayFonts.hasFont() &&
                            !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI | SDL_KMOD_SHIFT))) {
                            openSteps();
                        }
                        break;
                    case SDLK_SPACE:
                        if (!event.key.repeat) togglePlayback();
                        break;
                    case SDLK_LEFT: seek(frame - 1); break;
                    case SDLK_RIGHT: seek(frame + 1); break;
                    case SDLK_PAGEUP:
                    case SDLK_PAGEDOWN:
                        pageZoom(key, event.key.mod, event.key.repeat);
                        break;
                    case SDLK_HOME:
                        if (!event.key.repeat) {
                            if (event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) {
                                seek(0);
                            } else if (!(event.key.mod & SDL_KMOD_ALT)) {
                                zoomExtents(view, bar);
                            }
                        }
                        break;
                    case SDLK_END: seek(last); break;
                    case SDLK_C:
                        if (!event.key.repeat && !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
                            if (editStrip >= 0) status = "Return to the movie timeline to edit camera cuts";
                            else if (event.key.mod & SDL_KMOD_SHIFT) setCameraCut(frame, {});
                            else cutToCurrentView();
                            redraw = true;
                        }
                        break;
                    case SDLK_B:
                        if (!event.key.repeat && !shortcutMods) {
                            try { openBake(); }
                            catch (const std::exception& error) { report(error.what()); }
                            redraw = true;
                        }
                        break;
                    case SDLK_K:
                        if (!event.key.repeat && !shortcutMods && scene.previewClip && !scene.previewClip->node.empty()) {
                            setKey();
                            redraw = true;
                        }
                        break;
                    case SDLK_E:
                        if (!event.key.repeat && !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)))
                            redraw |= changeSelectedKeys(false);
                        break;
                    case SDLK_X:
                        if (!event.key.repeat && !shortcutMods) {
                            try { deleteSelected(); }
                            catch (const std::exception& error) { report(error.what()); }
                        }
                        break;
                    case SDLK_DELETE:
                        if (event.key.repeat) break;
                        if (editStrip<0 && stripSelection>=0 &&
                            (strips[stripSelection].source==StripSource::placed || strips[stripSelection].source==StripSource::skin))
                            removeSelectedPlacement();
                        else if (scene.previewClip && !scene.previewClip->node.empty()) {
                            try { removeClipPoseKey(localPoseKeyIndex()); }
                            catch (const std::exception& error) { report(error.what()); }
                        } else redraw |= changeSelectedKeys(true);
                        break;
                    case SDLK_O:
                        if (!event.key.repeat && !(event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
                            objectKeys = true;
                            status = selected >= 0 && secondarySelection.empty() && scene.objects[selected].isCamera()
                                ? "Object | X transform, C camera clips, I inspect animation" :
                                  canSizePrimitive() ? "Object | X transform, D dimensions, U material, C clips, I inspect animation" :
                                  hidePhysics ? "Object | X transform, I inspect animation, C clips, U material, M assign, T textures, A shader, S smoothing, P restore Phong"
                                              : "Object | X transform, I inspect animation, C clips, U material, B physics, L release, M assign, T textures, A shader";
                            redraw = true;
                        }
                        break;
                    case SDLK_A:
                        if (!event.key.repeat) {
                            if (meshEdit && selected >= 0) {
                                if (shiftOnly) clearVertices();
                                else if (!shortcutMods) selectAllVertices();
                            } else if (!transformMode && (shortcutMods & SDL_KMOD_CTRL) && !(shortcutMods & ~SDL_KMOD_CTRL)) {
                                try { openApplyTransform(); }
                                catch (const std::exception& e) { report(e.what()); }
                                redraw = true;
                            } else if ((!shortcutMods || shiftOnly) && overlayFonts.hasFont()) {
                                openAddMenu(shiftOnly);
                            }
                        }
                        break;
                    case SDLK_S:
                        if (event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) {
                            const bool ctrl = (shortcutMods & SDL_KMOD_CTRL) != 0;
                            const bool gui = (shortcutMods & SDL_KMOD_GUI) != 0;
                            if (event.key.repeat || ctrl == gui || (shortcutMods & SDL_KMOD_ALT)) break;
                            requestSave(shortcutMods & SDL_KMOD_SHIFT);
                            break;
                        }
                        [[fallthrough]];
                    case SDLK_M:
                    case SDLK_R:
                        if (event.key.repeat || shortcutMods) break;
                        beginEditorTransform(key);
                        break;
                    case SDLK_F:
                        if (!event.key.repeat) focusSelection();
                        break;
                    }
                    break;
                }
                case SDL_EVENT_MOUSE_BUTTON_DOWN: {
                    if (navigator && !files && event.button.button == SDL_BUTTON_LEFT) {
                        const int x = pixelX(event.button.x), y = pixelY(event.button.y);
                        if (navigator->overPrompt(x,y)) SDL_StartTextInput(window);
                        else if (navigator->pick(x,y) && event.button.clicks >= 2) chooseNode(false);
                        redraw = true;
                        break;
                    }
                    if (files && navigator) {
                        const int x = pixelX(event.button.x), y = pixelY(event.button.y);
                        if (event.button.button == SDL_BUTTON_LEFT && navigator->overPrompt(x, y)) {
                            fileSearch = SDL_StartTextInput(window);
                            redraw = true;
                        } else if (navigator->pick(x, y)) {
                            if (event.button.button == SDL_BUTTON_RIGHT) chooseWorkspaceItem(true);
                            else if (event.button.button == SDL_BUTTON_LEFT && event.button.clicks >= 2)
                                chooseWorkspaceItem(false);
                            redraw = true;
                        }
                        break;
                    }
                    if (inlineEdit && (inlineEdit->target == EditTarget::clipName || inlineEdit->pad)) {
                        if (event.button.button == SDL_BUTTON_LEFT) {
                            const int x = pixelX(event.button.x), y = pixelY(event.button.y);
                            if (inlineEdit->pad) numericPadAction(inlineEdit->pad->press(x,y,inlineEdit->padBounds));
                            else {
                                const auto action = inlineEdit->namePad.press(x,y,inlineEdit->text,inlineEdit->caret);
                                if (action == bitgui::TextPad::Action::accept) confirmClipName();
                                else if (action == bitgui::TextPad::Action::cancel) stopInlineEdit();
                                redraw = true;
                            }
                        }
                        break;
                    }
                    if (inlineEdit && inlineEdit->target==EditTarget::uv) {
                        auto tile=uvTile(width,height);
                        const int x=pixelX(event.button.x)-tile.x, y=pixelY(event.button.y)-tile.y;
                        if (event.button.button==SDL_BUTTON_LEFT && x>=0 && y>=0 && x<tile.width && y<tile.height) {
                            setUv(selected,uvCorner,(float(x)/tile.width-.05f)/.9f,(float(y)/tile.height-.05f)/.9f);
                            stopInlineEdit();
                            break;
                        }
                    }
                    if (inlineEdit && inlineEdit->fields && event.button.button == SDL_BUTTON_LEFT) {
                        const int x=pixelX(event.button.x), y=pixelY(event.button.y);
                        if (inlineEdit->picker) {
                            pickerAction(inlineEdit->picker->press(x,y,overlayFonts.active->font(),width,height));
                        } else componentAction(inlineEdit->fields->press(x,y));
                        redraw=true; break;
                    }
                    if (recordHud && transformMenu && overlayFonts.hasFont() && event.button.button==SDL_BUTTON_LEFT) {
                        if (transformMenu->pick(pixelX(event.button.x),pixelY(event.button.y),overlayFonts.active->font(),width,height))
                            try { toggleRecordRow(); } catch(const std::exception& error) { report(error.what()); }
                        redraw=true; break;
                    }
                    if (transformMenu && transformMenu->choosing() && !placingClip && !recordHud &&
                        overlayFonts.hasFont() && event.button.button == SDL_BUTTON_LEFT) {
                        if (transformMenu->pick(pixelX(event.button.x), pixelY(event.button.y), overlayFonts.active->font(), width, height))
                            confirmObjectChoice();
                        redraw = true;
                        break;
                    }
                    if (transformMenu && placingClip && overlayFonts.hasFont() &&
                        event.button.button==SDL_BUTTON_LEFT) {
                        int x=pixelX(event.button.x), y=pixelY(event.button.y);
                        if (transformMenu->pick(x,y,overlayFonts.active->font(),width,height)) {
                            const auto kind = clipChoices.at(transformMenu->choiceIndex()).kind;
                            if (kind == ClipKind::create || kind == ClipKind::createMaterial || event.button.clicks >= 2)
                                chooseClip(false,frame);
                            else { clipPress=std::make_pair(x,y); pressedClipRow=transformMenu->choiceIndex(); }
                        }
                        redraw=true; break;
                    }
                    if (navigator || transformMenu || inlineEdit || keyDrag || rangeDrag || timelinePanX) break;
                    clearKeyEditTarget();
                    if (width < 1 || height < 1) break;
                    if (interactive && !(interactivePause && transformMode)) {
                        if (options.mouseCamera && beginViewportDrag(event.button.button)) break;
                        if (run && (event.button.button == SDL_BUTTON_LEFT ||
                                    (!hidePhysics && event.button.button == SDL_BUTTON_RIGHT && run->physicsEngine()))) {
                            const auto& targetView = view;
                            const int x = pixelX(event.button.x), y = pixelY(event.button.y);
                            if (x >= targetView.x && x < targetView.x + targetView.width &&
                                y >= targetView.y && y < targetView.y + targetView.height) {
                                if (event.button.button == SDL_BUTTON_RIGHT) {
                                    const float ndcX = 2 * (x - targetView.x + .5f) / targetView.width - 1;
                                    const float ndcY = 2 * (y - targetView.y + .5f) / targetView.height - 1;
                                    const float aspect = static_cast<float>(targetView.width) / targetView.height;
                                    const auto ray = previewRay(previewCamera(scene, frame, nav, aspect), ndcX, ndcY);
                                    const auto hit = ray ? run->raycast(ray->first, ray->second) : std::nullopt;
                                    status = hit ? "Ray: " + scene.objects[*hit].name : "Ray: miss";
                                } else {
                                    pressRunObject(x,y);
                                }
                                redraw = true;
                            }
                        }
                        break;
                    }
                    if (pixelY(event.button.y) < base || (renderView && pixelY(event.button.y) >= bar)) break;
                    finishViewGesture();
                    if (transformMode) {
                        if (event.button.button == SDL_BUTTON_LEFT &&
                            pixelY(event.button.y) >= bar) {
                            transformButton = true;
                            if (transformDragging) break; // Continue the pending touch transform.
                            dragX = dragY = 0;
                            dragStartX = pixelX(event.button.x) + .5f;
                            dragStartY = pixelY(event.button.y) + .5f;
                        }
                        break;
                    }
                    if (event.button.button == SDL_BUTTON_MIDDLE) {
                        if (pixelY(event.button.y) < bar) {
                            scrubbing = false;
                            timelinePanX = pixelX(event.button.x);
                        } else beginViewportDrag(event.button.button);
                        break;
                    }
                    if (event.button.button != SDL_BUTTON_LEFT) break;
                    const int x = pixelX(event.button.x), y = pixelY(event.button.y);
                    const bool extend = (heldModifiers & SDL_KMOD_SHIFT) != 0;
                    if (overMovableRow(y)) {
                        if (overTimelinePlayhead(x, y)) {
                            scrubbing = true;
                            scrub(x);
                            break;
                        }
                        const int row=trackScroll+keyTrackRowAt(bar,y);
                        stripSelection=row;
                        if(event.button.clicks>=2) openStrip(row);
                        else stripMouseFrame=TimelineScale(width,last,timelineView).frameAt(x);
                        status=strips[row].name+" | drag to move, Enter to open";
                        redraw=true; break;
                    }
                    if (y>=base+timelineHeight && y<bar && editStrip>=0 && strips[editStrip].source==StripSource::placed) {
                        const auto& p=stripPlacement(strips[editStrip]);
                        const TimelineScale scale(width,last,timelineView);
                        if (auto clip = activeMaterialClip()) {
                            propertyRow=trackScroll+keyTrackRowAt(bar,y);
                            if (event.button.clicks < 2 && !extend && overTimelinePlayhead(x,y)) {
                                scrubbing=true; scrub(x); break;
                            }
                            const auto property=activeProperty();
                            const bool keyLane = std::abs(y-keyTrackCenter(bar,propertyRow-trackScroll))<=7;
                            int at=scale.frameAt(x), distance=8;
                            for (const auto& [key,values]:clip->keys) {
                                const int pixels=std::abs(x-scale.x(key));
                                if (keyLane && scale.visible(key) && values.count(property) && pixels<distance) { distance=pixels; at=key; }
                            }
                            seek(at);
                            try {
                                if (event.button.clicks>=2) editClipProperty(true);
                                else if (distance<8) { clipKeyDrag=at; materialDragX=x; }
                                else { scrubbing=true; scrubOffset=0; }
                            } catch (const std::exception& error) { report(error.what()); }
                            redraw=true; break;
                        }
                        if(!p.node.empty()) {
                            const auto& keys=scene.clips.at(p.clip).keys;
                            for(size_t k=0;k<keys.size();++k) {
                                int at=p.start+static_cast<int>(std::lround(keys[k].frame*scene.fps/1000));
                                if(std::abs(x-scale.x(at))<=6) {clipKeyDrag=static_cast<int>(k);seek(at);break;}
                            }
                        }
                        if (!clipKeyDrag) seek(scale.frameAt(x));
                        scrubOffset=0; scrubbing=!clipKeyDrag; break;
                    }
                    if (previewSkin && y >= base+timelineHeight && y < bar) { scrub(x); scrubbing=true; break; }
                    if (y >= base+timelineHeight && y < bar) {
                        const int row = keyTrackRowAt(bar, y);
                        const auto index = static_cast<size_t>(trackScroll + row);
                        const TimelineScale scale(width, last, timelineView);
                        const int center = keyTrackCenter(bar, row);
                        const bool onKeyLane = std::abs(y - center) <= 7;
                        const bool onPlayhead = hitsPlayhead(scale, x);
                        if (onPlayhead && !onKeyLane) {
                            scrubbing = true;
                            scrub(x);
                            break;
                        }
                        if (index >= tracks.size()) {
                            const auto& name = materialRows[index - tracks.size()];
                            int pickedFrame = -1, distance = 8;
                            if (onKeyLane && x >= scale.left - 5) {
                                for (const auto& entry : scene.materials.at(name).keys) {
                                    if (!scale.visible(entry.first)) continue;
                                    const int pixels = std::abs(scale.x(entry.first) - x);
                                    if (pixels < distance) {
                                        pickedFrame = entry.first;
                                        distance = pixels;
                                    }
                                }
                                if (!onPlayhead || pickedFrame >= 0)
                                    seek(pickedFrame >= 0 ? pickedFrame : scale.frameAt(x));
                            }
                            if (onPlayhead && pickedFrame < 0) {
                                scrubbing = true;
                                scrub(x);
                                break;
                            }
                            status = "Material: " + name;
                            if (pickedFrame >= 0) {
                                if (event.button.clicks >= 2) {
                                    editFrameNumber(EditTarget::materialKey, pickedFrame, row, name);
                                } else {
                                    selectMaterialKey(name, pickedFrame, row);
                                    keyDrag = KeyDrag{-1, pickedFrame, x, TimelineKeyKind::material, name};
                                    status += " | E edit value, Enter retime";
                                }
                            }
                            redraw = true;
                            break;
                        }
                        const int node = tracks[index];
                        int pickedFrame = -1, distance = 8;
                        if (onKeyLane) {
                            for (const auto& key : scene.objects[node].animation) {
                                if (!scale.visible(key.frame)) continue;
                                const int pixels = std::abs(x - scale.x(key.frame));
                                if (pixels >= distance) continue;
                                pickedFrame = key.frame;
                                distance = pixels;
                            }
                        }
                        if (onPlayhead && pickedFrame < 0) {
                            scrubbing = true;
                            scrub(x);
                            break;
                        }
                        activateTrack(node);
                        leaveMeshEdit();
                        poseMode = true;
                        seek(frame);
                        if (pickedFrame >= 0) {
                            const auto picked = std::make_pair(node, pickedFrame);
                            if (extend && selectedKeys.erase(picked)) break;
                            if (!extend && !selectedKeys.count(picked)) selectedKeys.clear();
                            selectedKeys.insert(picked);
                            seek(pickedFrame);
                            if (event.button.clicks >= 2 && !extend) {
                                editFrameNumber(EditTarget::poseKey, pickedFrame, row);
                                break;
                            }
                            editSelectedKey = [&, pickedFrame, row] {
                                editFrameNumber(EditTarget::poseKey, pickedFrame, row);
                            };
                            keyDrag = KeyDrag{node, pickedFrame, x};
                        } else {
                            if (!extend) selectedKeys.clear();
                            if (onKeyLane && x >= scale.left) {
                                scrubbing = true;
                                scrub(x);
                            }
                        }
                        status = "Pose track | Drag keys to retime, E interpolation";
                    } else if (y < bar) {
                        const TimelineScale scale(width, last, timelineView);
                        const int ruler = std::min(bar-base, timelineHeight);
                        const int controlBase = base + frameRulerOffset(ruler);
                        if (!scene.previewClip && !previewSkin && ruler >= 28 && y >= controlBase + 4 && y <= controlBase + 14) {
                            const auto& range = scene.renderRange;
                            const int startDistance = scale.visible(range.first) ?
                                std::abs(x - renderMarkerX(scale, range, false)) : 100;
                            const int endDistance = scale.visible(range.last) ?
                                std::abs(x - renderMarkerX(scale, range, true)) : 100;
                            if (std::min(startDistance, endDistance) <= 6) {
                                playing = false;
                                scrubbing = false;
                                rangeDrag = RangeDrag{endDistance < startDistance, x, range};
                                redraw = true;
                                break;
                            }
                        }
                        if (!scene.previewClip && !previewSkin && ruler >= 28 && y >= base + ruler - 13) {
                            const auto cut = std::find_if(scene.cameraCuts.begin(), scene.cameraCuts.end(),
                                [&](const auto& entry) {
                                    return scale.visible(entry.first) && std::abs(scale.x(entry.first) - x) <= 5;
                                });
                            if (cut != scene.cameraCuts.end()) {
                                seek(cut->first);
                                if (event.button.clicks >= 2) editFrameNumber(EditTarget::cameraCut, cut->first);
                                else {
                                    selectCameraCut(cut->first);
                                    keyDrag = KeyDrag{-1, cut->first, x, TimelineKeyKind::cameraCut};
                                }
                                break;
                            }
                        }
                        if (x < scale.left && !hitsPlayhead(scale, x)) {
                            if (y >= controlBase) togglePlayback();
                        }
                        else { scrubbing = true; scrub(x); }
                    } else if (x >= view.x && x < view.x + view.width &&
                               y >= view.y && y < view.y + view.height) {
                        if (beginViewportDrag(event.button.button)) break;
                        if (barInput.selecting()) pickViewport(x, y);
                    }
                    break;
                }
                case SDL_EVENT_WINDOW_FOCUS_GAINED:
                    heldModifiers = SDL_GetModState();
                    break;
                case SDL_EVENT_WINDOW_FOCUS_LOST:
                    if (inlineEdit && inlineEdit->picker) inlineEdit->picker->release();
                    pressedClipRow.reset(); clipPress.reset(); clipDrop.reset(); stripMouseFrame.reset(); clipKeyDrag.reset(); stripPreviewDelta=0;
                    heldModifiers = SDL_KMOD_NONE;
                    clearKeyEditTarget();
                    timelinePanX.reset();
                    if (rangeDrag) { rangeDrag.reset(); status.clear(); redraw = true; }
                    if (keyDrag) { keyDrag.reset(); redraw = true; }
                    if (run) {
                        run->release(frame);
                        run->clearRuleInput(frame);
                    }
                    finishViewGesture();
                    if (transformMode) endTransform(false);
                    viewKeys.clear();
                    if (visualKeys || objectKeys) { status.clear(); redraw = true; }
                    visualKeys = objectKeys = false;
                    scrubbing = panning = orbiting = false;
                    break;
                case SDL_EVENT_MOUSE_BUTTON_UP:
                    if (inlineEdit && inlineEdit->picker && event.button.button==SDL_BUTTON_LEFT) {
                        inlineEdit->picker->drag(pixelX(event.button.x),width);
                        inlineEdit->picker->release(); redraw=true; break;
                    }
                    if (event.button.button==SDL_BUTTON_LEFT && clipPress) {
                        if (clipDrop && pixelY(event.button.y)>=base && pixelY(event.button.y)<bar &&
                            pixelX(event.button.x)>=0 && pixelX(event.button.x)<width && transformMenu)
                            chooseClip(true,TimelineScale(width,last,timelineView).frameAt(pixelX(event.button.x)));
                        pressedClipRow.reset(); clipDrop.reset(); clipPress.reset(); redraw=true; break;
                    }
                    if(event.button.button==SDL_BUTTON_LEFT && stripMouseFrame) {
                        moveStrip(stripSelection, stripDragDelta(pixelX(event.button.x)));
                        stripMouseFrame.reset(); stripPreviewDelta=0; redraw=true; break;
                    }
                    if(event.button.button==SDL_BUTTON_LEFT && clipKeyDrag) {
                        const auto i=*clipKeyDrag; clipKeyDrag.reset();
                        const int at = TimelineScale(width,last,timelineView).frameAt(pixelX(event.button.x));
                        if (activeMaterialClip()) {
                            try { if (std::abs(materialDragX-pixelX(event.button.x))>2) retimeProperty(i,at); }
                            catch (const std::exception& error) { report(error.what()); }
                        } else retimeClipKey(i,at);
                        redraw=true;break;
                    }
                    if (timelinePanX && event.button.button == SDL_BUTTON_MIDDLE) {
                        timelinePanX.reset();
                        break;
                    }
                    if (rangeDrag && event.button.button == SDL_BUTTON_LEFT) {
                        if (!rangeDrag->moved) updateRangeDrag(pixelX(event.button.x));
                        const auto drag = *rangeDrag;
                        rangeDrag.reset();
                        if (drag.moved) setRenderRange(drag.preview);
                        else editFrameNumber(drag.end ? EditTarget::rangeEnd : EditTarget::rangeStart,
                                             drag.end ? drag.preview.last : drag.preview.first);
                        break;
                    }
                    if (keyDrag && event.button.button == SDL_BUTTON_LEFT) {
                        finishKeyDrag();
                        break;
                    }
                    if (interactive && !(interactivePause && transformButton)) {
                        if (event.button.button == SDL_BUTTON_MIDDLE) panning = orbiting = false;
                        if (event.button.button == SDL_BUTTON_LEFT) {
                            if (run) {
                                run->release(frame);
                                redraw = true;
                            }
                            orbiting = false;
                        }
                        break;
                    }
                    if ((panning || orbiting) && (event.button.button == SDL_BUTTON_LEFT ||
                                                  event.button.button == SDL_BUTTON_MIDDLE))
                        finishViewGesture();
                    if (event.button.button == SDL_BUTTON_LEFT && transformButton) {
                        transformButton = false;
                        if (gizmoDrag || (transformDragging && !confirmBarTransform)) endTransform(true);
                        break;
                    }
                    if (event.button.button == SDL_BUTTON_LEFT) {
                        if (scrubbing) seek(TimelineScale(width,last,timelineView).frameAt(pixelX(event.button.x)+scrubOffset));
                        scrubbing = orbiting = false;
                    }
                    if (event.button.button == SDL_BUTTON_MIDDLE) panning = orbiting = false;
                    break;
                case SDL_EVENT_MOUSE_MOTION:
                    if (inlineEdit && inlineEdit->picker) {
                        if (event.motion.state & SDL_BUTTON_LMASK) {
                            inlineEdit->picker->drag(pixelX(event.motion.x),width);
                            redraw=true;
                        }
                        break;
                    }
                    if (clipPress && transformMenu && placingClip) {
                        const int x=pixelX(event.motion.x), y=pixelY(event.motion.y);
                        if (currentClipChoice().kind!=ClipKind::create && currentClipChoice().kind!=ClipKind::createMaterial && (clipDrop || std::abs(x-clipPress->first)+std::abs(y-clipPress->second)>5))
                            clipDrop=TimelineScale(width,last,timelineView).frameAt(x);
                        redraw=true; break;
                    }
                    if(stripMouseFrame) {
                        stripPreviewDelta=stripDragDelta(pixelX(event.motion.x));
                        redraw=true; break;
                    }
                    if (width < 1 || height < 1) break;
                    if (navigator || transformMenu) break;
                    if (timelinePanX) {
                        const int x = pixelX(event.motion.x);
                        const int delta = x - std::exchange(*timelinePanX, x);
                        const TimelineScale scale(width, last, timelineView);
                        timelineView.pan(-static_cast<double>(delta) / std::max(1, scale.right - scale.left), last);
                        redraw = true;
                        break;
                    }
                    if (rangeDrag) { updateRangeDrag(pixelX(event.motion.x)); break; }
                    if (keyDrag) { updateKeyDrag(pixelX(event.motion.x)); break; }
                    if (transformButton) {
                        dragX += event.motion.xrel;
                        dragY -= event.motion.yrel;
                        if (!transformDragging && std::hypot(dragX, dragY) < 3) break;
                        const auto node = transformTarget();
                        if (node == scene.objects.end()) { endTransform(false); break; }
                        if (!transformDragging) {
                            if (poseMode && !meshEdit) {
                                poseBeforeDrag = scene.previewKey;
                                dragOriginalKey = poseAtPlayhead();
                            }
                            if (!selectionTransform) dragOriginal = node->poses;
                            if (meshEdit) dragOriginalMesh = *node;
                            if (transformMode == 'm' || (transformMode == 'r' && !rotationAxis)) {
                                const auto world = scene.worldPoses(frame, interactivePause ? &run->localOffsets : nullptr);
                                const auto camera = previewCamera(scene, frame, nav, static_cast<float>(view.width) / view.height);
                                dragParentView = selectionTransform || node->parent < 0 ? camera.view :
                                    compose(camera.view, world[node->parent]);
                                if (transformMode == 'm') {
                                    dragProjection = camera.projection;
                                    auto eye = compose(camera.view, selectionTransform ? selectionTransform->pivot :
                                                       world[node - scene.objects.begin()]);
                                    if (grid.snaps())
                                        snapDrag.begin(scene, static_cast<size_t>(node - scene.objects.begin()),
                                                       world, meshEdit ? &vertexOverlay.selection : nullptr,
                                                       dragOriginalKey.has_value(), camera,
                                                       view, dragStartX, dragStartY, rotationAxis, frame,
                                                       selectionTransform ? &*selectionTransform : nullptr);
                                    if (meshEdit) {
                                        dragParentView = eye;
                                        const auto center = meshSelectionCenter(*node, vertexOverlay.selection);
                                        for (int row = 0; row < 3; ++row)
                                            for (int col = 0; col < 3; ++col)
                                                eye[12 + row] += eye[col * 4 + row] * center[col];
                                    }
                                    const auto clip = compose(dragProjection, eye);
                                    dragClipW = clip[15];
                                    dragNdcX = 2.0f * width / (std::max(1, logicalWidth) * view.width);
                                    dragNdcY = 2.0f * height / (std::max(1, logicalHeight) * view.height);
                                    const auto& base = node->poses.empty() ? identityMatrix :
                                        node->poses[node->poses.size() == 1 ? 0 : frame];
                                    if (dragOriginalKey) dragParentView = compose(dragParentView, base);
                                    if (rotationAxis) {
                                        dragMoveAxis = projectMoveAxis(dragParentView, dragProjection,
                                                                       meshEdit || dragOriginalKey || selectionTransform ? identityMatrix : base, clip,
                                                                       rotationAxis, dragNdcX, dragNdcY);
                                    }
                                }
                            }
                            transformDragging = true;
                        }
                        if (dragOriginalMesh) node->batches = dragOriginalMesh->batches;
                        else if (!selectionTransform) node->poses = dragOriginal;
                        try {
                            const float delta = rotationAxis == 'y' ? dragY : dragX;
                            float amount = transformMode == 'r' ? delta * .5f :
                                transformMode == 's' ? std::exp(std::clamp(delta * .01f, -8.0f, 8.0f))
                                                     : rotationAxis ? dragMoveAxis.amount(dragX, dragY) : 0;
                            if (gizmoDrag && transformMode!='m') {
                                bitgui::GizmoPoint now{pixelX(event.motion.x)+.5f,pixelY(event.motion.y)+.5f};
                                if(transformMode=='r') {
                                    gizmoAngle+=gizmoDrag->rotationStep(gizmoPrevious,now);
                                    amount=gizmoAngle;
                                } else {
                                    const auto dir=gizmoDrag->direction;
                                    float travel=(now.x-dragStartX)*dir.x+(now.y-dragStartY)*dir.y;
                                    amount=std::max(.01f,1+travel/gizmoDrag->pixelsPerUnit);
                                }
                                gizmoPrevious=now;
                            }
                            const float neutral = transformMode == 's' ? 1.0f : 0.0f;
                            if (dragOriginalKey) {
                                auto key = *dragOriginalKey;
                                if (transformMode == 'm') {
                                    MeshPoint offset{};
                                    if (rotationAxis) offset[rotationAxis-'x'] = amount;
                                    else offset = viewPlaneMove(dragParentView,dragProjection,dragClipW,
                                                                dragX*dragNdcX,dragY*dragNdcY);
                                    if (grid.snaps()) offset = snapDrag.snap(offset,pixelX(event.motion.x)+.5f,pixelY(event.motion.y)+.5f);
                                    for (int i = 0; i < 3; ++i) key.translate[i] += offset[i];
                                    applyPose(key, 'm', 0, 0);
                                } else if (transformMode == 'r' && !rotationAxis) {
                                    key.rotate[0] -= dragY * .5f;
                                    applyPose(key, 'r', 'y', dragX * .5f);
                                } else {
                                    applyPose(key, transformMode, rotationAxis, amount);
                                }
                            } else if (transformMode == 'm') {
                                MeshPoint offset{};
                                if (rotationAxis) {
                                    const int col = 4 * (rotationAxis - 'x');
                                    const auto& base = meshEdit || selectionTransform || node->poses.empty() ? identityMatrix :
                                        node->poses[node->poses.size() == 1 ? 0 : frame];
                                    const float length = std::hypot(base[col], base[col + 1], base[col + 2]);
                                    if (!(length > 0)) throw std::runtime_error("Local move axis has zero length");
                                    for (int i = 0; i < 3; ++i) offset[i] = amount * base[col + i] / length;
                                } else if (dragX != 0 || dragY != 0) {
                                    offset = viewPlaneMove(dragParentView, dragProjection, dragClipW,
                                                           dragX * dragNdcX, dragY * dragNdcY);
                                }
                                if (grid.snaps())
                                    offset = snapDrag.snap(offset, pixelX(event.motion.x) + .5f,
                                                          pixelY(event.motion.y) + .5f);
                                if (selectionTransform) {
                                    auto move = identityMatrix;
                                    std::copy(offset.begin(),offset.end(),move.begin()+12);
                                    selectionTransform->apply(scene,move);
                                } else if (meshEdit) {
                                    meshDragChanged = applyMeshEdit(*node, offset);
                                } else if (offset != MeshPoint{}) {
                                    if (snapDrag.marker || !rotationAxis) {
                                        if (node->poses.empty()) node->poses.push_back(identityMatrix);
                                        for (auto& pose : node->poses)
                                            for (int i = 0; i < 3; ++i) {
                                                pose[12 + i] += offset[i];
                                                if (!std::isfinite(pose[12 + i]))
                                                    throw std::runtime_error("Move exceeds the scene's numeric range");
                                            }
                                    } else {
                                        transformNode(scene, rotationNode, transformMode, rotationAxis, amount);
                                    }
                                }
                            } else if (selectionTransform) {
                                const auto offset = transformMode == 'r' && !rotationAxis ?
                                    trackballOffset(dragParentView,dragX,dragY) :
                                    selectionOffset(transformMode,rotationAxis,amount);
                                selectionTransform->apply(scene,offset);
                            } else if (meshEdit) {
                                meshDragChanged = applyMeshEdit(*node, {}, rotationAxis, amount);
                            } else if (transformMode == 'r' && !rotationAxis) {
                                if (dragX != 0 || dragY != 0) {
                                    const auto offset = trackballOffset(dragParentView, dragX, dragY);
                                    if (node->poses.empty()) node->poses.push_back(identityMatrix);
                                    for (auto& pose : node->poses) rotateAroundPivot(pose, offset);
                                }
                            } else if (amount != neutral) {
                                transformNode(scene, rotationNode, transformMode, rotationAxis, amount);
                            }
                            status = snapDrag.marker ? std::string("Snapped to ") + snapDrag.kind + " | Release to apply" :
                                                      "Release to apply | Esc cancel";
                        } catch (const std::exception& error) {
                            snapDrag.marker.reset();
                            if (dragOriginalKey) {
                                scene.previewKey = poseBeforeDrag;
                            } else if (dragOriginalMesh) {
                                node->batches = dragOriginalMesh->batches;
                                meshDragChanged = false;
                            } else if (selectionTransform) selectionTransform->restore(scene.objects);
                            else node->poses = dragOriginal;
                            report(error.what());
                        }
                        redraw = true;
                        break;
                    }
                    if (scrubbing) seek(TimelineScale(width,last,timelineView).frameAt(pixelX(event.motion.x)+scrubOffset));
                    if (panning || orbiting)
                        dragView(orbiting, event.motion.xrel, event.motion.yrel,
                                 2 * event.motion.xrel * width / (std::max(1, logicalWidth) * view.width),
                                 2 * event.motion.yrel * height / (std::max(1, logicalHeight) * view.height));
                    break;
                case SDL_EVENT_MOUSE_WHEEL: {
                    if (files && navigator) {
                        float delta = event.wheel.y;
                        if (event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) delta = -delta;
                        if (delta) navigator->move(delta > 0 ? -1 : 1);
                        redraw = true;
                        break;
                    }
                    if (transformMenu && transformMenu->choosing() && !clipPress && event.wheel.y) {
                        const bool up=(event.wheel.y>0)!=(event.wheel.direction==SDL_MOUSEWHEEL_FLIPPED);
                        transformMenu->key(up?SDLK_UP:SDLK_DOWN,SDL_KMOD_NONE);
                        redraw=true; break;
                    }
                    if (projectNotes) {
                        projectNotes->wheel(event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED
                            ? -event.wheel.y : event.wheel.y);
                        redraw = true;
                        break;
                    }
                    if (navigator || transformMenu || inlineEdit || keyDrag || rangeDrag || timelinePanX) break;
                    if (width < 1 || height < 1) break;
                    const int x = pixelX(event.wheel.mouse_x), y = pixelY(event.wheel.mouse_y);
                    if (hasToolbar() && viewportBar(width,height).hit(x,y)) break;
                    const float scroll = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED
                        ? -event.wheel.y : event.wheel.y;
                    if (y >= base && y < bar && scroll != 0) {
                        const TimelineScale scale(width, last, timelineView);
                        if (y < base+timelineHeight || (heldModifiers & SDL_KMOD_CTRL))
                            timelineView.zoom(scale.positionAt(x), std::pow(1.3, scroll), last);
                        else {
                            trackScroll += scroll > 0 ? -1 : 1;
                            timelineBar(width,height);
                        }
                        redraw = true;
                        break;
                    }
                    if ((interactive && !options.mouseCamera) || renderView || y < bar || x < view.x || x >= view.x + view.width ||
                        y < view.y || y >= view.y + view.height) break;
                    const float cursorX = 2.0f * (x - view.x) / view.width - 1;
                    const float cursorY = 2.0f * (y - view.y) / view.height - 1;
                    if (!wheelDeadline && (viewBeforeGesture || cameraGestureRecorded)) finishViewGesture();
                    navigate([&](Navigation& viewNav) {
                        zoomView(viewNav, std::pow(zoomPerStep,scroll), cursorX, cursorY);
                        return true;
                    }, true);
                    wheelDeadline = Clock::now() + std::chrono::milliseconds(250);
                    break;
                }
                }
                if (running) updateInputGeometry();
            } while (running && SDL_PollEvent(&event));
        }
        if (barInput.takeFocus(SDL_GetTicksNS()) && canNavigateViewport() && timelineVisible) focusSelection();
        applyFingerMotion(fingers.flushPair(SDL_GetTicks()));
        if (!running) break;
#ifdef TOYFIX_WITH_SCHEME
        scheme.advance();
        if (auto text = scheme.status(); text != schemeStatus) {
            schemeStatus = std::move(text);
            redraw = true;
        }
#endif
        if (auto result = videoExport.poll()) {
            if (!result->checkOnly) report(std::move(result->message));
            // Never reopen the picker after cancellation or a project switch.
            else if (transformMenu && choiceMenu == ChoiceMenu::videoCheck) {
                transformMenu.reset();
                toolbarMenuItems.clear();
                try {
                    if (result->message.empty()) prepareMovie();
                    else report(std::move(result->message));
                } catch (const std::exception& error) { report(error.what()); }
            }
        }
        expireWheelGesture();
        updateRecovery(DraftTiming::periodic);
        if(pathPreview || drop) redraw=true;
        const int runFrame = advancePreview();
        updateCursor();
        if (SDL_GetTicks() < resizeSettlesAt) {
            if (resizePaint && space.pixelWidth > 0 && space.pixelHeight > 0 &&
                !(SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED)) {
                resizeFrame.draw(space.pixelWidth, space.pixelHeight);
                must(SDL_GL_SwapWindow(window));
            }
            continue;
        }
        if (!redraw && visibleGizmo && hoveredGizmo != gizmoHover(width,height,bar)) redraw = true;
        if (!redraw && !tips.due()) continue;
        present(runFrame);
        redraw = std::exchange(repaintAfterSwap, false);
    }
    if (interactivePause) restorePausedPoses(false);
    if (!interrupted) recovery.clear();
    return nextScene;
}

void renderFrames(SDL_Window* window, const Renderer& renderer) {
    const auto& scene = renderer.scene;
    int width, height;
    must(SDL_GetWindowSizeInPixels(window, &width, &height));
    if (width != scene.width || height != scene.height)
        throw std::runtime_error("OpenGL drawable did not match the requested render size");
#ifdef _WIN32
    if (_setmode(_fileno(stdout), _O_BINARY) == -1)
        throw std::runtime_error("Cannot set binary output mode");
#endif
    std::vector<unsigned char> pixels(static_cast<size_t>(width) * height * 4);
    for (int frame = scene.renderRange.first; frame <= scene.renderRange.last; ++frame) {
        renderer.drawMovieFrame(frame);
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        if (glGetError() != GL_NO_ERROR) throw std::runtime_error("OpenGL frame capture failed");
        const size_t count = pixels.size() / 4;
        for (size_t i = 0; i < count; ++i) {
            const std::array<unsigned char, 3> rgb{pixels[4*i], pixels[4*i+1], pixels[4*i+2]};
            std::copy(rgb.begin(), rgb.end(), pixels.begin() + 3*i);
        }
        if (std::fwrite(pixels.data(), 3, count, stdout) != count)
            throw std::runtime_error("Cannot write frame stream");
    }
    if (std::fflush(stdout) != 0) throw std::runtime_error("Cannot flush frame stream");
}
}

#ifdef __ANDROID__
void androidDocumentResult(AndroidPicker mode,std::string path) {
    if (path.empty() && mode!=AndroidPicker::save && mode!=AndroidPicker::video) return;
    int event=sceneDialog;
    if (mode==AndroidPicker::video) event=videoDialog;
    else if (mode==AndroidPicker::save) event=saveAsDialog;
    else if (mode==AndroidPicker::fbx) event=fbxDialog;
    else if (mode==AndroidPicker::image) event=imageDialog;
    else if (mode==AndroidPicker::collect) event=collectDialog;
    else if (mode==AndroidPicker::notes) event=notesDialog;
    else if (mode==AndroidPicker::postprocess) event=postprocessDialog;
    else if (mode==AndroidPicker::shader) event=shaderDialog;
    postDialogResult(event,path.empty() ? nullptr : SDL_strdup(path.c_str()));
}
#endif

int main(int argc, char** argv) {
#ifdef _WIN32
    installWindowsCrashReporter();
#endif
    CommandLine cmd;
    try { cmd = parseCommandLine(argc, argv); }
    catch (const std::exception& error) {
        std::cerr << "ToyFix: " << error.what() << " (use --help for usage)\n";
        return 2;
    }
    if (cmd.help) return 0;
    const bool controlled = cmd.liveId.has_value();
    try {
        auto path = cmd.scene;
        if (cmd.info) {
            const ProjectFiles files(path);
            const auto scene = Scene::load(files.scenePath());
            std::cout << scene.width << ' ' << scene.height << ' ' << std::setprecision(12)
                      << scene.fps << ' ' << scene.renderRange.last - scene.renderRange.first + 1 << '\n';
            return 0;
        }
        Window window;
        if (cmd.raw) {
            const ProjectFiles files(path);
            auto scene = Scene::load(files.scenePath());
            window.open(scene.width, scene.height, true);
            Renderer renderer(std::move(scene));
            loadAssignments(renderer, assignmentsPath(files.scenePath(),renderer.scene.language), true);
            const auto& app = renderer.scene.settings;
            renderer.msaa.select(app.msaaSamples);
            if (!app.postprocessShader.empty())
                renderer.setPostprocess(app.postprocessShader);
            renderFrames(window.handle, renderer);
            return 0;
        }
        window.open(960, 600, false, true);
#ifdef __ANDROID__
        // SDL reports "./" as the Android base path. Use the private directory
        // containing the unpacked templates, fonts and other filesystem assets.
        const char* storage = SDL_GetAndroidInternalStoragePath();
        if (!storage) throw std::runtime_error(SDL_GetError());
        fs::current_path(fs::u8path(storage) / "toyfix");
#endif
        OverlayFonts overlayFonts;
        AppControl control;
        ToyFixConfig config;
        if (const char* base = SDL_GetBasePath()) {
            const auto folder = fs::u8path(base);
            try {
                control.start(folder / "live", controlled ? *cmd.liveId : newWindowId());
            } catch (const std::exception& error) {
                if (controlled) throw;
                SDL_Log("ToyFix live control unavailable: %s", error.what());
            }
            config = ToyFixConfig::load(folder);

        }
        DocumentRequest document = path.empty() ? newDocument() : DocumentRequest{path};
        std::unique_ptr<EditorProject> replacement;
        VideoExport videoExport;
        fs::path workspaceRoot = fs::u8path(SDL_GetBasePath()).lexically_normal();
        if (!workspaceRoot.has_filename()) workspaceRoot = workspaceRoot.parent_path();
        // Explicit MCP launches must answer their caller without a modal prompt.
        bool offerDrafts = !controlled && !cmd.interactive;
        while (!document.path.empty()) {
            const auto requested = document;
            auto project = std::move(replacement);
            ProjectRecovery recovery;
            if (std::exchange(offerDrafts,false)) {
                try {
                    const auto draft = recovery.offer(window.handle,dialogColors);
                    if (!draft.empty()) document = {draft,true};
                } catch (const std::exception& e) {
                    SDL_Log("Could not check recovery drafts: %s",e.what());
                }
            }
            const bool startInteractive = std::exchange(cmd.interactive, false);
            try {
                path = fs::absolute(document.path);
                document.path = path;
                if (!project) project = std::make_unique<EditorProject>(document,controlled || recovery.recovered());
                project->renderer.scene.settings.restoreWindow(window.handle);
                must(SDL_ShowWindow(window.handle));
                project->renderer.scene.settings.captureWindow(window.handle);
                if (!document.untitled) workspaceRoot = path.parent_path();
                document = preview(window.handle, *project, recovery, path, document.untitled, control, replacement, config.physicsEngine, videoExport, startInteractive, cmd, overlayFonts, workspaceRoot);
            } catch (const std::exception& error) {
                if (recovery.recovered()) {
                    must(SDL_ShowWindow(window.handle));
                    showErrorBox(window.handle,"Could not recover project",error.what());
                    document = requested;
                    continue;
                }
                if (controlled || startInteractive || document.untitled) throw;
                must(SDL_ShowWindow(window.handle));
                showErrorBox(window.handle, "ToyFix", error.what());
                document = newDocument();
            }
        }
    } catch (const std::exception& error) {
        std::cerr << "ToyFix: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
