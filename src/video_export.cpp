#include "video_export.hpp"

#include <stdexcept>

bool VideoExport::running() const { return process && !probe; }

void VideoExport::start(const std::filesystem::path& scene, const std::filesystem::path& output) {
    launch(false,scene,output);
}

void VideoExport::check(Settings) {
    // Reuse a still-running check if the user dismissed it and tried again.
    if (!process || !probe) launch(true,{},{});
}

void VideoExport::launch(bool checkOnly, const std::filesystem::path& scene, const std::filesystem::path& output) {
    if (process) throw std::runtime_error("A video export is already running");
    const char* base = SDL_GetBasePath();
    if (!base) throw std::runtime_error(SDL_GetError());
    const auto folder = std::filesystem::u8path(base);
#ifdef _WIN32
    const char* python = "pythonw.exe";
    const auto executable = (folder / "toyfix.exe").u8string();
#else
    const char* python = "python3";
    auto executable = (folder / "toyfix").u8string();
#ifdef __APPLE__
    const auto bundled = folder / ".." / "MacOS" / "toyfix";
    if (std::filesystem::is_regular_file(bundled)) executable = bundled.lexically_normal().u8string();
#endif
#endif
    const auto script = folder / "render_video.py";
    if (!std::filesystem::is_regular_file(script))
        throw std::runtime_error("Restore render_video.py beside ToyFix to export video");
    const auto helper = script.u8string();
    const auto input = scene.u8string(), destination = output.u8string();
    const char* args[] = {python, helper.c_str(), checkOnly ? "--check" : "--prechecked",
                          checkOnly ? nullptr : executable.c_str(), input.c_str(), destination.c_str(), nullptr};
    const auto props = SDL_CreateProperties();
    if (!props) throw std::runtime_error(SDL_GetError());
    if (SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, args) &&
        SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_NULL) &&
        SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_NULL) &&
        SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_APP))
        process.reset(SDL_CreateProcessWithProperties(props));
    SDL_DestroyProperties(props);
    if (!process) throw std::runtime_error(std::string("Video export needs Python 3. Add ") + python + " to PATH");
    probe = checkOnly;
    errors.clear();
}

std::optional<VideoExport::Result> VideoExport::poll() {
    if (!process) return std::nullopt;
    auto drain = [&] {
        auto* io = static_cast<SDL_IOStream*>(SDL_GetPointerProperty(
            SDL_GetProcessProperties(process.get()), SDL_PROP_PROCESS_STDERR_POINTER, nullptr));
        if (!io) return;
        char bytes[512];
        while (const auto count = SDL_ReadIO(io, bytes, sizeof(bytes))) {
            errors.append(bytes, count);
            if (errors.size() > 4096) errors.erase(0, errors.size() - 4096);
        }
    };
    drain();
    int result = 0;
    if (!SDL_WaitProcess(process.get(), false, &result)) return std::nullopt;
    drain();
    process.reset();
    if (result == 0) return Result{probe,probe ? "" : "Video exported"};
    const auto end = errors.find_last_not_of("\r\n");
    if (end == std::string::npos)
        return Result{probe,probe ? "Video check failed. Check Python 3 and FFmpeg" : "Video export failed"};
    const auto start = errors.find_last_of("\r\n", end);
    const auto first = start == std::string::npos ? 0 : start + 1;
    return Result{probe,errors.substr(first,end + 1 - first)};
}
