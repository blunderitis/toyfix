#include <bitgui/display_space.hpp>
#include "linux_scene_picker.hpp"
#include <algorithm>
#include <bitgui/text_edit.hpp>
#include <bitgui/hud_control.hpp>
#include <bitgui/tree_navigator.hpp>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>

namespace fs = std::filesystem;
namespace {
std::set<fs::path> mounts() {
    std::set<fs::path> result;
    std::ifstream input("/proc/self/mountinfo");
    for (std::string line; std::getline(input, line);) {
        std::istringstream fields(line);
        std::string id, parent, dev, root, point;
        if (!(fields >> id >> parent >> dev >> root >> point))
            continue;
        std::string decoded;
        for (size_t i = 0; i < point.size(); ++i) {
            if (point[i] == '\\' && i + 3 < point.size() &&
                point.find_first_not_of("01234567", i + 1) >= i + 4) {
                decoded += static_cast<char>(std::stoi(point.substr(i + 1, 3), nullptr, 8));
                i += 3;
            } else
                decoded += point[i];
        }
        // Exclude kernel and per-process mounts from the volume list.
        if (decoded.rfind("/proc/", 0) == 0 || decoded.rfind("/sys/", 0) == 0 ||
            decoded.rfind("/dev/", 0) == 0 || decoded == "/proc" || decoded == "/sys" || decoded == "/dev")
            continue;
        std::error_code ec;
        if (fs::is_directory(decoded, ec))
            result.insert(decoded);
    }
    return result;
}

} // namespace

bitgui::TreeModel LinuxScenePicker::model() const {
    return {rows.size(), [this](size_t i) { return bitgui::TreeItem{rows[i].label, -1, U' '}; }};
}

LinuxScenePicker::LinuxScenePicker(SDL_Window *window, fs::path project, std::vector<std::string> extensions, fs::path saveName)
    : window(window), project(std::move(project)), suggested(std::move(saveName)), extensions(std::move(extensions)) {
    list(this->project, false);
}

LinuxScenePicker::~LinuxScenePicker() {
    if (editing)
        SDL_StopTextInput(window);
}

void LinuxScenePicker::list(fs::path directory, bool volumes) {
    std::vector<Row> next{{"Enter path...", {}, Action::path}, {"Project", project, Action::project}};
    if (auto home = SDL_getenv("HOME"))
        next.push_back({"Home", home, Action::home});
    next.push_back({"Volumes", {}, Action::volumes});
    if (volumes) {
        for (const auto &mount : mounts())
            next.push_back({mount.string(), mount, Action::entry});
    } else {
        directory = fs::absolute(directory).lexically_normal();
        next.push_back({"../", directory.parent_path(), Action::entry});
        std::vector<Row> dirs, files;
        for (const auto &item : fs::directory_iterator(directory)) {
            std::error_code ec;
            bool dir = item.is_directory(ec);
            if (dir || (accepts(item.path()) && item.is_regular_file(ec)))
                (dir ? dirs : files)
                    .push_back(
                        {item.path().filename().string() + (dir ? "/" : ""), item.path(), Action::entry});
        }
        for (auto *group : {&dirs, &files}) {
            std::sort(group->begin(), group->end(),
                      [](const Row &a, const Row &b) { return a.label < b.label; });
            next.insert(next.end(), group->begin(), group->end());
        }
        folder = directory;
        if (collecting())
            next.insert(next.begin(), {"Collect in a new subfolder here", folder, Action::save});
        else if (!suggested.empty())
            next.insert(next.begin(), {std::string(suggested.extension()==".mp4" ? "Export " : "Save ") + suggested.string() + " here", folder / suggested, Action::save});
    }
    rows = std::move(next);
    tree.refresh(model(), 0);
    message = volumes ? "Mounted volumes" : folder.string();
}

bool LinuxScenePicker::accepts(const fs::path &path) const {
    auto ext = path.extension().string();
    return std::any_of(extensions.begin(), extensions.end(), [&](const auto& supported) {
        return SDL_strcasecmp(ext.c_str(), supported.c_str()) == 0;
    });
}

void LinuxScenePicker::draw(bitgui::Canvas &canvas, int w, int h) {
    if (editing) {
        const auto action = suggested.empty() ? "Open" : suggested.extension()==".mp4" ? "Export" : "Save";
        pathPad.draw(canvas,w,h,collecting() ? "Destination folder" : "File or folder",text,caret,action);
        return;
    }
    const int bottom = tree.draw(canvas, w, h, model(), [](int) { return false; }, {.2f, .8f, .9f}, message,
              "Enter or double-click open   Ctrl+L enter path   Esc cancel",
              "Empty", false, bitgui::TreeAnchor::top, "Enter a file or folder path (Ctrl+L)");
    constexpr int cancelWidth = 120, cancelHeight = 32;
    cancelRow = {(w-cancelWidth)/2,std::max(0,bottom-cancelHeight),cancelWidth,cancelHeight};
    bitgui::HudControl(cancelRow).button(canvas,"Cancel");
}

