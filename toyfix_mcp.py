"""Local MCP tools for controlling ToyFix over stdio."""
import argparse
import base64
import struct
import tempfile
import zlib
import json
import math
import os
import shutil
from pathlib import Path
import subprocess
import sys
import time
import uuid

ROOT = Path(__file__).resolve().parent
PROTOCOLS = {"2024-11-05", "2025-03-26", "2025-06-18", "2025-11-25"}
DEFAULT_PROTOCOL = "2025-11-25"


def tool(name, description, properties=None, read_only=False, optional=()):
    properties = properties or {}
    return {
        "name": name,
        "description": description,
        "inputSchema": {
            "type": "object", "properties": properties,
            "required": [key for key in properties if key not in optional], "additionalProperties": False,
        },
        "annotations": {"readOnlyHint": read_only, "openWorldHint": False},
    }


TEXT = {"type": "string", "minLength": 1}
OPTIONAL_TEXT = {"type": ["string", "null"]}
NUMBER = {"type": "number"}
FRAME = {"type": "integer"}
VECTOR3 = {"type": "array", "items": NUMBER, "minItems": 3, "maxItems": 3}
MATERIAL_VALUE = {"type": "array", "items": NUMBER, "minItems": 1, "maxItems": 4}
VERTEX_IDS = {"type":"array", "items":{"type":"integer","minimum":0,"maximum":4294967295}, "minItems":1}
SPLINE_BAKE = {"spline":TEXT, "target":TEXT, "start":FRAME, "end":FRAME,
               "track_location":{"type":"boolean"}, "track_rotation":{"type":"boolean"}}
