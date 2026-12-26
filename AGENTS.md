# ToyFix project guidelines

## Product direction

ToyFix is a **VERY nerdy project**. Build for people who want keyboard shortcuts,
direct prompting from Codex, and immediate feedback from a live renderer. A short
prompt should be enough to inspect the current scene, edit a mesh or shader, jump
to a frame, and see the result. Keep the viewport and timeline usable by hand.
Add UI where it helps people see, select, or control something directly.

Wherever practical, every user-facing feature must have a visual way to
inspect its current state and change its editable values. Support both
mouse operation and keyboard-only operation for those tasks. Use the same
scene operations for both input methods and MCP. Extend existing HUDs and
timelines where they fit. For Interactive clips, this means users should be
able to see which clip targets a node and inspect and edit its keys on a
timeline labeled in clip-relative time.

Keep the desktop app small. The target workflow starts and finishes in ToyFix.
Users assemble a scene from an editable gallery, set its camera, and render the
result to video. Keep Blender import and legacy shader compatibility as optional
paths. Bundle original visual looks around useful concepts.

Keep the interface and workflows fixed. Share scene operations between keyboard
controls and MCP where both expose them. Expose gallery mesh parameters through MCP initially. Keep viewport transforms
and direct vertex editing on the keyboard.
See `docs/roadmap.html` for the target workflow and transition plan.

Take inspiration from Go's approach to simplicity. Keep the feature set small
and give each common task one clear workflow. Keyboard controls and MCP tools
can expose the same operation. Extend existing workflows when a proposed feature
overlaps one.

Expose every operation that inspects or changes scene content through live MCP.
Share the editor operation and its validation, undo history and redraw behavior
with keyboard, mouse and touch. Pure UI preferences may stay local. Verify new
tools through the live server, including failure cases and observable results.

## Animation terminology

Use these terms consistently in the UI, tooltips, MCP descriptions and docs.

- **Clip** means keyframed animation of a node transform or material properties.
  Camera movement uses a transform clip because a camera is a scene node.
  Use **skeletal clip** for imported character animation.
- **Take** means a recorded physics simulation. It stores per-frame samples
  of the resulting transforms and any recorded material properties. A take
  has no editable keyframes, even when a clip contributed to the motion.
- **Movie** means the arrangement of clips, takes and camera cuts on the main
  timeline. A strip places a library item at a movie frame. Keeping a take
  adds it to the library. Placing it adds it to the movie.
- **Video** means the MP4 file exported by rendering the movie's chosen range.

## Development logic

Try a proposed workflow in a small, runnable scene. Play through the whole
task, including what the author wants to do next. When that exposes an
ambiguous control, revise or remove the earlier behavior and try the scene again.

## Maintainability

- When a warning or error has a safe fix, offer the action beside the
  explanation. Confirm that it applies to the current scene, make any
  side effects clear and keep the fix and retry together in undo history.
- Comment the reason for a decision, the units at a boundary, or the behavior
  a future edit must preserve. Let clear names and straightforward code explain
  routine steps.
- Share an operation when its callers promise the same behavior. For example,
  Home and the Zoom Extents button should use the same framing operation.
  Keep similar-looking code separate when its callers have different rules.
- Name values that encode a policy, threshold, format, or unit. For example,
  a double-tap threshold should say which gesture it controls and whether it
  uses milliseconds or nanoseconds. Ordinary indices and obvious arithmetic
  can stay literal.
- When a change risks a specific regression, add a small behavioral test
  through the relevant entry points. For framing, check both the fitted view
  and that the previously selected node stays active.

## Architecture

- Use C++17, SDL3, and OpenGL ES 3.0. Keep the renderer portable across
  Windows and Linux. Load optional GL functions through SDL and check required
  capabilities when a feature needs them. Keep Windows GUI launches console-free.
- Use the BitGUI submodule for BDF text, HUD widgets, and timeline presentation.
  Build its OpenGL ES 3 backend alongside the desktop renderer.
  Implement all UI improvements in the BitGUI repository, then update the
  submodule revision in ToyFix. Keep ToyFix-specific scene data and commands
  in ToyFix and connect them to BitGUI through its public API.
- Build with the CMake `clang` preset, Ninja, and Clang. Use the local toolchain and
  SDL installation or source checkout. Keep machine-specific paths out of the
  project configuration.
