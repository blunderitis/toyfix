#pragma once
#include <SDL3/SDL.h>
#include <bitgui/tree_navigator.hpp>
#include <bitgui/text_pad.hpp>
#include <filesystem>
#include <optional>

class LinuxScenePicker {
    using Path = std::filesystem::path;
    enum class Action { path, project, home, volumes, entry, save };
    struct Row {
        std::string label;
        Path path;
        Action action;
    };
    SDL_Window *window;
    Path project, folder, suggested;
    std::vector<std::string> extensions;
    bool editing = false;
    size_t caret = 0;
    std::string text, message;
    bitgui::TreeNavigator tree;
    bitgui::TextPad pathPad;
    bitgui::CalloutRow cancelRow;
    std::vector<Row> rows;
    bitgui::TreeModel model() const;
    void list(Path directory, bool volumes);
    bool accepts(const Path &path) const;
    bool collecting() const { return extensions.empty(); }

  public:
    LinuxScenePicker(SDL_Window *window, Path project, std::vector<std::string> extensions, Path saveName = {});
    ~LinuxScenePicker();
    static bool handles(const SDL_Event &event);
    void draw(bitgui::Canvas &canvas, int width, int height);
    // Empty path cancels. No result keeps browsing.
    std::optional<Path> input(const SDL_Event &event);
};
