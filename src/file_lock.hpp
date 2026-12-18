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
    ~FileLock() { if (acquired()) CloseHandle(lock); }
#else
    int lock = -1;
    bool acquired() const { return lock >= 0; }
    ~FileLock() { if (acquired()) close(lock); }
#endif

    explicit FileLock(const std::filesystem::path& marker) {
#ifdef _WIN32
        lock = CreateFileW(marker.c_str(),GENERIC_WRITE,FILE_SHARE_DELETE,nullptr,
                           OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
#else
        lock = open(marker.c_str(),O_CREAT | O_WRONLY | O_CLOEXEC,0600);
        if (lock >= 0 && flock(lock,LOCK_EX | LOCK_NB) != 0) {
            close(lock);
            lock = -1;
        }
#endif
    }
};
