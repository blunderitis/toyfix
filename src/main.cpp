#include "editor_session.hpp"
#include <SDL3/SDL_main.h>

using namespace toyfix;

#ifdef __ANDROID__
extern "C" JNIEXPORT void JNICALL Java_dev_mandala_toyfix_ToyFixActivity_finishTouchSample(JNIEnv*, jclass) {
    SDL_Event event{};
    event.type = SDL_EVENT_USER;
    event.user.code = touchSampleComplete;
    SDL_PushEvent(&event);
}
#endif

namespace {
class Window {
public:
    SDL_Window* handle = nullptr;
    SDL_GLContext context = nullptr;

    void open(int width = 960, int height = 600, bool exportVideo = false, bool startHidden = false) {
        SDL_SetHint(SDL_HINT_OPENGL_ES_DRIVER, "1");
#ifdef __APPLE__
        // SDL loads these libraries separately from the executable's GL imports.
        SDL_SetHint(SDL_HINT_EGL_LIBRARY, "@executable_path/../Frameworks/liblibEGL_angle.dylib");
        SDL_SetHint(SDL_HINT_OPENGL_LIBRARY, "@executable_path/../Frameworks/liblibGLESv2_angle.dylib");
#endif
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
        if (!exportVideo)
            must(SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8));
        SDL_WindowFlags flags = SDL_WINDOW_OPENGL;
        if (!exportVideo)
            flags |= SDL_WINDOW_RESIZABLE;
        if (exportVideo || startHidden)
            flags |= SDL_WINDOW_HIDDEN;
        handle = SDL_CreateWindow("Toyfix|Untitled", width, height, flags);
        must(handle != nullptr);
        context = SDL_GL_CreateContext(handle);
        must(context != nullptr);
        SDL_GL_SetSwapInterval(exportVideo ? 0 : 1);
    }
    ~Window() {
        if (context)
            SDL_GL_DestroyContext(context);
        if (handle)
            SDL_DestroyWindow(handle);
        SDL_Quit();
    }
};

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
        if (glGetError() != GL_NO_ERROR)
            throw std::runtime_error("OpenGL frame capture failed");
        const size_t count = pixels.size() / 4;
        for (size_t i = 0; i < count; ++i) {
            const std::array<unsigned char, 3> rgb{pixels[4 * i], pixels[4 * i + 1], pixels[4 * i + 2]};
            std::copy(rgb.begin(), rgb.end(), pixels.begin() + 3 * i);
        }
        if (std::fwrite(pixels.data(), 3, count, stdout) != count)
            throw std::runtime_error("Cannot write frame stream");
    }
    if (std::fflush(stdout) != 0)
        throw std::runtime_error("Cannot flush frame stream");
}
} // namespace

#ifdef __ANDROID__
void androidDocumentResult(AndroidPicker mode, std::string path) {
    if (path.empty() && mode != AndroidPicker::save && mode != AndroidPicker::video)
        return;
    int event = sceneDialog;
    if (mode == AndroidPicker::video)
        event = videoDialog;
    else if (mode == AndroidPicker::save)
        event = saveAsDialog;
    else if (mode == AndroidPicker::fbx)
        event = fbxDialog;
    else if (mode == AndroidPicker::image)
        event = imageDialog;
    else if (mode == AndroidPicker::collect)
        event = collectDialog;
    else if (mode == AndroidPicker::notes)
        event = notesDialog;
    else if (mode == AndroidPicker::postprocess)
        event = postprocessDialog;
    else if (mode == AndroidPicker::shader)
        event = shaderDialog;
    postDialogResult(event, path.empty() ? nullptr : SDL_strdup(path.c_str()));
}
#endif

