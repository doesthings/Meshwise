// Renderer tests: the overlay model, triangle highlights, hiding the shown model and the
// Deviation colours. They render offscreen in the headless GL context that tests.cpp creates
// and read pixels back; without a context they are skipped.
#include <EGL/egl.h>

#include <chrono>
#include <cstdio>
#include <memory>
#include <vector>

#include "engine.h"
#include "test_util.h"

using namespace fsv;

namespace {

bool haveGl() {
    if (eglGetCurrentContext() != EGL_NO_CONTEXT) return true;
    static bool said = false;
    if (!said) std::printf("[skip] render tests: no headless GL context\n");
    said = true;
    return false;
}

std::shared_ptr<const Model> modelOf(const std::vector<float>& tris) {
    return std::shared_ptr<const Model>(load(binaryStl(tris), "stl").release());
}

std::shared_ptr<const Model> boxModel(Vec3 mn, Vec3 mx) { return modelOf(boxTris(mn, mx)); }

// The same box wound inside out.
std::shared_ptr<const Model> invertedBox(Vec3 mn, Vec3 mx) {
    auto t = boxTris(mn, mx);
    for (size_t i = 0; i < t.size(); i += 9)
        for (int k = 0; k < 3; ++k) std::swap(t[i + 3 + k], t[i + 6 + k]);
    return modelOf(t);
}

std::vector<uint32_t> allTriangles(const Model& m) {
    std::vector<uint32_t> t(m.triangleCount());
    for (uint32_t i = 0; i < t.size(); ++i) t[i] = i;
    return t;
}

// Triangles whose centroid satisfies `pred`.
template <typename Pred>
std::shared_ptr<std::vector<uint32_t>> trianglesWhere(const Model& m, Pred pred) {
    auto out = std::make_shared<std::vector<uint32_t>>();
    for (uint32_t t = 0; t < m.triangleCount(); ++t) {
        Vec3 c = (m.vertex(m.indices[3 * t]) + m.vertex(m.indices[3 * t + 1]) + m.vertex(m.indices[3 * t + 2])) / 3.f;
        if (pred(c)) out->push_back(t);
    }
    return out;
}

// sRGB, RGBA in [0,255] (0xAABBGGRR, as the engine stores colours).
constexpr uint32_t rgba(uint32_t r, uint32_t g, uint32_t b, uint32_t a = 255) { return r | (g << 8) | (b << 16) | (a << 24); }

struct Px {
    int r = 0, g = 0, b = 0;
    int maxDiff(const Px& o) const { return std::max({std::abs(r - o.r), std::abs(g - o.g), std::abs(b - o.b)}); }
    bool grey(int tol = 14) const { return std::abs(r - g) <= tol && std::abs(g - b) <= tol && std::abs(r - b) <= tol; }
};

// An engine looking at a model from the front (+y), on a plain white background without grid or
// shadows, rendered offscreen at `size` x `size`.
struct Scene {
    Engine engine;
    std::shared_ptr<const Model> model;
    int size;
    RenderOptions opt;
    std::vector<uint8_t> px;

    explicit Scene(std::shared_ptr<const Model> m, int size_ = 128) : model(std::move(m)), size(size_) {
        engine.onSurfaceCreated();
        engine.onSurfaceChanged(size, size);
        engine.setModel(model, true);
        opt.grid = false;
        opt.shadows = false;
        opt.background = 5;  // white
        engine.setOptions(opt);
        engine.setStandardView(0, false);  // front: x right, z up
        engine.fitView(false);
    }
    void options() { engine.setOptions(opt); }
    // Renders and keeps the pixels; false if the render failed.
    bool shot() { return engine.snapshot(size, size, false, px); }
    Px at(const Vec3& world) const {
        float o[3];
        if (!engine.project(world, o)) return {};
        int x = std::clamp((int)o[0], 0, size - 1), y = std::clamp((int)o[1], 0, size - 1);
        const uint8_t* p = &px[((size_t)y * size + x) * 4];
        return {p[0], p[1], p[2]};
    }
};

bool noGlError() {
    GLenum e = glGetError();
    if (e != GL_NO_ERROR) std::printf("  GL error 0x%x\n", e);
    return e == GL_NO_ERROR;
}

const float kIdentity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

}  // namespace

