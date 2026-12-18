"""Desktop video checks must finish before the renderer touches a project."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
import render_video


class VideoExportTest(unittest.TestCase):
    def test_missing_ffmpeg_precedes_renderer_and_preserves_output(self):
        scratch = ROOT / "build" / "tmp"
        scratch.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=scratch) as directory:
            folder = Path(directory)
            output = folder / "existing.mp4"
            output.write_bytes(b"previous video")
            # An absent renderer would give a different error if started first.
            result = subprocess.run([
                sys.executable, ROOT / "render_video.py", folder / "no-renderer",
                folder / "scene.toyfix", output, "--ffmpeg", folder / "no-ffmpeg",
            ], capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("FFmpeg not found", result.stderr)
            self.assertEqual(output.read_bytes(), b"previous video")
            self.assertEqual(list(folder.iterdir()), [output])

    def test_missing_encoder_and_timeout(self):
        with patch("render_video.subprocess.run") as run:
            run.return_value = subprocess.CompletedProcess([], 1, stderr=b"Unknown encoder 'libx264'")
            with self.assertRaisesRegex(RuntimeError, "Install.*libx264"):
                render_video.check_encoder("ffmpeg")
            run.side_effect = subprocess.TimeoutExpired("ffmpeg", 10)
            with self.assertRaisesRegex(RuntimeError, "timed out"):
                render_video.check_encoder("ffmpeg")

    @unittest.skipUnless(shutil.which("ffmpeg"), "FFmpeg is optional for editing")
    def test_standalone_encoder_check(self):
        result = subprocess.run([sys.executable, ROOT / "render_video.py", "--check"],
                                text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("MP4", result.stdout)


if __name__ == "__main__":
    unittest.main()
