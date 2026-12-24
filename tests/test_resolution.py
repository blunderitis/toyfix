"""Run against the local clang build with python3 tests/test_resolution.py."""
from contextlib import contextmanager
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
import uuid
import zipfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from toyfix_mcp import ToyFix


class LiveProjectTest(unittest.TestCase):
    @contextmanager
    def tracking_shot(self, env=None):
        app = ToyFix(ROOT / "build" / "clang" / ("toyfix.exe" if os.name == "nt" else "toyfix"))
        scratch = ROOT / "build" / "tmp"
        scratch.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=scratch) as directory:
            scene = Path(directory) / "tracking-shot.toyfix"
            for source in (ROOT / "examples").glob(scene.name + "*"):
                shutil.copyfile(source, scene.parent / source.name)

            ident = uuid.uuid4().hex
            process = subprocess.Popen([app.executable, scene, "--disable-save-warning", "--live-id", ident], env=env)
            try:
                deadline = time.monotonic() + 15
                while ident not in app.windows():
                    self.assertIsNone(process.poll(), "Demo closed during startup")
                    self.assertLess(time.monotonic(), deadline, "No live window")
                    time.sleep(.05)
                app.call("attach_window", {"window_id": ident})

                yield app, scene
            finally:
                process.terminate()
                process.wait(timeout=10)
                shutil.rmtree(app.directory / ident, ignore_errors=True)


class LiveAuthoringTest(LiveProjectTest):
    def test_geometry_and_parenting(self):
        with self.tracking_shot() as (app, path):
            def call(tool, **kw):
                return app.call(tool, kw)
            self.assertEqual(call("new_scene")["scene"], "")
            name = call("add_primitive", kind="Box", dimensions=[1, 1, 1])["selected_node"]
            call("rename_node", name=name, new_name="Cab")
            call("set_dimensions", name="Cab", dimensions=[2, 1, 1])
            self.assertEqual(call("get_transform", name="Cab")["size"], [2, 1, 1])
            call("add_empty", name="Child", parent="Cab")
            call("add_empty", name="Root")
            call("set_transform", name="Root", position=[2, 0, 0])
            call("set_parent", name="Cab", parent="Root")
            with self.assertRaisesRegex(RuntimeError, "cycle"):
                call("set_parent", name="Root", parent="Child")
            with self.assertRaisesRegex(RuntimeError, "Save"):
                call("new_scene")
            call("set_smooth_shading", name="Cab", smooth=True)
            data = call("get_mesh_geometry", name="Cab")
            self.assertTrue(data["smooth"])
            self.assertEqual(len(data["vertices"]), 8)
            self.assertEqual(len(data["batches"][0]["faces"]), 6)
            uv = call("get_mesh_uvs", name="Cab")
            self.assertEqual(len(uv["batches"][0]["corners"]), 24)
            call("select_vertices", name="Cab", vertices=[0, 1])
            with self.assertRaisesRegex(RuntimeError, "Unknown vertex"):
                call("transform_vertices", name="Cab", vertices=[0, 200], position=[1, 0, 0])
            call("transform_vertices", name="Cab", position=[0, 1, 0], rotation=[0, 90, 0], scale=[1, 1, 2])
            moved = call("get_mesh_geometry", name="Cab")
            self.assertAlmostEqual(moved["vertices"][0]["position"][0], -1.5)
            self.assertEqual(moved["vertices"][0]["position"][1], .5)
            call("undo")
            self.assertEqual(call("get_mesh_geometry", name="Cab"), data)
            call("redo")
            self.assertEqual(call("get_mesh_geometry", name="Cab"), moved)
            call("set_vertex_positions", name="Cab", vertices=[1, 0], positions=[[0, 1, 0], [1, 0, 0]])
            self.assertEqual(call("get_mesh_uvs", name="Cab"), uv)
            call("leave_vertex_mode")
            call("add_light", name="Light", kind="point", x=1, y=4, z=2, red=1, green=1, blue=1,
                 intensity=1, spot_degrees=45, area_width=1, area_height=1)
            call("set_light", name="Light", color=[1, 0, 0], intensity=3)
            call("set_postprocessing", path=str(ROOT / "examples/looks/notebook.shader"))
            call("set_postprocessing", path=None)
            saved = str(path.parent / "Test.toyfix")
            call("save_scene_as", path=saved)
            opened = call("open_scene", path=saved)
            nodes = {m["name"]: m for m in opened["meshes"]}
            self.assertEqual(nodes["Cab"]["parent"], "Root")
            self.assertEqual(nodes["Child"]["world_position"], [0, 0, 0])
            self.assertEqual(nodes["Light"]["light"]["intensity"], 3)
            self.assertEqual(call("get_mesh_geometry", name="Cab")["vertices"][0]["position"], [1, 0, 0])

    def test_timeline_and_captures(self):
        with self.tracking_shot() as (app, path):
            def call(tool, **kw):
                return app.call(tool, kw)
            call("new_scene")
            node = call("add_primitive", kind="Box", dimensions=[1, 1, 1])["selected_node"]
            call("create_clip", name="Jump")
            for frame in [0, 4, 8]:
                call("key_clip_pose", clip="Jump", frame=frame, translate=[0, frame, 0],
                     rotate=[0, 0, 0], scale=[1, 1, 1])
            call("set_key_interpolation", clip="Jump", frame=0, interpolation="hold")
            with self.assertRaisesRegex(RuntimeError, "order"):
                call("move_pose_key", clip="Jump", frame=4, to=8)
            call("move_pose_key", clip="Jump", frame=4, to=5)
            call("remove_pose_key", clip="Jump", frame=8)
            call("close_clip")
            call("place_clip", clip="Jump", node=node, frame=1)
            self.assertFalse(call("remove_placement", index=0)["strips"])
            call("set_render_range", start=2, end=20)
            call("add_spline", name="Path", points=[[0, 0, 0], [1, 0, 0]])
            call("add_spline_point", name="Path", point_name="Finish", position=[3, 0, 0])
            call("set_spline_point", name="Path", index=1, position=[2, 1, 0])
            self.assertEqual(call("get_spline_points", name="Path")["points"][1]["position"], [2, 1, 0])
            args = dict(spline="Path", target=node, start=2, end=20, track_location=True, track_rotation=True)
            self.assertTrue(call("preview_spline", **args)["spline_preview"])
            self.assertTrue(call("capture_viewport")["png"].startswith("iVBOR"))
            call("end_spline_preview")
            call("bake_spline", **args)
            call("add_camera", name="Shot")
            self.assertTrue(call("capture_render")["png"].startswith("iVBOR"))
            saved = str(path.parent / "Shot.toyfix")
            call("save_scene_as", path=saved)
            self.assertEqual(call("open_scene", path=saved)["render_end"], 20)
            keys = call("get_pose_keys", clip="Jump")["keys"]
            self.assertEqual([k["frame"] for k in keys], [0, 5])
            self.assertEqual(keys[0]["interpolation"], "hold")

    def test_paused_recording(self):
        with self.tracking_shot() as (app, path):
            def call(tool, **kw):
                return app.call(tool, kw)
            call("new_scene")
            box = call("add_primitive", kind="Box", dimensions=[1, 1, 1])["selected_node"]
            call("set_transform", name=box, position=[0, 3, 0])
            call("set_body", name=box, body="dynamic", shape="box", size=[1, 1, 1], push=[1, 0, 0])
            actor = call("add_primitive", kind="Box", dimensions=[.5, .5, .5])["selected_node"]
            call("create_clip", name="Recoil")
            call("key_clip_pose", clip="Recoil", frame=12, translate=[1, 0, 0], rotate=[0, 0, 0], scale=[1, 1, 1])
            call("close_clip")
            call("set_tap_clip", name=actor, target=actor, clip="Recoil")
            call("set_simulation_speed", speed=.5)
            self.assertEqual(call("get_physics_world")["speed"], .5)
            call("start_interactive", record=True, paused=True)
            call("tap_node", name=box)
            call("tap_node", name=actor)
            state = call("step_interactive", steps=12)
            self.assertGreater(state["meshes"][1]["world_position"][0], .1)
            self.assertLess(state["meshes"][1]["world_position"][0], 1)
            self.assertTrue(state["paused"])
            self.assertGreater(state["recorded_frames"], 1)
            self.assertLess(state["meshes"][0]["world_position"][1], 3)
            with self.assertRaisesRegex(RuntimeError, "discard"):
                call("restart_interactive")
            with self.assertRaisesRegex(RuntimeError, "discard"):
                call("stop_interactive")
            self.assertTrue(call("restart_interactive", discard_recording=True)["paused"])
            call("step_interactive", steps=32)
            kept = call("stop_interactive", recording="keep")
            self.assertFalse(kept["interactive"])
            self.assertIn(kept["kept_take"], kept["clip_library"])
            sample = call("get_take", name=kept["kept_take"], sample=1)
            self.assertGreater(sample["samples"], 1)
            self.assertIn(box, [node["name"] for node in sample["nodes"]])
            self.assertEqual(len(sample["nodes"][0]["matrix"]), 16)
            with self.assertRaisesRegex(RuntimeError, "outside"):
                call("get_take", name=kept["kept_take"], sample=sample["samples"])
            placed = call("place_clip", clip=kept["kept_take"], node=None, frame=1)
            self.assertTrue(placed["strips"])
            call("remove_placement", index=0)
            call("start_interactive", record=True, paused=True)
            self.assertFalse(call("pause_interactive", paused=False)["paused"])
            call("pause_interactive", paused=True)
            self.assertEqual(call("stop_interactive", recording="discard")["clip_library"], kept["clip_library"])


