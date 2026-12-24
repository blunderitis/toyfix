#pragma once

#include "editor_support.hpp"

namespace toyfix {

// One session owns the input state, tools and undo history for one open document.
// It is immovable because menu callbacks refer to this session.
class EditorSession {
public:
    EditorSession(SDL_Window* window, EditorProject& project, ProjectRecovery& recovery, fs::path path, bool untitled,
                  const AppControl& control, std::unique_ptr<EditorProject>& replacement,
                  std::optional<PhysicsEngine> physicsOverride, VideoExport& videoExport, const CommandLine& options,
                  OverlayFonts& overlayFonts, fs::path& workspaceRoot);
    EditorSession(const EditorSession&) = delete;
    EditorSession& operator=(const EditorSession&) = delete;
    DocumentRequest runLoop(bool startInteractive);

private:
    SDL_Window* window;
    EditorProject& project;
    ProjectRecovery& recovery;
    fs::path path;
    bool untitled;
    const AppControl& control;
    std::unique_ptr<EditorProject>& replacement;
    std::optional<PhysicsEngine> physicsOverride;
    VideoExport& videoExport;
    const CommandLine& options;
    OverlayFonts& overlayFonts;
    fs::path& workspaceRoot;

    Renderer& renderer = project.renderer;
    const fs::path& workingScene = project.files.scenePath();
    Scene& scene = renderer.scene;
    ProjectSettings& app = scene.settings;
    const int last = static_cast<int>(scene.cameras.size()) - 1;
    int frame = scene.editor.frame, selected = editorSelection(scene);
    bool groupSelected = selected >= 0 && scene.editor.group;
    bool multiSelect = false;
    std::vector<std::pair<int, bool>> secondarySelection;
    std::vector<int> tracks;
    std::vector<std::string> materialRows;
    KeySelection selectedKeys;
    std::optional<KeyDrag> keyDrag;
    bool poseMode = false;
    int trackScroll = 0;
    TimelineView timelineView;
    std::optional<int> timelinePanX;
    struct RangeDrag {
        bool end;
        int mouseX;
        RenderRange preview;
        bool moved = false;
    };
    std::optional<RangeDrag> rangeDrag;
    std::optional<AnimationKey> dragOriginalKey;
    decltype(scene.previewKey) poseBeforeDrag;
    decltype(scene.clips) savedClips = scene.clips;
    decltype(scene.sequence.materialClips) savedMaterialClips = scene.sequence.materialClips;
    decltype(scene.animationTracks()) savedTracks = scene.animationTracks();
    decltype(scene.materialTracks()) savedMaterialTracks = scene.materialTracks();
    EditorGrid& grid = app.grid;

