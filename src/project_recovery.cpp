#include "project_recovery.hpp"
#include "app_control.hpp"
#include "project_archive.hpp"
#include "file_lock.hpp"

#include <SDL3/SDL.h>
#include <algorithm>

namespace {
constexpr Uint64 firstDraftDelayMs = 2000;
constexpr Uint64 draftIntervalMs = 20000;

fs::path recoveryRoot() {
    std::unique_ptr<char, decltype(&SDL_free)> preferences(SDL_GetPrefPath("ToyFix","ToyFix"), SDL_free);
    if (!preferences) throw std::runtime_error(SDL_GetError());
    return fs::u8path(preferences.get()) / "recovery";
}
}

BackgroundCheckpoint::BackgroundCheckpoint(std::function<void()> callback) : save(std::move(callback)) {
    if (!SDL_AddEventWatch(watch,this)) SDL_Log("Background recovery unavailable: %s",SDL_GetError());
}

BackgroundCheckpoint::~BackgroundCheckpoint() {
    SDL_RemoveEventWatch(watch,this);
}

bool SDLCALL BackgroundCheckpoint::watch(void* data, SDL_Event* event) {
    if (event->type == SDL_EVENT_WILL_ENTER_BACKGROUND && SDL_IsMainThread()) {
        try { static_cast<BackgroundCheckpoint*>(data)->save(); }
        catch (const std::exception& e) { SDL_Log("Background recovery failed: %s",e.what()); }
    }
    return true;
}

struct ProjectRecovery::Slot {
    fs::path file;
    FileLock lock;
    explicit Slot(fs::path draft) : file(std::move(draft)), lock(file.parent_path() / "session.lock") {}
    bool acquired() const { return lock.acquired(); }

    void discard() {
        std::error_code ec;
        // Remove the recoverable document under lock. A second opener
        // rechecks its existence after acquiring the session marker.
        fs::remove(file, ec);
        if (!ec) {
            lock.release();
            fs::remove_all(file.parent_path(), ec);
        }
        if (ec) SDL_Log("Could not remove recovery draft: %s",ec.message().c_str());
    }
};

ProjectRecovery::ProjectRecovery() = default;
ProjectRecovery::~ProjectRecovery() = default;

fs::path ProjectRecovery::offer(SDL_Window* window, const SDL_MessageBoxColorScheme& colors) {
    const auto root = recoveryRoot();
    if (!fs::is_directory(root)) return {};
    std::vector<std::pair<fs::file_time_type,fs::path>> drafts;
    for (const auto& dir : fs::directory_iterator(root)) {
        if (!validWindowId(dir.path().filename().u8string()) || dir.is_symlink() || !dir.is_directory()) continue;
        std::error_code ec;
        for (const auto& item : fs::directory_iterator(dir.path(),ec)) {
            if (SDL_strcasecmp(item.path().extension().u8string().c_str(),".toyfix") != 0 ||
                item.is_symlink(ec) || !item.is_regular_file(ec)) continue;
            const auto time = item.last_write_time(ec);
            if (!ec) drafts.emplace_back(time,item.path());
        }
    }
    std::sort(drafts.rbegin(),drafts.rend());
    for (const auto& entry : drafts) {
        auto candidate = std::make_unique<Slot>(entry.second);
        if (!candidate->acquired() || !fs::exists(candidate->file)) continue;
        const auto message = "ToyFix closed with unsaved edits to " + candidate->file.stem().u8string() +
            ".\n\nRecover opens a copy. The original project stays unchanged.";
        const SDL_MessageBoxButtonData buttons[] = {
            {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Recover"},
            {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Later"},
            {0, 2, "Discard draft"}
        };
        const SDL_MessageBoxData dialog{SDL_MESSAGEBOX_INFORMATION,window,"Recover project",
                                        message.c_str(),3,buttons,&colors};
        int choice = 0;
        if (!SDL_ShowMessageBox(&dialog,&choice)) break;
        if (choice == 2) candidate->discard();
        if (choice != 1) continue;
        slot = std::move(candidate);
        restored = true;
        return slot->file;
    }
    return {};
}

void ProjectRecovery::wait() {
    if (writer.valid()) writer.wait();
}

void ProjectRecovery::clear() {
    if (!slot && !nextWrite) return;
    wait();
    writer = {};
    if (slot) slot->discard();
    slot.reset();
    latest.reset();
    nextWrite = 0;
    restored = failureReported = false;
}

std::string ProjectRecovery::update(const Scene& scene, const fs::path& source, const fs::path& name,
                                    size_t revision, const EditorState& editor, bool recordingChanged, Timing timing) {
    const auto now = SDL_GetTicks();
    try {
        if (writer.valid()) {
            if (timing == Timing::periodic && writer.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return {};
            writer.get();
            failureReported = false;
        }
        if (!nextWrite) nextWrite = now + firstDraftDelayMs;
        if (timing == Timing::periodic && now < nextWrite) return {};
        if (latest && latest->revision == revision && latest->editor == editor &&
            !scene.settings.changedSince(latest->settings)) return {};

        nextWrite = now + draftIntervalMs;
        if (!slot) {
            const auto directory = recoveryRoot() / newWindowId();
            fs::create_directories(directory);
#ifndef _WIN32
            fs::permissions(directory,fs::perms::owner_all);
#endif
            auto candidate = std::make_unique<Slot>(directory / name.filename());
            if (!candidate->acquired()) throw std::runtime_error("Cannot lock draft folder");
            slot = std::move(candidate);
        }
        Scene snapshot = scene;
        snapshot.editor = editor;
        // A worker must never own the last reference to a GL resource.
        for (auto& object : snapshot.objects) {
            object.shader.reset();
            for (auto& batch : object.batches) batch.gpuVertices.reset();
        }
        for (auto& entry : snapshot.materials) entry.second.shader.reset();
        writer = std::async(std::launch::async,ProjectFiles::writeDraft,
                            std::move(snapshot),source,slot->file,recordingChanged);
        latest = Checkpoint{revision,editor,scene.settings};
        if (timing == Timing::suspend) {
            writer.get();
            failureReported = false;
        }
    } catch (const std::exception& error) {
        latest.reset();
        nextWrite = now + draftIntervalMs;
        if (!failureReported) {
            failureReported = true;
            return std::string("Recovery draft unavailable | ") + error.what();
        }
    }
    return {};
}