class AnimationSourceTest(LiveProjectTest):
    def test_recorded_pose_and_material_have_independent_sources(self):
        with self.tracking_shot() as (app, scene):
            example = ROOT / "examples" / "chrome-duel"
            for source in example.glob("chrome-duel-take.toyfix*"):
                shutil.copyfile(source, scene.parent / source.name)
            app.call("open_scene", {"path": str(scene.parent / "chrome-duel-take.toyfix")})
            node = "gearbox"  # The take still uses its original Box_41 binding.
            app.call("select_mesh", {"name": node})
            before = app.call("set_frame", {"frame": 32})
            self.assertEqual(before["animation_rows"], [0])
            self.assertEqual(before["strips"][0]["name"], "Take_1")
            pose = app.call("get_transform", {"name": node})
            self.assertIn("Take_1", pose["read_only_reason"])
            with self.assertRaisesRegex(RuntimeError, "Take_1"):
                app.call("set_transform", {"name": node, "position": [1, 2, 3]})
            self.assertEqual(app.call("get_transform", {"name": node}), pose)
            with self.assertRaisesRegex(RuntimeError, "Take_1 controls rotation"):
                app.call("rotate_node", {"name": node, "axis": "x", "degrees": 90})
            self.assertEqual(app.call("get_state", {}), before)

            app.call("create_material", {"name": "Signal"})
            app.call("assign_material", {"mesh": node, "material": "Signal"})
            app.call("create_material_clip", {"name": "Flash", "material": "Signal"})
            app.call("key_material_property", {"material": "Signal", "frame": 0,
                                               "property": "baseColor", "values": [1, 0, 0]})
            app.call("close_clip", {})
            app.call("place_clip", {"clip": "Flash", "node": None, "frame": 35})
            for frame, rows in [(34, [0]), (35, [0, 1]), (60, [0, 1])]:
                self.assertEqual(app.call("set_frame", {"frame": frame})["animation_rows"], rows)
            preview = app.call("open_clip", {"name": "Take_1"})
            self.assertEqual(preview["animation_rows"], [])
            self.assertEqual(preview["clip_frame"], 0)
            movie = app.call("close_clip", {})
            self.assertEqual(movie["frame"], 60)
            self.assertEqual(movie["animation_rows"], [0, 1])