int main(int argc, char** argv) {
#ifdef _WIN32
    installWindowsCrashReporter();
#endif
    CommandLine cmd;
    try {
        cmd = parseCommandLine(argc, argv);
    } catch (const std::exception& error) {
        std::cerr << "ToyFix: " << error.what() << " (use --help for usage)\n";
        return 2;
    }
    if (cmd.help)
        return 0;
    const bool controlled = cmd.liveId.has_value();
    try {
        auto path = cmd.scene;
        if (cmd.info) {
            const ProjectFiles files(path);
            const auto scene = Scene::load(files.scenePath());
            std::cout << scene.width << ' ' << scene.height << ' ' << std::setprecision(12) << scene.fps << ' '
                      << scene.renderRange.last - scene.renderRange.first + 1 << '\n';
            return 0;
        }
        Window window;
        if (cmd.raw) {
            const ProjectFiles files(path);
            auto scene = Scene::load(files.scenePath());
            window.open(scene.width, scene.height, true);
            Renderer renderer(std::move(scene));
            loadAssignments(renderer, assignmentsPath(files.scenePath(), renderer.scene.language), true);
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
        if (!storage)
            throw std::runtime_error(SDL_GetError());
        fs::current_path(fs::u8path(storage) / "toyfix");
#endif
        OverlayFonts overlayFonts;
        AppControl control;
        ToyFixConfig config;
        if (const char* base = SDL_GetBasePath()) {
            const auto folder = fs::u8path(base);
            try {
                // Keep the signed app bundle read-only, including during MCP sessions.
#ifdef __APPLE__
                std::unique_ptr<char, decltype(&SDL_free)> preferences(SDL_GetPrefPath("ToyFix", "ToyFix"), SDL_free);
                if (!preferences) throw std::runtime_error(SDL_GetError());
                const auto mailbox = fs::u8path(preferences.get()) / "live";
#else
                const auto mailbox = folder / "live";
#endif
                control.start(mailbox, controlled ? *cmd.liveId : newWindowId());
            } catch (const std::exception& error) {
                if (controlled)
                    throw;
                SDL_Log("ToyFix live control unavailable: %s", error.what());
            }
            config = ToyFixConfig::load(folder);
        }
        DocumentRequest document = path.empty() ? newDocument() : DocumentRequest{path};
        std::unique_ptr<EditorProject> replacement;
        VideoExport videoExport;
        fs::path workspaceRoot = fs::u8path(SDL_GetBasePath()).lexically_normal();
        if (!workspaceRoot.has_filename())
            workspaceRoot = workspaceRoot.parent_path();
        // Explicit MCP launches must answer their caller without a modal prompt.
        bool offerDrafts = !controlled && !cmd.interactive;
        while (!document.path.empty()) {
            const auto requested = document;
            auto project = std::move(replacement);
            ProjectRecovery recovery;
            if (std::exchange(offerDrafts, false)) {
                try {
                    const auto draft = recovery.offer(window.handle, dialogColors);
                    if (!draft.empty())
                        document = {draft, true};
                } catch (const std::exception& e) {
                    SDL_Log("Could not check recovery drafts: %s", e.what());
                }
            }
            const bool startInteractive = std::exchange(cmd.interactive, false);
            try {
                path = fs::absolute(document.path);
                document.path = path;
                if (!project)
                    project = std::make_unique<EditorProject>(document, controlled || recovery.recovered());
                project->renderer.scene.settings.restoreWindow(window.handle);
                must(SDL_ShowWindow(window.handle));
                project->renderer.scene.settings.captureWindow(window.handle);
                if (!document.untitled)
                    workspaceRoot = path.parent_path();
                document =
                    EditorSession(window.handle, *project, recovery, path, document.untitled, control, replacement,
                                  config.physicsEngine, videoExport, cmd, overlayFonts, workspaceRoot)
                        .runLoop(startInteractive);
            } catch (const std::exception& error) {
                if (recovery.recovered()) {
                    must(SDL_ShowWindow(window.handle));
                    showErrorBox(window.handle, "Could not recover project", error.what());
                    document = requested;
                    continue;
                }
                if (controlled || startInteractive || document.untitled)
                    throw;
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