- Read legacy scene formats. Version 1 stores flat world-space geometry and
  version 2 adds local geometry, parent links, and rigid transform samples.
  Version 3 preserves triangles, quads, and vertex identity across face corners.
  Version 4 stores all shot cameras as scene nodes, including sampled lenses.
  Compose parents before children. Keep the preview, picking, and export on the
  same pose at a given frame. Store texture references relative to the scene or
  shader file that contains them.
- Keep one main timeline for camera cuts, node poses, material properties, and
  shader time. Export follows the selected scene camera and uses the first camera
  node before the first cut. Imported cameras are ordinary scene nodes. Viewport navigation stays in the preview.
- Keep project material definitions and preset references in the scene's
  `.toyfix.mat` sidecar. Resolve preset and shader paths against the file
  containing the reference. Save edits as project overrides. Interactive
  rules in legacy scenes use the .toyfix.inter YAML sidecar.
- Scripted projects declare one language in the ASCII scene header. Material,
  image, shader assignment, animation and interaction files use its .yaml or
  .scm suffix. Keep hand-written interaction code separate from editor-owned
  declarations. Route console, MCP and sensor actions through the live project
  session. Build Plague Scheme from the sibling ../plague-scheme checkout
  through its embedding API. Keep ToyFix bindings in this repository.
- Assign the built-in Phong shader by default whenever a material is created.
  Meshes can reference one shared material. Store its property keys in the
  animation sidecar. Custom shaders use the ToyFX text format, including
  its supported buffer passes and texture channels. Preserve shader attribution
  and license information in examples. The separate Python image-sequence tool under
  `toyfx/` is currently outside the scope of ToyFix development, code review,
  and testing. The desktop renderer still supports the ToyFX shader format.

Use concise BitGUI tooltips for icons, shortcuts, disabled states, and guidance
that adds to a visible label. Omit hints that only repeat fully visible text.
Register each tooltip with the control's visible bounds and current state. Include disabled controls, modal
tools and Interactive controls. Tooltips must never capture input, steal focus
or appear in exports. Provide readable toolbar labels for touch. Exercise new
shared UI behavior in the BitGUI gallery before integrating it into ToyFix.

## Live editing and controls

- Make scene mutations through ToyFix's live MCP commands. Apply changes to the
  running scene on the SDL thread and redraw the viewport. Save persistent edits through the app only on an explicit save command. Editing files behind the running app and reopening them is
  unsuitable for live editing.
- Store MSAA, vertex snapping, normal window bounds, notes and postprocessing references
  in each scene's final SETTINGS section. Asset paths are relative to the scene.
  Restore the project's window bounds when opening it, or center the window if they
  do not fit a connected display. Window moves and resizes mark the project dirty
  and stay outside undo history. Persist settings on Save. Discard writes nothing.
- Use `list_windows` and `attach_window` when several windows are open. Confirm
  the target scene and inspect its state before editing. Verify the result in the
  same window, including the playhead or selection when it matters.
- Keep example-specific rules and behavior in project files. Add reusable
  primitives to the application when an example needs a new capability.
- Keep MCP tools narrowly named and explicit about their targets and side
  effects. Report errors to the caller and retain the previous usable state when
  an edit fails.
## Shortcut design

- In Object mode, **A** opens Add. Group mesh and light types under indented headings alongside Camera, Empty, and Material. Use the existing keyboard-driven
  HUD menu with all primitive types visible as rows: **Plane**, **Box**,
  **Cylinder**, **Torus**, and **Disc**. A disc is a filled, flat circle.
  **Up/Down** highlights a row, **Enter** creates and selects the mesh, and
  **Esc** cancels. Use this HUD pattern for other short lists of choices.
- Preserve familiar OS and application shortcuts such as **Alt+F4**,
  **Ctrl+O**, **Ctrl+S**, **Ctrl+F**, and the undo and redo chords.
- Use unmodified letters for frequent actions on the current selection or in
  the active mode. **M/R/S** transform, **F** frames, and **K** sets a pose key in a transform clip
  or a key for the selected property in a material clip.
  Use a short mnemonic prefix for related commands. **O** starts object
  properties and **V** starts viewport commands.
- Use **Ctrl** for document and app-wide commands. Use **Shift** to extend or
  reverse a related action where practical. **Shift+F3** searches backward,
  **Shift+F5** adds recording, and **Shift+F12** renders the animation.
  Give infrequent actions deliberate bindings.
