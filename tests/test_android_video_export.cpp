// Android NDK smoke test. Link with libtoyfix, SDL3 and EGL, then run on
// the device beside the libraries. No project or storage grant is needed.
#include "video_export.hpp"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <chrono>
#include <cstdio>
#include <thread>

int main() {
    const auto display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(display,nullptr,nullptr)) return 1;
    const EGLint attributes[] = {EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT_KHR,EGL_NONE};
    EGLConfig config;
    EGLint count;
    if (!eglChooseConfig(display,attributes,&config,1,&count) || !count) return 2;
    const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
    const EGLint size[] = {EGL_WIDTH,4,EGL_HEIGHT,4,EGL_NONE};
    const auto context = eglCreateContext(display,config,EGL_NO_CONTEXT,version);
    const auto surface = eglCreatePbufferSurface(display,config,size);
    if (!eglMakeCurrent(display,surface,surface,context)) return 3;

    VideoExport video;
    // The second check needs to reacquire the encoder after the first one.
    // The odd dimensions should be padded to the same size as the first.
    for (auto movie : {VideoExport::Settings{640,360,24}, VideoExport::Settings{639,359,24}}) {
        video.check(movie);
        video.check(movie); // Dismiss and retry while the first check is pending.
        if (video.running()) return 4;
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (true) {
            if (auto result = video.poll()) {
                if (!result->checkOnly || !result->message.empty()) {
                    std::fprintf(stderr,"%s\n",result->message.c_str());
                    return 5;
                }
                break;
            }
            if (std::chrono::steady_clock::now() >= limit) return 6;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (eglGetCurrentContext() != context || video.poll()) return 7;
    }
    eglMakeCurrent(display,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
    eglDestroySurface(display,surface);
    eglDestroyContext(display,context);
    eglTerminate(display);
    return 0;
}