    // editor_session.cpp
    static std::string sampleLabel(int count);
    enum class EditMode { object, vertices, splinePoints };
    EditMode editMode = EditMode::object;
    bool editingMesh() const { return editMode == EditMode::vertices; }
    VertexEditOverlay vertexOverlay;
    std::optional<Object> dragOriginalMesh;
    bool meshDragChanged = false;
    MoveSnapDrag snapDrag;
    float dragStartX = 0, dragStartY = 0;
    SceneHistory history{ShaderEffect::resizeMovieBuffers};
    bool running = true, playing = false, scrubbing = false, redraw = true;
    bool interrupted = false;
    bool visualKeys = false, objectKeys = false;
    bool interactive = false, editPlaying = false;
    bool renderView = false, livePostprocess = false, choosingVideo = false, choosingSceneSave = false;
    std::optional<bitgui::TextPanel> projectNotes;
    std::optional<bitgui::TreeNavigator> navigator;
    std::optional<bitgui::WorkspaceNavigator> files;
#if defined(__linux__) && !defined(__ANDROID__)
    std::optional<LinuxScenePicker> scenePicker;
    int pickerResult = sceneDialog;
#endif
    bool fileSearch = false;
    bitgui::TreeModel activeTree();
    std::optional<bitgui::NumericHudMenu> transformMenu;
    inline static bool timelineVisible = true;
    std::string lastNavigatorNode;
    std::string lastNodeSearch;
    int lastSearchNode = -1;
    int editFrame = frame;
    std::unique_ptr<InteractiveRun> run;
    std::string viewKeys;
    std::string lastInspectionCamera;
    void inspectCamera(std::string name);
    void cycleCamera(bool next);
    void toggleInspectionCamera();
    char transformMode = '\0';
    bool confirmBarTransform = false;
    struct PendingDuplicate {
        int source;
        MeshPoint origin;
    };
    std::optional<PendingDuplicate> pendingDuplicate;
    std::optional<MeshPoint> duplicateOffset; // Parent-space displacement for Repeat duplicate.
    std::optional<bitgui::GizmoHandle> gizmoDrag;
    SDL_MouseID gizmoPointer{};
    bitgui::GizmoPoint gizmoPrevious{};
    float gizmoAngle = 0;
    bool transformButton = false, transformDragging = false;
    float dragX = 0, dragY = 0;
    std::vector<Matrix> dragOriginal;
    std::optional<SelectionTransform> selectionTransform;
    Matrix dragParentView = identityMatrix, dragProjection = identityMatrix;
    float dragClipW = 1, dragNdcX = 0, dragNdcY = 0;
    ScreenAxisDrag dragMoveAxis;
    char rotationAxis = '\0';
    std::string rotationAngle, rotationNode;
    // Keep diagnostics for this open project only. Routine prompts and
    // transient values (including pairing codes) never enter the list.
    struct Message {
        std::string text;
        bool physics;
    };
    std::vector<Message> messages;
    void remember(std::string text, bool physics = false);
    std::string status = std::move(project.warning);
    void report(std::string message);
    std::string tapHint;
    inline static std::array<float, 3> transformSteps{.1f, 15.0f, .1f};
    enum class EditTarget {
        frameRate,
        resolution,
        dimensions,
        gridCenter,
        nodeTransform,
        worldSpeed,
        transformStep,
        timelineMove,
        bakeStart,
        bakeEnd,
        uv,
        name,
        clipName,
        rangeStart,
        rangeEnd,
        poseKey,
        materialKey,
        materialValue,
        lightValue,
        cameraCut
    };
    struct InlineEdit {
        std::string text;
        size_t caret;
        EditTarget target;
        int frame = 0, row = -1;
        std::string material;
        bool replaceOnInput = false;
        std::string property;
        std::optional<bitgui::NumberFields> fields;
        std::optional<NodeTransform> transform;
        std::optional<bitgui::NumberPad> pad;
        std::function<bool(int)> moveTo;
        bool clipTime = false;
        bitgui::CalloutRow padBounds;
        std::optional<bitgui::ColorPicker> picker;
        bitgui::TextPad namePad;
        std::string nodeName;
        bool offersColorPicker() const { return fields && fields->hasOption(); }
    };
    std::optional<InlineEdit> inlineEdit;
    std::function<void()> editSelectedKey;
    std::optional<MaterialKeySelection> selectedMaterialKey;
    std::optional<int> selectedCut;
    void clearKeyEditTarget();
    Navigation nav = scene.editor.navigation, editNavigation;
    bool panning = false, orbiting = false;
    SDL_Keymod heldModifiers = SDL_GetModState();
    DocumentRequest nextScene;
    std::optional<DocumentRequest> switchAfterSave;
    using Clock = std::chrono::steady_clock;
#ifdef TOYFIX_WITH_SCHEME
    SchemePreview scheme{workingScene, scene.language == ProjectLanguage::legacy};
    std::unique_ptr<ProjectScript>& projectScript = project.script;
    bitgui::Console console;
    std::string schemeStatus;
#endif
    Clock::time_point start = Clock::now();
    Clock::time_point runStart = start;
    std::optional<Clock::time_point> interactivePause;
    struct PausedPose {
        size_t node;
        std::vector<Matrix> authored;
        Matrix initial, offset;
    };
    std::vector<PausedPose> pausedPoses;
    int editSelection = -1;
    bool editGroup = false;
    std::vector<std::pair<int, bool>> editSecondary;
    int lastRunFrame = -1;
    int startFrame = 0;
    void resetTrackSelection();
    std::vector<TimelineStrip> strips;
    int stripSelection = -1, editStrip = -1, arrangementFrame = 0;
    std::optional<SkinPlacement> previewSkin;
    int previewSkinNode = -1;
    bool placingClip = false;
    std::vector<ClipChoice> clipChoices;
    std::optional<size_t> pressedClipRow;
    std::optional<std::pair<int, int>> clipPress;
    std::optional<int> clipDrop;