class CameraNavigationTest(LiveProjectTest):
    def test_vertex_pivot_preserves_view_and_origin_preserves_children(self):
        with self.tracking_shot() as (app, scene):
            project = scene.parent / "Pivot.toyfix"
            shutil.copyfile(ROOT / "examples" / "empty.toyfix", project)
            app.call("open_scene", {"path": str(project)})
            box = dict(kind="Box", dimensions=[1, 1, 1])
            node = app.call("add_primitive", box)["selected_node"]
            app.call("set_transform", dict(name=node, position=[.5, 0, 0], rotation=[0, 0, 90], scale=[2, 1, 1]))
            child = app.call("add_primitive", dict(box, parent=node))["selected_node"]
            app.call("set_transform", dict(name=child, position=[1, 0, 0]))
            app.call("focus_view", dict(name=node))
            app.call("orbit_view", dict(yaw=20, pitch=10))
            app.call("set_view", dict(x=.3, y=-.2, zoom=1.3))

            def camera(name):
                app.call("add_camera", dict(name=name))
                return app.call("get_transform", dict(name=name))

            def near(actual, expected):
                for a, b in zip(actual, expected):
                    self.assertAlmostEqual(a, b, places=4)

            before = camera("Before")
            args = dict(name=node, vertices=[5, 6])
            pivot = app.call("set_vertex_pivot", dict(args, target="orbit"))
            near(pivot["orbit_pivot"], [0, 0, .5])
            after = camera("After")
            for part in ("position", "rotation", "scale"):
                near(after[part], before[part])
            app.call("inspect_camera", dict(name="After"))
            app.call("set_vertex_pivot", dict(args, target="orbit"))
            self.assertEqual(app.call("get_transform", dict(name="After")), after)
            app.call("inspect_camera", dict(name=None))
            with self.assertRaisesRegex(RuntimeError, "Unknown vertex"):
                app.call("set_vertex_pivot", dict(name=node, target="origin", vertices=[1, 999]))
            result = app.call("set_vertex_pivot", dict(args, target="origin"))
            poses = {m["name"]: m["world_position"] for m in result["meshes"]}
            near(poses[node], [0, 0, .5])
            near(poses[child], [.5, 2, 0])
            app.call("save_scene", {})
            opened = app.call("open_scene", dict(path=str(project)))
            near(opened["orbit_pivot"], [0, 0, .5])
            corner = app.call("set_vertex_pivot", dict(name=node, target="orbit", vertices=[6]))
            near(corner["orbit_pivot"], [0, 1, .5])

    def test_deletion_preserves_view_with_anonymous_and_named_pivots(self):
        with self.tracking_shot() as (app, scene):
            project = scene.parent / "Delete.toyfix"
            shutil.copyfile(ROOT / "examples" / "empty.toyfix", project)
            app.call("open_scene", {"path": str(project)})
            app.call("reset_view", {})

            def box(x):
                name = app.call("add_primitive", {"kind": "Box", "dimensions": [1, 1, 1]})["selected_node"]
                app.call("set_transform", {"name": name, "position": [x, 0, 0]})
                return name

            def camera_pose(name):
                # The reported pan, zoom and angles alone cannot detect a lost pivot.
                app.call("add_camera", {"name": name})
                pose = app.call("get_transform", {"name": name})
                return pose["position"], pose["rotation"]

            first = box(-1)
            box(2)
            app.call("orbit_view", {"yaw": 28, "pitch": 12})
            app.call("set_view", {"x": .1, "y": -.2, "zoom": .65})
            before = camera_pose("Before")
            distant = box(30)
            app.call("remove_mesh", {"name": distant})
            self.assertEqual(camera_pose("After"), before)

            app.call("focus_view", {"name": first})
            focused = camera_pose("Focused")
            result = app.call("remove_mesh", {"name": first})
            self.assertIsNone(result["focused_mesh"])
            self.assertEqual(camera_pose("Detached"), focused)
            app.call("save_scene", {})
            app.call("open_scene", {"path": str(project)})
            self.assertEqual(camera_pose("Reopened"), focused)

    def test_perspective_zoom_moves_camera_and_preserves_lens(self):
        with self.tracking_shot() as (app, scene):
            project = scene.parent / "Dolly.toyfix"
            shutil.copyfile(ROOT / "examples" / "empty.toyfix", project)
            app.call("open_scene", {"path": str(project)})
            app.call("reset_view", {})
            def position(name):
                return app.call("get_transform", {"name": name})["position"]

            app.call("add_camera", {"name": "Original"})
            start = position("Original")
            app.call("set_view", {"zoom": 2, "x": 0, "y": 0})
            app.call("add_camera", {"name": "Closer"})
            # The empty scene looks slightly above the origin. A centered
            # dolly halves eye-space depth while preserving lateral offsets.
            view = list(map(float, project.read_text().splitlines()[2].split()))
            for i, new in enumerate(position("Closer")):
                self.assertAlmostEqual(new, start[i] + view[4*i+2] * view[14] / 2, places=5)

            app.call("inspect_camera", {"name": "Closer"})
            app.call("set_view", {"zoom": 0.5, "x": 0, "y": 0})
            for old, new in zip(start, position("Closer")):
                self.assertAlmostEqual(new, old, places=5)
            app.call("save_scene", {})
            lenses = [list(map(float, row.split()[2:])) for row in project.read_text().splitlines()
                      if row.split()[1:2] == ["c"]]
            self.assertEqual(len(lenses), 2)
            self.assertEqual(lenses[0], lenses[1])
            app.call("open_scene", {"path": str(project)})
            for old, new in zip(start, position("Closer")):
                self.assertAlmostEqual(new, old, places=5)


class GridTest(LiveProjectTest):
    def test_grid_is_per_project_and_preserves_selection(self):
        with self.tracking_shot() as (app, scene):
            old = app.call("get_grid", {})
            self.assertEqual((old["preset"], old["visible"], old["width"]), ("origin", True, 0))
            before = app.call("select_mesh", {"name": "Beacon"})
            for name, size in [("room", (6, 4)), ("loft", (16, 10))]:
                updated = app.call("set_grid", dict(preset=name, center=[-2.25, 1, 3],
                                                    vertices=True, origins=True, intersections=True))
                self.assertEqual((updated["width"], updated["depth"]), size)
            saved = app.call("set_grid", {"visible": False, "origins": False})
            self.assertFalse(saved["visible"])
            self.assertTrue(saved["intersections"])
            self.assertTrue(saved["vertices"])
            self.assertFalse(saved["origins"])
            after = app.call("get_state", {})
            self.assertEqual(before["selected_nodes"], after["selected_nodes"])
            self.assertEqual(before["meshes"], after["meshes"])
            self.assertTrue(after["dirty"])
            app.call("save_scene", {})
            app.call("open_scene", {"path": str(scene)})
            self.assertEqual(app.call("get_grid", {}), saved)


