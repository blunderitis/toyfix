"""Run against the local clang build with python3 tests/test_node_tracking.py."""
import math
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


class NodeTrackingTest(unittest.TestCase):
    def test_tracking_shot(self):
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

                def nodes(tool, **args):
                    return {n["name"]: n for n in app.call(tool, args)["meshes"]}

                def position(snapshot, name):
                    return snapshot[name]["world_position"]

                def check_aim(snapshot):
                    # The housing pivot sits 0.46 units behind the camera lens.
                    eye = position(snapshot, "Tracking_Camera")
                    back = position(snapshot, "Camera_Housing")
                    beacon = position(snapshot, "Beacon")
                    distance = math.dist(eye, beacon)
                    expected = [e + .46 * (e - t) / distance for e, t in zip(eye, beacon)]
                    self.assertLess(math.dist(back, expected), .0001)

                for frame in (1, 49, 25, 1, 49):
                    shot = nodes("set_frame", frame=frame)
                    self.assertAlmostEqual(position(shot, "Tracking_Camera")[0], position(shot, "Cart")[0])
                    check_aim(shot)

                pose = app.call("get_transform", {"name": "Tracking_Camera"})
                self.assertIn("Tracking", pose["read_only_reason"])
                for actual, expected in zip(pose["position"], position(shot, "Tracking_Camera")):
                    self.assertAlmostEqual(actual, expected, places=4)
                with self.assertRaisesRegex(RuntimeError, "Tracking"):
                    app.call("set_transform", {"name": "Tracking_Camera", "rotation": [0, 0, 0]})
                check_aim(nodes("get_state"))

                # Reject cycles through a child, with the original relationship intact.
                with self.assertRaisesRegex(RuntimeError, "cycle"):
                    nodes("set_look_at", node="Tracking_Camera", target="Camera_Housing")
                check_aim(nodes("get_state"))

                # Bind away from frame one. The follower must keep its position on assignment.
                without_follow = nodes("set_follow_position", node="Tracking_Camera", target=None)
                rebound = nodes("set_follow_position", node="Tracking_Camera", target="Cart")
                self.assertEqual(position(rebound, "Tracking_Camera"), position(without_follow, "Tracking_Camera"))
                saved = nodes("set_frame", frame=25)
                app.call("save_scene", {})
                nodes("open_scene", path=str(scene))
                reopened = nodes("get_state")
                self.assertEqual(position(saved, "Tracking_Camera"), position(reopened, "Tracking_Camera"))
                check_aim(reopened)

                after_delete = nodes("remove_mesh", name="Beacon")
                self.assertNotIn("look_at", after_delete["Tracking_Camera"])
                self.assertEqual(after_delete["Tracking_Camera"]["follow_position"], "Cart")
            finally:
                process.terminate()
                process.wait(timeout=10)
                shutil.rmtree(app.directory / ident, ignore_errors=True)


if __name__ == "__main__":
    unittest.main()
