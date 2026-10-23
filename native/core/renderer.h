// OpenGL ES 3.0 renderer.
#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "gl.h"
#include "model.h"

namespace fsv {

enum PartFlag : uint32_t {
    kPartVisible = 1,
    kPartSelected = 2,
    kPartVertexColors = 4,
    kPartHighlight = 8,
    kPartGhost = 16,
    kPartInverted = 32,  // negative volume: triangles wound inside-out
};

struct PartGpu {
    float color[4];
    float offsetFlags[4];
    float material[4];
    float cap[4];
};

// Deviation colours signed per-vertex scalars on a diverging map: |s| <= threshold neutral, then
// blue (negative, material removed) to red (positive, added) at +-scalarMax.
enum class ShadingMode : int { Shaded = 0, ThicknessGradient = 1, ThicknessThreshold = 2, Overhang = 3, Normals = 4, Deviation = 5 };

// Deviation map colours (sRGB, ColorBrewer RdBu). The app's legends use the same values.
namespace deviation {
constexpr uint32_t kNeutral = 0xCFCFCF;                                      // |s| <= threshold
constexpr uint32_t kAddedNear = 0xF4A582, kAddedFar = 0xB2182B, kAddedBeyond = 0x67001F;        // s > 0
constexpr uint32_t kMissingNear = 0x92C5DE, kMissingFar = 0x2166AC, kMissingBeyond = 0x053061;  // s < 0
}  // namespace deviation

constexpr int kCustomBackground = -1;

struct RenderOptions {
    bool grid = true;
    bool shadows = true;
    bool edges = false;
    bool wireframe = false;
    bool axes = false;
    bool openEdges = false;
    int background = 0;        // preset index, or kCustomBackground for bgTop/bgBottom
    uint32_t bgTop = 0xFF3C4C55u, bgBottom = 0xFF222B31u;  // ARGB, used by kCustomBackground
    int lighting = 0;
    float exposure = 1.f;
    ShadingMode mode = ShadingMode::Shaded;
    float scalarMin = 0, scalarMax = 1, threshold = 1;
    float overhangAngle = 45.f;
    bool section = false;
    int sectionAxis = 2;       // 0 x, 1 y, 2 z
    float sectionValue = 0;    // world coordinate along the axis
    bool sectionFlip = false;  // keep the + side instead of the - side
    bool hatch = true;
    bool sectionPlane = true;  // draw the plane outline
    float lineScale = 1.f;     // display density for line widths
    uint32_t selectColor = 0xFFFFB37Fu;
    bool transparentBackground = false;
};

// What a frame draws besides the shown model (Engine::setOverlay, setHighlight, setHideMain).
// The geometry itself is uploaded separately; this says how to draw it this time, so a
// thumbnail can leave it all out.
struct SceneExtras {
    bool hideMain = false;   // skip the shown model: surfaces, lines and its shadow
    bool overlay = false;    // draw the uploaded overlay model
    int overlayStyle = 0;    // 0 = see-through ghost, 1 = solid
    uint32_t overlayRgba = 0x80FFFFFFu;
    float overlayAffine[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};  // overlay -> world, row-major 3x4
    bool highlight = false;  // draw the uploaded triangle highlight
    uint32_t highlightRgba = 0;
};

struct FrameParams {
    Mat4 viewProj;
    Vec3 eye, forward, right, up;
    bool ortho = false;
    float worldPerPixel = 1.f;  // at the camera target
    float targetDistance = 1.f; // eye to camera target
    Box3 bounds;        // scene bounds including part offsets
    float groundZ = 0;  // floor height
    int width = 1, height = 1;
    SceneExtras extras;
};

enum class LineSet : int { Feature = 0, Wire = 1, Open = 2, NonManifold = 3, Count = 4 };

class Renderer {
public:
    bool init();
    // Forget GL names after the context was lost (do not delete).
    void invalidate();
    void release();
    bool ready() const { return ready_; }

    void uploadModel(const Model& m);
    void clearModel();
    bool hasModel() const { return indexCount_ > 0; }
    void uploadLines(LineSet set, const std::vector<uint32_t>& lines);
    void uploadScalars(const std::vector<float>& s);
    void clearScalars();
    void updateParts(const std::vector<PartGpu>& parts);
    void markShadowDirty() { shadowDirty_ = true; }

    // The overlay model: its own buffers in the same vertex layout, drawn as SceneExtras say.
    // Its scalars (one per overlay render vertex) colour it in the Deviation mode.
    void uploadOverlay(const Model& m);
    void clearOverlay();
    bool hasOverlay() const { return ovCount_ > 0; }
    uint64_t overlayUploads() const { return ovGeneration_; }
    void uploadOverlayScalars(const std::vector<float>& s);
    void clearOverlayScalars();
    // Triangle highlight: `indices` holds 3 render-vertex indices per triangle of the model it
    // belongs to, which must be uploaded first. `onMain` / `onOverlay` say whose vertex buffer it
    // uses (both when the overlay is the shown model itself); the frame draws it over whichever
    // of those is visible. Replacing or clearing that model drops it.
    void uploadHighlight(const std::vector<uint32_t>& indices, bool onMain, bool onOverlay);
    void clearHighlight();
    bool hasHighlight() const { return hlCount_ > 0 && (hlVao_[0] || hlVao_[1]); }

