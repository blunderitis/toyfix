#include "editor_session.hpp"

namespace toyfix {

void showErrorBox(SDL_Window* window, const char* title, const char* message) {
    const SDL_MessageBoxButtonData ok{SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT,
                                      0, "OK"};
    const SDL_MessageBoxData box{SDL_MESSAGEBOX_ERROR, window, title, message, 1, &ok, &dialogColors};
    SDL_ShowMessageBox(&box, nullptr);
}

void postDialogResult(int code, char* ownedPath) {
    SDL_Event event{};
    event.type = SDL_EVENT_USER;
    event.user.code = code;
    event.user.data1 = ownedPath;
    if (!SDL_PushEvent(&event))
        SDL_free(ownedPath);
}

void SDLCALL saveDialogResult(void* userdata, const char* const* files, int) {
    postDialogResult(*static_cast<const int*>(userdata), files && files[0] ? SDL_strdup(files[0]) : nullptr);
}

void SDLCALL dialogResult(void* userdata, const char* const* files, int) {
    const int code = *static_cast<const int*>(userdata);
    if (!files) {
        SDL_Log("File dialog failed: %s", SDL_GetError());
#if defined(__linux__) && !defined(__ANDROID__)
        if (code == sceneDialog)
            postDialogResult(scenePickerFallback);
        else if (code == shaderDialog)
            postDialogResult(shaderPickerFallback);
        else if (code == postprocessDialog)
            postDialogResult(postprocessFallback);
        else if (code == imageDialog)
            postDialogResult(imagePickerFallback);
        else if (code == notesDialog)
            postDialogResult(notesPickerFallback);
#endif
        return;
    }
    if (files[0]) {
        if (auto* path = SDL_strdup(files[0]))
            postDialogResult(code, path);
    }
}

void chooseNotesFile(SDL_Window* window, const fs::path& directory) {
#ifdef __ANDROID__
    pickAndroidDocument(AndroidPicker::notes);
#else
    static int code = notesDialog;
    static const SDL_DialogFileFilter filter[] = {{"UTF-8 text", "txt;md"}};
    SDL_ShowOpenFileDialog(dialogResult, &code, window, filter, 1, directory.u8string().c_str(), false);
#endif
}

std::string readNotes(const fs::path& file) {
    auto text = readTextFile(file);
    if (text.empty() || text == "\xef\xbb\xbf")
        throw std::runtime_error("Project notes are empty");
    const char* cursor = text.data();
    size_t remaining = text.size();
    while (remaining) {
        const auto start = cursor;
        const auto ch = SDL_StepUTF8(&cursor, &remaining);
        // SDL consumes a single byte on error. A literal U+FFFD is valid UTF-8.
        if (!ch || (ch == SDL_INVALID_UNICODE_CODEPOINT && cursor == start + 1))
            throw std::runtime_error("Choose a UTF-8 text file for project notes");
    }
    return text;
}

void chooseFile(SDL_Window* window, OpenFile kind) {
    const bool postprocess = kind == OpenFile::postprocess;
    const bool shader = postprocess || kind == OpenFile::materialShader;
    const bool allowImport = kind == OpenFile::sceneOrFbx;
    static const SDL_DialogFileFilter scenes[] = {
        {"ToyFix scenes and FBX", "toyfix;fbx"}, {"ToyFix scenes", "toyfix"}, {"FBX scenes", "fbx"}};
    static const SDL_DialogFileFilter shaders[] = {{"ToyFX fragment shaders", "shader"}};
    // SDL's callback may run on a different thread.
    static int sceneCode = sceneDialog, shaderCode = shaderDialog, effectCode = postprocessDialog;
#ifdef __ANDROID__
    pickAndroidDocument(postprocess   ? AndroidPicker::postprocess
                        : shader      ? AndroidPicker::shader
                        : allowImport ? AndroidPicker::sceneOrFbx
                                      : AndroidPicker::scene);
    return;
#endif
#ifdef _WIN32
    if (!shader) {
        openWindowsSceneDialog(window, allowImport, dialogResult, &sceneCode);
        return;
    }
#endif
    SDL_ShowOpenFileDialog(dialogResult,
                           postprocess ? &effectCode
                           : shader    ? &shaderCode
                                       : &sceneCode,
                           window, shader ? shaders : scenes + (allowImport ? 0 : 1), !shader && allowImport ? 3 : 1,
                           shader ? nullptr : SDL_GetBasePath(), false);
}

void must(bool condition) {
    if (!condition)
        throw std::runtime_error(SDL_GetError());
}

Viewport fit(const Scene& scene, int width, int height, int bar) {
    const int area = std::max(1, height - bar);
    const double scale = std::min(static_cast<double>(width) / scene.width, static_cast<double>(area) / scene.height);
    const int w = std::max(1, static_cast<int>(scene.width * scale));
    const int h = std::max(1, static_cast<int>(scene.height * scale));
    return {(width - w) / 2, bar + (area - h) / 2, w, h};
}

namespace {
// Private-use glyphs in helvR12.bdf.
char32_t navigatorIcon(const Object& node) {
    if (node.isCamera())
        return U'\uE001';
    if (node.light) {
        switch (node.light->kind) {
        case LightKind::point:
            return U'\uE002';
        case LightKind::directional:
            return U'\uE003';
        case LightKind::spot:
            return U'\uE004';
        case LightKind::area:
            return U'\uE005';
        }
    }
    return node.batches.empty() ? U'\uE000' : U'\uE006';
}
} // namespace

bitgui::TreeModel navigatorModel(const Scene& scene) {
    return {scene.objects.size(), [&scene](size_t index) {
                const auto& node = scene.objects[index];
                return bitgui::TreeItem{node.name, node.parent, navigatorIcon(node)};
            }};
}

Object rectangleMesh(const Camera& camera, const std::string& argument) {
    std::istringstream input(argument);
    Object object;
    std::array<float, 3> center;
    float width, height;
    if (!(input >> std::quoted(object.name) >> width >> height >> center[0] >> center[1] >> center[2]) ||
        object.name.empty() || !(width > 0) || !(height > 0) || !std::isfinite(width) || !std::isfinite(height) ||
        !std::all_of(center.begin(), center.end(), [](float value) { return std::isfinite(value); }))
        throw std::runtime_error("Invalid rectangle dimensions or position");

    Batch batch{};
    batch.color = {0.8f, 0.8f, 0.8f};
    const auto& view = camera.view;
    constexpr std::array<std::array<float, 2>, 4> uv{{{0, 0}, {1, 0}, {1, 1}, {0, 1}}};
    batch.faceSizes.push_back(4);
    for (const auto& corner : uv) {
        Vertex vertex{};
        for (int axis = 0; axis < 3; ++axis) {
            vertex.position[axis] = center[axis] + (corner[0] - 0.5f) * width * view[axis * 4] +
                                    (corner[1] - 0.5f) * height * view[axis * 4 + 1];
            vertex.normal[axis] = view[axis * 4 + 2];
        }
        vertex.uv[0] = corner[0];
        vertex.uv[1] = corner[1];
        vertex.point = static_cast<unsigned>(batch.vertices.size());
        batch.vertices.push_back(vertex);
    }
    object.batches.push_back(std::move(batch));
    return object;
}

Object importMesh(const std::string& argument, const fs::path& destination) {
    std::istringstream input(argument);
    std::string source, name, rename;
    if (!(input >> std::quoted(source) >> std::quoted(name) >> std::quoted(rename)))
        throw std::runtime_error("Expected a source scene, mesh name, and optional new name");
    const ProjectFiles files(fs::absolute(fs::u8path(source)));
    auto scene = Scene::load(files.scenePath());
    const auto match =
        std::find_if(scene.objects.begin(), scene.objects.end(), [&](const Object& mesh) { return mesh.name == name; });
    if (match == scene.objects.end())
        throw std::runtime_error("Source mesh was not found: " + name);
    const auto index = static_cast<size_t>(match - scene.objects.begin());
    if (match->tracking.active() || match->parent >= 0 || !match->poses.empty() || !match->animation.empty()) {
        auto poses = scene.worldPoses(0);
        match->poses = {poses[index]};
        match->animation.clear();
        match->parent = -1;
    }
    match->tracking = {};
    match->sidecarName.clear();
    match->skinPlacement.reset();
    // Imported mesh geometry retains its baked batch colors and textures.
    if (files.packed()) {
        // Imported batches outlive the source archive's working folder.
        const auto root = destination.parent_path() / "mesh-assets" / newWindowId();
        std::map<fs::path, fs::path> copies;
        for (auto& batch : match->batches) {
            if (batch.texturePath.empty())
                continue;
            auto [entry, added] = copies.try_emplace(batch.texturePath);
            if (added) {
                fs::create_directories(root);
                entry->second =
                    root / fs::u8path(std::to_string(copies.size()) + "-" + batch.texturePath.filename().u8string());
                copyProjectFile(batch.texturePath, entry->second);
            }
            batch.texturePath = entry->second;
        }
    }
    match->material.clear();
    match->light.reset();
    match->cameraProjections.clear();
    match->name = rename.empty() ? importedNodeName(match->name) : std::move(rename);
    return std::move(*match);
}

void removeSceneNode(Scene& scene, int index) {
    auto& objects = scene.objects;
    if (std::any_of(scene.cameraCuts.begin(), scene.cameraCuts.end(),
                    [&](const auto& cut) { return cut.second == objects[index].name; }))
        throw std::runtime_error("Remove the camera's timeline cuts before deleting it");
    if (!objects[index].animation.empty())
        throw std::runtime_error("Remove the node's keyframes from the animation YAML before removing the node");
    const auto& removedNode = objects.at(index);
    for (const auto& p : scene.sequence.placements) {
        if ((!p.node.empty() && removedNode.matchesSidecarName(p.node)) ||
            (scene.sequence.takes.count(p.clip) &&
             scene.sequence.takes.at(p.clip)->tracks.count(removedNode.bindingName())))
            throw std::runtime_error("Remove the node's clip placements before deleting it");
    }
    std::vector<std::pair<int, std::vector<Matrix>>> children;
    for (size_t i = 0; i < objects.size(); ++i) {
        const auto& node = objects[i];
        if (node.parent != index)
            continue;
        const auto& removed = objects[index];
        const auto count = std::max<size_t>(1, std::max(removed.poses.size(), node.poses.size()));
        std::vector<Matrix> rebased;
        rebased.reserve(count);
        for (size_t frame = 0; frame < count; ++frame) {
            const auto& base = node.basePose(frame);
            rebased.push_back(compose(removed.localPose(static_cast<int>(frame)), base));
        }
        children.emplace_back(static_cast<int>(i), std::move(rebased));
    }
    Object removed = std::move(objects[index]);
    objects.erase(objects.begin() + index);
    for (auto& node : objects) {
        if (node.tap) {
            if (node.tap->target == index)
                node.tap.reset();
            else if (node.tap->target > index)
                --node.tap->target;
        }
        if (node.release && !node.release->contact.empty() && removed.matchesSidecarName(node.release->contact))
            node.release.reset();
        if (node.parent == index)
            node.parent = removed.parent;
        if (node.parent > index)
            --node.parent;
        for (int* target : {&node.tracking.lookAt, &node.tracking.follow}) {
            if (*target == index)
                *target = -1;
            else if (*target > index)
                --*target;
        }
    }
    for (auto& [oldIndex, poses] : children)
        objects[oldIndex - (oldIndex > index)].poses.swap(poses);
}

void drawSnapMarker(bitgui::Canvas& canvas, const ProjectedPoint& point) {
    const int x = static_cast<int>(point.x), y = static_cast<int>(point.y);
    for (const auto& rect : {std::array<int, 4>{x - 6, y - 6, 13, 1},
                             {x - 6, y + 6, 13, 1},
                             {x - 6, y - 5, 1, 11},
                             {x + 6, y - 5, 1, 11}}) {
        canvas.rect(rect[0], rect[1], rect[2], rect[3], {.85f, 1, .30f});
    }
}

int editorSelection(const Scene& scene) {
    if (scene.editor.selection.empty())
        return -1;
    const auto found = std::find_if(scene.objects.begin(), scene.objects.end(),
                                    [&](const Object& object) { return object.name == scene.editor.selection; });
    return found == scene.objects.end() ? -1 : static_cast<int>(found - scene.objects.begin());
}

Viewport framebufferView(const bitgui::DisplaySpace& s, Viewport v) {
    const int x = s.framebufferX(v.x), y = s.framebufferY(v.y);
    return {x, y, s.framebufferX(v.x + v.width) - x, s.framebufferY(v.y + v.height) - y};
}

char keyDigit(SDL_Keycode key) {
    if (key >= SDLK_0 && key <= SDLK_9)
        return static_cast<char>(key);
    if (key == SDLK_KP_0)
        return '0';
    if (key >= SDLK_KP_1 && key <= SDLK_KP_9)
        return static_cast<char>('1' + key - SDLK_KP_1);
    return '\0';
}

bool newSceneShortcut(const SDL_KeyboardEvent& key) {
    const bool ctrl = (key.mod & SDL_KMOD_CTRL) != 0;
    const bool cmd = (key.mod & SDL_KMOD_GUI) != 0;
    return key.key == SDLK_N && ctrl != cmd && !(key.mod & (SDL_KMOD_SHIFT | SDL_KMOD_ALT));
}

DocumentRequest newDocument(std::string_view name) {
    const auto file = std::string(name) + ".toyfix";
    return {fs::u8path(SDL_GetBasePath()) / "templates" / file, true};
}

} // namespace toyfix
