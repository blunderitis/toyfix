"""Regression cases for editor recovery and project boundaries, via the live server."""
import time
import zipfile

from test_resolution import LiveProjectTest, ROOT


class ReviewTest(LiveProjectTest):
    def test_asset_boundary_follows_document_lifetime(self):
        with self.tracking_shot() as (app, original):
            root = original.parent
            notes = root / "notes.txt"
            notes.write_text("shared", encoding="utf-8")
            source = (ROOT / "examples/empty.toyfix").read_text().split("SETTINGS 1")[0]
            source += "SETTINGS 1\nmsaa_samples 0\n"
            loose = root / "sub" / "shared.toyfix"
            loose.parent.mkdir()
            loose.write_text(source + 'project_text "../notes.txt"\n')
            packed = root / "working.toyfix"
            with zipfile.ZipFile(packed, "w") as archive:
                archive.writestr("scene.toyfix", source + 'project_text "sub/../notes.txt"\n')
                archive.writestr("notes.txt", "packed")
            app.call("open_scene", {"path": str(packed)})
            current = app.call("get_state", {})
            self.assertTrue(current["packed"])
            self.assertEqual(current["msaa_samples"], 0)
            self.assertEqual(current["msaa_supported"][0], 0)
            for key in ("project_text", "postprocess_shader"):
                bad = root / (key + ".toyfix")
                with zipfile.ZipFile(bad, "w") as archive:
                    archive.writestr("scene.toyfix", source + key + ' "../notes.txt"\n')
                with self.assertRaisesRegex(RuntimeError, "outside packed project"):
                    app.call("open_scene", {"path": str(bad)})
                state = app.call("get_state", {})
                for field in ("scene", "project_text", "dirty", "frame"):
                    self.assertEqual(state[field], current[field])
            self.assertTrue(app.call("capture_viewport", {})["png"].startswith("iVBOR"))
            reopened = app.call("open_scene", {"path": str(loose)})
            self.assertEqual(reopened["project_text"], str(notes))
            self.assertFalse(reopened["packed"])

    def test_preview_error_keeps_unsaved_edits_and_undo(self):
        with self.tracking_shot() as (app, original):
            # A singular camera is harmless until the renderer needs its inverse.
            rows = original.read_text().splitlines()
            self.assertTrue(rows[2].startswith('"Tracking_Camera"'))
            rows[3] = "0 0 0 0 0 0 0 0 0 0 0 0 -2 1 6 1"
            start = rows.index("TRACKING 1")
            del rows[start:start + 2]
            broken = original.parent / "singular.toyfix"
            broken.write_text("\n".join(rows) + "\n")
            app.call("open_scene", {"path": str(broken)})
            before = app.call("add_empty", {"name": "Unsaved"})
            app.call("inspect_camera", {"name": "Tracking_Camera"})
            deadline = time.monotonic() + 5
            while True:
                state = app.call("get_state", {})
                if any("Camera transform is singular" in msg for msg in state["recent_messages"]):
                    break
                self.assertLess(time.monotonic(), deadline, state["recent_messages"])
                time.sleep(.05)
            for field in ("dirty", "selected_node", "can_undo"):
                self.assertEqual(state[field], before[field])
            app.call("inspect_camera", {"name": None})
            self.assertTrue(app.call("capture_viewport", {})["png"].startswith("iVBOR"))
            self.assertTrue(app.call("undo", {})["can_redo"])
            with self.assertRaisesRegex(RuntimeError, "Unknown node"):
                app.call("get_transform", {"name": "Unsaved"})
            app.call("redo", {})
            self.assertEqual(app.call("get_transform", {"name": "Unsaved"})["scale"], [1, 1, 1])

    def test_history_eviction_never_clears_dirty(self):
        with self.tracking_shot() as (app, _):
            app.call("save_scene", {})
            for i in range(33):
                app.call("add_empty", {"name": f"Part{i}"})
            for _ in range(32):
                state = app.call("undo", {})
            self.assertFalse(state["can_undo"])
            self.assertTrue(state["dirty"])
            self.assertFalse(app.call("save_scene", {})["dirty"])
            self.assertTrue(app.call("redo", {})["dirty"])
            self.assertFalse(app.call("undo", {})["dirty"])
