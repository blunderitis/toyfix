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

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from toyfix_mcp import ToyFix


class LiveProjectTest(unittest.TestCase):
    @contextmanager
    def tracking_shot(self):
        app = ToyFix(ROOT / "build" / "clang" / ("toyfix.exe" if os.name == "nt" else "toyfix"))
        scratch = ROOT / "build" / "tmp"
        scratch.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=scratch) as directory:
            scene = Path(directory) / "tracking-shot.toyfix"
            for source in (ROOT / "examples").glob(scene.name + "*"):
                shutil.copyfile(source, scene.parent / source.name)

            ident = uuid.uuid4().hex
            process = subprocess.Popen([app.executable, scene, "--disable-save-warning", "--live-id", ident])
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


class ObjectEditingTest(LiveProjectTest):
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