CAPTURES = ("capture_viewport", "capture_render")
TOOLS = {
    entry["name"]: entry for entry in (
        tool("capture_viewport", "Return the current window including HUD as a PNG image. Optionally write a new PNG file.",
             {"output":TEXT}, optional=("output",)),
        tool("capture_render", "Return a clean movie-camera PNG preview at the playhead, fitted to the window. Optionally write a new PNG file.",
             {"output":TEXT}, optional=("output",)),
        tool("undo", "Undo one editor history entry, including viewport edits."),
        tool("redo", "Redo one editor history entry."),
        tool("new_scene", "Start an untitled empty project. Refuses to discard unsaved changes."),
        tool("rename_node", "Rename a node, preserving project bindings.", {"name":TEXT, "new_name":TEXT}),
        tool("add_empty", "Add an empty node at the local origin and select it.", {"name":TEXT, "parent":TEXT}, optional=("parent",)),
        tool("set_parent", "Parent a node, preserving its world pose at the playhead. Use clear_parent to detach.",
             {"name":TEXT, "parent":TEXT}),
        tool("set_light", "Update the specified light properties. RGB is in [0,1], spot angle in degrees.",
             {"name":TEXT, "color":VECTOR3, "intensity":NUMBER, "spot_degrees":NUMBER,
              "area_width":NUMBER, "area_height":NUMBER}, optional=("color","intensity","spot_degrees","area_width","area_height")),
        tool("set_dimensions", "Set absolute scaled mesh dimensions along local XYZ by changing node scale. Use zero for a flat axis.",
             {"name":TEXT, "dimensions":VECTOR3}),
        tool("set_smooth_shading", "Use smooth or flat shading on a mesh.", {"name":TEXT, "smooth":{"type":"boolean"}}),
        tool("set_postprocessing", "Compile and enable a postprocessing shader or pass null to clear it.", {"path":OPTIONAL_TEXT}),
        tool("get_mesh_geometry", "Read unique local vertices with IDs, and face vertex IDs in batch/corner order.",
             {"name":TEXT}, read_only=True),
        tool("get_mesh_uvs", "Read each batch's UV corners in get_corner_uv order with their vertex IDs.",
             {"name":TEXT}, read_only=True),
        tool("select_vertices", "Enter vertex mode and replace the vertex selection. Pass [] to clear.",
             {"name":TEXT,"vertices":dict(VERTEX_IDS,minItems=0)}),
        tool("leave_vertex_mode", "Return to object mode without changing geometry."),
        tool("transform_vertices", "Scale and rotate XYZ in degrees about the local centroid, then translate. Omit IDs for the live selection.",
             {"name":TEXT,"vertices":VERTEX_IDS,"position":VECTOR3,"rotation":VECTOR3,"scale":VECTOR3},
             optional=("vertices","position","rotation","scale")),
        tool("set_vertex_positions", "Set local XYZ for each listed vertex ID in order, preserving face corners and UVs.",
             {"name":TEXT,"vertices":VERTEX_IDS,"positions":{"type":"array","items":VECTOR3,"minItems":1}}),
        tool("get_spline_points", "Read ordered child names and local coordinates of a spline.", {"name":TEXT}, read_only=True),
        tool("set_spline_point", "Move a spline point by zero-based index to local XYZ.", {"name":TEXT,"index":FRAME,"position":VECTOR3}),
        tool("add_spline_point", "Append a child point at spline-local XYZ.", {"name":TEXT,"point_name":TEXT,"position":VECTOR3}),
        tool("preview_spline", "Preview a bake without creating a clip. Use capture_viewport and end_spline_preview.", SPLINE_BAKE),
        tool("end_spline_preview", "Leave spline preview without baking."),
        tool("get_take", "List recorded nodes, materials and duration. Supply a zero-based sample for parent-space 4x4 transforms in column-major order.",
             {"name":TEXT, "sample":FRAME}, read_only=True, optional=("sample",)),
        tool("get_pose_keys", "Read a transform clip's local keys, interpolation and channels.", {"clip":TEXT}, read_only=True),
        tool("remove_pose_key", "Remove a transform key by zero-based local frame. The first key is required.", {"clip":TEXT,"frame":FRAME}),
        tool("move_pose_key", "Retime a transform key within its neighbors, in zero-based local frames.",
             {"clip":TEXT,"frame":FRAME,"to":FRAME}),
        tool("set_key_interpolation", "Set the outgoing interpolation at a zero-based local frame.",
             {"clip":TEXT,"frame":FRAME,"interpolation":{"type":"string","enum":["linear","smooth","hold"]}}),
        tool("remove_placement", "Remove a placed strip by get_state index, keeping its library item.", {"index":FRAME}),
        tool("set_render_range", "Set the inclusive absolute movie frame range for export.", {"start":FRAME,"end":FRAME}),
        tool("get_physics_world", "Inspect effective engine and simulation speed.", read_only=True),
        tool("set_simulation_speed", "Set simulation speed multiplier, above 0 and at most 1.", {"speed":NUMBER}),
        tool("start_interactive", "Start Interactive at the first movie frame. Optionally record a take and/or start paused.",
             {"record":{"type":"boolean"},"paused":{"type":"boolean"}}, optional=("record","paused")),
        tool("pause_interactive", "Pause or resume the active simulation.", {"paused":{"type":"boolean"}}),
        tool("restart_interactive", "Restart from the first frame. Explicitly acknowledge discarding any recorded samples.",
             {"discard_recording":{"type":"boolean"}}, optional=("discard_recording",)),
        tool("step_interactive", "Advance a paused run by 1 to 240 fixed physics ticks.", {"steps":FRAME}, optional=("steps",)),
        tool("tap_node", "Trigger an Interactive press and release on a named node.", {"name":TEXT}),
        tool("stop_interactive", "Exit Interactive. For a recording explicitly choose keep or discard. Keeping adds a take to the library.",
             {"recording":{"type":"string","enum":["keep","discard"]}}, optional=("recording",)),
        tool("list_windows", "List live ToyFix windows, with window IDs and the scene each has open.",
             read_only=True),
        tool("attach_window", "Choose which already open ToyFix window this Codex session controls.",
             {"window_id": TEXT}),
        tool("collect_project", "Copy the current project and assets to a new subfolder in an existing directory. Returns the new scene path and keeps editing the original.", {"directory": TEXT}),
        tool("save_scene", "Save edits in the current format, packed or unpacked.", {}),
        tool("save_scene_as", "Save a portable ZIP-based .toyfix project under a new filename and continue editing it. Never overwrites an existing file.", {"path": TEXT}),
        tool("get_record_set", "Inspect the recording mode, eligible nodes and enabled targets.", read_only=True),
        tool("set_record_set", "Set automatic recording, or supply a custom list of eligible node names. Save explicitly to persist.",
             {"mode": {"type":"string","enum":["automatic","custom"]}, "nodes":{"type":"array","items":TEXT}}, optional=("nodes",)),
        tool("eval_project", "Submit one expression to the open project's live console.", {"source": TEXT}),
        tool("inspect_rules", "Inspect the paused run: last fired rule, integer state, and pending timers in milliseconds.", read_only=True),
        tool("get_state", "Inspect the scene, selection, playback, cameras and recent_messages (newest first). On the movie timeline, animation_rows lists indices in strips that drive the active node or its material.",
             read_only=True),
        tool("open_scene", "Open a .toyfix scene in the live ToyFix window. Starts the desktop app on first use.",
             {"path": TEXT}),
        tool("create_clip", "Create a named pose clip on the selected node and open its local editor.", {"name": TEXT}),
        tool("create_material_clip", "Create an unplaced clip for a shared material and open its local editor.", {"name": TEXT, "material": TEXT}),
        tool("open_clip", "Audition a library clip on the selected node or inspect a recorded take.", {"name": TEXT}),
        tool("close_clip", "Return from the local clip editor to the movie playhead."),
        tool("place_clip", "Place a named clip on a node or a recorded take with its own targets. Frame is absolute.",
             {"clip": TEXT, "node": OPTIONAL_TEXT, "frame": FRAME}),
        tool("move_clip", "Move a strip from the current get_state strips list to an absolute start frame.",
             {"index": FRAME, "frame": FRAME}),
        tool("set_project_notes", "Reference an existing UTF-8 notes file, or pass null to detach it. Save explicitly.", {"path": OPTIONAL_TEXT}),
        tool("set_frame_rate", "Set movie frames per second, preserving movie key and cut frames. Save explicitly.", {"fps": {"type": "number", "minimum": 1, "maximum": 1000}}),
        tool("set_resolution", "Set movie width and height in even pixels, preserving vertical framing. Save explicitly.", {"width": {"type":"integer"}, "height": {"type":"integer"}}),
        tool("set_frame", "Pause and seek to an absolute Blender frame number.", {"frame": {"type": "integer"}}),
        tool("set_playing", "Play or pause the single camera and shader timeline.", {"playing": {"type": "boolean"}}),
        tool("toggle_selection", "Add or remove one named object. The last added node is active. get_state lists selected_nodes in order.", {"name": TEXT}),
        tool("clear_parent", "Move a named child to the root and keep its current world pose.", {"name": TEXT}),
        tool("duplicate_mesh", "Duplicate the selected mesh at its current pose with a parent-space XYZ offset. Copies geometry and body settings, shares its material and selects the copy.", {"offset": VECTOR3}),
        tool("repeat_duplicate", "Duplicate the selected mesh with the last duplicate offset and select the new copy.", {}),
        tool("select_mesh", "Select a scene node by its exact name, or pass null to clear selection.", {"name": OPTIONAL_TEXT}),
        tool("test_drop", "Preview a generated ragdoll on an isolated floor.", {"name": TEXT}),
        tool("set_drop_bone", "Adjust a named preview bone and retest the fit.", {"name": TEXT, "separate": {"type": "boolean"}}),
        tool("keep_drop", "Keep the preview rig and optionally place the pose at a zero-based sample.", {"sample": FRAME}, optional=("sample",)),
        tool("cancel_drop", "Discard the Test Drop preview."),
        tool("set_tap_clip", "Play a pose clip on target when the named mesh is tapped in Interactive. Replaces its editor tap action. Omit target and clip to clear.", {"name": TEXT, "target": TEXT, "clip": TEXT}, optional=("target","clip")),
        tool("set_release_cue", "Release a mesh or ragdoll at an absolute movie frame or on contact with a named collider. Omit both to clear.", {"name": TEXT, "frame": FRAME, "contact": TEXT}, optional=("frame","contact")),
        tool("set_look_at", "Aim a node at a target pivot. Pass null to clear. Save explicitly.",
             {"node": TEXT, "target": OPTIONAL_TEXT}),
        tool("set_follow_position", "Add target world displacement from the current frame to the node's authored motion. Pass null to clear. Save explicitly.",
             {"node": TEXT, "target": OPTIONAL_TEXT}),
        tool("get_shader_info", "Inspect a mesh's assigned shader, passes, texture sources at the playhead and Interactive looks.", {"name": TEXT}, read_only=True),
        tool("get_behavior", "Inspect declared triggers, actions and tracking for a node.", {"name":TEXT}, read_only=True),
        tool("set_body_properties", "Set only the specified properties on all selected physics bodies as one undoable edit. Returns scene state.",
             {"friction": NUMBER, "bounce": NUMBER, "density": NUMBER}, optional=("friction","bounce","density")),
        tool("get_body", "Inspect a mesh's effective rigid body settings.", {"name":TEXT}, read_only=True),
        tool("set_body", "Set a mesh's rigid body and collision primitive. Box size is XYZ; round shapes use radius and cylinder height. Starting velocity (units/s) and angular_velocity (radians/s) use world axes. World XYZ linear_factor and angular_factor range from 0 (locked) to 1 (free). extra_box takes local size XYZ then offset XYZ, or [] to remove. Omitted motion, factors and extra box are preserved.",
             {"name":TEXT,"body":{"type":"string","enum":["none","static","dynamic","kinematic","switchable"]},
              "shape":{"type":"string","enum":["box","sphere","capsule","cylinder","plane"]},"size":VECTOR3,
              "friction":NUMBER,"bounce":NUMBER,"density":NUMBER,"push":VECTOR3,"velocity":VECTOR3,"angular_velocity":VECTOR3,"linear_factor":VECTOR3,"angular_factor":VECTOR3,
              "extra_box":{"type":"array","items":NUMBER,"minItems":0,"maxItems":6},"sensor":{"type":"boolean"},"local_push":{"type":"boolean"}},
             optional=("friction","bounce","density","push","local_push","velocity","angular_velocity","linear_factor","angular_factor","extra_box","sensor")),
        tool("add_spline", "Create and select an editor spline through ordered world-space control points.",
             {"name": TEXT, "points": {"type":"array","minItems":2,"items":VECTOR3}}),
        tool("bake_spline", "Place an editable one-key-per-frame pose clip on a target node over an inclusive absolute frame range.",
             SPLINE_BAKE),
        tool("add_primitive", "Create and select a root primitive. Supply a parent name to create a child at its local origin. Dimensions are local X/Y/Z extents. Plane and Disc use X/Z.",
             {"kind": {"type": "string", "enum": ["Plane", "Box", "Cylinder", "Torus", "Disc"]},
              "dimensions": VECTOR3, "parent": TEXT}, optional=("parent",)),
        tool("add_rectangle", "Add a UV-mapped rectangle with a world-space center, facing the camera orientation at the current frame. Selects the new mesh in the live scene.",
             {"name": TEXT, "x": {"type": "number"}, "y": {"type": "number"}, "z": {"type": "number"},
              "width": {"type": "number", "exclusiveMinimum": 0},
              "height": {"type": "number", "exclusiveMinimum": 0}}),
        tool("add_mesh", "Import a mesh by name from another .toyfix scene, preserving its geometry, UVs, and textures. Selects it in the live scene.",
             {"source_scene": TEXT, "name": TEXT, "new_name": OPTIONAL_TEXT}),
        tool("add_character", "Import one rigged .blend or FBX character and its clips. Optionally specify a Blender image datablock for diffuse color. Pass a Blender executable path or null to use Blender on PATH.",
             {"path": TEXT, "name": TEXT, "blender": OPTIONAL_TEXT, "diffuse_image": TEXT},
             optional=("diffuse_image",)),
        tool("set_character_clip", "Place and trim an imported character clip. Scene frames are absolute; source samples are zero-based and inclusive.",
             {"name": TEXT, "clip": TEXT, "first_frame": FRAME, "last_frame": FRAME,
              "first_sample": FRAME, "last_sample": FRAME, "loop": {"type": "boolean"}}),
        tool("get_grid", "Inspect editor grid and snapping. Width and depth zero mean infinite. Hidden grids suspend intersection snapping.", read_only=True),
        tool("set_grid", "Change editor grid preset, world center, visibility or independent snap targets. Omitted values stay unchanged. Save explicitly.",
             {"preset": {"type":"string","enum":["origin","room","loft"]}, "center": VECTOR3,
              "visible": {"type":"boolean"}, "vertices": {"type":"boolean"},
              "origins": {"type":"boolean"}, "intersections": {"type":"boolean"}},
             optional=("preset","center","visible","vertices","origins","intersections")),
        tool("get_transform", "Inspect parent-space position, XYZ rotation in degrees, scale, scaled local mesh size and any read-only reason at the movie playhead.",
             {"name": TEXT}, read_only=True),
        tool("set_vertex_pivot", "Set the orbit pivot without reframing, or move a static mesh origin without moving geometry. Supply vertex IDs or omit to use the current vertex selection. Multiple vertices use their centroid. Save explicitly.",
             {"name": TEXT, "target": {"type":"string", "enum":["orbit","origin"]},
              "vertices":VERTEX_IDS},
             optional=("vertices",)),
        tool("transform_selection", "Transform two or more selected objects together. Scale by positive XYZ factors, rotate in XYZ degrees around their mean world origin, then translate by a world-space position offset. Returns scene state. Save explicitly.",
             {"position": VECTOR3, "rotation": VECTOR3, "scale": VECTOR3},
             optional=("position", "rotation", "scale")),
        tool("apply_transform", "Bake a local transform into a static mesh without changing its world geometry. Location and all move the pivot to the parent or world origin. Returns the resulting transform. Save explicitly.",
             {"name": TEXT, "part": {"type": "string", "enum": ["scale", "rotation", "rotation_scale", "location", "all"]}}),
        tool("set_transform", "Set absolute parent-space position, XYZ rotation in degrees or positive scale on a static node. Omitted triples stay unchanged. Returns the resulting transform. Save explicitly.",
             {"name": TEXT, "position": VECTOR3, "rotation": VECTOR3, "scale": VECTOR3},
             optional=("position", "rotation", "scale")),
        tool("rotate_node", "Rotate a rigid node about its pivot along an X, Y or Z axis in parent space. Applies a rotation offset to every timeline sample and updates descendants live.",
             {"name": TEXT, "axis": {"type": "string", "enum": ["x", "y", "z"]},
              "degrees": {"type": "number"}}),
        tool("remove_mesh", "Delete a scene node by exact name from the live scene.",
             {"name": TEXT}),
        tool("assign_shader", "Set the selected mesh's shader, or pass null for Phong. For a shared material this changes every mesh using it. The result lists material mesh counts.",
             {"path": OPTIONAL_TEXT}),
        tool("create_material", "Create an unassigned material using the built-in Phong shader.",
             {"name": TEXT}),
        tool("duplicate_material", "Copy a material, including its shader values.",
             {"name": TEXT, "new_name": TEXT}),
        tool("assign_material", "Assign a shared material as the mesh's only material.",
             {"mesh": TEXT, "material": TEXT}),
        tool("set_material_shader", "Set a material's shader. Pass null to use built-in Phong.",
             {"material": TEXT, "path": OPTIONAL_TEXT}),
        tool("set_palette_swatch", "Store an RGBA swatch in a project slot (1-12), or clear it with null. get_state lists slots in order.",
             {"slot":{"type":"integer","minimum":1,"maximum":12},
              "color":{"type":["array","null"],"items":NUMBER,"minItems":4,"maxItems":4}}),
        tool("get_corner_uv", "Inspect one face corner's UV. Batch and corner indices start at zero.", {"mesh":TEXT,"batch":FRAME,"corner":FRAME}),
        tool("set_corner_uv", "Change a single mesh face corner, preserving UV seams.", {"mesh":TEXT,"batch":FRAME,"corner":FRAME,"u":NUMBER,"v":NUMBER}),
        tool("register_image", "Register an external PNG, JPEG or PPM. get_state lists project image IDs and paths.", {"path": TEXT}),
        tool("set_material_property", "Set a material uniform or image slot. For a slot supply one catalog ID, 0 for the default, or -1 for none.",
             {"material": TEXT, "property": TEXT, "values": MATERIAL_VALUE}),
        tool("key_material_property", "Key a uniform in the open material clip at a zero-based local frame. Image slot keys hold until the next key. Numeric uniforms interpolate component-wise.",
             {"material": TEXT, "property": TEXT, "values": MATERIAL_VALUE, "frame": FRAME}),
        tool("remove_material_key", "Remove a keyed property in the open material clip at a zero-based local frame. Pass null for all properties at that frame.",
             {"material": TEXT, "property": OPTIONAL_TEXT, "frame": FRAME}),
        tool("bake_ragdoll_take", "Simulate the open ragdoll scene at its configured physics speed. Place synchronized skin and moving collider tracks over the timeline. Returns the absolute breakaway frame. Save explicitly.", {"name": TEXT, "trigger_frame": FRAME}),
        tool("key_clip_pose", "Insert or replace a linear key in a named pose clip at a zero-based local frame. Translation and XYZ Euler degrees are relative to the authored node pose.", {"clip": TEXT, "frame": FRAME, "translate": VECTOR3, "rotate": VECTOR3, "scale": VECTOR3}),
        tool("inspect_camera", "View the scene through a named camera. Pass null to return to viewport navigation.", {"name": OPTIONAL_TEXT}),
        tool("add_camera", "Create a scene camera from the current viewport view and select it.",
             {"name": TEXT}),
        tool("set_camera_cut", "Switch render cameras at an absolute frame. Use the camera node name from get_state, or null to remove the cut.",
             {"frame": FRAME, "camera": OPTIONAL_TEXT}),
        tool("add_light", "Create and select a light facing local negative Z. Use 45 degrees and a 1 by 1 area for unused shape parameters.",
             {"name": TEXT, "kind": {"type": "string", "enum": ["point", "directional", "spot", "area"]},
              "x": NUMBER, "y": NUMBER, "z": NUMBER, "red": NUMBER, "green": NUMBER, "blue": NUMBER,
              "intensity": NUMBER, "spot_degrees": NUMBER, "area_width": NUMBER, "area_height": NUMBER}),
        tool("focus_view", "Focus a named node at its world-space origin for orbit and zoom. Pass null to frame the whole scene.",
             {"name": OPTIONAL_TEXT}),
        tool("orbit_view", "Orbit the preview by relative yaw and pitch in degrees. Defaults to the scene center until a mesh is focused.",
             {"yaw": {"type": "number"}, "pitch": {"type": "number"}}),
        tool("reset_view", "Reset focus, orbit, pan and zoom to the imported camera view."),
        tool("set_view", "Set preview pan and zoom. Positive x/y shifts right/up. A zoom of 1 is the default framing.",
             {"x": {"type": "number"}, "y": {"type": "number"},
              "zoom": {"type": "number", "minimum": 0.2, "maximum": 20}}),
        tool("render_video", "Export MP4 via FFmpeg, replacing an existing output. Defaults to the saved movie. Set live to export current unsaved edits from a temporary snapshot.",
             {"output":TEXT,"live":{"type":"boolean"}}, optional=("live",)),
    )
}


