#pragma once

namespace bitgui { class Canvas; struct DisplaySpace; }

#include "multisampling.hpp"

#include "mesh_edit.hpp"
#include "shader_effect.hpp"

#include <unordered_map>

inline constexpr std::array<float, 3> selectionOutlineCyan{.22f, .93f, 1};

enum class RenderPass { scene, isolatedSkin, objectIds, vertexDepth };

struct Viewport { int x, y, width, height; };

struct VertexEditOverlay {
    MeshSelection selection;
    std::optional<unsigned> cursor;
};

struct SkinPoseOverride;

class Renderer {
    Shaders gl;
    GlBuffer overlayVertices{gl};
    GlBuffer focusSphere{gl};
    GLuint gridProgram;
    void drawGrid(const Camera& camera) const;
    GLuint focusProgram;
    Shaders::Transform focusTransform;
    static constexpr int sphereRings = 8, sphereSides = 16;
    GLuint flat;
    Shaders::Transform flatTransform;
    GLint flatColor;
    int supportedLights;
    GLuint phong;
    Shaders::Transform phongTransform;
    GLint phongColor, gloss, lightCount;
    PFNGLACTIVETEXTUREPROC activeTexture = glProc<PFNGLACTIVETEXTUREPROC>("glActiveTexture");
    std::array<GLint,4> mapEnabled{};
    GLint pickPass;
    std::unordered_map<fs::path, GLuint> textures;
    std::unique_ptr<ShaderEffect> postprocess;

    void setObjectId(GLint uniform, size_t node) const;
    void setLights(const std::vector<Matrix>& poses, const Matrix& view, int selected, const Light* lightPreview) const;
    void drawFocusSphere(const ViewFocus& focus, const Camera& camera, Viewport view) const;
    void drawMeshOverlay(const Object& object, const VertexEditOverlay& edit,
                         const Matrix& view, const Matrix& projection) const;
    void drawStageNodes(int frame, const std::vector<Matrix>& poses, const Camera& camera, Viewport view, bool picking,
                        int selected, const std::vector<std::pair<int, bool>>* secondary) const;

public:
    Multisampling msaa;
    Scene scene;

    static int readObjectId(int x, int y);
    void drawMovieFrame(int frame) const;
    void setPostprocess(const fs::path& path);
    int lightLimit() const { return supportedLights; }
    explicit Renderer(Scene loaded);
    ~Renderer();
    GLuint prepareTexture(const fs::path& path);
    void relocateTextures(const std::map<fs::path,fs::path>& paths);
    void prepareMesh(Object& object);
    void assign(Object& object, fs::path path) const;
    std::shared_ptr<ShaderEffect> loadEffect(const fs::path& path) const;
    void drawUvFace(int width,int height,Viewport tile,const Batch& batch,size_t corner);
    void flushHud(bitgui::Canvas& canvas, const bitgui::DisplaySpace& space);
    void draw(int frame, Viewport view, RenderPass pass = RenderPass::scene, const Navigation& nav = {},
              int selected = -1, int previewBar = 0, bool groupSelected = false,
              const std::vector<const InteractiveLook*>* runLooks = nullptr, int runFrame = 0,
              const std::vector<Matrix>* runLocalOffsets = nullptr,
              std::array<int, 2> drawableSize = {},
              const VertexEditOverlay* meshOverlay = nullptr,
              const std::vector<std::pair<int, bool>>* secondarySelection = nullptr,
              bool exporting = false, const SkinPoseOverride* skinOverride = nullptr,
              const MaterialFrames* runMaterialFrames = nullptr,
              bool applyPostprocess = false, bool renderInspectionView = false, bool showLocalAxes = true, const Light* lightPreview = nullptr) const;
};