class ObjectEditingTest(LiveProjectTest):
    def test_edit_selected_body_properties(self):
        with self.tracking_shot() as (app, _):
            names = []
            for i, body in enumerate(("static", "dynamic")):
                size = [1, i+1, 1]
                name = app.call("add_primitive", dict(kind="Box", dimensions=size))["selected_node"]
                app.call("set_body", dict(name=name, body=body, shape="box", size=size,
                                          friction=.25+i*.5, bounce=.1+i*.1, density=i+1))
                names.append(name)
            selection = app.call("toggle_selection", dict(name=names[0]))["selected_nodes"]

            def bodies():
                return [app.call("get_body", dict(name=n)) for n in names]

            original = bodies()
            result = app.call("set_body_properties", dict(bounce=.95))
            self.assertEqual(result["selected_nodes"], selection)
            self.assertEqual(bodies(), [dict(b, bounce=.95) for b in original])
            with self.assertRaises(RuntimeError):
                app.call("set_body_properties", dict(bounce=.2, friction=2))
            self.assertEqual(bodies(), [dict(b, bounce=.95) for b in original])
            plain = app.call("add_primitive", dict(kind="Box", dimensions=[1,1,1]))["selected_node"]
            app.call("toggle_selection", dict(name=names[0]))
            with self.assertRaisesRegex(RuntimeError, plain):
                app.call("set_body_properties", dict(density=4))
            self.assertEqual(bodies(), [dict(b, bounce=.95) for b in original])

    def test_selection_transform_uses_one_world_pivot_and_moves_descendants_once(self):
        with self.tracking_shot() as (app, _):
            box = dict(kind="Box", dimensions=[1, 1, 1])
            parent = app.call("add_primitive", box)["selected_node"]
            app.call("set_transform", dict(name=parent, rotation=[0, 0, 90]))
            child = app.call("add_primitive", dict(box, parent=parent))["selected_node"]
            app.call("set_transform", dict(name=child, position=[0, 1, 0]))
            other = app.call("add_primitive", box)["selected_node"]
            app.call("set_transform", dict(name=other, position=[1, 0, 0]))
            selection = app.call("toggle_selection", dict(name=child))["selected_nodes"]

            def check(state, expected):
                for mesh, point in zip(state["meshes"][-3:], expected):
                    for actual, value in zip(mesh["world_position"], point):
                        self.assertAlmostEqual(actual, value, places=4)

            moved = app.call("transform_selection", dict(position=[3, 0, 0], rotation=[0, 0, 90], scale=[2, 2, 2]))
            self.assertEqual(moved["selected_nodes"], selection)
            self.assertEqual(moved["selected_node"], child)
            check(moved, [(0, 0, 0), (3, -2, 0), (3, 2, 0)])
            for name in (child, other):
                self.assertEqual(app.call("get_transform", dict(name=name))["scale"], [2, 2, 2])
            app.call("toggle_selection", dict(name=parent))
            local = app.call("get_transform", dict(name=child))
            translated = app.call("transform_selection", dict(position=[1, 0, 0]))
            check(translated, [(1, 0, 0), (4, -2, 0), (4, 2, 0)])
            self.assertEqual(app.call("get_transform", dict(name=child)), local)
            with self.assertRaisesRegex(RuntimeError, "positive"):
                app.call("transform_selection", dict(position=[1, 1, 1], scale=[1, 0, 1]))
            self.assertEqual(app.call("get_state", {})["meshes"], translated["meshes"])

    def test_first_light_tip_belongs_to_the_current_project(self):
        with self.tracking_shot() as (app, scene):
            light = dict(kind="point", x=1, y=2, z=2, red=1, green=1, blue=1, intensity=1,
                         spot_degrees=45, area_width=1, area_height=1)
            first = app.call("add_light", dict(light, name="KeyLight"))
            self.assertIn("default Phong light", first["recent_messages"][0])
            self.assertIn("Intensity", first["recent_messages"][0])
            second = app.call("add_light", dict(light, name="RimLight"))
            self.assertEqual(second["recent_messages"], first["recent_messages"])
            app.call("save_scene", {})
            app.call("open_scene", {"path": str(scene)})
            self.assertEqual(app.call("get_state", {})["recent_messages"], [])

    def test_absolute_transform_in_parent_space(self):
        with self.tracking_shot() as (app, scene):
            box = {"kind": "Box", "dimensions": [2, 4, 6]}
            parent = app.call("add_primitive", box)["selected_node"]
            app.call("set_transform", dict(name=parent, position=[2, 3, 0], rotation=[0, 0, 90]))
            child = app.call("add_primitive", dict(box, parent=parent))["selected_node"]
            args = dict(name=child, position=[1, 0, 0], rotation=[20, -40, 60], scale=[2, .5, 1])
            pose = app.call("set_transform", args)
            self.assertEqual(pose["parent"], parent)
            self.assertEqual(pose["position"], args["position"])
            self.assertEqual(pose["read_only_reason"], "")
            for key, expected in [("size", [4, 2, 6]), ("rotation", args["rotation"])]:
                for a, b in zip(pose[key], expected):
                    self.assertAlmostEqual(a, b, places=4)
            world = app.call("get_state", {})["meshes"][-1]["world_position"]
            for a, b in zip(world, [2, 4, 0]):
                self.assertAlmostEqual(a, b, places=4)
            with self.assertRaisesRegex(RuntimeError, "positive"):
                app.call("set_transform", dict(name=child, position=[7, 0, 0], scale=[1, 0, 1]))
            self.assertEqual(app.call("get_transform", {"name": child}), pose)
            moved = app.call("set_transform", dict(name=child, position=[-2, 0, 0]))
            self.assertEqual(moved["rotation"], pose["rotation"])
            self.assertEqual(moved["size"], pose["size"])
            app.call("save_scene", {})
            app.call("open_scene", {"path": str(scene)})
            self.assertEqual(app.call("get_transform", {"name": child}), moved)

    def test_apply_scale_keeps_geometry_and_child_and_allows_physics(self):
        with self.tracking_shot() as (app, scene):
            box = {"kind": "Box", "dimensions": [2, 1, 3]}
            name = app.call("add_primitive", box)["selected_node"]
            child = app.call("add_primitive", dict(box, parent=name))["selected_node"]
            app.call("set_transform", dict(name=child, position=[2, 1, 0]))
            original = app.call("set_transform", dict(name=name, position=[3, 1, 2],
                                                       rotation=[0, 0, 90], scale=[3, 2, .5]))
            collider = dict(name=name, body="static", shape="box", size=original["size"])
            with self.assertRaisesRegex(RuntimeError, "scale or shear"):
                app.call("set_body", collider)
            before = app.call("get_state", {})["meshes"][-1]
            pose = app.call("apply_transform", dict(name=name, part="scale"))
            self.assertEqual(pose["scale"], [1, 1, 1])
            for field in ("size", "position", "rotation"):
                self.assertEqual(pose[field], original[field])
            after = app.call("get_state", {})
            self.assertEqual(after["selected_node"], child)
            self.assertEqual(after["meshes"][-1]["world_position"], before["world_position"])
            self.assertEqual(app.call("set_body", collider)["size"], [6, 2, 1.5])
            with self.assertRaisesRegex(RuntimeError, "physics body"):
                app.call("apply_transform", dict(name=name, part="all"))
            app.call("save_scene", {})
            app.call("open_scene", {"path": str(scene)})
            self.assertEqual(app.call("get_transform", {"name": name}), pose)

    def test_apply_transform_rolls_back_if_a_child_has_a_future_clip(self):
        with self.tracking_shot() as (app, _):
            box = {"kind": "Box", "dimensions": [1, 1, 1]}
            parent = app.call("add_primitive", box)["selected_node"]
            app.call("set_transform", dict(name=parent, scale=[2, 1, 1]))
            first = app.call("add_primitive", dict(box, parent=parent))["selected_node"]
            last = app.call("add_primitive", dict(box, parent=parent))["selected_node"]
            app.call("create_clip", {"name": "later"})
            app.call("key_clip_pose", {"clip": "later", "frame": 4, "translate": [1, 0, 0],
                                       "rotate": [0, 0, 0], "scale": [1, 1, 1]})
            app.call("close_clip", {})
            app.call("place_clip", {"clip": "later", "node": last, "frame": 15})
            app.call("set_frame", {"frame": 1})
            before = app.call("get_transform", {"name": first})
            with self.assertRaisesRegex(RuntimeError, "transform clip"):
                app.call("apply_transform", dict(name=parent, part="scale"))
            self.assertEqual(app.call("get_transform", {"name": first}), before)
            self.assertEqual(app.call("get_transform", {"name": parent})["scale"], [2, 1, 1])

    def test_apply_transform_components(self):
        with self.tracking_shot() as (app, _):
            for part in ("rotation", "rotation_scale", "location", "all"):
                name = app.call("add_primitive", {"kind": "Box", "dimensions": [2, 1, 1]})["selected_node"]
                app.call("set_transform", dict(name=name, position=[2, 4, 1],
                                               rotation=[0, 0, 90], scale=[2, 3, 1]))
                pose = app.call("apply_transform", dict(name=name, part=part))
                self.assertEqual(pose["position"], [0, 0, 0] if part in ("location", "all") else [2, 4, 1])
                self.assertEqual(pose["scale"], [1, 1, 1] if part in ("rotation_scale", "all") else [2, 3, 1])
                self.assertAlmostEqual(pose["rotation"][2], 90 if part == "location" else 0, places=4)
                for value, expected in zip(pose["size"], [4, 3, 1] if part == "location" else [3, 4, 1]):
                    self.assertAlmostEqual(value, expected, places=4)

    def test_explicit_parent_and_clear_keep_world_pose(self):
        with self.tracking_shot() as (app, _):
            box = {"kind": "Box", "dimensions": [1, 1, 1]}
            parent = app.call("add_primitive", box)["selected_nodes"][0]
            app.call("rotate_node", {"name": parent, "axis": "z", "degrees": 90})
            root = app.call("add_primitive", box)["meshes"][-1]
            self.assertIsNone(root["parent"])
            child = app.call("add_primitive", dict(box, parent=parent))["meshes"][-1]
            self.assertEqual(child["parent"], parent)
            copy = app.call("duplicate_mesh", {"offset": [2, 0, 0]})["meshes"][-1]
            self.assertEqual(copy["parent"], parent)
            self.assertAlmostEqual(copy["world_position"][1], 2, places=5)
            detached = app.call("clear_parent", {"name": copy["name"]})["meshes"][-1]
            self.assertIsNone(detached["parent"])
            self.assertEqual(detached["world_position"], copy["world_position"])
            app.call("rotate_node", {"name": parent, "axis": "z", "degrees": 90})
            self.assertEqual(app.call("get_state", {})["meshes"][-1], detached)

    def test_selection_and_domino_duplicates(self):
        with self.tracking_shot() as (app, scene):
            size = [.22, 1.4, .8]
            tile = app.call("add_primitive", {"kind": "Box", "dimensions": size})["selected_nodes"][0]
            app.call("create_material", {"name": "Tangerine"})
            app.call("assign_material", {"mesh": tile, "material": "Tangerine"})
            body = {"body": "dynamic", "shape": "box", "size": size, "friction": .46}
            app.call("set_body", dict(body, name=tile))
            copy = app.call("duplicate_mesh", {"offset": [.7, 0, 0]})["selected_nodes"][0]
            for _ in range(6):
                app.call("repeat_duplicate", {})
            last = app.call("get_state", {})["selected_nodes"][0]
            for name, expected in [(tile, [last, tile]), (copy, [last, tile, copy]),
                                   (tile, [last, copy]), (copy, [last])]:
                self.assertEqual(app.call("toggle_selection", {"name": name})["selected_nodes"], expected)
            self.assertEqual(app.call("select_mesh", {"name": tile})["selected_nodes"], [tile])
            app.call("set_body", dict(body, name=tile, push=[1.5, 0, 0]))
            app.call("save_scene", {})
            reopened = app.call("open_scene", {"path": str(scene)})
            self.assertEqual(reopened["selected_nodes"], [tile])
            row = reopened["meshes"][-8:]
            self.assertEqual(len({node["name"] for node in row}), 8)
            for i, node in enumerate(row):
                self.assertAlmostEqual(node["world_position"][0], .7 * i, places=5)
                self.assertIsNone(node["parent"])
                self.assertEqual(node["material"], "Tangerine")
                settings = app.call("get_body", {"name": node["name"]})
                for field, value in body.items():
                    self.assertEqual(settings[field], value)
                self.assertEqual(settings["push"], [1.5 if i == 0 else 0, 0, 0])