FSV_TEST("render: a solid overlay stands in for the hidden model") {
    if (!haveGl()) return;
    Scene s(boxModel({-10, -5, 0}, {10, 5, 10}));
    // A smaller box sticking out in front of the left half.
    auto ov = boxModel({-3, -8, 0}, {3, 3, 6});
    const float left[12] = {1, 0, 0, -5, 0, 1, 0, 0, 0, 0, 1, 0};
    const Vec3 onOverlay(-5, -8, 3), onModelOnly(5, -5, 3);
    CHECK(s.shot());
    const Px model = s.at(onModelOnly);
    CHECK(model.grey() && model.r < 250);

    s.engine.setOverlay(ov, left, rgba(0, 200, 0), Engine::kOverlaySolid);
    CHECK(s.engine.hasOverlay());
    CHECK(s.shot());
    Px green = s.at(onOverlay);
    CHECK(green.g > green.r + 40 && green.g > green.b + 40);
    CHECK(s.at(onModelOnly).maxDiff(model) <= 2);  // the model is still there

    s.engine.setHideMain(true);
    CHECK(s.engine.hideMain());
    CHECK(s.shot());
    green = s.at(onOverlay);
    CHECK(green.g > green.r + 40 && green.g > green.b + 40);
    Px bg = s.at(onModelOnly);
    CHECK(bg.r > 245 && bg.g > 245 && bg.b > 245);  // background where only the model was

    // Its edges and problem lines go with it.
    s.opt.edges = true;
    s.opt.openEdges = true;
    s.options();
    CHECK(s.shot());
    bg = s.at(onModelOnly);
    CHECK(bg.r > 245 && bg.g > 245 && bg.b > 245);

    s.engine.clearOverlay();
    CHECK(!s.engine.hasOverlay());
    CHECK(s.shot());
    bg = s.at(onOverlay);
    CHECK(bg.r > 245 && bg.g > 245 && bg.b > 245);  // hidden model, no overlay: nothing
    CHECK(noGlError());
}

FSV_TEST("render: a ghost overlay blends between what is behind it and its colour") {
    if (!haveGl()) return;
    Scene s(boxModel({-10, -5, 0}, {10, 5, 10}));
    auto ov = boxModel({-3, -8, 0}, {3, 3, 6});
    const float left[12] = {1, 0, 0, -5, 0, 1, 0, 0, 0, 0, 1, 0};
    const Vec3 onOverlay(-5, -8, 3), onModelOnly(5, -5, 3);
    CHECK(s.shot());
    const Px under = s.at(onOverlay), model = s.at(onModelOnly);

    s.engine.setOverlay(ov, left, rgba(230, 0, 0, 0x80), Engine::kOverlayGhost);
    CHECK(s.shot());
    Px over = s.at(onOverlay);
    CHECK(over.r > over.g + 15);                         // tinted red...
    CHECK(over.g < under.g - 15 && over.g > 20);         // ...but the model shows through
    CHECK(s.at(onModelOnly).maxDiff(model) <= 2);        // and nothing changes elsewhere

    // Over the background (model hidden): between white and red.
    s.engine.setHideMain(true);
    CHECK(s.shot());
    over = s.at(onOverlay);
    CHECK(over.r > 150 && over.g > 30 && over.g < 230 && over.r > over.g + 15);

    // A more opaque ghost is redder; the alpha is clamped so it never turns solid.
    s.engine.setOverlay(ov, left, rgba(230, 0, 0, 0xFF), Engine::kOverlayGhost);
    CHECK(s.shot());
    Px opaque = s.at(onOverlay);
    CHECK(opaque.g < over.g && opaque.g > 10);
    CHECK(noGlError());
}

FSV_TEST("render: a ghost identical to the model leaves the view unchanged") {
    if (!haveGl()) return;
    std::vector<float> tris = washerTris(10, 4, 6, 48);
    auto m = modelOf(tris);
    Scene s(m);
    s.engine.setStandardView(6, false);  // iso: curved, sloped and coincident surfaces everywhere
    s.engine.fitView(false);
    CHECK(s.shot());
    const std::vector<uint8_t> plain = s.px;
    // A separate copy of the same geometry (different buffers, same surfaces): no z-fighting.
    s.engine.setOverlay(modelOf(tris), kIdentity, rgba(230, 0, 0, 0xC0), Engine::kOverlayGhost);
    CHECK(s.shot());
    int changed = 0;
    for (size_t i = 0; i < plain.size(); i += 4)
        if (std::max({std::abs(plain[i] - s.px[i]), std::abs(plain[i + 1] - s.px[i + 1]), std::abs(plain[i + 2] - s.px[i + 2])}) > 8)
            ++changed;
    CHECK(changed == 0);
    CHECK(noGlError());
}

