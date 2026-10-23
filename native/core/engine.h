// Engine: owns the scene (model + analysis data + per-part state), the camera and the
// renderer. Public methods are thread-safe; GL work happens in the draw/snapshot calls,
// which must run on the GL thread.
//
// Locking: mu_ guards the scene and camera and is only held briefly. glMu_ guards the
// renderer and is held for a whole GL call, including slow GPU uploads. Lock order is
// glMu_ before mu_; nothing takes glMu_ while holding mu_.
#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "analysis.h"
#include "bvh.h"
#include "camera.h"
#include "model.h"
#include "feature_finder.h"
#include "renderer.h"

namespace fsv {

struct PickResult {
    bool hit = false;
    int part = -1;
    Vec3 point;   // world space (includes part offsets)
    Vec3 normal;  // world space surface normal (facing the camera)
    bool onCap = false;
    uint32_t triangle = UINT32_MAX;
};

struct PartState {
    uint32_t color = 0xFFCCCCCCu;  // RGBA
    bool visible = true;
    bool selected = false;
    bool highlight = false;
    bool ghost = false;
    bool useVertexColors = false;
    float roughness = 0.62f, metalness = 0.f, clearcoat = 0.f;
    Vec3 manualOffset;
};

class Engine {
public:
    Engine();

    // ---- GL thread ----
    void onSurfaceCreated();
    void onSurfaceChanged(int w, int h);
    // Renders a frame into the bound default framebuffer. Returns true if another frame
    // is needed (animation, inertia, pending uploads).
    bool drawFrame();
    // Offscreen render with the current camera (or a fitted iso camera for thumbnails).
    bool snapshot(int w, int h, bool transparent, std::vector<uint8_t>& rgba);
    bool thumbnail(int size, std::vector<uint8_t>& rgba);

    // ---- any thread ----
    void setModel(std::shared_ptr<const Model> model, bool resetView);
    std::shared_ptr<const Model> model() const;
    // Background analysis results. When `source` is given, the result is dropped (and false
    // returned) if the engine's model has been replaced since the analysis started.
    bool setTopology(std::shared_ptr<const Topology> topo, const Model* source = nullptr);
    bool setBVH(std::shared_ptr<const ModelBVH> bvh, const Model* source = nullptr);
    std::shared_ptr<const ModelBVH> bvh() const;
    // Adjacency and feature-edge chains for measuring (built with the other analysis).
    bool setFeatureData(std::shared_ptr<const TriangleAdjacency> adj, std::shared_ptr<const EdgeGraph> edges,
                        const Model* source = nullptr);
    bool setScalars(std::shared_ptr<const std::vector<float>> scalars, const Model* source = nullptr);

    // A second model drawn with the scene without becoming part of it: the other version
    // when comparing, or the model before a repair. `affine` (row-major 3x4, nullptr for
    // identity; not finite = identity) places it in the shown model's space.
    // - kOverlayGhost: see-through in `rgba` (alpha clamped to 0.15-0.85), showing where it
    //   sticks out of the shown model; where the two coincide, the shown model wins.
    // - kOverlaySolid: opaque in `rgba`, lit like the model, with faces seen from behind tinted
    //   red so flipped faces stand out; it casts the shadow while the shown model is hidden.
    //   The section cut applies to it without caps.
    // `scalars` (optional, one per overlay render vertex) colour it with the Deviation map
    // instead while that mode is on. Not part of picking, bounds or thumbnails. Kept across
    // setModel. Calling it again with the same model (a new style, affine or values) does not
    // upload the model again; a null model clears it.
    enum OverlayStyle : int { kOverlayGhost = 0, kOverlaySolid = 1 };
    void setOverlay(std::shared_ptr<const Model> overlay, const float* affine, uint32_t rgba, int style,
                    std::shared_ptr<const std::vector<float>> scalars = nullptr);
    void clearOverlay();
    bool hasOverlay() const;
    // Tints these triangles (global triangle indices; out-of-range ones are ignored), e.g. the
    // faces a repair added or turned. `source` is the model they belong to: the shown model
    // (also when null) or the overlay model. Refused (false) if it is neither, i.e. stale. The
    // highlight goes when its model is replaced or cleared. Empty `triangles` clears it.
    bool setHighlight(std::shared_ptr<const std::vector<uint32_t>> triangles, uint32_t rgba, const Model* source = nullptr);
    void clearHighlight();
    bool hasHighlight() const;
    // Hides the shown model (surfaces, lines, shadow) while an overlay stands in for it.
    void setHideMain(bool hide);
    bool hideMain() const;

