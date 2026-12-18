#pragma once

#include "scene.hpp"
#include <SDL3/SDL_messagebox.h>
#include <SDL3/SDL_events.h>
#include <functional>
#include <future>
#include <memory>

// SDL delivers Android lifecycle events directly to watchers during the
// event pump. Keep the callback scoped to the live editor it captures.
class BackgroundCheckpoint {
    std::function<void()> save;
    static bool SDLCALL watch(void* data, SDL_Event* event);
public:
    explicit BackgroundCheckpoint(std::function<void()> callback);
    ~BackgroundCheckpoint();
    BackgroundCheckpoint(const BackgroundCheckpoint&) = delete;
    BackgroundCheckpoint& operator=(const BackgroundCheckpoint&) = delete;
};

// One session owns its draft until an explicit save or a normal close.
// Unwinding after a failure releases the lock but leaves the draft intact.
class ProjectRecovery {
    struct Slot;
    std::unique_ptr<Slot> slot;
    std::future<void> writer;
    struct Checkpoint {
        size_t revision;
        EditorState editor;
        ProjectSettings settings;
    };
    std::optional<Checkpoint> latest;
    Uint64 nextWrite = 0;
    bool restored = false;
    bool failureReported = false;

public:
    ProjectRecovery();
    ~ProjectRecovery();
    fs::path offer(SDL_Window* window, const SDL_MessageBoxColorScheme& colors);
    bool recovered() const { return restored; }
    void clear();
    void wait();
    enum class Timing { periodic, beforeRun, suspend };
    std::string update(const Scene& scene, const fs::path& source, const fs::path& name,
                       size_t revision, const EditorState& editor, bool recordingChanged, Timing timing);
};