    // editor_tracks.cpp
    const ClipPlacement& stripPlacement(const TimelineStrip& strip);
    std::optional<int> stripMouseFrame, clipKeyDrag;
    int stripPreviewDelta = 0, materialDragX = 0, scrubOffset = 0;
    void clearStripSelection();
    void refreshTracks();
    int propertyRow = 0;
    MaterialClip* activeMaterialClip();
    std::string activeProperty();
    void seek(int next);
    TimelineView arrangementView;
    void closeClip();
    void openSource(ClipPlacement source);
    void openStrip(int row);
    void showClips(std::string_view highlight = {});
    RecordSet savedRecordSet, draftRecordSet;
    bool recordSetLoaded = false, recordHud = false;
    RecordCandidates candidates;
    std::vector<std::string> recordRows;

    // editor_physics.cpp
    InteractiveSpec interactionSpec();
    std::string behavior(int node, bool showPhysics);
    std::string shaderDetails(int node);
    int physicsTarget(const std::string& name);
    BodyEditor makeBodyEditor(const std::vector<int>& nodes);
    void clearParent(int node);
    enum class ScaleFix { none, check, accept };
    void applyBodies(const BodyEditor& editor, bool detach = false, ScaleFix fix = ScaleFix::none);
    bool offerScaleFix(BodyEditor& editor, const NonRigidCollider& error, bool detach);
    std::optional<BodyEditor> bodyEditor;
    static std::string preferenceFile(const char* name);
    const std::string handednessFile = preferenceFile("left-handed-toolbar");
    const std::string physicsHiddenFile = preferenceFile("hide-physics-controls");
    static bool hasPreference(const std::string& path);
    bool leftHanded = hasPreference(handednessFile);
    bool hidePhysics = hasPreference(physicsHiddenFile);
    void togglePreference(bool& flag, const std::string& path);
    bitgui::CalloutRow movieBadge{}, animationBadge{}, localTimeBadge{};
    bitgui::CalloutRow bodyBadge{};
    int bodyBadgeNode = -1;
    std::string bodyBadgeText;
    bool keyboardPress = false;
    static bool acceptsClip(const Object& target, const AnimationClip& clip);
    void setTap(int source, std::optional<TapClip> tap);
    void setRelease(int node, std::optional<ReleaseCue> cue);
    struct DropPreview {
        int node, at, bone = 0, sample = 0;
        bool playing = true;
        Clock::time_point start = Clock::now();
        std::shared_ptr<Skin> skin;
        Navigation previewNav;
        float floorY = 0;
        GeneratedRagdoll rig;
        std::vector<std::vector<Matrix>> poses;
        std::vector<std::optional<ProjectedPoint>> joints;
        std::array<bitgui::CalloutRow, 7> buttons{};
        bitgui::CalloutRow scrub{};
        bool scrubbing = false;
        std::string error;
    };
    std::optional<DropPreview> drop;

    // editor_ragdoll.cpp
    void updateDrop(DropPreview& d);
    void startDrop(int node);
    void keepDrop(bool pose);
    void setDropBone(size_t bone, bool separate);
    void dropAction(int action);
    std::unique_ptr<InteractiveRun> makeRun(int at, bool recording);
    void loadRecordSet();

    // editor_keys.cpp
    void applyRecordSet(const RecordSet& choice);
    void refreshRecordRows();
    void openRecordHud();
    void finishRecordHud(bool confirm);
    void toggleRecordRow();
    int localPoseKeyIndex();
    void editPoseClip(const std::string& clip, const std::function<void(AnimationClip&)>& edit);
    void erasePoseKey(const std::string& clip, int index);
    void removeClipPoseKey(int index);
    void moveLocalKey(const std::string& clip, int index, int local);
    bool retimeClipKey(int index, int at);
    bool moveStrip(int row, int delta);
    void placeClip(const std::string& name, int target, int at);
    void removePlacement(int index);
    void removeSelectedPlacement();
    void togglePlayback();
    EditorState editorState();
    EditorState savedEditor = editorState();
    ProjectSettings savedSettings = app;

    // editor_navigation.cpp
    bool isDirty();
    std::optional<Navigation> viewBeforeGesture;
    std::optional<Clock::time_point> wheelDeadline;
    float previewAspect();
    bool cameraGestureRecorded = false;
    std::map<std::string, ViewFocus> cameraPivots;
    const ViewFocus* cameraPivot(int camera);
    bool navigate(const std::function<bool(Navigation&)>& change, bool gesture = false);
    void finishViewGesture();
    void zoomView(Navigation& n, float factor, float anchorX, float anchorY, bool pinch = false);
    static constexpr float zoomPerStep = 1.15f;
    void dragView(bool orbit, float dx, float dy, float ndcX, float ndcY);
    void restorePausedPoses(bool apply);
    void leaveInteractive();
    void exitInteractive();
    bool beginViewportDrag(Uint8 button);
    void pageZoom(SDL_Keycode key, SDL_Keymod modifiers, bool repeat);
    void expireWheelGesture();
    std::vector<int> selectedNodes();

