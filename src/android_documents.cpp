#include "project_input.hpp"
#include <SDL3/SDL.h>
#include <jni.h>
#include <array>
#include <cerrno>
#include <stdexcept>
#include <sstream>
#include <unistd.h>

namespace fs = std::filesystem;
namespace {
// Read UTF-16 directly so supplementary characters survive the JNI boundary.
fs::path documentPath(JNIEnv* env, jstring value) {
    if (!value) throw std::runtime_error("Missing Android document path");
    const auto length = env->GetStringLength(value);
    std::u16string result(length, u'\0');
    env->GetStringRegion(value, 0, length, reinterpret_cast<jchar*>(result.data()));
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        throw std::runtime_error("Cannot read Android document path");
    }
    return fs::path(result);
}

struct LocalFrame {
    JNIEnv* env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    LocalFrame() {
        if (!env || env->PushLocalFrame(16) < 0) {
            if (env) env->ExceptionClear();
            throw std::runtime_error("Android JNI unavailable");
        }
    }
    LocalFrame(const LocalFrame&) = delete;
    ~LocalFrame() { env->PopLocalFrame(nullptr); }
};

class Documents : public LocalFrame {
    template<class T>
    T required(T value) {
        check();
        if (!value) throw std::runtime_error("Android document service unavailable");
        return value;
    }

  public:
    jobject object;
    jclass type;

    Documents() {
        auto activity = required(static_cast<jobject>(SDL_GetAndroidActivity()));
        auto cls = required(env->GetObjectClass(activity));
        auto member = required(env->GetFieldID(cls, "documents", "Ldev/mandala/toyfix/ProjectDocuments;"));
        object = required(env->GetObjectField(activity, member));
        type = required(env->GetObjectClass(object));
    }
    jmethodID method(const char* name, const char* signature) {
        return required(env->GetMethodID(type, name, signature));
    }
    jstring path(const fs::path& p) {
        const auto text = p.u16string();
        if (text.size() > size_t(INT32_MAX)) throw std::runtime_error("Android path too long");
        return required(env->NewString(reinterpret_cast<const jchar*>(text.data()), jsize(text.size())));
    }
    void check() {
        auto error = env->ExceptionOccurred();
        if (!error) return;
        env->ExceptionClear();
        // Formatting a Java exception can itself fail. Never recurse into check().
        auto cls = env->GetObjectClass(error);
        auto method = cls ? env->GetMethodID(cls, "toString", "()Ljava/lang/String;") : nullptr;
        auto message = method ? static_cast<jstring>(env->CallObjectMethod(error, method)) : nullptr;
        if (env->ExceptionCheck() || !message) {
            env->ExceptionClear();
            throw std::runtime_error("Android document operation failed");
        }
        throw std::runtime_error(documentPath(env, message).u8string());
    }
};
class DescriptorBuffer final : public std::streambuf {
    int fd;
    std::array<char, 32768> buffer;
    int_type underflow() override {
        ssize_t n;
        do {
            n = ::read(fd, buffer.data(), buffer.size());
        } while (n < 0 && errno == EINTR);
        if (n < 0)
            throw std::system_error(errno, std::generic_category(), "Read Android document");
        setg(buffer.data(), buffer.data(), buffer.data() + n);
        return n ? traits_type::to_int_type(*gptr()) : traits_type::eof();
    }
    pos_type seekoff(off_type offset, std::ios::seekdir dir, std::ios::openmode) override {
        if (dir == std::ios::cur && gptr())
            offset -= egptr() - gptr();
        auto pos = lseek(fd, offset,
                         dir == std::ios::beg   ? SEEK_SET
                         : dir == std::ios::end ? SEEK_END
                                                : SEEK_CUR);
        if (pos >= 0)
            setg(nullptr, nullptr, nullptr);
        return pos;
    }
    pos_type seekpos(pos_type pos, std::ios::openmode mode) override {
        return seekoff(pos, std::ios::beg, mode);
    }

  public:
    explicit DescriptorBuffer(int descriptor) : fd(descriptor) {}
    ~DescriptorBuffer() override { close(fd); }
};

} // namespace