FSV_TEST("render: a highlight tints the chosen triangles only") {
    if (!haveGl()) return;
    Scene s(boxModel({-10, -5, 0}, {10, 5, 10}));
    // The front face is two triangles split along its diagonal: take the lower right one.
    auto tris = trianglesWhere(*s.model, [](Vec3 c) { return c.y < -4.9f && c.x > 0; });
    CHECK(tris->size() == 1);
    const Vec3 inside(6, -5, 2), otherHalf(-6, -5, 8);
    CHECK(s.shot());
    const Px a0 = s.at(inside), b0 = s.at(otherHalf);

    CHECK(s.engine.setHighlight(tris, rgba(0, 0, 255, 0xCC), s.model.get()));
    CHECK(s.engine.hasHighlight());
    CHECK(s.shot());
    Px a = s.at(inside);
    CHECK(a.b > a.r + 40 && a.b > a.g + 40);
    CHECK(s.at(otherHalf).maxDiff(b0) <= 2);

    // Out-of-range and repeated indices are ignored.
    auto messy = std::make_shared<std::vector<uint32_t>>(*tris);
    messy->insert(messy->end(), {(*tris)[0], 999999u, (uint32_t)s.model->triangleCount()});
    CHECK(s.engine.setHighlight(messy, rgba(0, 0, 255, 0xCC), s.model.get()));
    CHECK(s.shot());
    CHECK(s.at(inside).maxDiff(a) <= 2);  // not darker for being listed twice
    CHECK(s.at(otherHalf).maxDiff(b0) <= 2);

    s.engine.clearHighlight();
    CHECK(!s.engine.hasHighlight());
    CHECK(s.shot());
    CHECK(s.at(inside).maxDiff(a0) <= 2);
    CHECK(noGlError());
}

FSV_TEST("render: a highlight follows exploded parts and the section cut") {
    if (!haveGl()) return;
    auto m = std::shared_ptr<const Model>(
        load(bytesOf(asciiStl({boxTris({-10, -5, 0}, {-1, 5, 10}), boxTris({1, -5, 0}, {10, 5, 10})})), "stl").release());
    CHECK(m->parts.size() == 2);
    Scene s(m);
    s.engine.setExplode(1.f);
    s.engine.fitView(false);
    const Vec3 off = s.engine.partOffset(1);
    CHECK(off.x > 4.f);
    // Every triangle of part 1.
    auto tris = std::make_shared<std::vector<uint32_t>>();
    for (uint32_t t = m->parts[1].firstIndex / 3; t < (m->parts[1].firstIndex + m->parts[1].indexCount) / 3; ++t) tris->push_back(t);
    CHECK(s.engine.setHighlight(tris, rgba(0, 0, 255, 0xCC), m.get()));
    const Vec3 moved = Vec3(5.5f, -5, 5) + off;
    CHECK(s.shot());
    Px p = s.at(moved);
    CHECK(p.b > p.r + 40);                       // drawn where the part is now
    Px left = s.at(Vec3(-5.5f, -5, 5) + s.engine.partOffset(0));
    CHECK(left.grey());                          // part 0 is not highlighted

    // Section through part 1: the cut-away side shows no highlight.
    s.opt.section = true;
    s.opt.sectionAxis = 0;
    s.opt.sectionValue = moved.x;
    s.opt.sectionPlane = false;
    s.options();
    CHECK(s.shot());
    Px kept = s.at(moved - Vec3(2.5f, 0, 0)), cut = s.at(moved + Vec3(2.5f, 0, 0));
    CHECK(kept.b > kept.r + 40);
    CHECK(!(cut.b > cut.r + 40));
    CHECK(cut.r > 245 && cut.g > 245 && cut.b > 245);
    CHECK(noGlError());
}