    // editor_selection.cpp
    std::vector<Object>::iterator transformTarget();
    bool frameSelection(Navigation& nav, bool preserveScale);
    void leaveMeshEdit();
    std::vector<std::pair<int, bool>>::iterator secondaryNode(int node);
    void selectNode(int node, bool group, bool extend);
    void insertNode(Object object);
    struct CreatedPrimitive {
        std::string kind;
        std::array<float, 3> size;
        std::weak_ptr<GlBuffer> geometry;
        bool flat() const { return kind == "Plane" || kind == "Disc"; }
    };
    std::optional<CreatedPrimitive> createdPrimitive;
    bitgui::CalloutRow dimensionsBadge{};
    void addPrimitive(std::string kind, const std::array<float, 3>& size, int parent);
    bool canSizePrimitive();
    void addSpline(const std::string& name, Matrix origin, const std::vector<SplinePoint>& points, int parent = -1);
    Object captureCamera(std::string name);
    void addCamera(std::string name, int parent = -1);
    void addLight(Object node);
    void addMaterial(const std::string& name);
    void assignMaterial(Object& node, const std::string& name);
    using MenuItem = std::pair<std::string, std::function<void()>>;
    std::vector<MenuItem> toolbarMenuItems;
    enum class ChoiceMenu {
        toolbar,
        videoCheck,
        add,
        newScene,
        material,
        baseProperty,
        msaa,
        textureSlots,
        textureImages,
        uvCorners
    };
    ChoiceMenu choiceMenu = ChoiceMenu::add;
    int addParent = -1;
    std::string importParent;

    // editor_transform.cpp
    void openMaterialHud();
    bool applyMeshEdit(Object& node, const MeshPoint& offset, char axis = 0, float factor = 1);
    AnimationKey poseAtPlayhead();
    void applyPose(AnimationKey key, char mode, char axis, float amount);
    void applyKeyboardTransform(float amount);
    void storePoseKey(const std::string& clipName, AnimationKey key, bool preserveInterpolation);
    void setKey();
    bool changeSelectedKeys(bool erase);
    void finishDuplicate(bool commit, std::optional<MeshPoint> offset = {});
    void recordSelectionTransform(const SelectionTransform& edit);
    void endTransform(bool commit);
    void pauseCurrentRun();

    // editor_project.cpp
    void stepHistory(bool redo, bool propagate = false);
    bool usesAxisSteps();
    void confirmTransform(bool pointer);
    void transformPrompt();
    fs::path projectName();
    void chooseSceneDestination();
    std::unique_ptr<EditorProject> prepareProject(const DocumentRequest& request);
    void finishSwitch(DocumentRequest request, std::unique_ptr<EditorProject> candidate = {});
    void updateProjectTitle();
    void save(fs::path destination = {});
    fs::path collect(const fs::path& directory);
    void chooseCollectionFolder();
    void requestSave(bool saveAs);
    void setSamples(int count);
    void stopInlineEdit();

    // editor_clips.cpp
    void startInlineEdit(EditTarget target, std::string value, int at = 0, int row = -1, std::string material = {});
    ClipPlacement clipSource(const std::string& name, int target);
    void createClip(const std::string& name, const std::string& material = std::string{});
    void confirmClipName();
    const ClipChoice& currentClipChoice();
    void chooseClip(bool place, int at);
    void editFrameNumber(EditTarget target, int at, int row = -1, std::string material = {});
    void changeClipKeys(MaterialKeys keys);
    void removePropertyKey();
    void retimeProperty(int from, int to);
    void changeMaterialProperty(const std::string& name, const std::string& property, MaterialValue value,
                                std::optional<int> at);
    static std::string formatMaterialValue(const MaterialValue& value);