@unittest.skipUnless(sys.platform.startswith("linux"), "Isolate SDL preferences through XDG_DATA_HOME")
class RecoveryTest(LiveProjectTest):
    def test_checkpoint_is_private_and_retired_on_save_or_clean_state(self):
        def wait_for(condition):
            deadline = time.monotonic() + 10
            while not condition():
                self.assertLess(time.monotonic(), deadline, "Recovery state did not settle")
                time.sleep(.05)

        root = ROOT / "build" / "tmp"
        root.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=root) as folder:
            env = dict(os.environ, XDG_DATA_HOME=folder)
            with self.tracking_shot(env) as (app, scene):
                def drafts():
                    return list(Path(folder).glob("ToyFix/ToyFix/recovery/*/*.toyfix"))

                original = scene.read_bytes()
                frame = app.call("get_state", {})["frame"]
                app.call("set_frame", {"frame": frame + 1})
                wait_for(drafts)
                app.call("set_frame", {"frame": frame})
                wait_for(lambda: not drafts())

                app.call("add_camera", {"name": "UnsavedCamera"})
                wait_for(drafts)
                self.assertTrue(app.call("get_state", {})["dirty"])
                self.assertEqual(scene.read_bytes(), original)
                with zipfile.ZipFile(drafts()[0]) as archive:
                    self.assertIsNone(archive.testzip())
                    self.assertIn(b"UnsavedCamera", archive.read("scene.toyfix"))
                app.call("save_scene", {})
                self.assertFalse(drafts())
                self.assertFalse(zipfile.is_zipfile(scene))
                self.assertIn(b"UnsavedCamera", scene.read_bytes())


