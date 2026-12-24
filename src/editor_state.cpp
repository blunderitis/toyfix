#include "editor_session.hpp"

namespace toyfix {
namespace {
template <class Values> void writeNumbers(std::ostream& out, const Values& values) {
    out << '[';
    bool first = true;
    for (auto value : values) {
        if (!first)
            out << ',';
        first = false;
        out << value;
    }
    out << ']';
}
} // namespace

std::string EditorSession::state() {
    return previewState(scene, untitled ? fs::path{} : path, frame, playing, selected, nav, groupSelected, isDirty(),
                        project.files.packed(), run.get(), secondarySelection,
                        cameraPivot(scene.inspectionCameraNode()),
                        [this](std::ostream& out) { writeEditorFields(out); });
}

void EditorSession::writeEditorFields(std::ostream& out) const {
    out << std::boolalpha;
    if (editingMesh()) {
        out << R"(,"selected_vertices":)";
        writeNumbers(out, vertexOverlay.selection);
    }
    out << R"(,"can_undo":)" << history.canUndo() << R"(,"can_redo":)" << history.canRedo() << R"(,"paused":)"
        << interactivePause.has_value() << R"(,"spline_preview":)" << pathPreview.has_value() << R"(,"postprocessing":)"
        << jsonString(app.postprocessShader.u8string());
    if (run) {
        const auto* take = run->recordedTake();
        out << R"(,"recorded_frames":)" << (take ? take->last() - take->first + 1 : 0) << R"(,"take_full":)"
            << run->takeIsFull();
    }
    out << R"(,"recent_messages":[)";
    bool first = true;
    for (const auto& entry : messages) {
        if (hidePhysics && entry.physics)
            continue;
        if (!first)
            out << ',';
        first = false;
        out << jsonString(entry.text);
    }
    out << R"(],"render_view":)" << renderView << R"(,"base_pose_preview":)" << (scene.previewBaseNode >= 0);
    if (drop) {
        const auto& d = *drop;
        const auto& owner = d.rig.parts.at(d.rig.owners.at(d.bone));
        out << R"(,"drop_preview":{"bone":)" << jsonString(d.skin->skeleton.at(d.bone).name) << R"(,"sample":)"
            << d.sample << R"(,"bodies":)" << d.rig.parts.size() << R"(,"separate":)" << (owner.bone == size_t(d.bone))
            << '}';
    }
    out << R"(,"ragdoll_active":)" << (run && run->ragdollActive()) << R"(,"release_cues":{)";
    first = true;
    for (const auto& o : scene.objects) {
        if (!o.release)
            continue;
        if (!first)
            out << ',';
        first = false;
        out << jsonString(o.name) << ':';
        if (o.release->contact.empty())
            out << R"({"frame":)" << scene.start + o.release->frame << '}';
        else
            out << R"({"contact":)" << jsonString(o.release->contact) << '}';
    }
    out << '}';
    if (projectScript) {
        out << R"(,"project_language":)" << jsonString(scene.language == ProjectLanguage::scheme ? "scheme" : "yaml")
            << R"(,"console_open":)" << console.open;
    }
    out << R"(,"msaa_samples":)" << app.msaaSamples << R"(,"msaa_supported":)";
    writeNumbers(out, renderer.msaa.supported());
    if (placingClip && transformMenu) {
        out << R"(,"clip_menu":[)";
        for (size_t i = 0; i < clipChoices.size(); ++i) {
            if (i)
                out << ',';
            out << jsonString(clipChoiceLabel(scene, clipChoices[i], !secondarySelection.empty()));
        }
        out << R"(],"highlighted_clip_row":)" << transformMenu->choiceIndex();
    }
}
} // namespace toyfix