def quoted_token(value):
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


def validate(name, arguments):
    if name not in TOOLS:
        raise ValueError(f"Unknown tool: {name}")
    schema = TOOLS[name]["inputSchema"]
    properties = schema["properties"]
    required = set(schema["required"])
    if (not isinstance(arguments, dict) or not required <= arguments.keys()
            or not arguments.keys() <= properties.keys()):
        raise ValueError(f"Expected arguments: {', '.join(schema['required']) or '(none)'}")
    for key, value in arguments.items():
        spec = properties[key]
        expected = spec["type"]
        if expected == "number":
            valid = type(value) in (float, int) and abs(value) <= 1e30 and math.isfinite(value)
            if valid and "minimum" in spec:
                valid = spec["minimum"] <= value <= spec["maximum"]
        elif expected == "array" and spec["items"]["type"] == "string":
            valid = isinstance(value,list) and all(isinstance(v,str) and v and not any(c in v for c in "\0\r\n") for v in value)
        elif expected == "array" and spec["items"]["type"] == "integer":
            item = spec["items"]
            valid = isinstance(value, list) and len(value) >= spec["minItems"] and all(
                type(v) is int and item["minimum"] <= v <= item["maximum"] for v in value)
        elif spec.get("items") == VECTOR3:
            valid = (isinstance(value, list) and spec["minItems"] <= len(value) <= 0xffffff
                     and all(isinstance(point, list) and len(point) == 3
                             and all(type(v) in (float, int) and abs(v) <= 1e30 and math.isfinite(v)
                                     for v in point) for point in value))
        elif expected == "array":
            valid = (isinstance(value, list) and spec["minItems"] <= len(value) <= spec["maxItems"]
                     and all(type(item) in (float, int) and abs(item) <= 1e30 and math.isfinite(item)
                             for item in value))
        elif name == "eval_project":
            valid = isinstance(value,str) and 0 < len(value.encode("utf-8")) <= 65536 and "\0" not in value
        elif expected == "integer":
            valid = type(value) is int and -(2**31) <= value < 2**31
        elif expected == "boolean":
            valid = type(value) is bool
        else:
            valid = ((isinstance(value, str) and bool(value) and
                      not any(c in value for c in "\0\r\n")) or
                     (value is None and isinstance(expected, list)))
        if valid and "exclusiveMinimum" in spec:
            valid = value > spec["exclusiveMinimum"]
        if valid and "enum" in spec:
            valid = value in spec["enum"]
        if not valid:
            raise ValueError(f"Invalid value for {key}")


