#include "video_export.hpp"
#include "project_input.hpp"
#include "renderer.hpp"
#include "scene_files.hpp"
#include "project_archive.hpp"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <android/native_window.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaMuxer.h>
#include <unistd.h>
#include <chrono>
#include <cmath>

namespace {
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

// Encode into private storage so a failed render never streams a partial movie to a provider.
struct StagedMovie {
    std::string path;
    int fd;
    StagedMovie() {
        const auto* storage = SDL_GetAndroidInternalStoragePath();
        require(storage != nullptr,"Cannot access movie staging directory");
        path = (fs::path(storage) / "movie-XXXXXX").string();
        fd = mkstemp(path.data());
        require(fd >= 0,"Cannot create temporary movie");
    }
    ~StagedMovie() { close(fd); unlink(path.c_str()); }
};

struct EncoderSurface {
    EGLDisplay display;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    PFNEGLPRESENTATIONTIMEANDROIDPROC timestamp = nullptr;

    void open(ANativeWindow* window) {
        const EGLint attributes[] = {EGL_SURFACE_TYPE,EGL_WINDOW_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT_KHR,
            EGL_RECORDABLE_ANDROID,EGL_TRUE,EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_DEPTH_SIZE,16,EGL_NONE};
        EGLConfig config;
        EGLint count;
        require(eglChooseConfig(display,attributes,&config,1,&count) && count,"No GLES encoder surface available");
        const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
        context = eglCreateContext(display,config,EGL_NO_CONTEXT,version);
        surface = eglCreateWindowSurface(display,config,window,nullptr);
        require(context != EGL_NO_CONTEXT && surface != EGL_NO_SURFACE &&
                eglMakeCurrent(display,surface,surface,context),"Cannot initialize movie renderer");
        timestamp = reinterpret_cast<PFNEGLPRESENTATIONTIMEANDROIDPROC>(eglGetProcAddress("eglPresentationTimeANDROID"));
        require(timestamp != nullptr,"Movie timestamps unavailable");
    }
    ~EncoderSurface() {
        eglMakeCurrent(display,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
        if (surface != EGL_NO_SURFACE) eglDestroySurface(display,surface);
        if (context != EGL_NO_CONTEXT) eglDestroyContext(display,context);
        eglReleaseThread();
    }
};

// Use exactly the same codec, surface and format for the check and export.
// Release them before showing the picker, so a slow user decision never
// holds the device encoder or its graphics context.
struct MovieEncoder {
    std::unique_ptr<AMediaCodec,decltype(&AMediaCodec_delete)> codec{nullptr,AMediaCodec_delete};
    std::unique_ptr<ANativeWindow,decltype(&ANativeWindow_release)> window{nullptr,ANativeWindow_release};
    EncoderSurface target;

    MovieEncoder(EGLDisplay display, VideoExport::Settings movie) : target{display} {
        constexpr char mime[] = "video/avc";
        codec.reset(AMediaCodec_createEncoderByType(mime));
        std::unique_ptr<AMediaFormat,decltype(&AMediaFormat_delete)> format(AMediaFormat_new(),AMediaFormat_delete);
        require(codec && format,"H.264 encoder unavailable");
        // YUV 4:2:0 needs even dimensions. Keep the bit rate in bits per second.
        constexpr double bitsPerPixel = .18, minBitrate = 256000, maxBitrate = 50000000;
        const double pixelsPerSecond = double(movie.width) * movie.height * movie.fps;
        constexpr int surfaceColorFormat = 0x7f000789; // MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface
        constexpr int constrainedBaseline = 0x10000; // MediaCodecInfo.CodecProfileLevel.AVCProfileConstrainedBaseline
        AMediaFormat_setString(format.get(),"mime",mime);
        AMediaFormat_setInt32(format.get(),"width",movie.width + movie.width%2);
        AMediaFormat_setInt32(format.get(),"height",movie.height + movie.height%2);
        AMediaFormat_setFloat(format.get(),"frame-rate",float(movie.fps));
        AMediaFormat_setInt32(format.get(),"bitrate",int(std::clamp(pixelsPerSecond * bitsPerPixel,minBitrate,maxBitrate)));
        AMediaFormat_setInt32(format.get(),"i-frame-interval",1);
        AMediaFormat_setInt32(format.get(),"color-format",surfaceColorFormat);
        AMediaFormat_setInt32(format.get(),"profile",constrainedBaseline);
        require(AMediaCodec_configure(codec.get(),format.get(),nullptr,nullptr,AMEDIACODEC_CONFIGURE_FLAG_ENCODE) == AMEDIA_OK,
                "H.264 setup failed. Try a lower resolution or frame rate");
        ANativeWindow* rawWindow = nullptr;
        require(AMediaCodec_createInputSurface(codec.get(),&rawWindow) == AMEDIA_OK,"Cannot create encoder input");
        window.reset(rawWindow);
        target.open(window.get());
        require(AMediaCodec_start(codec.get()) == AMEDIA_OK,"Cannot start H.264 encoder");
    }

