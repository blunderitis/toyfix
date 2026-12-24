// Build the toyfix_checks target and run build/clang/toyfix_checks from the repository root.
#include "../src/app_control.hpp"
#include "../src/file_lock.hpp"
#include "../src/interactive_rules.hpp"
#include "../src/scene_history.hpp"
#include "../src/scheme_preview.hpp"
#include "../src/skin.hpp"
#include "../src/spline.hpp"
#include "../src/timeline.hpp"
#include "../src/viewport_camera.hpp"
#include "../src/viewport_edit.hpp"
#include "../src/project_language.hpp"

#include <iostream>
#include <thread>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<class Action>
void rejects(Action action, const char* message) {
    try {
        action();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error(message);
}

void checkScene() {
    Scene scene{};
    scene.objects.resize(1);
    auto& node = scene.objects.front();
    node.poses = {identityMatrix};
    require(node.basePose(100) == identityMatrix, "Constant pose must span every frame");
    node.poses.push_back(identityMatrix);
    rejects([&] { scene.worldPoses(2); }, "Missing pose sample");
    node.poses.clear();
    node.parent = 0;
    rejects([&] { scene.worldPoses(0); }, "Self parent");
    rejects([&] { isSplinePoint(scene, 0); }, "Malformed spline parent");
    node.parent = -1;
    std::vector<Matrix> offsets;
    rejects([&] { scene.worldPoses(0, &offsets); }, "Stale simulation offsets");
    rejects([&] { selectionPivot({}, {}); }, "No selection for pivot");

    scene.clips["Clip"] = {};
    rejects([&] { scene.clipDuration({"Clip", "Target"}); }, "Empty pose clip");
    scene.sequence.takes["Take"] = std::make_shared<RecordedClip>();
    rejects([&] { scene.clipDuration({"Take", ""}); }, "Empty take");
    auto skin = std::make_shared<Skin>();
    skin->bones = 2;
    skin->clips.push_back({"Walk", 24, 1, {identityMatrix}});
    node.skin = skin;
    rejects([&] { skinPalette(node, 0, 24); }, "Missing bone sample");
    skin->weights[0] = {{1, 1}};
    std::vector<Vertex> vertices(1);
    vertices[0].point = 0;
    rejects([&] { deformSkin(*skin, {identityMatrix}, vertices); }, "Invalid bone palette");

    SceneHistory history(nullptr);
    history.record(scene.objects, 0);
    scene.objects.clear();
    Navigation nav{};
    std::string selection = "Old";
    rejects([&] { history.step(scene, nav, selection, false); }, "Stale rename history");
    require(history.canUndo() && scene.objects.empty() && selection == "Old", "Failed undo changed the document");
}

void checkExtents() {
    Scene scene{};
    scene.width = scene.height = 600;
    // Perspective with a 0.1 to 100 depth range.
    const Matrix lens{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1.002f, -1, 0, 0, -.2002f, 0};
    scene.cameras.push_back({identityMatrix, lens});
    auto& vertices = scene.objects.emplace_back().batches.emplace_back().vertices;
    vertices = {{{-2, 0, 0}}, {{2, 0, 0}}, {{0, 1, 0}}};
    Navigation view;
    require(frameSceneExtents(scene, 0, view, 600, 600, 50), "Ordinary frame failed");
    const auto previous = view;
    vertices[0].position[0] = -500;
    vertices[1].position[0] = 500;
    rejects([&] { frameSceneExtents(scene, 0, view, 600, 600, 50); }, "Framed beyond far plane");
    require(previous == view && scene.cameras.front().projection == lens, "Invalid fit changed the view");
}

void checkTimeline() {
    constexpr int bar = 100;
    const int height = timelineHeight + 3 * keyTrackHeight;
    const TrackRows shrunk(height, 3, 1);
    require(!shrunk.hit(bar, keyTrackCenter(bar, 0)), "Stale scroll exposed missing rows");
    const TrackRows rows(height, 2, 3);
    require(rows.hit(bar, keyTrackCenter(bar, 0)) == 2, "Wrong scrolled hit");
    require(!rows.hit(bar, bar) && !rows.hit(bar, keyTrackCenter(bar, 1)), "Hit outside visible rows");
    require(!TrackRows(0, 0, 1).visible(0), "Undersized timeline exposed a row");
}

void checkPhysics(PhysicsEngine engine) {
    Scene scene{};
    scene.end = 20;
    scene.objects.resize(1);
    InteractivePhysics physics(engine, 1);
    require(!physics.canRepose(0) && !physics.canRepose(1), "Missing body was editable");
    rejects([&] { physics.repose(0, identityMatrix); }, "Reposed missing body");
    rejects([&] { physics.hingeAngleDegrees(0); }, "Read missing backend pose");
    rejects([&] { physics.startTake(scene, 0, {}, {0}, {}); }, "Missing recording offset");
    require(!physics.recording(), "Failed recording left a partial take");
    const InteractivePhysics::Take empty{0, 20, {}};
    require(empty.last() == -1, "Empty take has a frame");

    PhysicsCollider box;
    box.size = {1, 1, 1};
    box.push = {1, 0, 0};
    box.body = "static";
    rejects([&] { box.validate(); }, "Static box accepted a push");
    box.body = "switchable";
    box.validate();
    box.body = "dynamic";
    physics.add(scene, 0, 0, true, box);
    if (engine == PhysicsEngine::bullet3) {
        require(physics.canRepose(0), "Valid box not editable");
        rejects([&] { physics.repose(0, Matrix{}); }, "Zero scale pose");
        physics.repose(0, identityMatrix);
    } else {
        require(!physics.canRepose(0), "Unsupported pose editing advertised");
        rejects([&] { physics.repose(0, axisRotation(2, 45)); }, "Silent no-op on unsupported backend");
        rejects([&] { physics.resetRuleBody(0); }, "Silent reset on unsupported backend");
        require(physics.hingeAngleDegrees(0) == 0, "Failed pose changed the box");
    }
    physics.startTake(scene, 0, {identityMatrix}, {0}, {});
    rejects([&] { physics.startTake(scene, 0, {}, {}, {}); }, "Empty recording set");
    require(physics.recording(), "Invalid replacement lost the previous take");
}

void checkRuleFailure() {
    Scene scene{};
    InteractivePhysics physics(PhysicsEngine::bullet3, 0);
    InteractiveSpec spec;
    spec.state["score"] = "0";
    spec.rules.push_back({"setup", {"start", "", "after clock 50; hud Score $score"}});
    spec.rules.push_back({"hit", {"step", "", "add score 1; after clock 100; hud Hit $score; play Jump Box"}});
    bool fail = true;
    InteractiveRules rules(spec, physics, scene, 0, {}, [&](const auto&, const auto&) {
        return [&] {
            if (fail) throw std::runtime_error("Playback failed");
        };
    });
    const auto before = rules.inspect();
    rejects([&] { rules.step(.01f); }, "Rule exception swallowed");
    require(rules.inspect() == before && rules.hud() == "Score 0", "Rule left partial state");
    fail = false;
    rules.step(.01f);
    require(rules.hud() == "Hit 1", "Rule retry failed");
}

void checkFiles() {
    const auto folder = fs::path("build/tmp") / ("checks-" + newWindowId());
    fs::create_directories(folder);
    struct Cleanup {
        fs::path folder;
        ~Cleanup() {
            std::error_code ignored;
            fs::remove_all(folder, ignored);
        }
    } cleanup{folder};
    const auto marker = folder / "test.lock";
    FileLock first(marker);
    require(first.acquired() && !FileLock(marker).acquired(), "Second writer acquired the lock");
#ifdef _WIN32
    std::error_code error;
    require(!fs::remove(marker, error), "Active lock removed");
#endif
    first.release();
    require(FileLock(marker).acquired(), "Failed to release lock");

    const auto scene = folder / "test.toyfix";
    const auto script = scene.string() + ".scm";
    std::ofstream(script, std::ios::binary).write("a\0b", 3);
    rejects([&] { readTextFile(script); }, "Accepted embedded NUL");
    std::ofstream(script) << "(toyfix-on! 'update (lambda (dt) 42))";
    SchemePreview preview(scene, true);
    preview.advance();
    require(preview.active(), "Baseline script failed");
    std::ofstream(script) << std::string(65537, ' ');
    fs::last_write_time(script, fs::last_write_time(script) + std::chrono::seconds(2));
    std::this_thread::sleep_for(std::chrono::milliseconds(275));
    preview.advance();
    require(preview.active() && preview.status().find("64 KiB") != std::string::npos,
            "Oversize reload discarded the live script or accepted a prefix");
}
} // namespace

int main() {
    try {
        checkScene();
        checkTimeline();
        checkExtents();
        for (auto engine : {PhysicsEngine::bullet3, PhysicsEngine::reactphysics3d, PhysicsEngine::qu3e})
            checkPhysics(engine);
        checkRuleFailure();
        checkFiles();
        std::cout << "ToyFix invariant checks passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
