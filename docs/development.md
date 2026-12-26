# Building and developing ToyFix

Run these commands from the repository root. For a ready-to-run app, see
[desktop releases](https://github.com/blunderitis/toyfix/releases/latest).
For editor controls, see the [user guide](https://toyfix.org/guide/).

## Source dependencies

Initialize the BitGUI submodule and check out the version of
[Plague Scheme](https://github.com/blunderitis/plague-scheme) used by the desktop builds.
CMake expects the embedding library in a sibling checkout named `plague-scheme`.

```sh
git submodule update --init third_party/bitgui
git clone https://github.com/blunderitis/plague-scheme.git ../plague-scheme
git -C ../plague-scheme checkout dbdc62139db9bd820a35db12488a037e7b0895c9
```

## Desktop build

Install CMake, Ninja, Clang, SDL 3.2 or newer, and OpenGL ES 3 development headers and libraries. On Windows, run the commands in an x64 Visual Studio Developer
Command Prompt with the C++ tools and Windows SDK installed. Use a Clang version
compatible with the installed MSVC standard library. On Linux, use SDL's
development package or build SDL from source. An EGL/GLES 3 driver and a
display session are required for both preview and export. On Linux, native dialogs for saving and selecting assets
require the XDG Desktop Portal with a file-chooser backend for your
desktop, or Zenity on PATH. SDL selects the available backend automatically.

```sh
cmake --preset clang
cmake --build --preset clang
```

The Linux build uses Mesa or a vendor GLES implementation. CMake looks for
`GLES3/gl3.h` and the GLES client library (often named `libGLESv2` even
when it implements ES 3). A separate GLES SDK such as ANGLE can be located
with `CMAKE_PREFIX_PATH`. Its matching EGL and GLES runtime libraries must
be available to SDL and the executable.

For an SDL source checkout, configure with
`cmake --preset clang -DTOYFIX_SDL_SOURCE=/path/to/SDL`. For an installed SDL
outside the default discovery paths, pass `-DCMAKE_PREFIX_PATH=/path/to/install`.

Run `build/clang/toyfix` on Linux or `build/clang/toyfix.exe` on Windows.
To check the build, run these commands (add `.exe` to the last command on Windows).

```sh
cmake --build --preset clang --target toyfix_checks
build/clang/toyfix_checks
```

The [desktop workflow](../.github/workflows/desktop-builds.yml) lists the
packages and build flags used for the Linux and Windows releases.
For the universal macOS 0.9 app, see the [Mac release branch](https://github.com/blunderitis/toyfix/tree/release/macos-0.9)
and its [packaging workflow](https://github.com/blunderitis/toyfix/blob/release/macos-0.9/.github/workflows/desktop-builds.yml).

## Android debug APK

The Android build targets ARM64, Android 8.0 (API 26) or newer, and OpenGL ES 3.0.
See [touch controls and opening projects](https://toyfix.org/guide/#touch).

On Linux, use the same submodules and sibling Plague Scheme checkout as the
desktop build. Install JDK 17, CMake, Ninja, Bash and Python 3. Set
`ANDROID_HOME` to the SDK directory and `JAVA_HOME` to the JDK. With Android
command-line tools, install the following SDK components and build from the
repository root.

```sh
sdkmanager --sdk_root="$ANDROID_HOME" "platform-tools" "platforms;android-36" \
    "build-tools;35.0.0" "ndk;28.2.13676358"
git clone --depth 1 --branch release-3.4.20 https://github.com/libsdl-org/SDL.git ../SDL-android
export TOYFIX_SDL_SOURCE="$PWD/../SDL-android"
android/build-debug-apk.sh
```

### Install on a device

Enable USB debugging, connect the device and authorize the computer.
Save any work in the running app before updating it. Choose the serial
of the intended device from the list and replace `SERIAL` below.

```sh
export PATH="$ANDROID_HOME/platform-tools:$PATH"
adb devices -l
adb -s SERIAL install -r build/android/toyfix-arm64-debug.apk
adb -s SERIAL shell am start -W -n dev.mandala.toyfix/.ToyFixActivity
```

### Isolated device checks

Use this disposable package to test without replacing the regular app or
accessing its projects. Omit the intent extra to test the normal save prompt.
Uninstalling the test package removes its test data.

```sh
android/build-debug-apk.sh --dev-check
adb -s SERIAL install -r build/android/toyfix-arm64-dev-check.apk
adb -s SERIAL shell am start -S -W -n dev.mandala.toyfix.devcheck/dev.mandala.toyfix.ToyFixActivity --ez disable-save-warning true
# Exercise the feature and inspect the result.
adb -s SERIAL shell am force-stop dev.mandala.toyfix.devcheck
adb -s SERIAL uninstall dev.mandala.toyfix.devcheck
```

### Google Play bundle

The Play build uses the same native libraries, Java code and assets as the
sideload APK. Install Google's [bundletool 1.18.3](https://github.com/google/bundletool/releases/tag/1.18.3)
at `$ANDROID_HOME/bundletool/bundletool-all-1.18.3.jar`, or set
`BUNDLETOOL_JAR` to the downloaded JAR.

```sh
android/build.sh --play "$VERSION_CODE" "$VERSION_NAME"
```

Set the two variables to the Play version code and the version name shown to testers.
Increase the code for each new upload. The script signs and verifies
`build/android/toyfix-arm64-<version-code>.aab` with JDK 17's `jarsigner` and validates
it with bundletool. The release manifest targets API 36, supports API 26 and
later, and uses the application ID `dev.mandala.toyfix`.

The upload keystore (`upload.p12`, alias `toyfix-upload`) and its password
file (`upload-password`) live under `~/.local/share/toyfix-signing/`.
Set `TOYFIX_SIGNING_DIR` to use another private location. Keep a recoverable
encrypted backup. The public certificate is `upload-certificate.pem`.
In Play Console, create an internal testing release, choose Google's
app-signing key option on first enrollment, and upload the signed AAB.

## Running and debugging

### Launch an Interactive project

```sh
toyfix --interactive --no-mouse-camera examples/air-hockey/air-hockey.toyfix
```

**-i** or **--interactive** starts the same unrecorded run as **F5**. Mouse
camera controls default to enabled. **--no-mouse-camera** disables mouse pan,
orbit and wheel zoom during Interactive runs in this window. Gameplay clicks
and keyboard controls still work. **Esc** returns to the editor. Use **--help**
for the complete command line.

For development checks, launch with `toyfix --disable-save-warning project.toyfix`.
Closing that window discards unsaved edits immediately. Opening another scene
or starting a new one still prompts if the current scene has unsaved edits.

### Windows crash reports

If ToyFix encounters an unhandled Windows exception, it attempts to write a
local minidump in `%LOCALAPPDATA%\ToyFix\Crashes` before Windows terminates
the process. A dump includes thread stacks and can contain private data.
Share it only if you choose to. Fatal errors that bypass exception filters
(such as fast-fail), a debugger, or a damaged process can prevent a dump.

The Windows x64 Clang preset produces `toyfix.pdb` beside `toyfix.exe`.
Archive the executable and PDB together for each build you distribute. To
diagnose a report, open the `.dmp` in Visual Studio or WinDbg and point the
symbol and image paths at that build. A later rebuild can have different symbols.

## Blender and video export

Set the active camera, output resolution, frame rate, and frame range in
Blender. In Blender 4.0, install [the add-on](../blender/export_toyfix.py) through **Edit > Preferences > Add-ons > Install**, enable **ToyFix Scene Exporter**, then choose **File > Export > ToyFix Scene (.toyfix)**. To export from the command line, run the following from the repository root.

```sh
blender -b scene.blend --python-exit-code 1 -P blender/export_toyfix.py -- scene.toyfix
build/clang/toyfix scene.toyfix
```

### Try the demo

```sh
blender -b --python-exit-code 1 -P examples/make_demo.py -- build/demo.blend
blender -b build/demo.blend --python-exit-code 1 -P blender/export_toyfix.py -- build/demo.toyfix
build/clang/toyfix build/demo.toyfix
```

The demo has a textured cube, a sphere for trying the UV shader, and a keyed
camera move.

### Export a saved movie

Install Python 3 and FFmpeg with libx264. To render the saved frame range
from a Linux build, run the following command.

```sh
python3 render_video.py build/clang/toyfix scene.toyfix output.mp4
```

Windows uses `python` and `build/clang/toyfix.exe`. See the
[export guide](https://toyfix.org/guide/#video) for camera cuts, preview
and postprocessing.

## Live automation with MCP

Build and launch ToyFix. The local MCP server uses Python 3 and discovers
open ToyFix windows from the same build. If one window is open, Codex attaches
automatically. If several are open, use `list_windows` and `attach_window`.
`open_scene` starts a window if none is open. Windows remain open between
Codex threads, and reconnecting lets you continue editing the same scene.

Register the server on Windows, then reopen the Codex thread.

```powershell
codex mcp add toyfix -- python C:/path/to/toyfix/toyfix_mcp.py
```

On Linux, use `python3` and the absolute path to your checkout. If Codex cannot
find Python on PATH, use the absolute Python executable path. For a custom
ToyFix build, pass `--app /path/to/toyfix` after the script path.

The server advertises the current commands and argument schemas through MCP
`tools/list`. See the [tool guide](https://toyfix.org/guide/#codex) for setup
on macOS and the commands for each editing task.

- `capture_viewport` returns the live window with its HUD. `capture_render`
  returns a clean movie-camera preview fitted to the window. Both return
  PNG images and accept an optional new output path.
- `get_mesh_geometry` lists vertex IDs, local coordinates and faces.
  `get_mesh_uvs` lists corners in the same order. Edit IDs directly with
  `set_vertex_positions` or `transform_vertices`. Use `undo` and `redo`
  to step through editor history.
- `get_pose_keys` reports zero-based local frames. Use `move_pose_key`,
  `remove_pose_key` and `set_key_interpolation` to edit the clip.
  Movie placements and `set_render_range` use absolute frames.
- For a reproducible Bullet3 run, call `start_interactive` with `record`
  and `paused` true. Use `tap_node` and `step_interactive` to advance the
  action. Each tick is 1/60 of a simulation second. Inspect `get_state`
  for positions and the recorded frame count. Call `stop_interactive`
  with `recording` set to `keep` or `discard`. Inspect the returned
  `kept_take` name with `get_take`, then use `place_clip` with a null node.
- Use `save_scene_as` for a new project and `save_scene` for later edits.
  `render_video` exports the saved movie by default. Pass `live` as true to
  export a temporary snapshot including unsaved edits.

Video export uses FFmpeg and may need a longer Codex tool timeout. You can set it
in Codex’s `config.toml`.

```toml
[mcp_servers.toyfix]
command = "python"
args = ["C:/path/to/toyfix/toyfix_mcp.py"]
tool_timeout_sec = 300
```

Try asking Codex to open `examples/two-shader-panels.toyfix`, seek to frame
84, and report both mesh names and their shaders.

### Rigid arm example

Open [rigid-arm.toyfix](../examples/rigid-arm.toyfix) and press **Space**. The
shoulder, elbow, and wrist are parented nodes with sampled Blender keyframes.
The preview and object picking use the same transforms at each frame.
Parent links and world positions are available in MCP `get_state`.

Try asking Codex to seek to frame 40 and rotate **Shoulder** 25 degrees
around Z. `rotate_node` applies an offset in parent space to each sample,
preserving the node's pivot and moving its descendants live. Removing a node
keeps its surviving children at their existing world poses throughout the
timeline. Importing an individual mesh from a hierarchy uses its first-frame
world pose.

Generate editable Blender source with
`blender -b --python-exit-code 1 -P examples/make_rigid_arm.py -- build/rigid-arm.blend`.
This workflow covers rigid object hierarchies. Mesh deformation, armature
skinning, and inverse kinematics are outside the exporter.