class UnpackedProjectTest(LiveProjectTest):
    def test_interrupted_save_recovers_only_before_main_scene_replacement(self):
        with self.tracking_shot() as (app, scene):
            project = scene.parent / "Interrupted.toyfix"
            shutil.copyfile(scene, project)
            animation = Path(str(project) + ".animation.yaml")
            original = Path(str(scene) + ".animation.yaml").read_bytes()
            material = Path(str(project) + ".mat")
            marker = Path(str(project) + ".saving")

            for committed in (False, True):
                token = uuid.uuid4().hex
                pending = Path(f"{project}.{token}.pending")
                if not committed:
                    shutil.copyfile(project, pending)
                shutil.copyfile(project, str(pending) + ".backup")
                Path(str(pending) + ".animation.yaml.backup").write_bytes(original)
                edited = original + b"\n"
                animation.write_bytes(edited)
                contents = b"TOYFIX_MATERIALS 1\n"
                material.write_bytes(contents)
                marker.write_text(f"TOYFIX_SAVE 1 {token}\n.animation.yaml 1 {zlib.crc32(edited)}\n"
                                  f".mat 0 {zlib.crc32(contents)}\n")
                if not committed:
                    material.write_bytes(contents.lower())
                    with self.assertRaisesRegex(RuntimeError, "File changed after save"):
                        app.call("open_scene", {"path": str(project)})
                    self.assertEqual(animation.read_bytes(), edited)
                    self.assertEqual(material.read_bytes(), contents.lower())
                    material.write_bytes(contents)
                app.call("open_scene", {"path": str(project)})
                self.assertEqual(animation.read_bytes(), edited if committed else original)
                self.assertEqual(material.exists(), committed)
                self.assertFalse(marker.exists())
                self.assertFalse(list(scene.parent.glob("*.pending*")))
                app.call("open_scene", {"path": str(scene)})


class PackedProjectTest(LiveProjectTest):
    def test_move_resave_and_unpack(self):
        with self.tracking_shot() as (app, scene):
            app.call("select_mesh", {"name": "Cart"})
            app.call("set_frame", {"frame": 32})
            self.assertFalse(app.call("save_scene", {})["packed"])
            self.assertFalse(zipfile.is_zipfile(scene))
            original = scene.read_bytes()
            notes = scene.parent / "Grüße.txt"
            notes.write_text("Portable notes", encoding="utf-8")
            app.call("set_project_notes", {"path": str(notes)})
            folder = scene.parent / "portable"
            folder.mkdir()
            project = folder / "Cart.toyfix"
            saved = app.call("save_scene_as", {"path": str(project)})
            self.assertTrue(saved["packed"])
            self.assertFalse(saved["dirty"])
            self.assertEqual(list(folder.iterdir()), [project])
            self.assertEqual(original, scene.read_bytes())
            with zipfile.ZipFile(project) as archive:
                self.assertIsNone(archive.testzip())
                entries = set(archive.namelist())
                self.assertIn("scene.toyfix.animation.yaml", entries)
                self.assertIn("scene.toyfix", entries)
            notes.unlink()
            app.call("set_grid", {"preset": "loft"})
            app.call("save_scene", {})
            with zipfile.ZipFile(project) as archive:
                self.assertEqual(entries, set(archive.namelist()))
            moved = project.rename(folder / "Köln.toyfix")
            app.call("open_scene", {"path": str(moved)})
            loaded = app.call("get_state", {})
            self.assertEqual(loaded["scene"], str(moved))
            self.assertEqual((loaded["selected_node"], loaded["frame"]), ("Cart", 32))
            self.assertEqual(app.call("get_grid", {})["preset"], "loft")
            self.assertEqual(Path(loaded["project_text"]).read_text(), "Portable notes")
            copy = Path(app.call("collect_project", {"directory": str(folder)})["scene"])
            self.assertEqual(app.call("get_state", {})["scene"], str(moved))
            self.assertFalse(zipfile.is_zipfile(copy))
            unloaded = app.call("open_scene", {"path": str(copy)})
            self.assertEqual(Path(unloaded["project_text"]).read_text(), "Portable notes")
            self.assertFalse(app.call("get_state", {})["packed"])

    def test_render_after_save_as_and_preserve_script(self):
        with self.tracking_shot() as (app, scene):
            for source, suffix in [
                (ROOT / "examples/zombie.toyfix", ".inter"),
                (ROOT / "examples/inspection-gate/scheme/gate.toyfix", ".inter.scm"),
                (ROOT / "examples/inspection-gate/yaml/gate.toyfix", ".inter.yaml"),
            ]:
                app.call("open_scene", {"path": str(source)})
                project = scene.parent / (source.parent.name + ".toyfix")
                app.call("save_scene_as", {"path": str(project)})
                # The next draw must still find textures under their new paths.
                app.call("set_frame", {"frame": 2})
                app.call("save_scene", {})
                with zipfile.ZipFile(project) as archive:
                    script = archive.read("scene.toyfix" + suffix)
                    if suffix != ".inter":
                        self.assertEqual(script, Path(str(source) + suffix).read_bytes())
                    else:
                        self.assertTrue(script)
                        self.assertTrue(any(name.endswith(".ppm") for name in archive.namelist()))
                app.call("open_scene", {"path": str(project)})
                self.assertTrue(app.call("get_state", {})["packed"])
            app.call("open_scene", {"path": str(scene)})

    def test_failed_save_keeps_last_archive_and_live_edits(self):
        with self.tracking_shot() as (app, scene):
            folder = scene.parent / "saves"
            folder.mkdir()
            project = folder / "Cart.toyfix"
            app.call("save_scene_as", {"path": str(project)})
            original = project.read_bytes()
            notes = scene.parent / "notes.txt"
            notes.write_text("New notes")
            app.call("set_project_notes", {"path": str(notes)})
            notes.unlink()
            with self.assertRaises(RuntimeError):
                app.call("save_scene", {})
            self.assertTrue(app.call("get_state", {})["dirty"])
            self.assertEqual(list(folder.iterdir()), [project])
            self.assertEqual(project.read_bytes(), original)
            notes.write_text("Restored")
            app.call("save_scene", {})
            self.assertEqual(Path(app.call("open_scene", {"path": str(project)})["project_text"]).read_text(),
                             "Restored")
            app.call("open_scene", {"path": str(scene)})

    def test_damaged_image_keeps_last_archive_and_can_be_retried(self):
        with self.tracking_shot() as (app, scene):
            archive = scene.parent / "Images.toyfix"
            app.call("save_scene_as", {"path": str(archive)})
            original = archive.read_bytes()
            image = scene.parent / "Attached.ppm"
            header = b"P6\n1 1\n255\n"
            valid = header + b"\xff\0\0"
            image.write_bytes(valid)
            app.call("register_image", {"path": str(image)})
            image.write_bytes(header)  # Valid dimensions, missing pixels.
            with self.assertRaisesRegex(RuntimeError, "Attached.ppm"):
                app.call("save_scene", {})
            self.assertTrue(app.call("get_state", {})["dirty"])
            self.assertEqual(archive.read_bytes(), original)
            image.write_bytes(valid)
            app.call("save_scene", {})
            image.unlink()
            self.assertTrue(app.call("open_scene", {"path": str(archive)})["packed"])
            app.call("open_scene", {"path": str(scene)})

    def test_invalid_archive_preserves_current_project(self):
        with self.tracking_shot() as (app, scene):
            before = app.call("get_state", {})
            invalid = scene.parent / "invalid.toyfix"
            for member in ("missing.toyfix", "../scene.toyfix"):
                with zipfile.ZipFile(invalid, "w") as archive:
                    archive.writestr(member, scene.read_bytes())
                with self.assertRaises(RuntimeError):
                    app.call("open_scene", {"path": str(invalid)})
                self.assertEqual(app.call("get_state", {}), before)
            with self.assertRaises(RuntimeError):
                app.call("save_scene_as", {"path": str(scene)})
            self.assertEqual(app.call("get_state", {}), before)