    // editor_materials.cpp
    const MaterialKeys& materialKeysForEdit(const std::string& name);
    void componentHint();
    void loadComponentValue(const std::string& property, const MaterialValue& value);
    std::optional<MaterialKeySelection> materialKeyForEdit();
    void editMaterialValue(const MaterialKeySelection& selection, std::string property = {});
    void cycleMaterialProperty(bool next);
    std::optional<MaterialValue> readComponentValues(bool reportError = true);
    void openColorPicker();
    std::optional<Light> draftLight(bool reportError);
    void setLight(int index, const Light& light);
    void confirmPropertyValue();
    void setSwatch(size_t slot, std::optional<Swatch> color);
    void pickerAction(bitgui::ColorPicker::Action action);
    std::string textureMaterial, textureSlot;
    std::optional<int> textureFrame;
    std::vector<int> textureIds;
    std::vector<std::string> textureSlots;
    int addImage(const fs::path& input);
    std::string imageLabel(int id);
    void chooseImage();
    void openTextureSlots();
    void editClipProperty(bool insert);
    using CornerAddress = std::pair<size_t, size_t>;
    std::vector<CornerAddress> uvCorners;
    CornerAddress uvCorner;
    static Viewport uvTile(int width, int height);
    void setUv(int node, CornerAddress address, float u, float v);
    void openDimensions();
    void setNodeTransform(int index, const NodeTransform& current, const AnimationKey& next);
    static std::string transformNumber(float n);
    std::string xyz(const MeshPoint& v);
    std::string sizeSummary(const NodeTransform& transform, const MeshPoint& scale);
    std::string draftSize(const InlineEdit& edit);
    void transformSelection(const AnimationKey& offset);

    // editor_fields.cpp
    bool movieSelection();
    void openNodeTransform();
    void setResolution(int width, int height);
    void applyComponentEdit();
    void componentAction(bitgui::NumberFields::Action action);
    void openUvCorners();
    void runMenuAction(bitgui::CalloutRow source, const std::function<void()>& action);
    void confirmObjectChoice();
    void selectMaterialKey(const std::string& name, int at, int row);
    void selectCameraCut(int at);
    void moveMaterialKey(const std::string& name, int from, int to);
    void moveCameraCut(int from, int to);
    void movePoseKeys(int offset);
    void setRenderRange(const RenderRange& range);
    RenderRange bakeRange{};
    bool trackLocation = true, trackRotation = true;
    std::pair<int, int> bakePair();
    struct PathPreview {
        std::vector<Matrix> offsets;
        int target;
        Clock::time_point start;
        std::optional<int> scrub;
        int localFrame(double fps) const {
            if (scrub)
                return *scrub;
            double seconds = std::chrono::duration<double>(Clock::now() - start).count();
            return int(std::fmod(seconds * fps, offsets.size()));
        }
        void togglePlayback(double fps) {
            if (scrub) {
                auto elapsed = std::chrono::duration<double>(*scrub / fps);
                start = Clock::now() - std::chrono::duration_cast<Clock::duration>(elapsed);
                scrub.reset();
            } else
                scrub = localFrame(fps);
        }
    };
    std::optional<PathPreview> pathPreview;
    void setWorldSpeed(double speed);
    void confirmFrameEdit();
    void setFrameRate(const std::string& text);
    void numericPadAction(bitgui::NumberPad::Action action);
    void startTimelineMove(int from, bool local, std::function<bool(int)> move);
    void renameNode(int index, const std::string& name);
    void confirmNameEdit();
    bool browseFolder(const fs::path& folder, bool setRoot);

    // editor_documents.cpp
    bool openNavigator(bool workspace = false);
    void closeNavigator();
    bool extendSelection();
    void chooseNode(bool keepOpen);

    void rememberNodeSearch();
    void continueNodeSearch(int direction);
    void switchDocument(DocumentRequest request, bool warnBeforeDiscard = true);
    void restartInteractive(bool remote = false);
    void setCameraCut(int at, const std::string& name);
    void cutToCurrentView();
    void setMaterialShader(const std::string& name, const fs::path& shader);
    void applyShaderToSelection(const fs::path& shader);

    // editor_menus.cpp
    void assign(const fs::path& path);

    int advancePreview();
    int pointRoot();
    bool editingPoints();
    void openToolbarMenu(std::string title, std::vector<MenuItem> items, bool withClose = true);
    void inspectSource(int row);
    void inspectAnimation();
    void warnAboutTake(const ClipPlacement& source, int node);
    void beginEditorTransform(SDL_Keycode key);
    bool singleObject();
    bool singleMovieMesh();
    struct ApplyOption {
        TransformPart part;
        const char* token;
        const char* label;
    };
    static constexpr ApplyOption applyOptions[] = {
        {TransformPart::scale, "scale", "Scale"},
        {TransformPart::rotation, "rotation", "Rotation"},
        {TransformPart::rotationScale, "rotation_scale", "Rotation and Scale"},
        {TransformPart::location, "location", "Location"},
        {TransformPart::all, "all", "All"}};

