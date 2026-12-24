"""Smoke-test the packaged Mac editor and the same offscreen renderer used by MP4 export."""
from pathlib import Path
import subprocess
import sys
import time
import uuid

contents = Path(sys.argv[1]) / "Contents"
resources = contents / "Resources"
exe = contents / "MacOS" / "toyfix"
sys.path.insert(0, str(resources))
from toyfix_mcp import ToyFix

command = [exe]
if len(sys.argv) > 2:
    command = ["/usr/bin/arch", "-" + sys.argv[2], exe]
    print("Checking", sys.argv[2], flush=True)

app = ToyFix(exe)
ident = uuid.uuid4().hex
process = subprocess.Popen([*command, "--disable-save-warning", "--live-id", ident])
try:
    deadline = time.monotonic() + 60
    while ident not in app.windows():
        if process.poll() is not None or time.monotonic() >= deadline:
            raise RuntimeError("Bundled editor did not open")
        time.sleep(.2)
    app.call("attach_window", {"window_id": ident})
    state = app.call("add_primitive", {"kind": "Box", "dimensions": [1, 1, 1]})
    if not state["meshes"] or not app.call("capture_viewport", {})["png"].startswith("iVBOR"):
        raise RuntimeError("Missing box or viewport capture")
    print("Bundled editor, box creation and MCP viewport capture passed", flush=True)
finally:
    if process.poll() is None:
        process.terminate()
    process.wait(timeout=10)

scene = resources / "examples/tracking-shot.toyfix"
movie = subprocess.check_output([*command, "--raw", scene], timeout=180)
frame_bytes = 640 * 360 * 3
if len(movie) != frame_bytes * 97 or len(set(movie[:frame_bytes])) < 8 or movie[:frame_bytes] == movie[48*frame_bytes:49*frame_bytes]:
    raise RuntimeError("Unexpected frame count, blank image or missing animation")
print("Rendered 97 frames of the tracking shot")
