#pragma once
#include <filesystem>
#include <fstream>

#ifdef __ANDROID__
#include <memory>

// Document providers may return pipes. Keep a seekable input for the scene
// parser regardless of the descriptor type; ordinary files still stream.
class ProjectInput : public std::istream {
  public:
    explicit ProjectInput(const std::filesystem::path &, std::ios::openmode = std::ios::in);

  private:
    std::filebuf file;
    std::unique_ptr<std::streambuf> document;
};
long long androidDocumentModified(const std::filesystem::path &);
bool isAndroidDocument(const std::filesystem::path &);
bool projectExists(const std::filesystem::path &);
void copyProjectFile(const std::filesystem::path &, const std::filesystem::path &);
void writeAndroidDocument(const std::filesystem::path &destination, const std::filesystem::path &staged);
void removeAndroidDocument(const std::filesystem::path &);
enum class AndroidPicker { scene, sceneOrFbx, folder, save, shader, image, fbx, video, postprocess, notes, collect };
void pickAndroidDocument(AndroidPicker, const std::filesystem::path &suggested = {});
#else
using ProjectInput = std::ifstream;
inline bool projectExists(const std::filesystem::path &p) { return std::filesystem::exists(p); }
inline void copyProjectFile(const std::filesystem::path &from, const std::filesystem::path &to) {
    std::filesystem::copy_file(from, to);
}
#endif