    // editor_geometry.cpp
    bool meshSelection();
    void applyTransform(std::vector<int> nodes, TransformPart part, MeshPoint origin = {});
    void setVertexPivot(int node, const MeshSelection& points, bool origin);
    void vertexPivotCommand(const MeshSelection& points, bool origin);
    void focusSelection();
    void openApplyTransform();
    void duplicate(std::optional<MeshPoint> offset, bool fromToolbar = false);
    void repeatDuplicate();
    void chooseSplinePoint(int root, int direction);
    bool canEditVertices();
    void stepVertex(bool next);
    void toggleVertex(unsigned id);
    void selectAllVertices();
    void clearVertices();
    void toggleVertexMode();
    void deleteNodes(std::set<int> nodes);
    void deleteSelected();
    void openAddMenu(bool child);
    void advanceTicks(int steps);
    void stepRun();
    void setPaused(bool pause);
    void pauseRun();

    // editor_recording.cpp
    void keepRecording(std::string* kept = nullptr);
    using Bar = bitgui::ViewportBar;
    bitgui::ViewportBarInput barInput;
    bitgui::Tooltips tips;
    bool showControlLabels = false;
    using Button = Bar::Button;
    std::optional<Button> panel;
    struct PanelItem {
        std::string label;
        std::function<void()> action;
        std::string hint;
        PanelItem(std::string text, std::function<void()> command, std::string help = {})
            : label(std::move(text)), action(std::move(command)), hint(std::move(help)) {}
    };
    std::vector<PanelItem> panelItems;
    static constexpr int minPanelWidth = 224;
    int panelChoice = 0, panelWidth = minPanelWidth, panelGroupStart = -1;
    enum class WindowPage { settings, gizmos, grid };
    WindowPage windowPage = WindowPage::settings;
    struct GridMove {
        EditorGrid before;
        SDL_MouseID pointer{};
        std::optional<MeshPoint> start;
    };
    std::optional<GridMove> gridMove;
    inline static std::array<bool, 3> gizmoTypes{true, false, false};