void androidDocumentResult(AndroidPicker mode, std::string path);
extern "C" JNIEXPORT void JNICALL Java_dev_mandala_toyfix_ToyFixActivity_documentChosen(JNIEnv *env, jclass,
                                                                                        jint mode,
                                                                                        jstring selected) {
    std::string result;
    try {
        if (selected) result = documentPath(env, selected).u8string();
    } catch (const std::exception& e) {
        SDL_Log("Android document selection failed: %s", e.what());
    }
    androidDocumentResult(static_cast<AndroidPicker>(mode), std::move(result));
}

bool isAndroidDocument(const fs::path &path) {
    // A normal file must remain readable even when the Java picker is
    // unavailable. ProjectDocuments creates its virtual files under getCacheDir().
    static const fs::path documentRoot = [] {
        const auto cache = SDL_GetAndroidCachePath();
        if (!cache || !*cache) throw std::runtime_error("Android cache folder unavailable");
        return fs::path(cache) / "project-documents";
    }();
    auto rel = path.lexically_normal().lexically_relative(documentRoot);
    return !rel.empty() && *rel.begin() != ".." && rel != ".";
}
void pickAndroidDocument(AndroidPicker mode, const fs::path &suggested) {
    Documents d;
    d.env->CallVoidMethod(d.object, d.method("pick", "(ILjava/lang/String;)V"), jint(mode),
                          d.path(suggested));
    d.check();
}
long long androidDocumentModified(const fs::path &path) {
    Documents d;
    auto stamp = d.env->CallLongMethod(d.object, d.method("modified", "(Ljava/lang/String;)J"),
                                       d.path(path.lexically_normal()));
    d.check();
    return stamp;
}
bool projectExists(const fs::path &path) {
    if (fs::exists(path))
        return true;
    if (!isAndroidDocument(path))
        return false;
    Documents d;
    bool exists = d.env->CallBooleanMethod(d.object, d.method("exists", "(Ljava/lang/String;)Z"),
                                           d.path(path.lexically_normal()));
    d.check();
    return exists;
}
ProjectInput::ProjectInput(const fs::path &path, std::ios::openmode mode) : std::istream(nullptr) {
    if (file.open(path, mode | std::ios::in)) {
        rdbuf(&file);
        return;
    }
    if (!isAndroidDocument(path))
        return;
    Documents d;
    int fd = d.env->CallIntMethod(d.object, d.method("openRead", "(Ljava/lang/String;)I"),
                                  d.path(path.lexically_normal()));
    d.check();
    if (fd < 0)
        return;
    auto input = std::make_unique<DescriptorBuffer>(fd);
    if (lseek(fd, 0, SEEK_CUR) < 0) {
        // Some providers deliver a pipe. The scene and FBX parsers also seek.
        constexpr size_t maxPipeBytes = 256 * 1024 * 1024;
        std::string bytes;
        std::array<char, 32768> chunk;
        while (auto n = input->sgetn(chunk.data(), chunk.size())) {
            if (size_t(n) > maxPipeBytes - bytes.size())
                throw std::runtime_error("Android document exceeds the pipe buffer limit");
            bytes.append(chunk.data(), size_t(n));
        }
        document = std::make_unique<std::stringbuf>(bytes, std::ios::in);
    } else
        document = std::move(input);
    rdbuf(document.get());
    if (mode & std::ios::ate)
        seekg(0, std::ios::end);
}
void copyProjectFile(const fs::path &from, const fs::path &to) {
    if (!isAndroidDocument(from) || fs::exists(from)) {
        fs::copy_file(from, to);
        return;
    }
    ProjectInput in(from, std::ios::binary);
    if (!in)
        throw std::runtime_error("Cannot read " + from.u8string());
    std::ofstream out(to, std::ios::binary);
    if (in.peek() != EOF)
        out << in.rdbuf();
    out.close();
    if (!out || in.bad())
        throw std::runtime_error("Cannot copy " + from.u8string());
}
void writeAndroidDocument(const fs::path &dest, const fs::path &staged) {
    Documents d;
    d.env->CallVoidMethod(d.object, d.method("put", "(Ljava/lang/String;Ljava/lang/String;)V"), d.path(dest),
                          d.path(staged));
    d.check();
}
void removeAndroidDocument(const fs::path &path) {
    Documents d;
    d.env->CallVoidMethod(d.object, d.method("remove", "(Ljava/lang/String;)V"), d.path(path));
    d.check();
}