    ~MovieEncoder() { AMediaCodec_stop(codec.get()); }
};

void encodeMovie(EGLDisplay display, const fs::path& path, const fs::path& destination) {
    const ProjectFiles files(path);
    auto scene = Scene::load(files.scenePath());
    StagedMovie staged;
    MovieEncoder encoder(display,{scene.width,scene.height,scene.fps});
    auto* codec = encoder.codec.get();
    auto& target = encoder.target;
    std::unique_ptr<AMediaMuxer,decltype(&AMediaMuxer_delete)> muxer(
        AMediaMuxer_new(staged.fd,AMEDIAMUXER_OUTPUT_FORMAT_MPEG_4),AMediaMuxer_delete);
    require(bool(muxer),"Cannot create MP4 container");
    ssize_t track = -1;
    auto drain = [&](bool finishing) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        for (;;) {
            AMediaCodecBufferInfo info{};
            const auto index = AMediaCodec_dequeueOutputBuffer(codec,&info,finishing ? 10000 : 0);
            if (index == AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
                if (!finishing) return;
                require(std::chrono::steady_clock::now() < deadline,"Timed out finishing video");
                continue;
            }
            if (index == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
            if (index == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                std::unique_ptr<AMediaFormat,decltype(&AMediaFormat_delete)> output(AMediaCodec_getOutputFormat(codec),AMediaFormat_delete);
                require(output && track < 0,"Unexpected encoder format change");
                track = AMediaMuxer_addTrack(muxer.get(),output.get());
                require(track >= 0 && AMediaMuxer_start(muxer.get()) == AMEDIA_OK,"Cannot start MP4 track");
                continue;
            }
            require(index >= 0,"H.264 encoding failed");
            if (info.size && !(info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG)) {
                size_t capacity;
                auto bytes = AMediaCodec_getOutputBuffer(codec,index,&capacity);
                info.offset = 0; // NDK returns a pointer to the start of the sample.
                require(bytes && track >= 0 && AMediaMuxer_writeSampleData(muxer.get(),track,bytes,&info) == AMEDIA_OK,
                        "Cannot write MP4 frame");
            }
            require(AMediaCodec_releaseOutputBuffer(codec,index,false) == AMEDIA_OK,"Cannot release video frame");
            if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) return;
            deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        }
    };
    Renderer renderer(std::move(scene));
    const auto& movie = renderer.scene;
    loadAssignments(renderer,assignmentsPath(files.scenePath(),movie.language),true);
    renderer.msaa.select(movie.settings.msaaSamples);
    if (!movie.settings.postprocessShader.empty()) renderer.setPostprocess(movie.settings.postprocessShader);
    for (int at = movie.renderRange.first; at <= movie.renderRange.last; ++at) {
        drain(false);
        renderer.drawMovieFrame(at);
        auto ns = std::llround((at-movie.renderRange.first)*1e9/movie.fps);
        require(target.timestamp(display,target.surface,ns) && eglSwapBuffers(display,target.surface),"Cannot submit movie frame");
    }
    require(AMediaCodec_signalEndOfInputStream(codec) == AMEDIA_OK,"Cannot finish H.264 stream");
    drain(true);
    require(track >= 0 && AMediaMuxer_stop(muxer.get()) == AMEDIA_OK,"Cannot finish MP4 container");
    writeAndroidDocument(destination,staged.path);
}
}

bool VideoExport::running() const { return job.valid() && !probe; }

void VideoExport::check(Settings movie) {
    if (running()) throw std::runtime_error("A video export is already running");
    if (probe) {
        // A dismissed check can still finish. Never reuse it for different settings.
        if (probe->width == movie.width && probe->height == movie.height && probe->fps == movie.fps) return;
        throw std::runtime_error("Previous video check is finishing. Try again shortly");
    }
    // EGL's current display belongs to the calling thread. Only copy values
    // into the worker, since the user can close or switch projects at any time.
    job = std::async(std::launch::async,[display = eglGetCurrentDisplay(),movie] {
        MovieEncoder encoder(display,movie);
    });
    probe = movie;
}

void VideoExport::start(const fs::path& scene, const fs::path& output) {
    if (job.valid()) throw std::runtime_error("Video export is busy");
    job = std::async(std::launch::async,encodeMovie,eglGetCurrentDisplay(),scene,output);
}

std::optional<VideoExport::Result> VideoExport::poll() {
    if (!job.valid() || job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return {};
    const bool checkOnly = probe.has_value();
    probe.reset();
    try { job.get(); return Result{checkOnly,checkOnly ? "" : "Video exported"}; }
    catch (const std::exception& e) { return Result{checkOnly,e.what()}; }
}
