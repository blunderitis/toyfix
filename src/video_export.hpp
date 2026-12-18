#pragma once

#include <SDL3/SDL.h>

#include <filesystem>
#ifdef __ANDROID__
#include <future>
#endif
#include <memory>
#include <optional>
#include <string>

class VideoExport {
public:
    bool running() const;
    struct Settings {
        int width, height;
        double fps;
    };
    void check(Settings movie);
    void start(const std::filesystem::path& scene, const std::filesystem::path& output);
    struct Result {
        bool checkOnly;
        std::string message;
    };
    std::optional<Result> poll();

private:
#ifdef __ANDROID__
    std::future<void> job;
    std::optional<Settings> probe;
#else
    bool probe = false;
    void launch(bool checkOnly, const std::filesystem::path& scene, const std::filesystem::path& output);
    std::unique_ptr<SDL_Process, decltype(&SDL_DestroyProcess)> process{nullptr, SDL_DestroyProcess};
    std::string errors;
#endif
};
