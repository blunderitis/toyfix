#include "timeline.hpp"
#include "preview_state.hpp"
#include "app_control.hpp"
#include "interactive_runtime.hpp"

#include <sstream>
#include <utility>

std::string previewState(const Scene& scene, const fs::path& path, int frame, bool playing,
                         int selected, const Navigation& nav, bool groupSelected, bool dirty, bool packed,
                         const InteractiveRun* run,
                         const std::vector<std::pair<int, bool>>& secondarySelection,
                         const ViewFocus* cameraPivot,
                         const std::function<void(std::ostream&)>& editorFields) {
    if (selected < -1 || (selected >= 0 && size_t(selected) >= scene.objects.size()))
        throw std::runtime_error("Selected node is no longer in the scene");
    const auto* materialFrames = run ? &run->materialFrames : nullptr;
    std::ostringstream json;
    json << "{\"running\":true,\"scene\":" << jsonString(path.u8string())
         << ",\"project_text\":" << jsonString(scene.settings.projectText.u8string())
         << ",\"width\":" << scene.width << ",\"height\":" << scene.height
         << ",\"frame\":" << scene.start + frame << ",\"start_frame\":" << scene.start
         << ",\"end_frame\":" << scene.end << ",\"fps\":" << scene.fps
         << ",\"playing\":" << (playing ? "true" : "false")
         << ",\"packed\":" << (packed ? "true" : "false")
         << ",\"dirty\":" << (dirty ? "true" : "false")
         << ",\"interactive\":" << (run ? "true" : "false")
         << ",\"recording\":" << (run && (run->recordingTake() || run->recordingRagdoll()) ? "true" : "false")
         << ",\"view\":{\"x\":" << nav.x << ",\"y\":" << nav.y << ",\"zoom\":" << nav.zoom << "}"
         << ",\"orbit\":{\"yaw\":" << nav.yaw << ",\"pitch\":" << nav.pitch << "}"
         << ",\"focused_mesh\":";
    if (nav.focus && !nav.focus->node.empty()) json << jsonString(nav.focus->node);
    else json << "null";
    const auto* pivot = scene.inspectionCameraNode() < 0 && nav.focus ? &*nav.focus : cameraPivot;
    if (pivot) {
        const auto& point = pivot->point;
        json << ",\"orbit_pivot\":[" << point[0] << ',' << point[1] << ',' << point[2] << ']';
    }
    if (run && run->physicsEngine()) {
        json << ",\"physics_engine\":" << jsonString(physicsEngineName(*run->physicsEngine()))
             << ",\"sensor_hits\":" << run->sensorHits();
    }
    if (materialFrames && !materialFrames->empty()) {
        json << ",\"driven_material_frames\":{";
        bool first = true;
        for (const auto& [name, sampledFrame] : *materialFrames) {
            if (!first) json << ',';
            first = false;
            json << jsonString(name) << ':' << (sampledFrame.keys ? 0 : scene.start) + sampledFrame.frame;
        }
        json << '}';
    }
    if (run && run->skinOverride()) json << ",\"ragdoll_pose\":true,\"detached_parts\":" << run->detachedParts();
    json << ",\"selected_nodes\":[";
    if (selected >= 0) {
        for (const auto& entry : secondarySelection)
            json << jsonString(scene.objects.at(entry.first).name) << ",";
        json << jsonString(scene.objects[selected].name);
    }
    json << "],\"selected_node\":";
    if (selected < 0) json << "null";
    else json << jsonString(scene.objects[selected].name);
    json << ",\"selected_mesh\":";
    if (selected < 0 || groupSelected || scene.objects[selected].batches.empty()) json << "null";
    else json << jsonString(scene.objects[selected].name);
    json << ",\"selected_group\":";
    if (selected >= 0 && groupSelected) json << jsonString(scene.objects[selected].name);
    else json << "null";
    const auto world = scene.worldPoses(frame, run ? &run->localOffsets : nullptr);
    json << ",\"render_start\":" << scene.start + scene.renderRange.first
         << ",\"render_end\":" << scene.start + scene.renderRange.last;
    json << ",\"current_camera\":" << jsonString(scene.inspectionCameraLabel());
    json << ",\"render_camera\":" << jsonString(scene.renderCameraName(frame));
    json << ",\"camera_cuts\":[";
    bool comma = false;
    for (const auto& [at, name] : scene.cameraCuts) {
        if (std::exchange(comma, true)) json << ',';
        json << "{\"frame\":" << scene.start + at << ",\"camera\":" << jsonString(name) << '}';
    }
    json << "],\"clip_library\":[";
    comma=false;
    for (const auto& entry: scene.clips) {
        if (std::exchange(comma,true)) json << ',';
        json << jsonString(entry.first);
    }
    for (const auto& entry: scene.sequence.materialClips) {
        if (std::exchange(comma,true)) json << ',';
        json << jsonString(entry.first);
    }
    for (const auto& entry: scene.sequence.takes) {
        if (std::exchange(comma,true)) json << ',';
        json << jsonString(entry.first);
    }
    json << "],\"open_clip\":" << (scene.previewClip ? jsonString(scene.previewClip->clip) : "null")
         << ",\"clip_frame\":" << (scene.previewClip ? std::to_string(frame) : "null");
    if (scene.previewClip) {
        auto clip = scene.sequence.materialClips.find(scene.previewClip->clip);
        if (clip != scene.sequence.materialClips.end()) {
            json << ",\"clip_material\":" << jsonString(clip->second.material) << ",\"property_keys\":[";
            bool separate = false;
            for (const auto& [at,values] : clip->second.keys) for (const auto& [property,value] : values) {
                if (std::exchange(separate,true)) json << ',';
                json << "{\"frame\":" << at << ",\"property\":" << jsonString(property) << ",\"values\":[";
                for (int i=0;i<value.components;++i) { if (i) json << ','; json << value.values[i]; }
                json << "]}";
            }
            json << ']';
        }
    }
    const auto strips = timelineStrips(scene);
    json << ",\"animation_rows\":[";
    comma=false;
    if (!run) for (int row : activeAnimationRows(scene,strips,selected,frame)) {
        if (std::exchange(comma,true)) json << ',';
        json << row;
    }
    json << "],\"strips\":[";
    comma=false;
    for(const auto& strip:strips) {
        if(std::exchange(comma,true)) json<<',';
        json<<"{\"name\":"<<jsonString(strip.name)<<",\"first\":"<<scene.start+strip.first
            <<",\"last\":"<<scene.start+strip.last;
        if (!strip.target.empty())
            json<<",\"target\":"<<jsonString(strip.target)<<",\"label\":"<<jsonString(strip.label());
        json<<'}';
    }
    json << "],\"images\":[";
    comma=false;
    for (const auto& [id,file] : scene.images) {
        if (std::exchange(comma,true)) json << ',';
        json << "{\"id\":" << id << ",\"path\":" << jsonString(file.u8string()) << '}';
    }
    json << "],\"palette\":[";
    for (size_t i=0;i<scene.palette.size();++i) {
        if (i) json << ',';
        if (const auto& color = scene.palette[i]) {
            json << '[' << (*color)[0] << ',' << (*color)[1] << ',' << (*color)[2] << ',' << (*color)[3] << ']';
        } else json << "null";
    }
    json << "],\"materials\":[";
    comma = false;
    for (const auto& [name, material] : scene.materials) {
        if (std::exchange(comma, true)) json << ',';
        const auto uses = scene.materialUseCount(name);
        json << "{\"name\":" << jsonString(name) << ",\"mesh_count\":" << uses << ",\"shader\":"
             << jsonString(material.shaderPath.empty() ? "Phong" : material.shaderPath.u8string())
             << ",\"properties\":{";
        bool propertyComma = false;
        for (const auto& [property, value] : material.sampleForSceneFrame(frame, materialFrameOverride(materialFrames, name))) {
            if (std::exchange(propertyComma, true)) json << ',';
            json << jsonString(property) << ":[";
            for (int c = 0; c < value.components; ++c) {
                if (c) json << ',';
                json << value.values[c];
            }
            json << ']';
        }
        json << "}}";
    }
    json << "],\"meshes\":[";
    for (size_t i = 0; i < scene.objects.size(); ++i) {
        if (i) json << ',';
        const auto& object = scene.objects[i];
        json << "{\"name\":" << jsonString(object.name) << ",\"shader\":";
        const auto& shader = object.material.empty() ? object.shaderPath :
            scene.materials.at(object.material).shaderPath;
        if (!shader.empty()) json << jsonString(shader.u8string());
        else json << "null";
        json << ",\"parent\":";
        if (object.parent < 0) json << "null";
        else json << jsonString(scene.objects[object.parent].name);
        json << ",\"kind\":" << jsonString(object.spline ? "spline" : object.isCamera() ? "camera" : object.light ? "light" :
                                                   object.batches.empty() ? "empty" : "mesh");
        if (object.tracking.lookAt >= 0)
            json << ",\"look_at\":" << jsonString(scene.objects[object.tracking.lookAt].name);
        if (object.tracking.follow >= 0)
            json << ",\"follow_position\":" << jsonString(scene.objects[object.tracking.follow].name);
        json << ",\"material\":" << (object.material.empty() ? "null" : jsonString(object.material));
        if (object.light) {
            const auto& light = *object.light;
            constexpr const char* names[]{"point", "directional", "spot", "area"};
            json << ",\"light\":{\"kind\":" << jsonString(names[static_cast<int>(light.kind)])
                 << ",\"color\":[" << light.color[0] << ',' << light.color[1] << ',' << light.color[2]
                 << "],\"intensity\":" << light.intensity << ",\"spot_degrees\":" << light.spotDegrees
                 << ",\"area_size\":[" << light.areaSize[0] << ',' << light.areaSize[1] << "]}";
        }
        if (object.skin) {
            json << ",\"character\":{\"auto_ragdoll\":" << (object.skin->autoRagdoll ? "true" : "false")
                 << ",\"clip\":";
            if (object.skinPlacement) {
                const auto& placement = *object.skinPlacement;
                json << jsonString(object.skin->clips[placement.clip].name)
                     << ",\"first_frame\":" << scene.start + placement.firstFrame
                     << ",\"last_frame\":" << scene.start + placement.lastFrame
                     << ",\"first_sample\":" << placement.firstSample << ",\"last_sample\":" << placement.lastSample
                     << ",\"loop\":" << (placement.loop ? "true" : "false");
            } else json << "null";
            json << ",\"clips\":[";
            for (size_t i = 0; i < object.skin->clips.size(); ++i) {
                if (i) json << ',';
                const auto& clip = object.skin->clips[i];
                json << "{\"name\":" << jsonString(clip.name) << ",\"samples\":" << clip.samples << '}';
            }
            json << "]}";
        }
        json << ",\"has_mesh\":" << (object.batches.empty() ? "false" : "true")
             << ",\"world_position\":[" << world[i][12] << ',' << world[i][13] << ',' << world[i][14]
             << "]}";
    }
    json << ']';
    if (editorFields) editorFields(json);
    json << '}';
    return json.str();
}