class ProjectSettingsTest(LiveProjectTest):
    def test_incomplete_project_does_not_replace_editor(self):
        with self.tracking_shot() as (app, scene):
            before = app.call("get_state", {})
            for name, missing, used_by in [
                ("studio-stool.toyfix", ".mat", "Ochre"),
                ("startup-chair.toyfix", ".animation.yaml", "Patina"),
            ]:
                copy = scene.parent / name
                shutil.copyfile(ROOT / "examples" / name, copy)
                with self.assertRaises(RuntimeError) as error:
                    app.call("open_scene", {"path": str(copy)})
                self.assertIn(name + missing, str(error.exception))
                self.assertIn(used_by, str(error.exception))
                self.assertEqual(app.call("get_state", {}), before)

            # Script initialization happens after the renderer has been created.
            gate = ROOT / "examples" / "inspection-gate" / "scheme"
            for source in gate.glob("gate.toyfix*"):
                shutil.copyfile(source, scene.parent / source.name)
            script = scene.parent / "gate.toyfix.inter.scm"
            script.write_text("(invalid-command)", encoding="utf-8")
            with self.assertRaises(RuntimeError) as error:
                app.call("open_scene", {"path": str(scene.parent / "gate.toyfix")})
            self.assertIn(script.name, str(error.exception))
            self.assertEqual(app.call("get_state", {}), before)

    def test_collect_live_snapshot(self):
        with self.tracking_shot() as (app, scene):
            initial = scene.read_bytes()
            assets = scene.parent / "external"
            assets.mkdir()
            notes = assets / "Project notes.txt"
            notes.write_text("Test notes", encoding="utf-8")
            shader = assets / "checked.shader"
            shader.write_text(
                "// Attribution stays here\n"
                "// iChannel0: red/tile.ppm filter=nearest wrap=clamp\n"
                "// iChannel1: blue/tile.ppm\n"
                "void mainImage(out vec4 c, in vec2 uv){c=texture(iChannel0,uv)+texture(iChannel1,uv);}\n",
                encoding="utf-8",
            )
            for name, pixel in [("red", b"\xff\0\0"), ("blue", b"\0\0\xff")]:
                (assets / name).mkdir()
                (assets / name / "tile.ppm").write_bytes(b"P6\n1 1\n255\n" + pixel)
            app.call("select_mesh", {"name": "Cart"})
            app.call("assign_shader", {"path": str(shader)})
            app.call("register_image", {"path": str(assets / "red" / "tile.ppm")})
            app.call("set_project_notes", {"path": str(notes)})
            before = app.call("get_state", {})
            self.assertTrue(before["dirty"])
            destination = scene.parent / "copies"
            destination.mkdir()

            def collect():
                return Path(app.call("collect_project", {"directory": str(destination)})["scene"])

            first = collect()
            self.assertNotEqual(first, collect())
            self.assertEqual(scene.read_bytes(), initial)
            self.assertEqual(app.call("get_state", {}), before)
            files = first.parent / "assets"
            self.assertEqual(len(list(files.glob("*.ppm"))), 2)
            source = next(files.glob("*.shader")).read_text(encoding="utf-8")
            self.assertIn("// Attribution stays here", source)
            self.assertIn("filter=nearest wrap=clamp", source)
            contents = list(destination.iterdir())
            assets.rename(scene.parent / "offline")
            with self.assertRaises(RuntimeError):
                collect()
            self.assertCountEqual(contents, destination.iterdir())
            self.assertEqual(app.call("get_state", {}), before)
            relocated = first.parent.rename(scene.parent / "moved")
            with self.tracking_shot() as (other, _):
                loaded = other.call("open_scene", {"path": str(relocated / first.name)})
                self.assertEqual(Path(loaded["project_text"]).read_text(), "Test notes")
                self.assertEqual(loaded["selected_node"], before["selected_node"])
                packed = scene.parent / "Shader.toyfix"
                other.call("save_scene_as", {"path": str(packed)})
                relocated.rename(scene.parent / "offline-copy")
                other.call("set_grid", {"preset": "room"})
                other.call("save_scene", {})
                with zipfile.ZipFile(packed) as archive:
                    self.assertEqual(sum(name.endswith(".ppm") for name in archive.namelist()), 2)
                self.assertTrue(other.call("open_scene", {"path": str(packed)})["packed"])
                other.call("open_scene", {"path": str(scene)})

    def test_notes_reference(self):
        with self.tracking_shot() as (app, scene):
            notes = scene.parent / "Grüße aus Köln.txt"
            contents = "Über die Szene\nMove the beacon.\n".encode("utf-8-sig")
            notes.write_bytes(contents)
            initial = scene.read_bytes()

            def choose(path):
                return app.call("set_project_notes", {"path": str(path) if path else None})

            self.assertTrue(choose(notes)["dirty"])
            self.assertEqual(scene.read_bytes(), initial)
            self.assertFalse(app.call("save_scene", {})["dirty"])
            self.assertIn(f'project_text "{notes.name}"', scene.read_text(encoding="utf-8"))
            reopened = app.call("open_scene", {"path": str(scene)})
            self.assertEqual(reopened["project_text"], str(notes))

            other = scene.parent / "other.txt"
            for bad in [None, b"", b"bad\xff", b"binary\x00data"]:
                if bad is not None:
                    other.write_bytes(bad)
                with self.assertRaises((ValueError, RuntimeError)):
                    choose(other)
                state = app.call("get_state", {})
                self.assertEqual(state["project_text"], str(notes))
                self.assertFalse(state["dirty"])

            other.write_text("Another file", encoding="utf-8")
            self.assertEqual(choose(other)["project_text"], str(other))
            self.assertFalse(choose(notes)["dirty"])
            self.assertTrue(choose(None)["dirty"])
            app.call("save_scene", {})
            self.assertNotIn(b"project_text", scene.read_bytes())
            self.assertEqual(app.call("open_scene", {"path": str(scene)})["project_text"], "")
            self.assertEqual(notes.read_bytes(), contents)

    def test_portrait_framing(self):
        with self.tracking_shot() as (app, scene):
            def resolution(width, height):
                return app.call("set_resolution", {"width": width, "height": height})
            def lens():
                line = next(row for row in scene.read_text().splitlines() if row.startswith("0 c "))
                return list(map(float, line.split()[2:]))
            original = lens()
            app.call("set_frame", {"frame": 49})
            app.call("select_mesh", {"name": "Beacon"})
            resolution(1280, 720)
            for invalid in [(0, 720), (721, 1280), (20000, 1080)]:
                with self.assertRaises(RuntimeError):
                    resolution(*invalid)
                state = app.call("get_state", {})
                self.assertEqual((state["width"], state["height"]), (1280, 720))
            portrait = resolution(720, 1280)
            self.assertEqual(portrait["frame"], 49)
            self.assertEqual(portrait["selected_node"], "Beacon")
            self.assertTrue(portrait["dirty"])
            app.call("save_scene", {})
            reopened = app.call("open_scene", {"path": str(scene)})
            self.assertEqual((reopened["width"], reopened["height"]), (720, 1280))
            self.assertEqual(reopened["camera_cuts"], portrait["camera_cuts"])
            # Only the horizontal projection changes. Depth and vertical framing stay fixed.
            for i, value in enumerate(lens()):
                expected = original[i] * ((16 / 9) ** 2 if i % 4 == 0 else 1)
                self.assertAlmostEqual(value, expected, places=5)

    def test_movie_frame_rate(self):
        with self.tracking_shot() as (app, scene):
            app.call("add_camera", {"name": "Side"})
            app.call("set_camera_cut", {"frame": 49, "camera": "Side"})
            app.call("select_mesh", {"name": "Beacon"})
            app.call("create_clip", {"name": "slide"})
            app.call("key_clip_pose", {"clip": "slide", "frame": 48, "translate": [2, 0, 0],
                                       "rotate": [0, 0, 0], "scale": [1, 1, 1]})
            app.call("close_clip", {})
            app.call("place_clip", {"clip": "slide", "node": "Beacon", "frame": 1})
            before = app.call("set_frame", {"frame": 49})
            self.assertEqual(before["fps"], 24)

            def positions(state):
                return {n["name"]: n["world_position"] for n in state["meshes"]}

            for fps in (30, 29.97, 24, 30):
                state = app.call("set_frame_rate", {"fps": fps})
                self.assertEqual(state["fps"], fps)
                self.assertEqual(state["frame"], 49)
                self.assertEqual(state["strips"], before["strips"])
                self.assertEqual(positions(state), positions(before))
                self.assertEqual(state["camera_cuts"], before["camera_cuts"])
            app.call("save_scene", {})
            reopened = app.call("open_scene", {"path": str(scene)})
            self.assertEqual(reopened["fps"], 30)
            self.assertEqual(reopened["strips"], before["strips"])
            self.assertEqual(app.call("set_frame", {"frame": 48})["render_camera"], "Tracking_Camera")
            self.assertEqual(app.call("set_frame", {"frame": 49})["render_camera"], "Side")

            # A clip used only by Interactive is timed in milliseconds.
            gate = ROOT / "examples" / "inspection-gate" / "yaml"
            for source in gate.glob("gate.toyfix*"):
                shutil.copyfile(source, scene.parent / source.name)
            copy = scene.parent / "gate.toyfix"
            animation = Path(str(copy) + ".animation.yaml")
            original = animation.read_bytes()
            app.call("open_scene", {"path": str(copy)})
            app.call("set_frame_rate", {"fps": 30})
            app.call("save_scene", {})
            self.assertEqual(animation.read_bytes(), original)


if __name__ == "__main__":
    unittest.main()