    // Camera.
    void orbit(float dx, float dy);
    void pan(float dx, float dy);
    void zoom(float factor, float px, float py);
    void fling(float vx, float vy);
    void stopMotion();
    void setStandardView(int view, bool animate);
    void setOrientation(float yaw, float pitch, bool animate);
    void fitView(bool animate);
    void focusPart(int part, bool animate);
    void focusPoint(const Vec3& p, float zoomFactor);
    void setOrtho(bool ortho);
    void setViewInsets(float top, float bottom, bool animate);
    void setTurntable(bool on);
    bool turntable() const;
    void setSensitivity(float s);
    void setTurntableSpeed(float radPerSec);
    void setFov(float radians);
    CameraState cameraState() const;
    void setCameraState(const CameraState& s, bool animate);
    // Fills viewProj (16 floats), returns camera version; also yaw/pitch for the view cube.
    uint64_t cameraMatrices(float* viewProj16, float* yawPitch2, float* viewport2) const;
    // Projects a world point to pixel coordinates (x, y, depth). Returns false if behind.
    bool project(const Vec3& p, float out[3]) const;

    // Picking.
    PickResult pick(float px, float py) const;
    // What a measuring tap at a pixel means: a corner, edge, hole, face… (world space).
    // Edges and corners within `snapPx` pixels of the tap win over the surface.
    Feature measurePick(float px, float py, float snapPx) const;

    // Part state.
    size_t partCount() const;
    void setPartColor(int part, uint32_t rgba);  // part < 0 => all
    void setPartVisible(int part, bool v);
    void setPartSelected(int part, bool s);     // part < 0 => clear
    void setPartHighlight(int part, bool h);
    void setPartGhost(int part, bool g);
    void setPartMaterial(int part, float rough, float metal, float clearcoat);
    void setPartVertexColors(int part, bool use);
    void setPartManualOffset(int part, const Vec3& off);
    Vec3 partManualOffset(int part) const;
    Vec3 partOffset(int part) const;  // total (explode + manual)
    void setExplode(float factor);
    float explode() const;
    void resetPartStates();
    std::vector<PartState> partStates() const;

    // Rendering options.
    RenderOptions options() const;
    void setOptions(const RenderOptions& o);

    // Scene bounds including offsets of visible parts.
    Box3 sceneBounds() const;
    float groundZ() const;

    uint64_t sceneVersion() const;

    // Test hook: runs on the GL thread right before a model upload, with only glMu_ held.
    void setUploadHookForTests(std::function<void()> hook);
    // Test hook: how many times the overlay model went to the GPU in this GL context.
    uint64_t overlayUploadsForTests();

private:
    void markPartsDirty() { partsDirty_ = true; ++sceneVersion_; }
    // GL thread, glMu_ held, mu_ not held. Returns what to draw besides the shown model, taken
    // together with the uploads so the two match.
    SceneExtras syncGpu();
    void dropHighlightLocked(bool main, bool overlay);
    Box3 sceneBoundsLocked(bool visibleOnly) const;
    Vec3 partOffsetLocked(int part) const;
    void buildPartGpu(std::vector<PartGpu>& out) const;
    FrameParams frameParamsLocked(const Camera& cam) const;
    void updateCameraSceneLocked();

    mutable std::mutex mu_;
    Camera camera_;

    // GL thread state, guarded by glMu_.
    std::mutex glMu_;
    Renderer renderer_;
    bool glReady_ = false;
    std::function<void()> uploadHook_;

    std::shared_ptr<const Model> model_;
    std::shared_ptr<const Topology> topo_;
    std::shared_ptr<const ModelBVH> bvh_;
    std::shared_ptr<const TriangleAdjacency> adj_;
    std::shared_ptr<const EdgeGraph> edges_;
    std::shared_ptr<const std::vector<float>> scalars_;
    // Overlay, highlight and hide-main state (see setOverlay); uploaded in syncGpu.
    struct Overlay {
        std::shared_ptr<const Model> model;
        float affine[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        uint32_t rgba = 0x80FFFFFFu;
        int style = kOverlayGhost;
        std::shared_ptr<const std::vector<float>> scalars;
    } overlay_;
    std::shared_ptr<const std::vector<uint32_t>> highlight_;
    uint32_t highlightRgba_ = 0x9933CC66u;
    // Whose triangles the highlight indexes (both when the overlay is the shown model itself).
    bool highlightOnMain_ = false, highlightOnOverlay_ = false;
    bool hideMain_ = false;
    // overlayDirty_: the overlay model changed (upload it); overlayScalarsDirty_: only its scalars.
    bool overlayDirty_ = false, overlayScalarsDirty_ = false, highlightDirty_ = false;
    std::vector<PartState> parts_;
    float explode_ = 0.f;
    RenderOptions options_;
    bool modelDirty_ = false, topoDirty_ = false, scalarsDirty_ = false, partsDirty_ = false;
    uint64_t sceneVersion_ = 1;
    std::chrono::steady_clock::time_point lastFrame_;
    bool hadFrame_ = false;
};

}  // namespace fsv
