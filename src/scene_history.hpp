#pragma once

#include "scene_files.hpp"

#include <stdexcept>
#include <utility>

class SceneHistory {
    struct Resolution {
        int width, height;
        std::vector<Camera> cameras;
    };
    struct Entry {
        std::vector<Object> objects;
        size_t revision;
        std::optional<Navigation> view;
        int renamedNode = -1;
        std::optional<Materials> materials;
        std::optional<std::map<int, std::string>> cuts;
        std::optional<RenderRange> range;
        std::optional<ColorPalette> palette;
        std::optional<Sequence> sequence;
        std::optional<RecordSet> recordSet;
        std::optional<std::map<std::string, AnimationClip>> clips;
        std::optional<ImageCatalog> images;
        std::optional<Resolution> resolution;
        std::optional<double> frameRate;
        std::optional<int> duplicateSource;
        std::optional<std::string> focusName;
    };
    void (*prepareResolution)(const Scene&, int, int);
    static constexpr size_t limit = 32;
    std::vector<Entry> undoStack, redoStack;
    size_t nextRevision = 0;
    size_t revision = 0, savedRevision = 0;

    bool restore(Scene& scene, Navigation& nav, std::string& selection, std::vector<Entry>& from,
                 std::vector<Entry>& to) {
        if (from.empty()) return false;
        auto& entry = from.back();
        if (entry.view) {
            std::swap(nav, *entry.view);
        } else {
            if (entry.renamedNode >= 0 &&
                (entry.objects.size() != scene.objects.size() || size_t(entry.renamedNode) >= entry.objects.size()))
                throw std::runtime_error("Rename history does not match the scene");
            if (entry.focusName && nav.focus) nav.focus->node.swap(*entry.focusName);
            if (entry.renamedNode >= 0) {
                const auto& oldName = scene.objects[entry.renamedNode].name;
                const auto& newName = entry.objects[entry.renamedNode].name;
                if (selection == oldName) selection = newName;
                if (scene.inspectionCamera == oldName) scene.inspectionCamera = newName;
                if (nav.focus && nav.focus->node == oldName) nav.focus->node = newName;
            }
            // Only transfer selection between source and copy. A user who
            // picked something else before undo should keep that selection.
            if (entry.duplicateSource) {
                const auto& source = scene.objects.at(*entry.duplicateSource).name;
                const bool undo = entry.objects.size() < scene.objects.size();
                const auto& copy = (undo ? scene.objects : entry.objects).back().name;
                if (selection == (undo ? copy : source)) selection = undo ? source : copy;
            }
            if (entry.resolution) {
                prepareResolution(scene, entry.resolution->width, entry.resolution->height);
                std::swap(scene.width, entry.resolution->width);
                std::swap(scene.height, entry.resolution->height);
                scene.cameras.swap(entry.resolution->cameras);
            }
            if (entry.materials) scene.materials.swap(*entry.materials);
            if (entry.cuts) scene.cameraCuts.swap(*entry.cuts);
            if (entry.range) std::swap(scene.renderRange, *entry.range);
            if (entry.recordSet) scene.recordSet.swap(*entry.recordSet);
            if (entry.images) scene.images.swap(*entry.images);
            if (entry.palette) scene.palette.swap(*entry.palette);
            if (entry.sequence) std::swap(scene.sequence, *entry.sequence);
            if (entry.frameRate) std::swap(scene.fps, *entry.frameRate);
            if (entry.clips) scene.clips.swap(*entry.clips);
            scene.objects.swap(entry.objects);
            scene.syncSequenceMaterials();
            std::swap(revision, entry.revision);
        }
        to.push_back(std::move(entry));
        from.pop_back();
        return true;
    }

    void push(Entry entry) {
        undoStack.push_back(std::move(entry));
        if (undoStack.size() > limit) undoStack.erase(undoStack.begin());
        redoStack.clear();
    }

public:
    explicit SceneHistory(void (*prepare)(const Scene&, int, int)) : prepareResolution(prepare) {
        undoStack.reserve(limit + 1);
        redoStack.reserve(limit + 1);
    }

    void record(std::vector<Object> before, int renamedNode = -1,
                std::optional<Materials> materials = {}, std::optional<std::map<int, std::string>> cuts = {},
                std::optional<RenderRange> range = {}, std::optional<Sequence> sequence = {},
                std::optional<std::map<std::string, AnimationClip>> clips = {}, std::optional<RecordSet> recording = {},
                std::optional<ImageCatalog> images = {}) {
        push({std::move(before), revision, std::nullopt, renamedNode, std::move(materials), std::move(cuts), range, {}, std::move(sequence), std::move(recording), std::move(clips),std::move(images)});
        revision = ++nextRevision;
    }

    void recordDeletion(std::vector<Object> before, const std::set<int>& removed,
                        RecordSet& recording, Navigation& nav) {
        Entry entry{std::move(before), revision, {}};
        for (int index : removed) {
            const auto& node = entry.objects.at(index);
            // The orbit pivot is fixed in world space. Only its name belongs
            // to the deleted node, and anonymous pivots are valid too.
            if (nav.focus && nav.focus->node == node.name)
                entry.focusName = std::exchange(nav.focus->node, std::string{});
            if (recording && recording->count(node.bindingName())) {
                if (!entry.recordSet) entry.recordSet = recording;
                recording->erase(node.bindingName());
            }
        }
        push(std::move(entry));
        revision = ++nextRevision;
    }

    void recordDuplicate(const Scene& scene, int source) {
        Entry entry{{scene.objects.begin(), scene.objects.end()-1}, revision, {}};
        entry.duplicateSource = source;
        push(std::move(entry));
        revision = ++nextRevision;
    }

    void changeFrameRate(Scene& scene, double rate) {
        if (scene.fps == rate) return;
        Entry entry{scene.objects, revision, {}};
        entry.frameRate = scene.fps;
        entry.clips = scene.setFrameRate(rate);
        push(std::move(entry));
        revision = ++nextRevision;
    }

    void recordResolution(const Scene& scene, int width, int height) {
        Entry entry{scene.objects, revision, {}};
        entry.resolution = Resolution{scene.width, scene.height, scene.cameras};
        prepareResolution(scene, width, height);
        push(std::move(entry));
        revision = ++nextRevision;
    }

    void recordImages(const Scene& scene) {
        Entry entry{scene.objects, revision, {}};
        entry.images = scene.images;
        push(std::move(entry));
        revision = ++nextRevision;
    }

    void recordPalette(const Scene& scene) {
        Entry entry{scene.objects, revision, {}};
        entry.palette = scene.palette;
        push(std::move(entry));
        revision = ++nextRevision;
    }

    void recordView(Navigation before, const Navigation& after) {
        if (!(before == after)) push({{}, 0, std::move(before)});
    }

    bool step(Scene& scene, Navigation& nav, std::string& selection, bool redo) {
        return redo ? restore(scene, nav, selection, redoStack, undoStack) :
                      restore(scene, nav, selection, undoStack, redoStack);
    }
    bool canUndo() const { return !undoStack.empty(); }
    bool canRedo() const { return !redoStack.empty(); }
    size_t currentRevision() const { return revision; }
    bool dirty() const { return revision != savedRevision; }
    void relocateAssets(const AssetRelocation& moved) {
        for (auto* stack : {&undoStack,&redoStack})
            for (auto& entry : *stack)
                moved.apply(entry.objects,entry.materials ? &*entry.materials : nullptr,
                            entry.images ? &*entry.images : nullptr);
    }
    void markSaved() { savedRevision = revision; }
};