std::optional<fs::path> LinuxScenePicker::input(const SDL_Event &e) {
    const auto space=bitgui::DisplaySpace::fromWindow(window);
    auto edit = [&] {
        SDL_StartTextInput(window);
        editing = true;
        pathPad = {};
        text.clear();
        caret = 0;
    };
    auto stopEditing = [&] {
        editing = false;
        SDL_StopTextInput(window);
    };
    bool activate = false;
    if (!editing && e.type == SDL_EVENT_MOUSE_WHEEL)
        tree.move(e.wheel.y > 0 ? -1 : 1);
    if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button == SDL_BUTTON_LEFT) {
        const int x=space.inputX(e.button.x), y=space.inputY(e.button.y);
        if (editing) {
            const auto action = pathPad.press(x,y,text,caret);
            if (action == bitgui::TextPad::Action::cancel) stopEditing();
            activate = action == bitgui::TextPad::Action::accept;
        } else if (cancelRow.contains(x,y)) return fs::path{};
        else if (tree.overPrompt(x,y)) edit();
        else if (tree.pick(x,y)) {
            const auto action = rows.at(tree.current()).action;
            activate = action == Action::save || action == Action::path || e.button.clicks >= 2;
        }
    }
    if (editing && e.type == SDL_EVENT_TEXT_INPUT) {
        text.insert(caret, e.text.text);
        caret += SDL_strlen(e.text.text);
    }
    if (e.type == SDL_EVENT_KEY_DOWN) {
        auto key = e.key.key;
        if (key == SDLK_ESCAPE) {
            if (!editing)
                return fs::path{};
            stopEditing();
        } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER)
            activate = !e.key.repeat;
        else if ((e.key.mod & SDL_KMOD_CTRL) && key == SDLK_L)
            edit();
        else if (editing && (e.key.mod & SDL_KMOD_CTRL) && key == SDLK_V) {
            char *clip = SDL_GetClipboardText();
            if (clip) {
                text.insert(caret, clip);
                caret += SDL_strlen(clip);
                SDL_free(clip);
            }
        } else if (editing)
            bitgui::editTextKey(text, caret, key);
        else if (key == SDLK_BACKSPACE) {
            try {
                list(folder.parent_path(), false);
            } catch (const std::exception &error) {
                message = error.what();
            }
        } else if (key == SDLK_UP || key == SDLK_DOWN)
            tree.move(key == SDLK_UP ? -1 : 1);
    }
    if (!activate)
        return std::nullopt;
    try {
        auto row = rows.at(tree.current());
        if (!editing && row.action == Action::path) {
            edit();
            return std::nullopt;
        }
        bool volumes = !editing && row.action == Action::volumes;
        auto path = editing ? folder / fs::u8path(text) : row.path;
        if (collecting() && !editing && row.action == Action::save) return folder;
        if (volumes || fs::is_directory(path))
            list(path, volumes);
        else if (!suggested.empty()) {
            if (path.extension().empty()) path += suggested.extension();
            if (!accepts(path) || !fs::is_directory(path.parent_path()))
                throw std::runtime_error("Choose a " + suggested.extension().string() + " filename in an existing folder");
            if (fs::exists(path)) {
                const SDL_MessageBoxButtonData buttons[] = {{SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT,0,"Cancel"},
                                                            {0,1,"Replace"}};
                const auto message = "Replace " + path.filename().string() + "?";
                SDL_MessageBoxData dialog{SDL_MESSAGEBOX_WARNING,window,"Replace file",message.c_str(),2,buttons,nullptr};
                int answer = 0;
                if (!SDL_ShowMessageBox(&dialog,&answer) || answer != 1) return std::nullopt;
            }
            return path;
        } else if (accepts(path) && fs::is_regular_file(path))
            return path;
        else
            throw std::runtime_error("Choose a supported file");
    } catch (const std::exception &ex) {
        message = ex.what();
    }
    if (editing) stopEditing();
    return std::nullopt;
}

bool LinuxScenePicker::handles(const SDL_Event &event) {
    return (event.type >= SDL_EVENT_KEY_DOWN && event.type <= SDL_EVENT_TEXT_INPUT) ||
           (event.type >= SDL_EVENT_MOUSE_MOTION && event.type <= SDL_EVENT_MOUSE_WHEEL) ||
           event.type == SDL_EVENT_DROP_FILE;
}