FSV_TEST("render: Deviation colours added red, neutral grey and missing blue") {
    if (!haveGl()) return;
    // Three boxes in one part: left gets -s, middle 0, right +s.
    std::vector<float> tris = boxTris({-16, -5, 0}, {-6, 5, 10});
    for (auto& b : {boxTris({-5, -5, 0}, {5, 5, 10}), boxTris({6, -5, 0}, {16, 5, 10})}) tris.insert(tris.end(), b.begin(), b.end());
    auto m = modelOf(tris);
    Scene s(m);
    auto scalarsFor = [&](float v) {
        auto sc = std::make_shared<std::vector<float>>(m->vertexCount());
        for (size_t i = 0; i < sc->size(); ++i) {
            float x = m->vertex((uint32_t)i).x;
            (*sc)[i] = x < -5.5f ? -v : x > 5.5f ? v : 0.f;
        }
        return sc;
    };
    const Vec3 L(-11, -5, 5), M(0, -5, 5), R(11, -5, 5);
    CHECK(s.engine.setScalars(scalarsFor(0.6f), m.get()));
    s.opt.mode = ShadingMode::Deviation;
    s.opt.threshold = 0.1f;
    s.opt.scalarMin = -1.f;
    s.opt.scalarMax = 1.f;
    s.options();
    CHECK(s.shot());
    Px l = s.at(L), mid = s.at(M), r = s.at(R);
    CHECK(l.b > l.r + 40);
    CHECK(r.r > r.b + 40);
    CHECK(mid.grey(10));
    // Beyond the range: the darker end colours, same sides.
    CHECK(s.engine.setScalars(scalarsFor(5.f), m.get()));
    CHECK(s.shot());
    Px l2 = s.at(L), r2 = s.at(R);
    CHECK(l2.b > l2.r + 30 && l2.b < l.b);
    CHECK(r2.r > r2.b + 30 && r2.r < r.r);
    CHECK(s.at(M).maxDiff(mid) <= 2);
    // Within the tolerance: neutral.
    s.opt.threshold = 6.f;
    s.options();
    CHECK(s.shot());
    CHECK(s.at(L).grey(10) && s.at(R).grey(10));
    // No values for this model: plain shading.
    s.opt.threshold = 0.1f;
    s.options();
    CHECK(s.engine.setScalars(nullptr));
    CHECK(s.shot());
    Px plainL = s.at(L), plainR = s.at(R);
    CHECK(plainL.grey() && plainR.grey());
    // Values of the wrong length are not drawn either.
    CHECK(s.engine.setScalars(std::make_shared<std::vector<float>>(3, 5.f), m.get()));
    CHECK(s.shot());
    CHECK(s.at(R).maxDiff(plainR) <= 2);
    CHECK(noGlError());
}

