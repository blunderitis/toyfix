#pragma once

#include <filesystem>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

// A live writer owns this lock even when suspended. The OS releases it
// automatically if the process exits without running destructors.
class FileLock {
public:
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
#ifdef _WIN32
    HANDLE lock = INVALID_HANDLE_VALUE;
    bool acquired() const { return lock != INVALID_HANDLE_VALUE; }
    void release() {
        if (acquired()) CloseHandle(lock);
        lock = INVALID_HANDLE_VALUE;
    }
    ~FileLock() { release(); }
#else
    int lock = -1;
    bool acquired() const { return lock >= 0; }
    void release() {
        if (acquired()) close(lock);
        lock = -1;
    }
    ~FileLock() { release(); }
#endif

    explicit FileLock(const std::filesystem::path& marker) {
#ifdef _WIN32
        // Exclusive sharing also prevents renaming or deleting the marker.
        // Let Windows remove that exact file on close, never a successor's lock.
        lock = CreateFileW(marker.c_str(), GENERIC_WRITE | DELETE, 0, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
#else
        lock = open(marker.c_str(),O_CREAT | O_WRONLY | O_CLOEXEC,0600);
        if (lock >= 0 && flock(lock,LOCK_EX | LOCK_NB) != 0) {
            close(lock);
            lock = -1;
        }
#endif
    }
};
