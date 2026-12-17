"""Check both ends of a connection through the live Behavior inspector."""
from contextlib import contextmanager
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


class BehaviorTest(unittest.TestCase):
    @contextmanager
    def live(self, scene):
        app = ToyFix(ROOT / "build" / "clang" / ("toyfix.exe" if sys.platform == "win32" else "toyfix"))
        ident = uuid.uuid4().hex
        process = subprocess.Popen([app.executable, scene, "--disable-save-warning", "--live-id", ident])
        try:
            deadline = time.monotonic() + 15
            while ident not in app.windows():
                self.assertIsNone(process.poll())
                self.assertLess(time.monotonic(), deadline)
                time.sleep(.05)
            self.assertEqual(app.call("attach_window", {"window_id": ident})["scene"], str(scene))

            yield app
        finally:
            process.terminate()
            process.wait(timeout=10)
            shutil.rmtree(app.directory / ident, ignore_errors=True)


    def test_gate(self):
        gate = ROOT / "examples" / "inspection-gate"
        scene = gate / "yaml" / "gate.toyfix"
        with self.live(scene) as app:
            def inspect(name):
                return app.call("get_behavior", {"name": name})["behavior"]

            connection = "Parcel enters Infeed -> Play raise on Barrier"
            self.assertIn(connection, inspect("Infeed").split("Outgoing")[1])
            barrier = inspect("Barrier")
            self.assertIn(connection, barrier.split("Outgoing")[0])
            self.assertIn("Barrier finishes raise -> Set Parcel velocity 2.8 0 0", barrier)
            self.assertIn("No declared links", inspect("Conveyor"))

            with tempfile.TemporaryDirectory(dir=ROOT / "build" / "tmp") as folder:
                copy = Path(folder) / scene.name
                for source in scene.parent.glob(scene.name + "*"):
                    shutil.copyfile(source, copy.parent / source.name)
                sidecar = Path(str(copy) + ".inter.yaml")
                original = sidecar.read_bytes()
                app.call("open_scene", {"path": str(copy)})
                tap = {"name": "Parcel", "target": "Barrier", "clip": "raise"}
                app.call("set_tap_clip", tap)
                action = "Tap Parcel -> Play raise on Barrier"
                self.assertIn(action, inspect("Parcel"))
                with self.assertRaisesRegex(RuntimeError, "pose clip"):
                    app.call("set_tap_clip", dict(tap, clip="missing"))
                with self.assertRaisesRegex(RuntimeError, "collider"):
                    app.call("set_body", {"name": "Barrier", "body": "static",
                                          "shape": "box", "size": [1, 1, 1]})
                self.assertIn(action, inspect("Barrier"))
                app.call("save_scene", {})
                app.call("open_scene", {"path": str(copy)})
                self.assertIn(action, inspect("Barrier"))
                app.call("set_tap_clip", dict(tap, clip="lower"))
                self.assertNotIn(action, inspect("Parcel"))
                self.assertIn("Tap Parcel -> Play lower", inspect("Parcel"))
                app.call("set_tap_clip", {"name": "Parcel"})
                self.assertNotIn("Tap Parcel", inspect("Parcel"))
                self.assertIn(connection, inspect("Barrier"))
                app.call("save_scene", {})
                self.assertEqual(sidecar.read_bytes(), original)

            app.call("open_scene", {"path": str(gate / "scheme" / scene.name)})
            self.assertIn("Parcel enters Infeed -> Scheme handler", inspect("Infeed"))
            self.assertIn("Barrier finishes raise -> Scheme handler", inspect("Barrier"))
            self.assertNotIn(connection, inspect("Barrier"))

    def test_shader_channels(self):
        with tempfile.TemporaryDirectory(dir=ROOT / "build" / "tmp") as directory:
            folder = Path(directory)
            scene = folder / "panel.toyfix"
            shutil.copyfile(ROOT / "examples" / "quad-panel.toyfix", scene)
            for name, rgb in [("default", (255, 0, 0)), ("alternate", (0, 255, 0))]:
                (folder / (name + ".ppm")).write_bytes(b"P6\n1 1\n255\n" + bytes(rgb))
            shader = folder / "panel.shader"
            shader.write_text("""*** Buffer A
// iChannel0: Buffer A filter=nearest
// iChannel1: default.ppm filter=nearest wrap=clamp vflip=no
void mainImage(out vec4 c, vec2 p) {
    c = mix(texture(iChannel0, p), texture(iChannel1, p), 0.5);
}
*** Image
// iChannel0: Buffer A filter=nearest
void mainImage(out vec4 c, vec2 p) { c = texture(iChannel0, p / iResolution.xy); }
""")
            with self.live(scene) as app:
                def inspect():
                    return app.call("get_shader_info", {"name": "Quad Panel"})["shader_info"]

                self.assertIn("Assigned shader: Phong", inspect())
                app.call("create_material", {"name": "Panel"})
                app.call("assign_material", {"mesh": "Quad Panel", "material": "Panel"})
                app.call("set_material_shader", {"material": "Panel", "path": str(shader)})
                details = inspect()
                self.assertIn("Buffer A (previous frame)", details)
                self.assertIn("iChannel1: default.ppm  [nearest, clamp]", details)
                self.assertIn("Image\n  iChannel0: Buffer A  [nearest, clamp]", details)
                app.call("register_image", {"path": str(folder / "alternate.ppm")})
                for value, expected in [(1, "Image 1 / alternate.ppm"), (-1, "None"), (0, "default.ppm")]:
                    app.call("set_material_property", {"material": "Panel",
                             "property": "toyfixImage_BufferA_1", "values": [value]})
                    self.assertIn("iChannel1: " + expected, inspect())

    def test_shader_looks(self):
        examples = ROOT / "examples"
        with self.live(examples / "startup-chair.toyfix") as app:
            info = app.call("get_shader_info", {"name": "CRT Screen"})["shader_info"]
            self.assertIn("static (initial)  looks/tv-noise.shader", info)
            self.assertIn("signal  crt-signal.shader", info)
        with self.live(examples / "crt-buttons" / "yaml" / "buttons.toyfix") as app:
            before = app.call("get_state", {})
            info = app.call("get_shader_info", {"name": "Screen"})["shader_info"]
            self.assertIn("TestCard (initial)", info)
            self.assertIn("Signal  ../../crt-signal.shader", info)
            after = app.call("get_state", {})
            for field in ("dirty", "frame", "selected_node"):
                self.assertEqual(before[field], after[field])

    def test_hinge_driver(self):
        lesson = ROOT / "examples" / "physics-tutorial" / "05-material-take"
        scene = lesson / "05-material-take.toyfix"
        with self.live(scene) as app:
            def inspect(name):
                return app.call("get_behavior", {"name": name})["behavior"]

            ocean = inspect("Observation_Window")
            self.assertIn("Hinge: Floodgate", ocean)
            self.assertIn("Material clip: OceanResponse", ocean)
            self.assertIn("-4 deg -> clip frame 0", ocean)
            self.assertIn("-49 deg -> clip frame 48", ocean)
            self.assertIn("CausticResponse", inspect("Starboard_Refracted_Light"))
            self.assertNotIn("Hinge:", inspect("Service_Floor"))

        with tempfile.TemporaryDirectory(dir=ROOT / "build" / "tmp") as folder:
            copy = Path(folder) / scene.name
            copy.write_text(scene.read_text().replace("../../", (ROOT / "examples").as_posix() + "/"))
            source = Path(str(scene) + ".inter").read_text()
            Path(str(copy) + ".inter").write_text(source.replace("clip: OceanResponse", "frames: 3 51"))
            shutil.copyfile(str(scene) + ".animation.yaml", str(copy) + ".animation.yaml")
            with self.live(copy) as app:
                legacy = app.call("get_behavior", {"name": "Observation_Window"})["behavior"]
                self.assertIn("-4 deg -> movie frame 3", legacy)
                self.assertIn("-49 deg -> movie frame 51", legacy)


if __name__ == "__main__":
    unittest.main()
