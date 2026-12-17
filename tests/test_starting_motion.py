"""Exercise legacy sidecar inheritance and explicit starting-motion overrides in a live window."""
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
import uuid
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from toyfix_mcp import ToyFix


class StartingMotionTest(unittest.TestCase):
    def test_inheritance_and_zero_override(self):
        app = ToyFix(ROOT / "build" / "clang" / ("toyfix.exe" if sys.platform == "win32" else "toyfix"))
        scratch = ROOT / "build" / "tmp"
        scratch.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=scratch) as directory:
            scene = Path(directory) / "01-lift.toyfix"
            for source in (ROOT / "examples" / "physics-tutorial").glob("01-lift.*"):
                shutil.copyfile(source, scene.parent / source.name)
            sidecar = Path(str(scene) + ".inter")
            sidecar.write_text(sidecar.read_text().replace("  Crate:\n", """  Crate:
    sensor: true
    velocity: 3 0 0
    spin: 0 0 4
    linear_factor: 1 0 0.4
    angular_factor: 0 1 1
    extra_box: 0.3 0.4 0.5 0 -0.5 0
"""))
            original = sidecar.read_bytes()
            ident = uuid.uuid4().hex
            process = subprocess.Popen([app.executable, scene, "--disable-save-warning", "--live-id", ident])
            try:
                deadline = time.monotonic() + 15
                while ident not in app.windows():
                    self.assertIsNone(process.poll())
                    self.assertLess(time.monotonic(), deadline)
                    time.sleep(.05)
                app.call("attach_window", {"window_id": ident})
                def body():
                    return app.call("get_body", {"name": "Crate"})
                def edit(**changes):
                    return app.call("set_body", dict(name="Crate", body="dynamic", shape="box",
                                                     size=[.62, .62, .62], **changes))

                self.assertEqual(body()["velocity"], [3, 0, 0])
                self.assertEqual(body()["angular_velocity"], [0, 0, 0])
                self.assertTrue(body()["sensor"])
                edit(angular_velocity=[0, 0, -2])
                self.assertTrue(body()["sensor"])
                self.assertEqual(body()["linear_factor"], [1, 0, .4])
                edit(linear_factor=[1, 1, .4], angular_factor=[1, 1, 1])
                with self.assertRaises(RuntimeError):
                    edit(linear_factor=[1, -1, 0])
                self.assertEqual(body()["extra_box"], [.3, .4, .5, 0, -.5, 0])
                with self.assertRaises(RuntimeError):
                    edit(extra_box=[0, .4, .5, 0, -.5, 0])
                edit(extra_box=[])
                edit(sensor=False)
                edit(velocity=[0, 0, 0])
                with self.assertRaises(RuntimeError):
                    edit(velocity=[101, 0, 0])
                app.call("save_scene", {})
                app.call("open_scene", {"path": str(scene)})
                self.assertEqual(body()["velocity"], [0, 0, 0])
                self.assertFalse(body()["sensor"])
                self.assertEqual(body()["extra_box"], [])
                box = [.4, .6, .8, -.2, 0, .1]
                edit(extra_box=box)
                app.call("save_scene", {})
                app.call("open_scene", {"path": str(scene)})
                self.assertEqual(body()["extra_box"], box)
                self.assertEqual(body()["linear_factor"], [1, 1, .4])
                self.assertEqual(body()["angular_factor"], [1, 1, 1])
                self.assertEqual(body()["angular_velocity"], [0, 0, -2])
                self.assertEqual(sidecar.read_bytes(), original)
            finally:
                process.terminate()
                process.wait(timeout=10)
                shutil.rmtree(app.directory / ident, ignore_errors=True)


if __name__ == "__main__":
    unittest.main()