def encode_capture(pixels, width, height):
    # GLES rows start at the bottom. The window alpha channel is not a mask.
    if len(pixels) != width * height * 4:
        raise RuntimeError("Incomplete frame capture")
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))
    rgba = bytearray(pixels)
    rgba[3::4] = b"\xff" * (width * height)
    stride = width * 4
    rows = b"".join(b"\0" + rgba[i:i+stride] for i in range(len(rgba)-stride, -1, -stride))
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows, 3)) + chunk(b"IEND", b"")


class ToyFix:
    def __init__(self, executable):
        self.executable = executable
        self.directory = executable.parent / "live"
        if sys.platform == "darwin":
            self.directory = Path.home() / "Library/Application Support/ToyFix/ToyFix/live"
        self.window_id = None

    def windows(self):
        result = {}
        for file in sorted(self.directory.glob("*/state.json")):
            ident = file.parent.name
            if len(ident) != 32 or any(c not in "0123456789abcdef" for c in ident):
                continue
            try:
                if time.time() - file.stat().st_mtime <= 15:
                    state = json.loads(file.read_bytes())
                    result[ident] = {"window_id": ident, "scene": state["scene"], "frame": state["frame"]}
            except (OSError, ValueError, KeyError):
                continue
        return result

    def target(self, *, replace_stale=False):
        windows = self.windows()
        if self.window_id in windows:
            return self.window_id
        if self.window_id is not None and not replace_stale:
            return None
        self.window_id = None
        if len(windows) > 1:
            raise RuntimeError("More than one ToyFix window is open. Use list_windows and attach_window.")
        if windows:
            self.window_id = next(iter(windows))
        return self.window_id

    def request(self, command, argument=""):
        window_id = self.target()
        if window_id is None:
            raise RuntimeError("No active ToyFix window. Use list_windows, attach_window, or open_scene.")
        ident = uuid.uuid4().hex
        directory = self.directory / window_id
        request = directory / f"request-{ident}"
        temporary = request.with_suffix(".tmp")
        reply = directory / f"reply-{ident}"
        try:
            temporary.write_bytes(f"{command}\n{argument}\n".encode("utf-8"))
            temporary.replace(request)
            deadline = time.monotonic() + 45
            while time.monotonic() < deadline:
                if reply.exists():
                    response = json.loads(reply.read_bytes())
                    reply.unlink()
                    if "error" in response:
                        raise RuntimeError(response["error"])
                    result = response["result"]
                    if command == "get_corner_uv" and isinstance(result, list):
                        result = {"uv": result}
                    return {"window_id": window_id, **result}
                if not directory.is_dir():
                    raise RuntimeError("The attached ToyFix window closed")
                time.sleep(0.025)
            raise RuntimeError("Timed out waiting for the ToyFix window")
        finally:
            request.unlink(missing_ok=True)
            temporary.unlink(missing_ok=True)

    def open(self, scene):
        if self.target(replace_stale=True):
            return self.request("new_scene") if scene is None else self.request("open_scene", str(scene))
        if not self.executable.is_file():
            raise FileNotFoundError(f"Build ToyFix first. Executable missing: {self.executable}")
        ident = uuid.uuid4().hex
        process = subprocess.Popen(
            [str(self.executable), *([str(scene)] if scene else []), "--live-id", ident],
            cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0,
        )
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            if ident in self.windows():
                self.window_id = ident
                return self.request("get_state")
            if process.poll() is not None:
                raise RuntimeError(f"ToyFix exited during startup (exit code {process.returncode})")
            time.sleep(0.05)
        raise RuntimeError("ToyFix did not register its window before the startup timeout")

    def capture(self, name, output):
        target = self.target()
        if not target:
            raise RuntimeError("Open a ToyFix window first")
        ident = uuid.uuid4().hex
        raw = self.directory / target / (ident + ".rgba")
        try:
            result = self.request(name, ident)
            png = encode_capture(raw.read_bytes(), result["width"], result["height"])
        finally:
            raw.unlink(missing_ok=True)
        if output:
            path = local_path(output, ".png")
            with path.open("xb") as file:
                file.write(png)
            result["output"] = str(path)
        result["png"] = base64.b64encode(png).decode("ascii")
        return result

    def call(self, name, args):
        validate(name, args)
        if name in CAPTURES:
            return self.capture(name, args.get("output"))
        if name == "new_scene":
            return self.open(None)
        if name in {"undo","redo","leave_vertex_mode","get_physics_world","end_spline_preview"}:
            return self.request(name)
        if name in {"tap_node","get_mesh_geometry","get_mesh_uvs","get_spline_points"}:
            return self.request(name, args["name"])
        if name in {"add_empty","rename_node","set_parent"}:
            return self.request(name, " ".join(quoted_token(args[key]) for key in TOOLS[name]["inputSchema"]["properties"] if key in args))
        if name in {"set_dimensions","set_spline_point","add_spline_point","set_smooth_shading"}:
            fields = [quoted_token(args["name"])]
            if "point_name" in args:
                fields.append(quoted_token(args["point_name"]))
            if "index" in args:
                fields.append(str(args["index"]))
            if "smooth" in args:
                fields.append(str(int(args["smooth"])))
            else:
                fields.extend(map(str, args.get("dimensions", args.get("position"))))
            return self.request(name, " ".join(fields))
        if name == "set_light":
            if len(args) == 1:
                raise ValueError("Specify a light property")
            fields = [quoted_token(args["name"])]
            for key, value in args.items():
                if key != "name":
                    fields.extend([key, *map(str, value if isinstance(value, list) else [value])])
            return self.request(name, " ".join(fields))
        if name == "set_postprocessing":
            return self.request(name, str((ROOT / args["path"]).resolve(strict=True)) if args["path"] else "")
        if name in {"select_vertices","transform_vertices","set_vertex_positions"}:
            ids = args.get("vertices", [])
            if len(set(ids)) != len(ids):
                raise ValueError("Repeated vertex ID")
            fields = [quoted_token(args["name"]), str(len(ids)), *map(str, ids)]
            if name == "transform_vertices":
                if not args.keys() & {"position","rotation","scale"}:
                    raise ValueError("Specify a vertex transform")
                for key in ("position","rotation","scale"):
                    fields.extend(map(str, args.get(key, [1 if key=="scale" else 0]*3)))
            if name == "set_vertex_positions":
                if len(ids) != len(args["positions"]):
                    raise ValueError("Supply one position per vertex")
                fields.extend(str(x) for xyz in args["positions"] for x in xyz)
            return self.request(name, " ".join(fields))
        if name == "get_take":
            if args.get("sample",0) < 0:
                raise ValueError("Sample must be nonnegative")
            return self.request(name, f'{quoted_token(args["name"])} {args.get("sample", -1)}')
        if name in {"get_pose_keys","remove_pose_key","move_pose_key","set_key_interpolation"}:
            fields = [quoted_token(args["clip"])]
            fields.extend(str(args[k]) for k in ("frame","to","interpolation") if k in args)
            return self.request(name, " ".join(fields))
        if name == "remove_placement":
            return self.request(name, str(args["index"]))
        if name == "set_render_range":
            return self.request(name, f'{args["start"]} {args["end"]}')
        if name == "set_simulation_speed":
            return self.request(name, str(args["speed"]))
        if name == "start_interactive":
            return self.request(name, f'{int(args.get("record",False))} {int(args.get("paused",False))}')
        if name in {"pause_interactive","restart_interactive"}:
            return self.request(name, str(int(args.get("paused",args.get("discard_recording",False)))))
        if name == "step_interactive":
            return self.request(name, str(args.get("steps",1)))
        if name == "stop_interactive":
            return self.request(name, args.get("recording",""))
        if name == "list_windows":
            return {"windows": list(self.windows().values())}
        if name == "attach_window":
            ident = args["window_id"]
            if ident not in self.windows():
                raise ValueError("ToyFix window ID was not found")
            self.window_id = ident
            return self.request("get_state")
        if name == "set_record_set":
            mode=args["mode"]
            if (mode=="custom") != ("nodes" in args):
                raise ValueError("Supply nodes only for custom mode")
            return self.request(name, " ".join([mode, *(quoted_token(n) for n in args.get("nodes", []))]))
        if name == "eval_project":
            return self.request(name,args["source"])
        if name in {"inspect_rules", "get_record_set", "close_clip", "reset_view", "save_scene"}:
            return self.request(name)
        if name == "get_state":
            return self.request(name) if self.target() else {"running": False}
        if name == "save_scene_as":
            return self.request(name, str(local_path(args["path"], ".toyfix")))
        if name == "collect_project":
            folder = (ROOT / args["directory"]).resolve(strict=True)
            if not folder.is_dir() or not args["directory"]:
                raise ValueError("Choose an existing destination directory")
            return self.request(name, str(folder))
        if name == "open_scene":
            return self.open(local_path(args["path"], ".toyfix", must_exist=True))
        if name in {"create_clip", "open_clip", "create_material", "inspect_camera", "focus_view", "select_mesh", "remove_mesh"}:
            return self.request(name, args["name"] or "")
        if name == "create_material_clip":
            return self.request(name, f'{quoted_token(args["name"])} {quoted_token(args["material"])}')
        if name == "place_clip":
            return self.request(name, f'{quoted_token(args["clip"])} {quoted_token(args["node"] or "")} {args["frame"]}')
        if name == "move_clip":
            return self.request(name, f'{args["index"]} {args["frame"]}')
        if name == "test_drop":
            return self.request(name, quoted_token(args["name"]))
        if name == "set_drop_bone":
            return self.request(name, f'{quoted_token(args["name"])} {int(args["separate"])}')
        if name == "keep_drop":
            return self.request(name, str(args.get("sample", -1)))
        if name == "cancel_drop":
            return self.request(name)
        if name == "set_tap_clip":
            if ("target" in args) != ("clip" in args):
                raise ValueError("Choose both a target and a clip")
            return self.request(name, " ".join(quoted_token(args.get(k, "")) for k in ("name", "target", "clip")))
        if name == "set_release_cue":
            if "contact" in args and "frame" in args:
                raise ValueError("Choose either a frame or a contact source")
            cue = "clear"
            if "contact" in args:
                cue = "contact " + quoted_token(args["contact"])
            elif "frame" in args:
                cue = "frame " + str(args["frame"])
            return self.request(name, quoted_token(args["name"]) + " " + cue)
        if name in {"set_look_at", "set_follow_position"}:
            return self.request(name, f'{quoted_token(args["node"])} {quoted_token(args["target"] or "")}')
        if name in {"get_body", "get_behavior", "get_shader_info"}:
            return self.request(name, quoted_token(args["name"]))
        if name == "set_body_properties":
            if not args:
                raise ValueError("Specify friction, bounce or density")
            return self.request(name, " ".join(f"{key} {value}" for key, value in args.items()))
        if name == "set_body":
            shape = ["box", "sphere", "capsule", "cylinder", "plane"].index(args["shape"])
            fields = [quoted_token(args["name"]), args["body"], shape, *args["size"], int("push" in args),
                      *args.get("push", []), int(args.get("local_push", False))]
            for key in ("friction", "bounce", "density"):
                fields.append(int(key in args))
                if key in args:
                    fields.append(args[key])
            if "extra_box" in args:
                box = args["extra_box"]
                if len(box) not in (0, 6):
                    raise ValueError("Expected size XYZ and offset XYZ, or [] to remove the extra box")
                fields.extend(["@box", int(bool(box)), *box])
            if "sensor" in args:
                fields.extend(["@sensor", int(args["sensor"])])
            for field, tag in (("linear_factor", "@linear"), ("angular_factor", "@angular")):
                if field in args:
                    fields.extend([tag, *args[field]])
            if "velocity" in args or "angular_velocity" in args:
                fields.append("@motion")
                for key in ("velocity", "angular_velocity"):
                    fields.extend([int(key in args), *args.get(key, [])])
            return self.request(name, " ".join(map(str, fields)))
        if name == "add_spline":
            points=args["points"]
            return self.request(name, " ".join([quoted_token(args["name"]),str(len(points)),*(str(v) for p in points for v in p)]))
        if name in {"bake_spline","preview_spline"}:
            return self.request(name, " ".join([quoted_token(args["spline"]),quoted_token(args["target"]),str(args["start"]),str(args["end"]),str(int(args["track_location"])),str(int(args["track_rotation"]))]))
        if name == "duplicate_mesh":
            return self.request(name, " ".join(map(str, args["offset"])))
        if name == "repeat_duplicate":
            return self.request(name)
        if name in {"clear_parent", "toggle_selection"}:
            return self.request(name, args["name"])
        if name == "add_primitive":
            values = [args["kind"], *map(str, args["dimensions"])]
            if "parent" in args:
                values.append(quoted_token(args["parent"]))
            return self.request(name, " ".join(values))
        if name == "add_rectangle":
            name_token = quoted_token(args["name"])
            numbers = " ".join(str(args[key]) for key in ("width", "height", "x", "y", "z"))
            return self.request(name, f"{name_token} {numbers}")
        if name == "add_mesh":
            source = local_path(args["source_scene"], ".toyfix", must_exist=True)
            tokens = (str(source), args["name"], args["new_name"] or "")
            return self.request(name, " ".join(map(quoted_token, tokens)))
        if name == "add_character":
            if any(c.isspace() or ord(c) < 32 or 127 <= ord(c) <= 133 for c in args["name"]):
                raise ValueError("Enter a node name without spaces")
            extension = Path(args["path"]).suffix.lower()
            if extension not in {".blend", ".fbx"}:
                raise ValueError("Choose a .blend or .fbx character file")
            source = local_path(args["path"], extension, must_exist=True)
            executable = args["blender"] or shutil.which("blender")
            if not executable:
                raise FileNotFoundError("Pass the Blender executable path or put Blender on PATH")
            state = self.request("get_state")
            directory = Path(state["scene"]).parent / "character-assets" / uuid.uuid4().hex
            directory.mkdir(parents=True)
            converted = directory / "character.toyfix"
            accepted = False
            try:
                command = [executable, "-b", "--factory-startup", "--python-exit-code", "1",
                           "--python", str(ROOT / "blender" / "import_character.py"), "--",
                           str(source), str(converted), "--name", args["name"]]
                if "diffuse_image" in args:
                    command.extend(["--diffuse-image", args["diffuse_image"]])
                subprocess.run(command, capture_output=True, text=True, timeout=120, check=True)
                tokens = (str(converted), args["name"], "")
                result = self.request("add_mesh", " ".join(map(quoted_token, tokens)))
                accepted = True
                return result
            except subprocess.CalledProcessError as error:
                raise RuntimeError(error.stdout[-2000:] or error.stderr[-2000:] or "Character import failed") from error
            finally:
                if accepted:
                    converted.unlink(missing_ok=True)
                    if not any(directory.iterdir()):
                        directory.rmdir()
                elif converted.is_file():
                    # Preserve texture files if a live request failed after delivery.
                    converted.unlink()
                if directory.exists() and not any(directory.iterdir()):
                    directory.rmdir()
        if name == "set_character_clip":
            values = (args["first_frame"], args["last_frame"], args["first_sample"],
                      args["last_sample"], int(args["loop"]))
            return self.request(name, f'{quoted_token(args["name"])} {quoted_token(args["clip"])} '
                                      + " ".join(map(str, values)))
        if name == "get_grid":
            return self.request(name)
        if name == "set_grid":
            if not args:
                raise ValueError("Specify at least one grid setting")
            tokens = []
            for key, value in args.items():
                tokens.append(key)
                if key == "center":
                    tokens.extend(map(str, value))
                else:
                    tokens.append(str(int(value)) if isinstance(value, bool) else value)
            return self.request(name, " ".join(tokens))
        if name == "set_vertex_pivot":
            return self.request(name, " ".join([quoted_token(args["name"]), args["target"], *map(str,args.get("vertices", []))]))
        if name == "apply_transform":
            return self.request(name, f'{quoted_token(args["name"])} {args["part"]}')
        if name in {"get_transform", "set_transform", "transform_selection"}:
            values = [] if name == "transform_selection" else [quoted_token(args["name"])]
            for field in ("position", "rotation", "scale"):
                if field in args:
                    values.extend([field, *map(str, args[field])])
            return self.request(name, " ".join(values))
        if name == "rotate_node":
            return self.request(name, f'{quoted_token(args["name"])} {args["axis"]} {args["degrees"]}')
        if name == "assign_shader":
            return self.request(name, str(local_path(args["path"], ".shader", must_exist=True)) if args["path"] else "")
        if name == "add_camera":
            return self.request(name, quoted_token(args["name"]))
        if name == "duplicate_material":
            return self.request(name, " ".join(quoted_token(args[key]) for key in ("name", "new_name")))
        if name == "assign_material":
            return self.request(name, " ".join(quoted_token(args[key]) for key in ("mesh", "material")))
        if name == "set_material_shader":
            path = str(local_path(args["path"], ".shader", must_exist=True)) if args["path"] else ""
            return self.request(name, f'{quoted_token(args["material"])} {quoted_token(path)}')
        if name in {"get_corner_uv", "set_corner_uv"}:
            request = f'{quoted_token(args["mesh"])} {args["batch"]} {args["corner"]}'
            if name == "set_corner_uv":
                request += f' {args["u"]} {args["v"]}'
            return self.request(name, request)
        if name == "register_image":
            return self.request(name, str(Path(args["path"]).resolve(strict=True)))
        if name == "set_palette_swatch":
            return self.request(name, " ".join(map(str, [args["slot"], *(args["color"] or [])])))
        if name in {"set_material_property", "key_material_property"}:
            prop = args["property"]
            if not prop.isascii() or not prop.isidentifier():
                raise ValueError("Expected a shader uniform identifier")
            values = args["values"]
            numbers = " ".join(map(str, values))
            request = f'{quoted_token(args["material"])} {prop} {len(values)} {numbers}'
            if name == "key_material_property":
                request += f' {args["frame"]}'
            return self.request(name, request)
        if name == "remove_material_key":
            return self.request(name, f'{quoted_token(args["material"])} {args["frame"]} '
                                      f'{quoted_token(args["property"] or "")}')
        if name == "bake_ragdoll_take":
            return self.request(name, f'{quoted_token(args["name"])} {args["trigger_frame"]}')
        if name == "key_clip_pose":
            values = [str(v) for key in ("translate", "rotate", "scale") for v in args[key]]
            return self.request(name, " ".join([quoted_token(args["clip"]), str(args["frame"]), *values]))
        if name == "set_camera_cut":
            return self.request(name, f'{args["frame"]} {quoted_token(args["camera"] or "")}')
        if name == "add_light":
            numbers = " ".join(str(args[key]) for key in (
                "x", "y", "z", "red", "green", "blue", "intensity",
                "spot_degrees", "area_width", "area_height",
            ))
            return self.request(name, f'{quoted_token(args["name"])} {args["kind"]} {numbers}')
        if name == "orbit_view":
            return self.request(name, f'{args["yaw"]} {args["pitch"]}')
        if name == "set_view":
            return self.request(name, f'{args["x"]} {args["y"]} {args["zoom"]}')
        if name == "set_playing":
            return self.request(name, json.dumps(args["playing"]))
        if name == "set_project_notes":
            if args["path"] is None:
                return self.request(name)
            path = (ROOT / args["path"]).resolve()
            if not path.is_file() or "\n" in str(path) or "\r" in str(path):
                raise ValueError(f"Expected a notes file: {path}")
            return self.request(name, str(path))
        if name == "set_frame_rate":
            return self.request(name, str(args["fps"]))
        if name == "set_resolution":
            return self.request(name, f'{args["width"]} {args["height"]}')
        if name == "set_frame":
            return self.request(name, str(args["frame"]))
        state = self.request("get_state")
        output = local_path(args["output"], ".mp4")
        if args.get("live"):
            with tempfile.TemporaryDirectory(prefix="toyfix-render-") as directory:
                snapshot = self.request("collect_project", directory)
                self.export(snapshot["scene"], output)
        else:
            if not state["scene"]:
                raise ValueError("Save the project or use live=true to export a temporary snapshot")
            self.export(state["scene"], output)
        return {"output":str(output), "scene":state["scene"]}

    def export(self, scene, output):
        encoded = subprocess.run(
            [sys.executable, str(ROOT / "render_video.py"), str(self.executable), scene, str(output)],
            cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        if encoded.returncode:
            raise RuntimeError(encoded.stderr.decode("utf-8", errors="replace").strip() or "Video export failed")


def local_path(value, extension, must_exist=False):
    path = (ROOT / Path(value)).resolve(strict=must_exist)
    if path.suffix.lower() != extension:
        raise ValueError(f"Expected a {extension} path")
    if must_exist and not path.is_file():
        raise ValueError(f"Expected a file: {path}")
    return path


class RpcError(Exception):
    def __init__(self, code, message):
        super().__init__(message)
        self.code = code


def dispatch(app, message):
    method = message.get("method")
    params = message.get("params", {})
    if not isinstance(params, dict):
        raise RpcError(-32602, "Expected object params")
    if method == "initialize":
        version = params.get("protocolVersion")
        return {
            "protocolVersion": version if isinstance(version, str) and version in PROTOCOLS else DEFAULT_PROTOCOL,
            "capabilities": {"tools": {}},
            "serverInfo": {"name": "toyfix", "version": "1.0.0"},
            "instructions": "Use list_windows and attach_window to choose an open ToyFix window. A single open window is selected automatically. Paths can be absolute or relative to the ToyFix repository.",
        }
    if method == "ping":
        return {}
    if method == "tools/list":
        return {"tools": list(TOOLS.values())}
    if method == "tools/call":
        name = params.get("name")
        if not isinstance(name, str):
            raise RpcError(-32602, "Expected tool name")
        try:
            result = app.call(name, params.get("arguments", {}))
        except (OSError, ValueError, RuntimeError) as error:
            return {"isError": True, "content": [{"type": "text", "text": str(error)}]}
        content = []
        if name in CAPTURES:
            content.append({"type":"image","mimeType":"image/png","data":result.pop("png")})
        content.append({"type":"text","text":json.dumps(result)})
        return {"structuredContent": result, "content": content}
    raise RpcError(-32601, "Method not found")


def serve(app):
    for line in sys.stdin.buffer:
        ident = None
        try:
            try:
                message = json.loads(line)
            except (ValueError, UnicodeError) as error:
                raise RpcError(-32700, "Invalid JSON") from error
            if not isinstance(message, dict) or message.get("jsonrpc") != "2.0" or not isinstance(message.get("method"), str):
                raise RpcError(-32600, "Invalid request")
            if "id" not in message:
                continue
            ident = message["id"]
            response = {"result": dispatch(app, message)}
        except RpcError as error:
            response = {"error": {"code": error.code, "message": str(error)}}
        sys.stdout.buffer.write(json.dumps({"jsonrpc": "2.0", "id": ident, **response}).encode("utf-8") + b"\n")
        sys.stdout.buffer.flush()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    executable = "toyfix.exe" if os.name == "nt" else "toyfix"
    bundled = ROOT / executable
    if sys.platform == "darwin" and ROOT.name == "Resources":
        bundled = ROOT.parent / "MacOS" / executable
    parser.add_argument("--app", type=Path,
                        default=bundled if bundled.is_file() else ROOT / "build" / "clang" / executable)
    args = parser.parse_args()
    serve(ToyFix(args.app.resolve()))


if __name__ == "__main__":
    main()
