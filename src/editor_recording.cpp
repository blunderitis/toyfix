#include "editor_session.hpp"

namespace toyfix {

void EditorSession::keepRecording(std::string* kept) {
    if (run->recordingTake()) {
        const auto* take = run->recordedTake();
        if (!take)
            status = "Let the run play before baking";
        else {
            auto recorded = std::make_shared<RecordedClip>();
            for (const auto& [node, track] : take->tracks) {
                const auto& o = scene.objects[node];
                recorded->tracks.emplace(o.bindingName(), track);
            }
            recorded->drivers = take->materials;
            auto before = scene.sequence;
            std::string name;
            for (int i = 1;; ++i) {
                name = "Take_" + std::to_string(i);
                if (!scene.hasClip(name))
                    break;
            }
            const auto firstActor = static_cast<int>(take->tracks.front().first);
            scene.sequence.takes.emplace(name, recorded);
            leaveInteractive();
            history.record(scene.objects, -1, {}, {}, {}, std::move(before));
            selectNode(firstActor, false, false);
            seek(editFrame);
            timelineVisible = true;
            status.clear();
            if (kept)
                *kept = name;
            else
                openToolbarMenu("Kept " + name,
                                {{"Place at playhead | " + std::to_string(scene.start + frame),
                                  [&, name] {
                                      // Placement can fail even though recording succeeded. Keep
                                      // the source selected so it can still be previewed or dragged.
                                      try {
                                          placeClip(name, -1, frame);
                                      } catch (const std::runtime_error& error) {
                                          showClips(name);
                                          status = name + " kept in library | " + error.what();
                                      }
                                  }},
                                 {"Preview take", [&, name] { openSource({name, {}, 0}); }},
                                 {"Keep in library", [&, name] { status = name + " is in the library (O, C)"; }}},
                                false);
        }
        redraw = true;
    } else if (run->recordingRagdoll()) {
        try {
            auto baked = run->bakeRagdoll();
            if (!baked)
                throw std::runtime_error("Click " + run->ragdollNodeName() + " and let it fall before baking");
            auto& object = scene.objects[baked->node];
            history.record(scene.objects);
            object.skin = std::move(baked->skin);
            const auto name = "Skin / " + object.skin->clips[baked->placement.clip].name;
            leaveInteractive();
            selectNode(static_cast<int>(baked->node), false, false);
            showClips(name);
            status = "Baked " + name;
        } catch (const std::exception& error) {
            report(error.what());
        }
        redraw = true;
    }
}

} // namespace toyfix