    // editor_controls.cpp
    void toggleControls();
    ViewportGesture fingers;
    bool penDown = false;
    struct ToolPress {
        SDL_MouseID pointer;
        int x, y;
    };
    std::optional<ToolPress> toolPress, bodyPick;
    enum class EditorLayer { viewport, toolbarMenu, notes, modal };
    EditorLayer editorLayer();
    bool canNavigateViewport();
    bool hasToolbar();
    static Bar::Help barHelp(Button b);
    bool canTransform(bool rotation);
    bool poseClipOpen();
    bool recordingRun();
    Bar viewportBar(int width, int height);
    int timelineBottom(int width, int height);
    int timelineRowCount();
    int timelineBar(int width, int height);
    enum class SettingControl {
        snap,
        aa,
        setup,
        labels,
        handedness,
        showPhysics,
        view,
        scale,
        rotate,
        move,
        back,
        gridSnap,
        originSnap,
        vertexSnap,
        resetGrid,
        positionGrid,
        moveGrid,
        preset,
        showGrid,
        gridBack,
        physics,
        timelineActions,
        dimensions,
        movieCamera,
        animation,
        localTime,
        firstItem
    };
    std::pair<SettingControl, SettingControl> windowRows();
    bitgui::HudControlPointer<SettingControl> controlPointer;
    bool physicsSelection();
    void openPhysics();
    void openGrid();
    void gridAction(SettingControl id);
    bool controlsVisible();
    bool projectRunPanel();
    static bitgui::HudControl previewClose(int width, int height);
    static bitgui::HudControl previewPlay(int width, int height);
    enum class PreviewButton { play, close };
    bitgui::HudControlPointer<PreviewButton> previewPointer;
    // Each panel exposes its own commands through the same bounds for paint and input.
    enum class PanelAction { pageUp, pageDown, close, type, submit, recall, find, previous, next, open, setRoot };
    struct PanelCommand {
        PanelAction action;
        const char* label;
        const char* hint;
    };
    inline static const std::vector<PanelCommand> notesCommands{
        {PanelAction::pageUp, "Page up", "Previous page (Page Up)"},
        {PanelAction::pageDown, "Page down", "Next page (Page Down)"},
        {PanelAction::close, "Close", "Return to the scene (F4 or Esc)"}};
    inline static const std::vector<PanelCommand> consoleCommands{
        {PanelAction::type, "Type", "Show the keyboard"},
        {PanelAction::recall, "History", "Recall the previous command (Up)"},
        {PanelAction::pageUp, "Page up", "Scroll back through output"},
        {PanelAction::pageDown, "Page down", "Scroll forward through output"},
        {PanelAction::submit, "Run", "Submit the command (Enter)"},
        {PanelAction::close, "Close", "Close the console (F10 or Esc)"}};
    inline static const std::vector<PanelCommand> workspaceCommands{
        {PanelAction::find, "Find", "Type a filename filter (Ctrl+F)"},
        {PanelAction::previous, "Previous", "Previous match (Shift+F3)"},
        {PanelAction::next, "Next", "Next match (F3)"},
        {PanelAction::setRoot, "Set root", "Use the highlighted folder as the workspace (W)"},
        {PanelAction::open, "Open", "Open the highlighted entry (Enter)"}};
    inline static const std::vector<PanelCommand> nodeSearchCommands{
        {PanelAction::find, "Find", "Type a node name (Ctrl+F)"},
        {PanelAction::previous, "Previous", "Previous match (Shift+F3)"},
        {PanelAction::next, "Next", "Next match (F3)"}};
    inline static const std::vector<PanelCommand> noCommands;
    const std::vector<PanelCommand>& panelCommands();
    bitgui::CalloutRow commandBounds(int i, int count, int width, int height);
    bitgui::HudControlPointer<PanelAction> panelCommandPointer;
    bool showTimelineActions();
    bitgui::HudControl timelineActionControl(int width, int height);
    bitgui::HudControl widget(SettingControl control, int width, int height);
    bitgui::HudControl panelRow(int index, int width, int height);
    std::optional<SettingControl> hitControl(int x, int y, int width, int height);
    std::optional<bitgui::TransformGizmo> selectionGizmo(int width, int height);
    bool gizmoAvailable(int x, int y, int width, int height, int bottom);
    // Hover tests reuse the last painted projection. Only a change of handle needs a redraw.
    std::optional<bitgui::TransformGizmo> visibleGizmo;
    std::pair<char, char> hoveredGizmo{};
    std::pair<char, char> gizmoHover(int width, int height, int bottom);
    ResizeFrame resizeFrame;
    struct CaptureRequest {
        std::string id, result;
    };

    // editor_draw.cpp
    void present(int runFrame, CaptureRequest* capture = nullptr);
    using DraftTiming = ProjectRecovery::Timing;

    // editor_session.cpp
    void updateRecovery(DraftTiming timing);
    void enterInteractive(bool recording, bool remote = false);
    struct ViewDirection {
        const char* label;
        const char* keys;
        Matrix orientation;
    };
    inline static const ViewDirection directions[] = {
        {"Front", "vfr", identityMatrix},     {"Back", "vba", axisRotation(1, 180)},
        {"Top", "vto", axisRotation(0, 90)},  {"Bottom", "vbo", axisRotation(0, -90)},
        {"Left", "vle", axisRotation(1, 90)}, {"Right", "vri", axisRotation(1, -90)}};

    // editor_menus.cpp
    void alignView(const Matrix& orientation);
    void resetViewport();
    void openSteps();
    void setEffect(const fs::path& shader);
    void toggleEffect();
    void openEffect();
    void openViewMenu();
    void openTimelineActions();
    void openMaterialProperties();
    void setSmoothShading(int index, bool smooth);
    void toggleSmoothShading();

    // editor_materials.cpp
    Material copyMaterial(const std::string& name);
    void makeMeshMaterial();
    void openMaterialMenu();
    void barTransform(SDL_Keycode key);
    void keyFromBar();
    void prepareBake(int path, int target, RenderRange range, bool location, bool rotation, bool preview);

    // editor_physics.cpp
    void runBake(bool preview);
    void showBakeMenu();
    void openBake();
    void setTracking(int owner, bool follow, int target);
    void contactChoices(std::vector<MenuItem>& items);
    void whenMenu();
    void releaseMenu();
    void ragdollMenu();
#ifdef __ANDROID__
    AndroidPairing pairing;
#endif
    void toggleRenderView();
    bool exportAfterSave = false;