    void render(const FrameParams& f, const RenderOptions& o, GLuint targetFbo);
    // Renders into an offscreen MSAA target and returns top-down RGBA8 pixels.
    bool renderToPixels(const FrameParams& f, const RenderOptions& o, int w, int h, std::vector<uint8_t>& rgba);

    static Vec4 sectionPlaneEquation(const RenderOptions& o);

private:
    struct Program {
        GLuint id = 0;
        std::unordered_map<std::string, GLint> locs;
        GLint loc(const char* name);
    };

    // One draw with a mesh program (see kMeshVS/kMeshFS for the uniforms).
    enum DrawKind : int { kDrawModel = 0, kDrawGhost = 1, kDrawSolid = 2, kDrawHighlight = 3 };
    struct MeshDraw {
        GLuint vao = 0;
        uint32_t count = 0;
        int pass = 0;          // 0 opaque parts, 1 ghosted parts, 2 every visible part, no caps
        int capPass = 0;       // section: 0 outside faces, 1 interior faces as caps
        DrawKind kind = kDrawModel;
        int mode = 0;          // shading mode after fallbacks
        bool overlay = false;  // the overlay's vertices: placed by its affine, no part state
        float bias = 0.f;      // depth bias along the view ray: +1 away from the camera, -1 towards
        float tint[4] = {0, 0, 0, 0};  // highlight colour / ghost alpha
    };
    // The overlay transform and what it implies, worked out once per frame.
    struct OverlayXf {
        Mat4 model = Mat4::identity();
        float normal[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // inverse transpose, column-major
        bool mirrored = false;
    };
    // What the cached shadow map was rendered from.
    struct ShadowKey {
        bool main = false, overlay = false;
        uint64_t overlayGen = 0;
        float affine[12] = {};
        bool operator==(const ShadowKey& o) const;
    };

    void renderShadowMap(const FrameParams& f, const ShadowKey& casters);
    void drawMesh(Program& p, const FrameParams& f, const RenderOptions& o, int pass, int capPass = 0);
    void drawSurface(Program& p, const FrameParams& f, const RenderOptions& o, const MeshDraw& d);
    void drawSolidOverlay(const FrameParams& f, const RenderOptions& o, float bias);
    void drawGhostOverlay(const FrameParams& f, const RenderOptions& o, bool mainShown);
    void drawHighlight(const FrameParams& f, const RenderOptions& o, bool onOverlay, float bias);
    void drawSectionDepth(const FrameParams& f, const RenderOptions& o);
    void drawLines(LineSet set, const FrameParams& f, const RenderOptions& o, const float color[4], float width, bool depthTest, float bias);
    void drawGrid(const FrameParams& f, const RenderOptions& o, bool shadows);
    void drawBackground(const RenderOptions& o);
    void drawSectionPlane(const FrameParams& f, const RenderOptions& o);
    void bindPartTex(Program& p, int unit);
    void setLights(Program& p, const FrameParams& f, const RenderOptions& o);
    void dropHighlightVao(int i);

    bool ready_ = false;
    Program mesh_[2];  // [0] = no clip, [1] = clip
    Program depth_, line_, grid_, bg_, plane_;

    GLuint vao_ = 0, vbo_ = 0, ibo_ = 0, scalarVbo_ = 0;
    uint32_t indexCount_ = 0;
    uint32_t vertexCount_ = 0;
    bool hasScalars_ = false;
    GLuint lineVao_[(int)LineSet::Count] = {0, 0, 0, 0};
    GLuint lineIbo_[(int)LineSet::Count] = {0, 0, 0, 0};
    uint32_t lineCount_[(int)LineSet::Count] = {0, 0, 0, 0};

    // Overlay model.
    GLuint ovVao_ = 0, ovVbo_ = 0, ovIbo_ = 0, ovScalarVbo_ = 0;
    uint32_t ovCount_ = 0, ovVertexCount_ = 0;
    bool ovScalars_ = false;
    uint64_t ovGeneration_ = 0;  // bumped per overlay upload (shadow cache key)
    OverlayXf ovXf_;

    // Highlight: one index buffer, a vertex array per owner ([0] main, [1] overlay).
    GLuint hlIbo_ = 0;
    GLuint hlVao_[2] = {0, 0};
    uint32_t hlCount_ = 0;

    GLuint partTex_ = 0;
    int partTexWidth_ = 1, partTexHeight_ = 1;
    bool anyGhost_ = false;

    GLuint quadVao_ = 0, quadVbo_ = 0;
    GLuint emptyVao_ = 0;
    GLuint planeVao_ = 0, planeVbo_ = 0;

    GLuint shadowFbo_ = 0, shadowTex_ = 0;
    int shadowSize_ = 2048;
    bool shadowDirty_ = true;
    ShadowKey shadowKey_;
    Mat4 lightViewProj_ = Mat4::identity();
    Box3 shadowBounds_;

    float lineWidthMax_ = 1.f;
    bool stencilWarned_ = false;
};

}  // namespace fsv
