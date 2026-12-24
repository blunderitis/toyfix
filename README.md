# ToyFix

![ToyFix artwork](artwork/ToyFix.png)

ToyFix is a keyboard-first desktop tool for editing and rendering scenes through
OpenGL ES 3.0. Animate node transforms and material properties, light the scene,
cut between cameras, and export an MP4. Control the live viewport by hand or
through Codex and MCP. Blender import and ToyFX shaders are supported.

See the [development roadmap](docs/roadmap.html) for the planned native scene creation workflow, mesh gallery, and ToyFix visual looks.

## Releases and license

[Download ToyFix 0.9 for Linux or Windows](https://github.com/blunderitis/toyfix/releases/tag/v0.9).
ToyFix's original software is
[MIT licensed](LICENSE). Third-party software, fonts, artwork, meshes and other
assets retain their respective terms. See [third-party notices](THIRD_PARTY_NOTICES.md).

## Project files

New projects save as one portable `.toyfix` file. It's a standard ZIP containing
`scene.toyfix`, its sidecars and the referenced assets. Send or rename the whole
file. Open it directly in ToyFix or inspect it with a ZIP reader.

- **Save** preserves the current format. Existing text projects stay unpacked.
- **Project → Save As (ZIP)** packs the current edits, including textures, shaders,
  notes and scripts, and switches to the saved file. Choose a new name to keep
  the original. Edits to the original assets no longer affect the packed copy.
- **Project → Collect unpacked** writes an editable folder and keeps the current
  project open. Open the text scene in that folder to work with separate files.

MCP exposes the same operations through `save_scene`, `save_scene_as` (new path
only) and `collect_project`. Inspect `packed` in `get_state` to check the format.

### Crash recovery

After an unexpected exit, start ToyFix normally. **Recover** opens the last
complete draft as an unsaved copy. Save it under a new name. **Later** keeps
the draft for another launch. **Discard draft** removes just that draft.

ToyFix keeps a private draft per window, separate from the project. It starts
after two seconds of unsaved edits and checks for changes every 20 seconds.
Save or discard the changes to retire the draft. The last few edits and a
simulation recording you haven't kept yet can be lost. Windows launched with
`--live-id` skip the startup prompt so automation can connect immediately.

## Build

Check out [Plague Scheme](https://github.com/blunderitis/plague-scheme) at revision `dbdc62139db9bd820a35db12488a037e7b0895c9` in the sibling directory `../plague-scheme`. CMake builds its embedding library with ToyFix.

Initialize the BitGUI submodule from the repository root before configuring:

~~~sh
git submodule update --init third_party/bitgui
~~~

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
with `CMAKE_PREFIX_PATH`; its matching EGL and GLES runtime libraries must
be available to SDL and the executable. The `gles2` branch preserves the
previous desktop OpenGL 2 renderer.

For an SDL source checkout, configure with
`cmake --preset clang -DTOYFIX_SDL_SOURCE=/path/to/SDL`. For an installed SDL
outside the default discovery paths, pass `-DCMAKE_PREFIX_PATH=/path/to/install`.

### Android debug APK

The initial phone build targets 64-bit ARM, Android 8.0 (API 26) or newer,
and OpenGL ES 3.0. It opens the bundled chair scene in landscape and keeps
the bundled project in app-private storage. Use **Project → Open** for a packed
`.toyfix` in Downloads. For an unpacked scene with separate assets, use
**Project → Open project folder** and select its containing folder. **Save As (ZIP)**
opens the Android file picker for a single document. The editor retains its desktop
keyboard shortcuts. Select is the default on every device. Click or tap a mesh to pick it.
Tap the mode button beside Power once to switch between Pick and Orbit. Tap the focus brackets in either mode to frame the
selection, just like **F**. Double-tap or double-click Focus to deselect everything. Zoom Extents beside Focus fits the whole scene and keeps the selection (Home). Tap the gamepad at the end of the toolbar to enter Interactive
mode (**F5**). Tap the lit gamepad to return to the editor (**Esc**). **Alt+1** chooses Select and **Alt+2** chooses Orbit. **Alt+arrows**
rotate in Orbit. In either mode, slide two fingers to pan and pinch to zoom. Hover a mouse or pen over a control for its tooltip. On touch, open **Window > Show control labels** for toolbar captions. **F9**, then **L**, toggles the same setting. Project, Save and Window sit beside the gamepad. Choose **Window > Left-handed toolbar** (or **F9**, then **H**) to put the gamepad on the left. ToyFix remembers this preference across projects and restarts. The Menu key opens Project. Left and Right switch toolbar menus, Up and Down choose a row, and Enter runs it.

Use Move, Rotate or Scale to start a transform. Pick an optional axis, drag in the viewport, then tap the checkmark to apply or the cross to cancel. Undo and Redo sit beside the transform tools. On narrower windows, look under Transform or the three-dot menu. The menu also opens Add, the scene navigator, Object/Vertex mode, project files and recording. Key appears while editing a pose clip. In Interactive, the bar offers Pause/Resume and single-step for runs that support pausing, plus Restart. A recording has Keep and Discard buttons.

On Linux, use the same submodules and sibling Plague Scheme checkout as the
desktop build. Install JDK 17, CMake, Ninja, Bash and Python 3. Set
`ANDROID_HOME` to the SDK directory and `JAVA_HOME` to the JDK. With Android
command-line tools, install the following SDK components and build from the
repository root:

```sh
sdkmanager --sdk_root="$ANDROID_HOME" "platform-tools" "platforms;android-36" \
    "build-tools;35.0.0" "ndk;28.2.13676358"
git clone --depth 1 --branch release-3.4.20 https://github.com/libsdl-org/SDL.git ../SDL-android
export TOYFIX_SDL_SOURCE="$PWD/../SDL-android"
android/build-debug-apk.sh
```

Connect a phone with USB debugging enabled and authorize the computer on the
phone. Install and launch from the repository root:

```sh
"$ANDROID_HOME/platform-tools/adb" install -r build/android/toyfix-arm64-debug.apk
"$ANDROID_HOME/platform-tools/adb" shell am start -n dev.mandala.toyfix/.ToyFixActivity
```

For a disposable on-device check, build the separate app ID and use ADB for
the full cycle. The test app has its own scene storage. Omit the intent extra
when checking the normal save prompt.

```sh
android/build-debug-apk.sh --dev-check
adb install -r build/android/toyfix-arm64-dev-check.apk
adb shell am start -S -W -n dev.mandala.toyfix.devcheck/dev.mandala.toyfix.ToyFixActivity --ez disable-save-warning true
# Exercise the feature and inspect the result.
adb shell am force-stop dev.mandala.toyfix.devcheck
adb uninstall dev.mandala.toyfix.devcheck
```

### Google Play bundle

The Play build uses the same native libraries, Java code and assets as the
sideload APK. Install Google's [bundletool 1.18.3](https://github.com/google/bundletool/releases/tag/1.18.3)
at `$ANDROID_HOME/bundletool/bundletool-all-1.18.3.jar`, or set
`BUNDLETOOL_JAR` to the downloaded JAR.

```sh
android/build.sh --play 7 0.7-internal
```

The arguments are the Play version code and the version name shown to testers.
Increase the code for each new upload. The script signs and verifies
`build/android/toyfix-arm64-1.aab` with JDK 17's `jarsigner` and validates
it with bundletool. The release manifest targets API 36, supports API 26 and
later, and uses the application ID `dev.mandala.toyfix`.

The upload keystore (`upload.p12`, alias `toyfix-upload`) and its password
file (`upload-password`) live under `~/.local/share/toyfix-signing/`.
Set `TOYFIX_SIGNING_DIR` to use another private location. Keep a recoverable
encrypted backup. The public certificate is `upload-certificate.pem`.
In Play Console, create an internal testing release, choose Google's
app-signing key option on first enrollment, and upload the signed AAB.

## Scripted inspection gate

**Ctrl+Shift+O** opens the workspace navigator. Browse with arrows, go up a directory with Backspace, open with Enter or double-click, and use **W** or right-click to set the workspace to a folder or a file?s containing folder. **Ctrl+F** filters the current listing. **Ctrl+O** opens the native file chooser. If it is unavailable on Linux, ToyFix opens an inline scene picker with Project, Home and Volumes shortcuts. Double-click or press Enter to open an entry, or use Ctrl+L to enter a path.

Open the [gimbal lock bench](examples/gimbal-lock/gimbal.toyfix) and press **F5**. Try **T** to move the pointer, **L** to align two rotation axes, then **T** to repeat the same stroke at lock. **U** runs the Scheme recovery. **F4** opens the walkthrough. Press **V** to look through the mounted camera and **G** to track a beacon. Repeat the pass with the rings locked to see the shot drift. From home, press **D** for two near-lock passes. Both reach the same final framing, but a 300 ms delay on one ring spoils the second crossing.

Try the CRT buttons in [Scheme](examples/crt-buttons/scheme/buttons.toyfix) or [YAML](examples/crt-buttons/yaml/buttons.toyfix). Press **F5** and operate the buttons with the mouse or the **Up/Down** keys. Both inputs use the same signals. Press advances or reverses the screen through three project materials. Release returns the button.

Open the [Scheme gate](examples/inspection-gate/scheme/gate.toyfix) or the [YAML gate](examples/inspection-gate/yaml/gate.toyfix). Press **F5** to watch the gate cycle. The parcel departs on clip completion and a named timer resets it at the outlet. **P** pauses and shows pending timers. **F8** advances one simulation step. **F10** opens the live project console. **F4** shows the experiment in the viewport. In the editor, select the barrier and press **O E** to edit its shared paint. See the [scripting guide](https://toyfix.org/guide/#scripting).

## Export and preview

Set the active camera, output resolution, frame rate, and frame range in
Blender. In Blender 4.0, install [the add-on](blender/export_toyfix.py) through **Edit > Preferences > Add-ons > Install**, enable **ToyFix Scene Exporter**, then choose **File > Export > ToyFix Scene (.toyfix)**. For a background export:

```sh
blender -b scene.blend --python-exit-code 1 -P blender/export_toyfix.py -- scene.toyfix
build/clang/toyfix scene.toyfix
```

Launching without a filename opens an empty, untitled scene. Its violet focus sphere marks
the world origin. Press **Ctrl+N** for **Empty scene**, **Stool**, or **Zombie**.
In Zombie, press **F5** to start the two-way parcel conveyor and watch the seated figure track it.

Set `physics_engine = bullet3`, `reactphysics3d`, or `qu3e` in the `ToyFix.cfg`
file to override the engine for all Interactive scenes on the next launch.
With that setting omitted, each scene uses its sidecar setting or qu3e.
Try `examples/box-physics-bullet3.toyfix` for the Bullet3 version of the demo.

Passing a scene filename opens that project directly. The chair, workbench, CRT and
zombie are in `examples/startup-chair.toyfix`. Press **Ctrl+O** in the app to
open the scene picker. Keep any
`scene.toyfix.texture-*.ppm` files beside the scene. The exporter samples the
active camera's evaluated view and projection at every frame, including both
ends of the range. It captures rigid mesh geometry on the first frame with split normals, the
active UV map, and one RGB texture per material. The exporter samples node
transforms relative to their parents at each frame. Mesh geometry stays fixed
in node space, and ToyFix composes the transforms on the timeline. Blender
Empties used as parents become transform-only nodes. Older flat scenes still
open with their baked world-space geometry. In Blender, connect an Image Texture directly to a Principled BSDF's
Base Color to export it. Untextured materials use their viewport diffuse color.
Phong uses scene lights when present and a camera-relative fallback otherwise.

- Pick is active at startup. Tap the Orbit button once or press **Alt+1** to return to Pick.
- Press **F1** or choose **Project → Help** to open the [online ToyFix guide](https://toyfix.org/guide/) in your browser. Internet access is required.
- Press **Shift+F1** or choose **Project → Recent messages** to review the last 12 distinct warnings and tips for this open project. **Esc** returns to the editor. The list resets when you open another project.
- Press **F2** to rename the selected node in the upper-left callout. **Enter**
  confirms and **Esc** cancels.
- **Ctrl+Z** undoes scene edits and viewport changes. **Ctrl+Y** or **Ctrl+Shift+Z** redoes them.
  A viewport drag or burst of wheel zoom is one step. Playhead movement and saves do not enter the history.
- Open a copy of [the empty scene](examples/empty/empty.toyfix) to start from scratch. Press **A** in Object mode for the Add HUD. Choose a mesh primitive, FBX import, camera, light, empty, or material. Click a row or use Up/Down and Enter. The new mesh starts at the active node origin or the scene root. MCP `add_primitive` accepts local X/Y/Z dimensions.
- Press **O**, then **A** with a mesh selected or drop a `.shader` file into the viewport
  to assign a shader. This changes the shader for every mesh using the selected
  mesh's named material. Press **O**, then **P**, to restore Phong. Legacy per-mesh assignments use the
  `scene.toyfix.shaders` sidecar.
- **Ctrl+N** (**Cmd+N** on macOS) opens the new-scene HUD after the usual unsaved-changes prompt. Choose with the mouse or Up/Down and Enter. Esc keeps the current scene. Ctrl+S names the new project.
- Tap the floppy beside the Project menu to save edits. The icon dims after saving. Press **Ctrl+S**
  (or **Cmd+S**) or use the MCP command `save_scene` to save them. Use **Ctrl+Shift+S** (**Cmd+Shift+S** on macOS) for Save As. Subsequent saves go to the chosen file. The scene
  file also remembers the viewport, playhead, and active node. Playback starts
  paused when you reopen it. Moving or resizing the window marks the project
  dirty and stays outside undo history. Window bounds and snapping are stored
  in the scene file. Discard leaves the saved files untouched.
- Click or tap a visible mesh to select it directly, even inside an imported
  hierarchy. Use **Shift+click** or the multiple selection toggle to add or
  remove individual meshes. To select a whole group, open the scene navigator
  with **Ctrl+F**, choose the parent and press **Enter**. A single group has a
  red outline. Multiple selections have cyan outlines and the active node glows.
- Press **F** to center the view and set the orbit and zoom pivot at the selected node's world-space origin. With
  several nodes selected, the pivot is the centroid of their origins. With
  nothing selected, **F** frames the whole scene.
- **Project** opens project notes, the workspace browser and the user guide. Scripted projects also offer a console with text input, command history and a Run button.
- Open **Window → View** (or press **F9**, then **V**) for aligned views, reset, transform increments, the HUD font, and the project postprocessing shader. **I** opens the same transform-step editor.
- Press **V**, then **FR**, **BA**, **TO**, **BO**, **LE**, or **RI** to look
  at the focus from the front, back, top, bottom, left, or right along ToyFix world axes. Front is Y-up and looks down -Z. The lower-left
  gizmo shows +X in red, +Y in green, and +Z in blue. Each command frames
  the selection, or the whole scene if nothing is selected. The WCS gizmo
  stays above the visible timeline stack.
- The upper-left callout shows the selected node's name. The local axis gizmo
  follows that node's origin. Press **F9**, then **F**, to cycle through
  the bitmap fonts in the `fonts/` folder beside the executable.
- Press **M** to move, **R** to rotate, or **S** to scale the selected node.
  Optionally press **X**, **Y**, or **Z** to constrain the edit to a local axis.
  Type a value and press **Enter**, or use a left drag and release to apply.
  **Esc** cancels. Without an axis, a drag moves in the current view plane, rotates freely like a trackball, or
  scales uniformly. Numeric moves default to local X.
- **Shift + middle-drag** pans. **Middle-drag** or **Alt + left-drag** orbits
  around the focus with world Y up.
  The wheel zooms toward the focus, or toward the pointer before a focus is
  set. **Page Up** zooms in, **Page Down** zooms out, and **Home** frames the whole scene.
  **V**, then **R**, then **E** restores the imported camera view. These controls affect only
  the preview.
- **Window → Show physics controls** (**F9**, then **B**) toggles physics editing controls and their shortcuts on this device. This includes the Recording menu, **F6** and **Shift+F5**. The gamepad and **F5** still start Interactive playback.
- Adding the first light replaces the default Phong light. If the scene gets dark, move the light closer or increase **Object > Light > Intensity**.
- Select one node on the movie timeline and choose **Object > Transform** (**O**, then **X**) for absolute position, XYZ rotation in degrees and positive scale. Coordinates are relative to the parent, or in world space for a root. Scaled mesh size follows the draft scale. **Enter** or **OK** applies all nine values in one undo step. Driven poses show their current values and the reason they are read-only. **M/R/S** still move by a distance, rotate by an angle or multiply scale.
- Select a static mesh and choose **Object > Apply Transform** (**Ctrl+A**) to bake scale, rotation, location or a combination into its vertices. The mesh stays in place. Applying location moves its pivot to the parent or world origin. When scale blocks a new collider, **Apply Scale + Retry** fits the collider in the same undo step.
- After adding a primitive, click **Dimensions** or press **O**, then **D** to set its local size before editing vertices. Type a value and use **Tab**, **Shift+Tab** or **Next** to change fields. You can also type a tuple like `8, 0.3, 3`. **Enter** or **OK** applies all fields together. **Esc** cancels the edit.
- Select one mesh and open **Object > Material** (or press **O**, then **U**) to inspect its shader and material. **Make unique** gives that mesh its own copy before you edit a shared material. **Create material** and **Make unique** open the property list immediately.
- The main timeline drives camera cuts, node poses, material properties, and
  shader time. The arrangement shows one strip per placement. Select a strip with Up/Down or a click. Drag it or use Shift+Left/Right to move it. Enter or a double-click opens it in local time. Esc returns to the arrangement.
  **Ctrl+T** or the bottom-left power button hides and restores the bar, timeline stack and callouts. The power button stays accessible.
  Select a strip or open a clip, then tap **Timeline** above the tracks or press **Shift+K**. The menu names each available action. Enter a movie frame to move a placement or a local frame to move a clip key. Removing a placement keeps the clip in the library.
  A selected mesh's named material appears in the stack once, even when shared.
  Tap the camera icon between the arrows on the movie timeline to see which camera renders the current frame. Cut to the view you are inspecting, or choose **Clear cut here** at an existing cut.
  Look through a camera and press **C** to cut to it at the playhead, **Shift+C** to
  remove the cut, or **F12** to preview the movie camera and its timeline cuts. **<** and **>** cycle cameras and **V** toggles between the free viewport and the last camera viewed. The first toggle uses the first camera node. With no camera nodes, V stays in the viewport. While looking through a camera node, Shift+middle-drag pans the camera, middle-drag or Alt+left-drag orbits it, and the wheel or PgUp/PgDn zooms it. F and Home frame the selection or scene. These edits affect the saved shot and support undo. Video export follows the movie’s camera cuts. In the free viewport, **C** captures the framing as a scene camera and cuts to it. A multiple selection lists clips for all selected nodes, with each target beside its clip name.
  From any view, **O**, then **C** opens clips for the selection. Choose **New clip...**, type a
  name, and press **Enter**. The clip opens at local frame 1. Scrub, pose
  with M/R/S, and press **K** to set keys. **Esc** returns to the movie.
  Double-click a library row or press **Enter** to inspect its source.
  Drag a row onto the movie ruler, or press **Shift+Enter** to place it at
  the movie playhead. **F6** opens the recording set. Click rows or use Up/Down and Space to choose actors. Enter applies the set and Esc cancels. During a **Shift+F5** recording, **Enter** keeps the take. Press **Enter** again to place it at the original movie playhead, or choose **Preview take** or **Keep in library**.
  Use the wheel over the ruler to zoom and middle-drag to pan. Drag either
  amber render marker to move it, or click it to type its frame. Drag a key or cut to retime it, or select it and press **Enter** for an exact frame.
  Drag the playhead to seek. Use its play button or **Space** to play or pause.
  **Left/Right** step one frame. **Ctrl+Home** jumps to the first frame and **End** jumps to the last.
- Press **F5** to enter Interactive mode. Click the startup CRT's channel
  buttons to change its shader. **F7** restarts the run. In a Bullet3 rigid-body
  scene, pause with **P** and press **F8** to advance one physics tick.
  **Esc** returns to editing.
- Open `examples/box-physics.toyfix` and press **F5** to try box physics.
  Click a crate to push it. **Esc** restores the authored arrangement.

Press **O**, then **S**, to toggle smooth or flat shading on a selected mesh.

### Vertex editing

**Ctrl+click** a vertex to orbit around it without moving the view. **Ctrl+Shift+click**
sets the mesh origin there while keeping the mesh and its children in place.
Neither gesture changes your selection. To use the average of selected vertices,
press **F** or tap **Focus** for the orbit pivot, or press **O**, then **O**
or choose **Object → Set Origin** for the mesh origin. Moving the origin uses
the same safeguards as Apply Transform for physics, skinning and animation.

Select a mesh and press **Tab**. Skinned meshes open in their bind pose. Return to Object mode to see the animation deform the edited shape. Click or tap a vertex to select it alone. Turn on multiple selection (**Alt+3**) or hold
**Shift** while clicking to add or remove individual vertices. Press **A** to select all. Use **M** and **S** with numeric
entry or a left drag. In **Window**, drag the AA slider to a supported sample count.
**F9**, then **A**, chooses the MSAA level for preview and export (default 4×, saved in the scene file).
Press **Tab** again to return to object mode. Saved
scenes and new Blender exports keep triangle and quad faces in ToyFix v3.
Older scenes still load. Try `examples/quad-panel.toyfix`.

Use **Tab** or the toolbar’s connected-points icon on a spline to edit its control points. Click or tap a point, or cycle with **[** and **]**. Move it with **M** or the move gizmo. **Tab** returns to the spline. The adjacent trash icon or **X** deletes the selected object or active spline point. Undo restores it.

### Grid and snapping

Open **Window → Grid & snap** or press **F9**, then **S**. The editor starts
with an infinite XZ grid at the world origin. Click the preset name or press
**P** to cycle through Origin, Room (6 × 4) and Loft (16 × 10). Grid lines are
one unit apart with quarter-unit subdivisions. The grid stays out of exports.

- **H** shows or hides the grid. **M** starts a grid drag in XZ. Release to
  finish or press **Esc** to cancel. **E** edits the world center including
  height. **R** resets the center to the world origin.
- Toggle **V** for vertices, **O** for origins and **G** for grid intersections
  in any combination. Hiding the grid pauses intersection snapping.
- Press **Esc** to close the menu. Move an object or selected vertices with a
  drag. The closest eligible target wins. Save to keep the settings per project.

### Editing physics

Keep the physics menu open and tap another compatible mesh to switch targets.
**Tab** and **Shift+Tab** cycle through compatible meshes. Use **Multi** in
the menu header, **Alt+3**, or Shift+click to add or remove targets. A dash
marks differing values. For example, setting Bounce updates all selected
bodies while preserving their individual friction and density. **Ctrl+Z**
undoes the change for the whole selection.

Select a mesh and click or tap its **Physics** label, choose **Physics > Body settings**, or press **O**, then **B**. Choose **static** for a floor, **kinematic** for a platform that follows animation, or **dynamic** for a crate. New boxes fit the mesh around its local origin. Click the collider outline or choose **Dimensions** to resize it. **Properties** holds friction, bounce, and density. For a dynamic body, **Push** sets the velocity change when the object is activated in Interactive mode. If a tap does nothing, check **Physics > Push**. With **Push 0**, a tap adds no linear velocity. Try setting X to 1.5 and testing again.

Select a skinned character and choose **Physics > Auto Ragdoll > Test drop** (**O**, **R**). The four-second preview uses a temporary floor. Scrub the sample slider or step with the arrow keys. Tap a joint or use **[** and **]** to select a bone. **B** switches between letting it bend and merging it into the parent body. **Enter** keeps the rig, **Shift+Enter** keeps the rig and places the displayed pose, and **Esc** discards the preview. Each scene supports one active character rig. Reimport older characters from their skinned source file to supply the bind skeleton.

Choose **Physics > Release cue** (**O**, **L**) with one target selected to release it at the playhead. For a contact release, select a collider and the target in either order, then choose the sentence naming the object to release. This works for a kept ragdoll or an ordinary root-level rigid mesh in Bullet3. Use **F5** to test, and **Space** to advance the movie for a later frame cue. To clear a cue, select its target and open Release cue again.

Drag the orange handles or select a value for exact entry with the keyboard or on-screen keypad. **Up/Down** and **Enter** navigate the inspector. **Back** or **Esc** returns one level. Each choice, confirmed number, or completed drag takes effect immediately and can be undone. Tap **×** or press **X** to close the inspector from any level. **Save** writes the edits to the project. Use the gamepad button or **F5** to test. Click the crate to push it, or select it before entering Interactive mode and press **Enter**. In a recording, **Enter** keeps the take.

### Clips, takes, movies and videos

| Term | Meaning in ToyFix |
|---|---|
| **Clip** | Keyframed animation of a node’s transform or a material’s properties. Camera movement uses a transform clip. |
| **Take** | A physics recording with per-frame samples of motion and any recorded material properties. You can inspect the samples but cannot edit individual poses. |
| **Movie** | The arrangement of clips, takes and camera cuts on the main timeline. |
| **Video** | The MP4 file ToyFix renders from the movie’s chosen frame range. |

For a domino scene, record the falling tiles as a **take** and key the camera
move in a **clip**. Place both on the [movie timeline](https://toyfix.org/guide/#timeline)
to play them together. Export the **video** to share the result.

On the movie timeline, click the cyan source under the active node or press
**O**, then **I** to inspect what drives it. The cyan time readout shows the
local frame, starting at 1. Tap it or press **Esc** to return to the movie.
MCP and project files use zero-based offsets, so local frame 1 has offset 0.
If a take controls a transform, choose **Preview base pose** to see that node
without the recorded motion. Tap anywhere or press **Esc** to return.

When **View** and **Movie** differ, the two names in the upper left show
your editing view and the camera scheduled at the playhead. Tap **Movie**
or press **F12** to preview the cuts. **Esc** restores the editing view.

### Keyframe animation

Save writes node and material keys to `scene.toyfix.animation.yaml`. Node
keys store local translation, Euler rotation, and scale at absolute frames.
Each outgoing node segment can be linear, smooth, or hold. Material properties
interpolate linearly between their own keys. See the [guide](https://toyfix.org/guide/#timeline)
for editing and the sidecar format.

### Materials, lights, and cameras

New materials use built-in Phong. Each mesh can reference one shared material.
Select a mesh and press **O**, then **M** to assign a project material. The
stool project includes Ochre, Slate, and Scanlines. Its `studio-stool.toyfix.mat`
shows how to reference reusable presets. Press **O**, then **C** on a mesh to create or open a shared material clip. Choose a property row, press **K** at a local frame, type its value and confirm with **Enter**. **E** edits an existing key. For RGB or RGBA values, click **Color picker** or press **C** in the value editor. The picker opens in HSV. **M** switches to RGB. Store reusable colors in the project palette. **Shift+Enter** in the clip browser places the clip on the movie timeline. The startup workbench has a placed Phong color clip named **Patina**. MCP also creates point, directional, spot, and area
lights and captures the viewport into scene cameras. The exported video follows
timeline cuts and uses the first camera node before the first cut. See the
[guide](https://toyfix.org/guide/#stage) for the controls and [MCP tools](https://toyfix.org/guide/#codex).

### Rigged characters

Drop FBX files onto the viewport or choose one with **Ctrl+O** to import its mesh hierarchy, diffuse
textures, and skeletal clips into the current scene. The imported group goes
under the active node, or at the scene root if nothing is selected. Files dropped together share that parent. Embedded
textures and images beside the FBX are supported. ToyFix copies them into
`fbx-assets/` alongside the project and stores relative paths on save.

You can also import one skinned FBX or Blender project with MCP `add_character`.
That command uses Blender to convert
the file in the background. New characters hold the first sample of their first
skeletal clip as their default pose. To animate one, select it, press **O**, then **C**, highlight a
skeletal clip and press **Shift+Enter** to place it at the playhead. **Delete**
removes a selected strip while keeping its source clip. Through MCP, use
`set_character_clip` to place a skeletal clip, trim its source samples, or loop it.
Diffuse images connected directly to Principled BSDF Base Color import with the
active UV map. If a legacy Blender file contains an unlinked image, pass its
datablock name as `diffuse_image`. ToyFix stores the converted texture alongside
the scene assets and uses a relative path.
The startup scene uses the Walk skeletal clip from the CC0 `models/zombie.fbx` and the
packed `Zombie.png` image and UVs from `models/Zombie.blend`.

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

### Mesh textures

Select a mesh with a material and press **O**, **T** to choose a diffuse, normal,
specular or cutout opacity map, or an image input of a custom shader. Register
external PNG, JPEG or PPM images here. Saving writes relative references to
`scene.toyfix.images`. Key image choices in a material clip with **K**.
In vertex edit mode, **[** and **]** browse individual vertices. **Enter** toggles the white-outlined vertex in the selection. **A** selects all and **Shift+A** clears the selection. **Object → Mesh → Edit UV corners…** or **U** edits the UV coordinates of a selected face corner.

### Fragment shaders

Use `mainImage(out vec4 color, in vec2 coord)` in a plain shader or in the
ToyFX text format with `*** Info`, `*** Common`, `*** Buffer A` through
`*** Buffer D`, and `*** Image`. Write GLSL ES 3.00 with `texture` or the legacy
`texture2D` alias for 2D sampling. The app maps ordinary
single-pass shaders to normalized mesh UVs. Shaders with buffers, explicit
channels, or `iResolution` receive pixel coordinates derived from the UVs.

Each pass can bind up to four inputs. Declare them with comments in that pass.
Paths are relative to the shader file.

```glsl
// iChannel0: textures/grain.png filter=nearest wrap=repeat vflip=yes
// iChannel2: Buffer A
```

PNG and JPEG inputs default to mipmap filtering, repeat wrapping, and vertical
flipping. Buffer inputs default to linear filtering and clamp wrapping.
Buffers render at the scene resolution in A-to-D order. A reference to the
current or a later buffer reads its previous frame. Feedback replays from
frame one as needed when seeking. Multipass shaders require OpenGL
ES framebuffer support for renderable floating-point color textures.

ToyFix supplies `iTime`, `iTimeDelta`, `iFrameRate`, `iFrame`, `iResolution`,
`iChannelResolution`, and `iChannel0` through `iChannel3` for 2D inputs.
The [Escape example](examples/sh16b-escape.toyfix) assigns an animated two-pass tunnel shader to a single rectangle.

### MP4 export

Use **Project → Preview render** (**F12**) to check the movie camera. Use **Play** or **Pause** and close the preview with **×**. Save the scene, then choose **Project → Export video…** (**Shift+F12**) and an MP4 destination. Android uses its document picker and built-in H.264 encoder.
**F9**, then **P**, toggles the configured postprocessing shader in the live viewport.
Export uses the project shader setting independently of the live toggle.

Install Python 3 and FFmpeg with the libx264 encoder. The desktop shortcut uses Python from PATH
(`pythonw.exe` on Windows and `python3` on Linux). The renderer streams
frames at the scene resolution and frame rate. The encoder pads odd
dimensions by one pixel and writes 8-bit H.264 in MP4 for broad playback compatibility.

```sh
python render_video.py build/clang/toyfix scene.toyfix output.mp4
```

### Try the demo

```sh
blender -b --python-exit-code 1 -P examples/make_demo.py -- build/demo.blend
blender -b build/demo.blend --python-exit-code 1 -P blender/export_toyfix.py -- build/demo.toyfix
build/clang/toyfix build/demo.toyfix
```

The demo has a textured cube, a sphere for trying the UV shader, and a keyed
camera move.

## Physics tutorial

[Lesson 1: A crate on a lift](examples/physics-tutorial/01-lift.html) walks through
static, kinematic, and dynamic bodies with a runnable Bullet3 scene.
[Lesson 2: Nudge a moving crate](examples/physics-tutorial/02-handoff/02-handoff.html)
shows how a keyed body can carry its velocity into a physics run. Press **F4**
inside a lesson scene to read its project notes.
[Lesson 3: Return to the loop](examples/physics-tutorial/03-shuttle/03-shuttle.html)
adds a local loop, contact handoff, and recovery after settling.
[Lesson 4: Record a take](examples/physics-tutorial/04-record-take/04-record-take.html)
bakes physics motion so you can edit camera cuts afterward.
[Lesson 5: Record a material response](examples/physics-tutorial/05-material-take/05-material-take.html)
captures the floodgate's evaluated material properties alongside the rigid poses.
[Lesson 6: The Inspection Gate](examples/physics-tutorial/06-inspection-gate/06-inspection-gate.html)
uses a sensor entry to start a timer that advances with physics.
[Lesson 7: The Loading Bay](examples/physics-tutorial/07-loading-bay/07-loading-bay.html) records a rule-triggered barrier clip alongside a parcel.

## Control ToyFix from Codex

Build and launch ToyFix. The local MCP server uses Python 3 and discovers
open ToyFix windows from the same build. If one window is open, Codex attaches
automatically. If several are open, use `list_windows` and `attach_window`.
`open_scene` starts a window if none is open. Windows remain open between
Codex threads, and reconnecting lets you continue editing the same scene.

Register the server on Windows, then reopen the Codex thread.

```powershell
codex mcp add toyfix -- python C:/grudla/repos/toyfix/toyfix_mcp.py
```

On Linux, use `python3` and the absolute path to your checkout. If Codex cannot
find Python on PATH, use the absolute Python executable path. For a custom
ToyFix build, pass `--app /path/to/toyfix` after the script path.

Use `list_windows` and `attach_window` to choose a project. With one window open,
the server selects it automatically. Start with `get_state` or `new_scene`.
Paths can be absolute or relative to the repository. The server advertises
the current commands and argument schemas through MCP `tools/list`.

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
with the following entry in Codex's `config.toml` instead of using the CLI.

```toml
[mcp_servers.toyfix]
command = "python"
args = ["C:/grudla/repos/toyfix/toyfix_mcp.py"]
tool_timeout_sec = 300
```

Try asking Codex to open `examples/two-shader-panels.toyfix`, seek to frame
84, and report both mesh names and their shaders.


### Rigid arm example

Open [rigid-arm.toyfix](examples/rigid-arm.toyfix) and press **Space**. The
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
