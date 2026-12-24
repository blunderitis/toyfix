#pragma once

#include "scheme_session.h"
#include "project_input.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

class SchemePreview {
public:
    explicit SchemePreview(std::filesystem::path scene,bool enabled)
        : path_(std::move(scene)), host_(enabled ? pscm_toyfix_create() : nullptr, pscm_toyfix_destroy) {
        path_ += ".scm";
        if (enabled && !host_) diagnostic_ = "Scheme: could not allocate a session";
    }

    bool active() const { return loaded_ && !updateFailed_; }

    void event(const char* name, const char* payload) {
        if (!loaded_) return;
        pscm_toyfix_error_t error{};
        if (!pscm_toyfix_event(host_.get(), name, payload, nullptr, &error))
            runtimeError_ = "Scheme: " + std::string(error.message);
    }

    void advance() {
        if (!host_) return;
        const auto now = Clock::now();
        if (now >= nextPoll_) {
            nextPoll_ = now + std::chrono::milliseconds(250);
            reloadIfChanged(now);
        }
        if (!active() || now - previousTick_ < std::chrono::milliseconds(33)) return;
        const double seconds = std::chrono::duration<double>(now - previousTick_).count();
        previousTick_ = now;
        pscm_toyfix_error_t error{};
        scm_val result = SCM_VOID;
        if (!pscm_toyfix_update(host_.get(), seconds, &result, &error)) {
            runtimeError_ = "Scheme update paused: " + std::string(error.message);
            updateFailed_ = true;
        } else if (scm_is_fixnum(result)) {
            output_ = "Scheme: " + std::to_string(scm_to_fixnum(result));
        } else if (scm_is_flonum(result)) {
            output_ = "Scheme: " + std::to_string(static_cast<scm_flonum_t*>(scm_to_ptr(result))->value);
        } else if (scm_is_string(result)) {
            const auto* string = static_cast<scm_string_t*>(scm_to_ptr(result));
            output_ = "Scheme: " + std::string(string->data, std::min<size_t>(string->length, 120));
        }
    }

    std::string status() const {
        if (!diagnostic_.empty()) return diagnostic_;
        if (!runtimeError_.empty()) return runtimeError_;
        return output_;
    }

private:
    using Clock = std::chrono::steady_clock;

    void reloadIfChanged(Clock::time_point now) {
        std::error_code error;
        bool exists;
        std::filesystem::file_time_type stamp{};
#ifdef __ANDROID__
        if (isAndroidDocument(path_)) {
            try {
                auto modified=androidDocumentModified(path_);
                exists=modified>=0;
                stamp=std::filesystem::file_time_type(std::chrono::milliseconds(std::max(0LL,modified)));
            } catch (const std::exception& e) { diagnostic_=e.what(); return; }
        } else
#endif
        {
            exists = std::filesystem::exists(path_, error);
            if (exists && !error) stamp = std::filesystem::last_write_time(path_, error);
        }
        if (error) {
            diagnostic_ = "Scheme: " + error.message();
            return;
        }
        if (!exists && !seen_) return;
        if (exists && seen_ && stamp == stamp_) return;

        std::string source;
        if (exists) {
            ProjectInput input(path_, std::ios::binary);
            if (!input) {
                diagnostic_ = "Scheme: could not read script";
                return;
            }
            // Read one extra byte so a complete prefix never replaces the live script.
            constexpr size_t sourceLimit = 64 * 1024;
            source.resize(sourceLimit + 1);
            input.read(source.data(), static_cast<std::streamsize>(source.size()));
            source.resize(static_cast<size_t>(input.gcount()));
            if (source.size() > sourceLimit) {
                diagnostic_ = "Scheme: script exceeds 64 KiB";
                return;
            }
            if (input.bad() || !input.eof()) {
                diagnostic_ = "Scheme: could not read script";
                return;
            }
        }
        seen_ = exists;
        stamp_ = stamp;
        if (source.find('\0') != std::string::npos) {
            diagnostic_ = "Scheme: script contains a NUL byte";
            return;
        }
        pscm_toyfix_error_t loadError{};
        if (!pscm_toyfix_reload(host_.get(), source.c_str(), &loadError)) {
            diagnostic_ = "Scheme reload failed: " + std::string(loadError.message);
            return;
        }
        loaded_ = exists;
        updateFailed_ = false;
        previousTick_ = now;
        diagnostic_.clear();
        runtimeError_.clear();
        output_ = exists ? "Scheme loaded" : "";
    }

    std::filesystem::path path_;
    std::unique_ptr<pscm_toyfix_t, decltype(&pscm_toyfix_destroy)> host_;
    Clock::time_point nextPoll_{}, previousTick_{};
    std::filesystem::file_time_type stamp_{};
    bool seen_ = false, loaded_ = false, updateFailed_ = false;
    std::string diagnostic_, runtimeError_, output_;
};