    // editor_toolbar.cpp
    bool movieNeedsSave();
    void chooseMovieDestination();
    void saveAndExport();
    void exportSavedMovie();
    void prepareMovie();
    void requestVideoExport();
    void toggleNotes();
    void setNotes(fs::path file);
    void openNotesMenu();
    void toggleConsole();
    void consoleKey(SDL_Keycode key, SDL_Keymod modifiers);
    void showMessages();
    void showHelp();
    void togglePanel(Button button);
    void activatePanelItem(int index, int width, int height);
    void zoomExtents(Viewport view, int bottomInset);
    void toolbarCommand(Button button, Viewport view, int bottomInset);
    // EGL can acquire the resized back buffer on the first swap, including
    // when the saved bounds differ from the hidden window's initial size.
    bool repaintAfterSwap = true;
    Uint64 resizeSettlesAt = 0;

    using CursorPtr = std::unique_ptr<SDL_Cursor, decltype(&SDL_DestroyCursor)>;
    CursorPtr playheadCursor{createTimelineMoveCursor(false), SDL_DestroyCursor};
    CursorPtr stripCursor{createTimelineMoveCursor(true), SDL_DestroyCursor};

    // editor_state.cpp
    std::string state();
    void writeEditorFields(std::ostream& out) const;
    void frameError(const std::exception& error);

    // editor_session.cpp
    void pressRunNode(size_t node, bool propagate = false);
    int width = 0, height = 0, logicalWidth = 0, logicalHeight = 0, bar = 0, base = 0;
    bitgui::DisplaySpace space{};
    Viewport view{};

    // editor_picking.cpp
    void updateInputGeometry();
    int pixelX(float x);
    int pixelY(float y);
    bool changeBodyTarget(int node, bool extend);
    void pickBody(int x, int y);
    void cycleBody(int direction);
    bool vertexShortcut();
    void pickViewport(int x, int y);
    void pickWithTool(int x, int y);
    void addFbx(const fs::path& source, int parent);
    void chooseWorkspaceItem(bool setRoot);
    void activateTrack(int node);

    // editor_tracks.cpp
    void updateRangeDrag(int x);
    void updateKeyDrag(int x);
    void finishKeyDrag();
    int stripDragDelta(int x);
    bool hitsPlayhead(const TimelineScale& scale, int x);
    void scrub(int x);
    bool timelineAcceptsPointer();
    bool overTimelinePlayhead(int x, int y);
    std::optional<int> movableRow(int y);
    void updateCursor();

    // editor_gestures.cpp
    bool runTouchNavigation();
    void pressRunObject(int x, int y);
    void dragMouseView(const SDL_MouseMotionEvent& motion);
    void applyFingerMotion(const std::optional<ViewportGesture::Motion>& motion);
    void viewportFinger(const SDL_Event& event, const std::function<bool(int, int)>& acceptsFinger);
    void wheelZoom(int x, int y, float scroll);
    bool bodyViewportInput(const SDL_Event& event);

    std::string finishSceneCommand();
    int commandNode(const std::string& name) const;
    std::optional<std::string> viewCommand(const std::string& command, const std::string& argument);
    std::optional<std::string> dropCommand(const std::string& command, const std::string& argument);
    std::optional<std::string> runCommand(const std::string& command, const std::string& argument);
    std::optional<std::string> geometryCommand(const std::string& command, const std::string& argument);
    std::optional<std::string> behaviorCommand(const std::string& command, const std::string& argument);
    std::optional<std::string> scriptCommand(const std::string& command, const std::string& argument);
    std::optional<std::string> documentCommand(const std::string& command, const std::string& argument);
    std::optional<std::string> sceneCommand(const std::string& command, const std::string& argument);
    std::optional<std::string> clipCommand(const std::string& command, const std::string& argument);
    std::optional<std::string> materialCommand(const std::string& command, const std::string& argument);
    std::optional<std::string> movieCommand(const std::string& command, const std::string& argument);
    std::optional<std::string> objectCommand(const std::string& command, const std::string& argument);
    std::string command(const std::string& command, const std::string& argument);
    bool routeTools(SDL_Event& event);
    void dispatchEvent(SDL_Event& event);
    void keyboardInput(SDL_Event& event);
    void pointerInput(SDL_Event& event);
    void waitForInput();
    void updateFrame();
    bool resizePaint = false;
};
} // namespace toyfix