- Use **Alt** for temporary viewport gestures, such as orbiting with
  **Alt+left-drag**. Use function keys for tools and mode changes. **F1** opens
  help, **F2** renames, **F4** shows project notes, **F5** enters Interactive
  mode, **F6** edits the recording set, **Enter** keeps an Interactive recording and **Esc** discards it, **F7** restarts a run, **F8**
  steps paused physics, **F9** starts viewport settings,
  and **F12** opens Render View.
- **Enter** confirms and **Esc** backs out of the active context. Keep mouse
  picking and timeline scrubbing available. Document context-dependent keys
  and update the README and user guide when a binding changes.

## Physics tutorial

- Keep the runnable lessons under `examples/physics-tutorial/`. Give each lesson a
  scene, the sidecars it needs, a step-by-step HTML walkthrough, and a short
  UTF-8 text file for the in-app notes. Configure the text with `project_text`
  in that lesson's `.toyfix` SETTINGS section and verify it opens with **F4**.
- Keep each lesson focused on one new concept. Explain what the timeline
  controls, what physics controls, and what the learner should see. Include a
  small experiment the learner can repeat. Keep shared project settings
  isolated when lessons have different notes.

## Git workflow

- When asked to drop or dump a commit message, write it to the ignored
  `commit-message.txt` file in the repository root.
- The `push-to-git.sh` and `push-to-git.bat` helpers read that file and push
  after a successful commit. Stage new files separately when they belong in
  the commit. Run the helpers only when asked to commit and push.

## Verification

- Configure with `cmake --preset clang` and build with
  `cmake --build --preset clang`. See `docs/development.md` for SDL and Windows
  toolchain setup.
- **Hard requirement:** Always build the main executable in `build/clang/`
  (`build/clang/toyfix.exe` on Windows). Before rebuilding, close any running
  instances of that executable yourself and wait for them to exit. Try a normal
  window close first. If you cannot release the executable lock, report the
  blocker. Never build in an alternate directory, redirect the build output,
  or create a second executable as a workaround.
- Launch development check windows with `--disable-save-warning` so they can be
  closed normally after the check. Omit it when testing the unsaved-changes prompt.
- During Android release preparation, build the regular APK with `android/build-debug-apk.sh`
  after each app change. If an authorized target is attached, update `dev.mandala.toyfix`
  from `build/android/toyfix-arm64-debug.apk` using the global Android deployment guidance.
- For device checks, use `android/build-debug-apk.sh --dev-check` and the isolated
  `dev.mandala.toyfix.devcheck` package as described in `docs/development.md`. Use this package
  when the regular app has an open project. Remove the test package after the check.
- Verify changes through their normal entry points. For live edits, use an actual
  ToyFix window connected through MCP. For rendering changes, inspect the
  viewport or decoded frames as appropriate. Check exported output when a change
  touches camera, timeline, shader, or scene-format behavior.
- Export MP4 as 8-bit H.264 in the Constrained Baseline profile through the
  installed FFmpeg with libx264. Create the temporary MP4 directly in the
  destination folder so it inherits the folder's Windows permissions. Replace
  the destination only after rendering and encoding both succeed.
- When verifying Windows exports, check that the desktop account can read the
  file and confirm playback in a desktop player when available. A decode test
  under the account that created the file can miss permission problems.
- Use the smallest relevant example. The startup chair covers basic preview,
  `sh16b-escape.toyfix` covers multipass shaders, and `rigid-arm.toyfix`
  covers animated parent-child transforms. Use copies for destructive tests.
  Put temporary verification scripts, folders, and fixtures under `build/tmp/`,
  for example `build/tmp/check-gallery.py` and `build/tmp/air-hockey-check/`.
  Run these scripts from the repository root. Resolve copied scene assets
  relative to the fixture's location. Keep the main build in `build/clang/`.

## Git preparation

When the user says `prep git`, `git prepare`, or makes an equivalent request, create a Windows batch file named `update-git.bat` in the repository root. Have it stage the intended additions, modifications, and deletions, commit them with a descriptive message, and push the commit to `origin/main`. Follow any branch, remote, commit message, or scope the user specifies. The script should stop if a Git command fails. Run the prepared batch file immediately as part of the same request unless the user explicitly asks for preparation only. Report the result.