FSV_TEST("render: overlay values use the Deviation map, back faces are tinted, mirroring is handled") {
    if (!haveGl()) return;
    Scene s(boxModel({-10, -5, 0}, {10, 5, 10}));
    s.engine.setHideMain(true);
    auto ov = boxModel({-10, -5, 0}, {10, 5, 10});
    const Vec3 front(0, -5, 5);
    // White solid overlay: plain grey shading.
    s.engine.setOverlay(ov, kIdentity, rgba(255, 255, 255), Engine::kOverlaySolid);
    CHECK(s.shot());
    const Px plain = s.at(front);
    CHECK(plain.grey(8));
    // Wound inside out: the faces we see are back faces, tinted.
    s.engine.setOverlay(invertedBox({-10, -5, 0}, {10, 5, 10}), kIdentity, rgba(255, 255, 255), Engine::kOverlaySolid);
    CHECK(s.shot());
    Px flipped = s.at(front);
    CHECK(flipped.r > flipped.g + 30 && flipped.r > flipped.b + 30);
    // Mirrored (x -> -x) is still right side out: no tint.
    const float mirror[12] = {-1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    s.engine.setOverlay(ov, mirror, rgba(255, 255, 255), Engine::kOverlaySolid);
    CHECK(s.shot());
    CHECK(s.at(front).maxDiff(plain) <= 12);
    // Its own values, coloured while the Deviation mode is on.
    auto plus = std::make_shared<std::vector<float>>(ov->vertexCount(), 0.6f);
    s.engine.setOverlay(ov, kIdentity, rgba(255, 255, 255), Engine::kOverlaySolid, plus);
    CHECK(s.shot());
    CHECK(s.at(front).maxDiff(plain) <= 2);  // shaded mode: values unused
    s.opt.mode = ShadingMode::Deviation;
    s.opt.threshold = 0.1f;
    s.opt.scalarMax = 1.f;
    s.options();
    CHECK(s.shot());
    Px red = s.at(front);
    CHECK(red.r > red.b + 40);
    // ...also as a ghost, and a wrong-length array is ignored.
    s.engine.setOverlay(ov, kIdentity, rgba(255, 255, 255, 0xC0), Engine::kOverlayGhost, plus);
    CHECK(s.shot());
    Px ghost = s.at(front);
    CHECK(ghost.r > ghost.b + 20);
    s.engine.setOverlay(ov, kIdentity, rgba(255, 255, 255), Engine::kOverlaySolid, std::make_shared<std::vector<float>>(5, 0.6f));
    CHECK(s.shot());
    CHECK(s.at(front).grey(8));
    // A placement with NaN falls back to identity instead of vanishing.
    float bad[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    bad[3] = std::nanf("");
    s.engine.setOverlay(ov, bad, rgba(0, 200, 0), Engine::kOverlaySolid);
    CHECK(s.shot());
    Px g = s.at(front);
    CHECK(g.g > g.r + 40);
    CHECK(noGlError());
}

FSV_TEST("render: a highlight on the overlay model (the before view)") {
    if (!haveGl()) return;
    Scene s(boxModel({-10, -5, 0}, {10, 5, 10}));
    auto before = boxModel({-10, -5, 0}, {10, 5, 10});
    auto tris = trianglesWhere(*before, [](Vec3 c) { return c.y < -4.9f && c.x > 0; });
    const Vec3 inside(6, -5, 2), otherHalf(-6, -5, 8);
    s.engine.setOverlay(before, kIdentity, rgba(200, 200, 200), Engine::kOverlaySolid);
    s.engine.setHideMain(true);
    CHECK(s.shot());
    const Px b0 = s.at(otherHalf);
    CHECK(s.engine.setHighlight(tris, rgba(245, 165, 36, 0xCC), before.get()));
    CHECK(s.shot());
    Px a = s.at(inside);
    CHECK(a.r > a.b + 60);  // warning orange
    CHECK(s.at(otherHalf).maxDiff(b0) <= 2);
    // Replacing the shown model keeps it (it belongs to the overlay).
    s.engine.setModel(boxModel({-10, -5, 0}, {10, 5, 10}), false);
    CHECK(s.engine.hasHighlight());
    CHECK(s.shot());
    CHECK(s.at(inside).maxDiff(a) <= 2);
    // Showing the model again: the overlay is solid and coincides with it; the model wins there,
    // so the overlay's highlight is not drawn over the model.
    s.engine.setHideMain(false);
    CHECK(s.shot());
    CHECK(s.at(inside).grey());
    CHECK(noGlError());
}

FSV_TEST("render: thumbnails leave out the overlay, the highlight, hiding and analysis colours") {
    if (!haveGl()) return;
    Scene s(boxModel({-10, -5, 0}, {10, 5, 10}));
    std::vector<uint8_t> t0, t1, s0;
    CHECK(s.engine.thumbnail(64, t0));
    CHECK(s.engine.snapshot(64, 64, false, s0));
    auto ov = boxModel({-3, -8, 0}, {3, 3, 6});
    s.engine.setOverlay(ov, kIdentity, rgba(0, 200, 0), Engine::kOverlaySolid);
    s.engine.setHideMain(true);
    auto all = std::make_shared<std::vector<uint32_t>>(allTriangles(*s.model));
    CHECK(s.engine.setHighlight(all, rgba(0, 0, 255, 0xCC), s.model.get()));
    CHECK(s.engine.setScalars(std::make_shared<std::vector<float>>(s.model->vertexCount(), 5.f), s.model.get()));
    s.opt.mode = ShadingMode::Deviation;
    s.options();
    CHECK(s.engine.thumbnail(64, t1));
    CHECK(t0 == t1);
    // Snapshots show what is on screen.
    std::vector<uint8_t> s1;
    CHECK(s.engine.snapshot(64, 64, false, s1));
    CHECK(s1 != s0);
    CHECK(noGlError());
}

FSV_TEST("render: highlight owners, stale sources and clearing") {
    // Engine state only; needs no GL.
    Engine e;
    auto a = boxModel({0, 0, 0}, {1, 1, 1}), b = boxModel({0, 0, 0}, {2, 2, 2});
    auto o = boxModel({0, 0, 0}, {3, 3, 3}), o2 = boxModel({0, 0, 0}, {4, 4, 4});
    auto t = std::make_shared<std::vector<uint32_t>>(std::vector<uint32_t>{0, 1, 2});
    e.setModel(a, true);
    CHECK(!e.hasOverlay() && !e.hasHighlight() && !e.hideMain());
    CHECK(e.setHighlight(t, 0xFF0000FFu, a.get()));
    CHECK(e.hasHighlight());
    CHECK(!e.setHighlight(t, 0xFF0000FFu, b.get()));  // neither the model nor the overlay
    CHECK(e.hasHighlight());                           // the refused call changed nothing
    e.setOverlay(o, nullptr, 0x80FFFFFFu, Engine::kOverlayGhost);
    CHECK(e.hasOverlay());
    CHECK(e.setHighlight(t, 0xFF0000FFu, o.get()));    // the overlay's triangles
    e.setModel(b, false);
    CHECK(e.hasOverlay());                             // the overlay stays across setModel...
    CHECK(e.hasHighlight());                           // ...and so does its highlight
    CHECK(!e.setHighlight(t, 0xFF0000FFu, a.get()));   // stale: a was replaced
    e.setOverlay(o, kIdentity, 0xFF00FF00u, Engine::kOverlaySolid);  // same model, new style
    CHECK(e.hasHighlight());
    e.setOverlay(o2, kIdentity, 0xFF00FF00u, Engine::kOverlaySolid);  // another model
    CHECK(!e.hasHighlight());
    CHECK(e.setHighlight(t, 0xFF0000FFu, o2.get()));
    e.clearOverlay();
    CHECK(!e.hasOverlay() && !e.hasHighlight());
    CHECK(!e.setHighlight(t, 0xFF0000FFu, o2.get()));
    // Null source means the shown model; a new model drops it.
    CHECK(e.setHighlight(t, 0xFF0000FFu, nullptr));
    e.setModel(a, false);
    CHECK(!e.hasHighlight());
    // The overlay can be the shown model itself: the highlight belongs to both.
    e.setOverlay(a, nullptr, 0xFFFFFFFFu, Engine::kOverlaySolid);
    CHECK(e.setHighlight(t, 0xFF0000FFu, a.get()));
    e.setModel(b, false);
    CHECK(e.hasHighlight());  // still on the overlay
    e.setOverlay(nullptr, nullptr, 0, Engine::kOverlayGhost);  // a null model clears
    CHECK(!e.hasOverlay() && !e.hasHighlight());
    // Empty triangles clear.
    CHECK(e.setHighlight(t, 0xFF0000FFu, b.get()));
    CHECK(e.setHighlight(std::make_shared<std::vector<uint32_t>>(), 0xFF0000FFu, b.get()));
    CHECK(!e.hasHighlight());
    e.setHideMain(true);
    CHECK(e.hideMain());
    // The overlay is not part of the scene's bounds.
    Box3 before = e.sceneBounds();
    e.setOverlay(o2, nullptr, 0x80FFFFFFu, Engine::kOverlayGhost);
    Box3 after = e.sceneBounds();
    CHECK_NEAR(after.max.x, before.max.x, 1e-6);
    CHECK_NEAR(after.max.x, 2.0, 1e-6);
}

FSV_TEST("render: clearing restores the plain view; a lost GL context re-uploads everything") {
    if (!haveGl()) return;
    Scene s(boxModel({-10, -5, 0}, {10, 5, 10}));
    s.opt.edges = true;
    s.options();
    CHECK(s.shot());
    const std::vector<uint8_t> plain = s.px;
    auto ov = boxModel({-3, -8, 0}, {3, 3, 6});
    const float left[12] = {1, 0, 0, -5, 0, 1, 0, 0, 0, 0, 1, 0};
    auto tris = trianglesWhere(*s.model, [](Vec3 c) { return c.y < -4.9f && c.x > 0; });
    const Vec3 onOverlay(-5, -8, 3), inside(6, -5, 2);
    s.engine.setOverlay(ov, left, rgba(0, 200, 0), Engine::kOverlaySolid);
    CHECK(s.engine.setHighlight(tris, rgba(0, 0, 255, 0xCC), s.model.get()));
    CHECK(s.shot());
    const Px g = s.at(onOverlay), hl = s.at(inside);
    CHECK(g.g > g.r + 40 && hl.b > hl.r + 40);
    // The GL context is recreated (the app was in the background): names are gone, all uploads
    // happen again on the next frame.
    s.engine.onSurfaceCreated();
    CHECK(s.shot());
    CHECK(s.at(onOverlay).maxDiff(g) <= 2);
    CHECK(s.at(inside).maxDiff(hl) <= 2);
    s.engine.setHideMain(true);
    CHECK(s.shot());
    s.engine.clearOverlay();
    s.engine.clearHighlight();
    s.engine.setHideMain(false);
    CHECK(s.shot());
    CHECK(s.px == plain);
    // Picking ignores the overlay.
    s.engine.setOverlay(ov, left, rgba(0, 200, 0), Engine::kOverlaySolid);
    float o[3];
    CHECK(s.engine.project(Vec3(0, -5, 5), o));
    auto bvh = std::make_shared<ModelBVH>();
    bvh->build(*s.model, Progress());
    CHECK(s.engine.setBVH(bvh, s.model.get()));
    PickResult r = s.engine.pick(o[0], o[1]);
    CHECK(r.hit && std::fabs(r.point.y + 5.f) < 1e-3f);
    CHECK(noGlError());
}

FSV_TEST("render: a solid overlay casts the shadow while the model is hidden") {
    if (!haveGl()) return;
    auto box = boxModel({0, 0, 0}, {10, 10, 10});
    Scene s(box, 160);
    s.opt.shadows = true;
    s.opt.grid = true;
    s.options();
    s.engine.setStandardView(4, false);  // straight down, orthographic: the walls do not hide the floor
    s.engine.setOrtho(true);
    s.engine.fitView(false);
    // The light comes from +x+y above: the shadow falls on the floor at -x (off the grid lines).
    const Vec3 floor(-1.5f, 3.5f, 0.f);
    CHECK(s.shot());
    const Px lit = s.at(floor);
    CHECK(s.at(Vec3(11.5f, 3.5f, 0.f)).r > lit.r + 20);  // the floor on the lit side is brighter
    s.engine.setHideMain(true);
    CHECK(s.shot());
    const Px empty = s.at(floor);
    CHECK(empty.r > lit.r + 20);  // no caster, no shadow
    s.engine.setOverlay(boxModel({0, 0, 0}, {10, 10, 10}), kIdentity, rgba(204, 204, 204), Engine::kOverlaySolid);
    CHECK(s.shot());
    const Px stand = s.at(floor);
    CHECK(stand.maxDiff(lit) <= 8);  // the overlay's shadow, like the model's
    // A ghost casts none.
    s.engine.setOverlay(boxModel({0, 0, 0}, {10, 10, 10}), kIdentity, rgba(204, 204, 204, 0x80), Engine::kOverlayGhost);
    CHECK(s.shot());
    CHECK(s.at(floor).r > lit.r + 20);
    // Shown again: the model's own shadow.
    s.engine.setHideMain(false);
    CHECK(s.shot());
    CHECK(s.at(floor).maxDiff(lit) <= 8);
    CHECK(noGlError());
}

FSV_TEST("render: frames with everything on leave no GL error") {
    if (!haveGl()) return;
    auto m = std::shared_ptr<const Model>(
        load(bytesOf(asciiStl({boxTris({-10, -5, 0}, {-1, 5, 10}), boxTris({1, -5, 0}, {10, 5, 10})})), "stl").release());
    Engine e;
    e.onSurfaceCreated();
    e.onSurfaceChanged(64, 64);
    e.setModel(m, true);
    auto topo = computeTopology(*m, 30.f, Progress());
    e.setTopology(std::shared_ptr<const Topology>(topo.release()), m.get());
    e.setScalars(std::make_shared<std::vector<float>>(m->vertexCount(), 0.4f), m.get());
    e.setPartGhost(1, true);
    e.setPartSelected(0, true);
    auto ov = boxModel({-3, -8, 0}, {3, 3, 6});
    const float mirror[12] = {-1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    RenderOptions o;
    o.edges = o.wireframe = o.openEdges = true;
    o.mode = ShadingMode::Deviation;
    o.threshold = 0.1f;
    for (int style = 0; style < 2; ++style)
        for (int section = 0; section < 2; ++section)
            for (int hide = 0; hide < 2; ++hide)
                for (int onOverlay = 0; onOverlay < 2; ++onOverlay) {
                    o.section = section != 0;
                    o.sectionAxis = 0;
                    o.sectionValue = 2.f;
                    e.setOptions(o);
                    e.setOverlay(ov, style ? mirror : kIdentity, 0x80FFFFFFu, style, std::make_shared<std::vector<float>>(ov->vertexCount(), -0.5f));
                    e.setHideMain(hide != 0);
                    auto t = std::make_shared<std::vector<uint32_t>>(allTriangles(onOverlay ? *ov : *m));
                    CHECK(e.setHighlight(t, 0xCCFF0000u, onOverlay ? ov.get() : m.get()));
                    e.drawFrame();
                    e.drawFrame();
                    CHECK(noGlError());
                }
    std::vector<uint8_t> px;
    CHECK(e.thumbnail(32, px));
    CHECK(noGlError());
}

FSV_TEST("render: overlay and highlight uploads of a large model (timing)") {
    if (!haveGl()) return;
    auto big = modelOf(washerTris(40, 20, 10, 125000));  // 1 M triangles
    Engine e;
    e.onSurfaceCreated();
    e.onSurfaceChanged(64, 64);
    e.setModel(boxModel({-40, -40, 0}, {40, 40, 10}), true);
    std::vector<uint8_t> px;
    CHECK(e.snapshot(64, 64, false, px));
    const uint64_t uploads = e.overlayUploadsForTests();
    auto t0 = std::chrono::steady_clock::now();
    e.setOverlay(big, kIdentity, 0x80FFFFFFu, Engine::kOverlayGhost);
    CHECK(e.snapshot(64, 64, false, px));
    auto t1 = std::chrono::steady_clock::now();
    CHECK(e.overlayUploadsForTests() == uploads + 1);
    auto all = std::make_shared<std::vector<uint32_t>>(allTriangles(*big));
    CHECK(e.setHighlight(all, 0xCCFF0000u, big.get()));
    CHECK(e.snapshot(64, 64, false, px));
    auto t2 = std::chrono::steady_clock::now();
    // Same model, other style, placement and values: no new upload of the model.
    const float moved[12] = {1, 0, 0, 5, 0, 1, 0, 0, 0, 0, 1, 0};
    e.setOverlay(big, moved, 0xFFFFFFFFu, Engine::kOverlaySolid,
                 std::make_shared<std::vector<float>>(big->vertexCount(), 0.2f));
    CHECK(e.snapshot(64, 64, false, px));
    auto t3 = std::chrono::steady_clock::now();
    CHECK(e.overlayUploadsForTests() == uploads + 1);
    CHECK(e.hasHighlight());
    // Nothing changed: a frame uploads nothing.
    CHECK(e.snapshot(64, 64, false, px));
    auto t4 = std::chrono::steady_clock::now();
    auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    std::printf("  1M-triangle overlay (64x64 frames): upload + frame %.0f ms, highlight of every triangle + frame %.0f ms, "
                "restyle + values + frame %.0f ms, plain frame %.0f ms\n",
                ms(t0, t1), ms(t1, t2), ms(t2, t3), ms(t3, t4));
    // A phone-sized frame: the 1M-triangle ghost (two passes) plus its highlight, against none.
    e.onSurfaceChanged(1080, 1920);
    e.setOverlay(big, kIdentity, 0x80FFFFFFu, Engine::kOverlayGhost);
    CHECK(e.snapshot(1080, 1920, false, px));  // warm up
    auto t5 = std::chrono::steady_clock::now();
    CHECK(e.snapshot(1080, 1920, false, px));
    auto t6 = std::chrono::steady_clock::now();
    e.clearOverlay();
    CHECK(e.snapshot(1080, 1920, false, px));
    auto t7 = std::chrono::steady_clock::now();
    CHECK(e.snapshot(1080, 1920, false, px));
    auto t8 = std::chrono::steady_clock::now();
    std::printf("  1080x1920 offscreen frame with readback: %.0f ms with the ghost and highlight, %.0f ms without\n",
                ms(t5, t6), ms(t7, t8));
    CHECK(noGlError());
}
