// Tests for the printability check (native/core/print_check.h).
#include <chrono>
#include <optional>

#include "print_check.h"
#include "print_estimate.h"
#include "test_util.h"

using namespace fsv;

namespace {

// Boxes in one part (they may touch).
std::unique_ptr<Model> boxes(const std::vector<std::pair<Vec3, Vec3>>& list) {
    std::vector<float> tris;
    for (auto& b : list) {
        auto t = boxTris(b.first, b.second);
        tris.insert(tris.end(), t.begin(), t.end());
    }
    return load(binaryStl(tris), "stl");
}

// Generic printer settings with line widths for the nozzle (like Printers.estimateSettings).
CheckOptions options(float nozzle = 0.4f, float layer = 0.2f, float bed = 256) {
    CheckOptions o;
    const float k = nozzle / 0.4f;
    o.print.layerHeight = layer;
    o.print.outerWidth = 0.42f * k;
    o.print.innerWidth = o.print.infillWidth = 0.45f * k;
    o.print.solidWidth = o.print.topWidth = o.print.supportWidth = 0.42f * k;
    o.print.firstLayerWidth = 0.5f * k;
    o.nozzle = nozzle;
    o.bedX = o.bedY = o.bedZ = bed;
    o.openEdges = o.nonManifoldEdges = 0;
    return o;
}

int count(const CheckReport& r, CheckKind k, Severity s) {
    int n = 0;
    for (const CheckIssue& is : r.issues) n += is.kind == k && is.severity == s;
    return n;
}

int countAtLeast(const CheckReport& r, Severity s) {
    int n = 0;
    for (const CheckIssue& is : r.issues) n += is.severity <= s;
    return n;
}

// The first issue of a kind (a copy, so it outlives the report).
std::optional<CheckIssue> first(const CheckReport& r, CheckKind k) {
    for (const CheckIssue& is : r.issues)
        if (is.kind == k) return is;
    return std::nullopt;
}

// A box with every face split into n × n squares (12 n² triangles).
std::vector<float> gridBox(Vec3 mn, Vec3 mx, int n) {
    std::vector<float> out;
    auto quad = [&](Vec3 o, Vec3 u, Vec3 v) {  // o + [0,1]u + [0,1]v, facing u × v
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j) {
                const Vec3 a = o + u * ((float)i / n) + v * ((float)j / n), b = o + u * ((float)(i + 1) / n) + v * ((float)j / n);
                const Vec3 c = o + u * ((float)(i + 1) / n) + v * ((float)(j + 1) / n), d = o + u * ((float)i / n) + v * ((float)(j + 1) / n);
                out.insert(out.end(), {a.x, a.y, a.z, b.x, b.y, b.z, c.x, c.y, c.z, a.x, a.y, a.z, c.x, c.y, c.z, d.x, d.y, d.z});
            }
    };
    const Vec3 s = mx - mn, X(s.x, 0, 0), Y(0, s.y, 0), Z(0, 0, s.z);
    quad(mn, Y, X);           // bottom, facing down
    quad(mn + Z, X, Y);       // top
    quad(mn, X, Z);           // front (-y)
    quad(mn + Y, Z, X);       // back (+y)
    quad(mn, Z, Y);           // left (-x)
    quad(mn + X, Y, Z);       // right (+x)
    return out;
}

bool inside(const Box3& b, const Vec3& p, float tol) {
    return p.x >= b.min.x - tol && p.x <= b.max.x + tol && p.y >= b.min.y - tol && p.y <= b.max.y + tol && p.z >= b.min.z - tol &&
           p.z <= b.max.z + tol;
}

}  // namespace

FSV_TEST("printability: a clean cube that fits has no problems") {
    auto cube = boxes({{{0, 0, 0}, {20, 20, 20}}});
    CheckReport r = checkPrintability(*cube, options(), Progress());
    CHECK(countAtLeast(r, Severity::Warning) == 0);
    CHECK(r.layers == 100);
    CHECK_NEAR(r.height, 20, 1e-3);
    CHECK_NEAR(r.contactArea, 400, 1);
    CHECK_NEAR(r.footprintWidth, 20, 0.01);
    CHECK_NEAR(r.footprintSize, 20 * std::sqrt(2.0), 0.01);
    CHECK(r.checked & (1u << (int)CheckKind::BuildVolume));
    CHECK(r.checked & (1u << (int)CheckKind::ThinWall));
    CHECK(r.dropped == 0);
    // Without a printer: a tip to choose one, and no build volume check.
    CheckOptions none = options();
    none.bedX = none.bedY = none.bedZ = 0;
    CheckReport n = checkPrintability(*cube, none, Progress());
    CHECK(count(n, CheckKind::NoPrinter, Severity::Tip) == 1);
    CHECK(!(n.checked & (1u << (int)CheckKind::BuildVolume)));
}

FSV_TEST("printability: build volume, turned and tight") {
    auto big = boxes({{{0, 0, 0}, {300, 20, 20}}});
    CheckReport r = checkPrintability(*big, options(), Progress());
    auto bv = first(r, CheckKind::BuildVolume);
    CHECK(bv && bv->severity == Severity::Critical && bv->variant == 0);
    if (bv) {
        CHECK_NEAR(bv->value, 256.f / 300.f, 1e-3);  // the scale that fits
        CHECK(bv->located && bv->normal.x > 0.9f);   // the long side
        CHECK(!bv->triangles->empty());              // what sticks out
    }
    // Only fits turned 90°: a warning, not critical.
    CheckOptions narrow = options();
    narrow.bedX = 200;
    narrow.bedY = 100;
    narrow.bedZ = 100;
    auto turned = boxes({{{0, 0, 0}, {90, 150, 20}}});
    CheckReport t = checkPrintability(*turned, narrow, Progress());
    auto tv = first(t, CheckKind::BuildVolume);
    CHECK(tv && tv->severity == Severity::Warning && tv->variant == 1);
    // Fits with 2 mm to spare: no room for a brim.
    auto tight = boxes({{{0, 0, 0}, {252, 100, 10}}});
    CheckReport g = checkPrintability(*tight, options(), Progress());
    auto gv = first(g, CheckKind::BuildVolume);
    CHECK(gv && gv->severity == Severity::Warning && gv->variant == 2);
    if (gv) CHECK_NEAR(gv->value, 2, 1e-3);
    // Too tall is critical however it is turned.
    auto tall = boxes({{{0, 0, 0}, {10, 10, 300}}});
    CHECK(count(checkPrintability(*tall, options(), Progress()), CheckKind::BuildVolume, Severity::Critical) == 1);
}

FSV_TEST("printability: thin walls by nozzle, located in the wall") {
    // A 10 mm long fin standing on a base plate.
    auto fin = [](float t) { return boxes({{{0, 0, 0}, {20, 20, 2}}, {{5, 10 - t / 2, 2}, {15, 10 + t / 2, 12}}}); };
    CheckReport r2 = checkPrintability(*fin(0.2f), options(0.4f), Progress());
    auto w2 = first(r2, CheckKind::ThinWall);
    CHECK(w2 && w2->severity == Severity::Critical);
    if (w2) {
        CHECK_NEAR(w2->value, 0.2, 0.02);
        CHECK(w2->located);
        CHECK(w2->position.x > 4.5f && w2->position.x < 15.5f && std::fabs(w2->position.y - 10) < 0.3f);
        CHECK(w2->position.z > 2 && w2->position.z < 12);
        CHECK(w2->triangles->size() >= 2);  // both faces of the fin
    }
    CheckReport r3 = checkPrintability(*fin(0.3f), options(0.4f), Progress());
    auto w3 = first(r3, CheckKind::ThinWall);
    CHECK(w3 && w3->severity == Severity::Warning);
    if (w3) {
        CHECK_NEAR(w3->value, 0.3, 0.02);
        CHECK_NEAR(w3->limit, 0.42, 1e-3);
    }
    // A 0.6 mm wall is fine for a 0.4 mm nozzle (one wide or two thin lines) but not for 0.8 mm.
    CHECK(first(checkPrintability(*fin(0.6f), options(0.4f), Progress()), CheckKind::ThinWall) == std::nullopt);
    auto w6 = first(checkPrintability(*fin(0.6f), options(0.8f, 0.4f), Progress()), CheckKind::ThinWall);
    CHECK(w6 && w6->severity == Severity::Warning);
    // A 1 mm wall is fine everywhere.
    CHECK(first(checkPrintability(*fin(1.0f), options(0.8f, 0.4f), Progress()), CheckKind::ThinWall) == std::nullopt);
    // Sharp corners are not thin walls: a 20° wedge.
    std::vector<float> wedge;
    const Vec3 a(0, 0, 0), b(20, -3.5f, 0), c(20, 3.5f, 0);
    const float H = 10;
    auto tri = [&](Vec3 p, Vec3 q, Vec3 r) { wedge.insert(wedge.end(), {p.x, p.y, p.z, q.x, q.y, q.z, r.x, r.y, r.z}); };
    const Vec3 up(0, 0, H);
    tri(a, c, b);
    tri(a + up, b + up, c + up);
    tri(a, b, b + up);
    tri(a, b + up, a + up);
    tri(b, c, c + up);
    tri(b, c + up, b + up);
    tri(c, a, a + up);
    tri(c, a + up, c + up);
    CHECK(first(checkPrintability(*load(binaryStl(wedge), "stl"), options(), Progress()), CheckKind::ThinWall) == std::nullopt);
}

FSV_TEST("printability: overlapping shells of one mesh are not thin walls") {
    // An assembly saved as one mesh: the second block reaches 0.05 mm into the first. The slicer
    // prints their union, so the overlap is no wall.
    auto pair = boxes({{{0, 0, 0}, {10, 10, 10}}, {{9.95f, 0, 0}, {20, 10, 10}}});
    CHECK(first(checkPrintability(*pair, options(), Progress()), CheckKind::ThinWall) == std::nullopt);
    // A real 0.2 mm fin next to it still is one.
    auto fin = boxes({{{0, 0, 0}, {10, 10, 10}}, {{9.95f, 0, 0}, {20, 10, 10}}, {{25, 0, 0}, {25.2f, 10, 10}}, {{25, 0, 0}, {30, 10, 1}}});
    CHECK(first(checkPrintability(*fin, options(), Progress()), CheckKind::ThinWall) != std::nullopt);
    // A pin pushed into a hole of the same mesh fills it: no small hole.
    std::vector<float> tris = washerTris(10, 0.3f, 3, 64);
    auto pin = boxTris({-0.4f, -0.4f, 0}, {0.4f, 0.4f, 3});
    tris.insert(tris.end(), pin.begin(), pin.end());
    CHECK(first(checkPrintability(*load(binaryStl(tris), "stl"), options(), Progress()), CheckKind::SmallHole) == std::nullopt);
}

FSV_TEST("printability: small holes, small details") {
    auto plate = load(binaryStl(washerTris(10, 0.15f, 3, 64)), "stl");  // a 0.3 mm hole
    CheckReport r = checkPrintability(*plate, options(), Progress());
    auto h = first(r, CheckKind::SmallHole);
    CHECK(h && h->severity == Severity::Critical);
    if (h) {
        CHECK_NEAR(h->value, 0.3, 0.02);
        CHECK(std::fabs(h->position.x) < 0.1f && std::fabs(h->position.y) < 0.1f);
        CHECK(!h->triangles->empty());
    }
    auto mid = load(binaryStl(washerTris(10, 0.35f, 3, 64)), "stl");  // 0.7 mm: under two lines
    auto hm = first(checkPrintability(*mid, options(), Progress()), CheckKind::SmallHole);
    CHECK(hm && hm->severity == Severity::Warning);
    auto tip = load(binaryStl(washerTris(10, 0.75f, 3, 64)), "stl");  // 1.5 mm: prints a little small
    auto ht = first(checkPrintability(*tip, options(), Progress()), CheckKind::SmallHole);
    CHECK(ht && ht->severity == Severity::Tip);
    auto ok = load(binaryStl(washerTris(10, 3, 3, 64)), "stl");
    CHECK(first(checkPrintability(*ok, options(), Progress()), CheckKind::SmallHole) == std::nullopt);
    // A 0.3 mm pin on a base.
    auto pin = boxes({{{0, 0, 0}, {10, 10, 2}}, {{4.85f, 4.85f, 2}, {5.15f, 5.15f, 7}}});
    auto d = first(checkPrintability(*pin, options(), Progress()), CheckKind::SmallDetail);
    CHECK(d && d->severity <= Severity::Warning);
    if (d) CHECK(d->value < 0.42f && std::fabs(d->position.x - 5) < 0.3f);
}

FSV_TEST("printability: floating parts, overhangs and bridges") {
    // A box floating 5 mm above another.
    auto floating = boxes({{{0, 0, 0}, {10, 10, 10}}, {{0, 0, 15}, {10, 10, 25}}});
    CheckReport off = checkPrintability(*floating, options(), Progress());
    auto is = first(off, CheckKind::Island);
    CHECK(is && is->severity == Severity::Critical);
    if (is) {
        CHECK_NEAR(is->position.z, 15, 0.25);
        CHECK_NEAR(is->position.x, 5, 0.3);
        CHECK_NEAR(is->value, 100, 5);
        CHECK(!is->triangles->empty());
    }
    CheckOptions on = options();
    on.supports = true;
    auto sup = first(checkPrintability(*floating, on, Progress()), CheckKind::Island);
    CHECK(sup && sup->severity == Severity::Tip);
    // A mushroom: the cap hangs off the stem.
    auto mush = boxes({{{-2, -2, 0}, {2, 2, 10}}, {{-10, -10, 10}, {10, 10, 12}}});
    CheckReport m = checkPrintability(*mush, options(), Progress());
    auto oh = first(m, CheckKind::Overhang);
    CHECK(oh && oh->severity == Severity::Warning);
    if (oh) {
        CHECK(oh->value > 300 && oh->value < 420);
        CHECK(oh->extra > 10.5 && oh->extra < 12.5);  // the cap corner is 11.3 mm from the stem
        CHECK(!oh->triangles->empty());
    }
    CHECK(first(m, CheckKind::Island) == std::nullopt);
    // A table: the top bridges 14 mm between two legs.
    auto table = boxes({{{0, 0, 0}, {3, 5, 10}}, {{17, 0, 0}, {20, 5, 10}}, {{0, 0, 10}, {20, 5, 12}}});
    CheckReport t = checkPrintability(*table, options(), Progress());
    auto br = first(t, CheckKind::Bridge);
    CHECK(br && br->severity == Severity::Warning);
    if (br) {
        CHECK_NEAR(br->value, 14, 0.6);
        CHECK_NEAR(br->position.x, 10, 1);
    }
    CHECK(first(t, CheckKind::Overhang) == std::nullopt);
    // A short bridge is fine.
    auto bench = boxes({{{0, 0, 0}, {3, 5, 10}}, {{7, 0, 0}, {10, 5, 10}}, {{0, 0, 10}, {10, 5, 12}}});
    CHECK(first(checkPrintability(*bench, options(), Progress()), CheckKind::Bridge) == std::nullopt);
}

FSV_TEST("printability: thinner than a layer, one layer thick") {
    // A 0.08 mm sheet: no slice plane cuts it.
    auto sheet = boxes({{{0, 0, 0}, {10, 10, 0.08f}}});
    auto v = first(checkPrintability(*sheet, options(), Progress()), CheckKind::ThinPlate);
    CHECK(v && v->severity == Severity::Critical && v->variant == 0);
    if (v) CHECK(v->value <= 0.2f && !v->triangles->empty());
    // A 0.1 mm flange around a block, between the planes at 5.1 and 5.3 mm.
    auto flange = boxes({{{0, 0, 0}, {10, 10, 10}}, {{-5, -5, 5.15f}, {15, 15, 5.25f}}});
    CheckReport f = checkPrintability(*flange, options(), Progress());
    CHECK(count(f, CheckKind::ThinPlate, Severity::Critical) >= 1);
    // A 0.2 mm flange cut by one plane: one layer.
    auto one = boxes({{{0, 0, 0}, {10, 10, 10}}, {{-5, -5, 5.0f}, {15, 15, 5.2f}}});
    CheckReport o = checkPrintability(*one, options(), Progress());
    std::optional<CheckIssue> p;
    for (const CheckIssue& is : o.issues)
        if (is.kind == CheckKind::ThinPlate && is.variant == 1) p = is;
    CHECK(p && p->severity == Severity::Warning);
    if (p) CHECK_NEAR(p->position.z, 5.1, 0.15);
    // A plain cube has neither.
    CHECK(first(checkPrintability(*boxes({{{0, 0, 0}, {10, 10, 10}}}), options(), Progress()), CheckKind::ThinPlate) == std::nullopt);
}

FSV_TEST("printability: stability, warping, layer height, mesh") {
    auto pillar = boxes({{{0, 0, 0}, {3, 3, 60}}});
    auto st = first(checkPrintability(*pillar, options(), Progress()), CheckKind::Stability);
    CHECK(st && st->severity == Severity::Warning && st->variant == 1);
    if (st) CHECK_NEAR(st->extra, 20, 0.5);
    // Leaning over: the weight is outside the base.
    auto lean = boxes({{{0, 0, 0}, {4, 4, 30}}, {{4, 0, 26}, {40, 4, 30}}});
    auto ln = first(checkPrintability(*lean, options(), Progress()), CheckKind::Stability);
    CHECK(ln && ln->severity == Severity::Critical && ln->variant == 0);
    // A big flat ABS plate warps; in PLA it is only a tip.
    auto plate = boxes({{{0, 0, 0}, {100, 100, 2}}});
    CheckOptions abs = options();
    abs.thermalLength = 100;
    auto wp = first(checkPrintability(*plate, abs, Progress()), CheckKind::Warping);
    CHECK(wp && wp->severity == Severity::Warning);
    if (wp) CHECK_NEAR(wp->value, 100 * std::sqrt(2.0), 0.1);
    auto wpl = first(checkPrintability(*plate, options(), Progress()), CheckKind::Warping);
    CHECK(wpl && wpl->severity == Severity::Tip);
    // Layers thicker than the nozzle.
    auto cube = boxes({{{0, 0, 0}, {10, 10, 10}}});
    auto ls = first(checkPrintability(*cube, options(0.4f, 0.5f), Progress()), CheckKind::LayerSettings);
    CHECK(ls && ls->severity == Severity::Critical && ls->variant == 0);
    auto lw = first(checkPrintability(*cube, options(0.4f, 0.32f), Progress()), CheckKind::LayerSettings);
    CHECK(lw && lw->severity == Severity::Warning);
    auto lt = first(checkPrintability(*cube, options(0.8f, 0.12f), Progress()), CheckKind::LayerSettings);
    CHECK(lt && lt->severity == Severity::Tip);
    // Open edges from the mesh check.
    CheckOptions holes = options();
    holes.openEdges = 5;
    auto me = first(checkPrintability(*cube, holes, Progress()), CheckKind::Mesh);
    CHECK(me && me->severity == Severity::Warning && me->value == 5);
}

FSV_TEST("printability: several parts, only the printed ones") {
    auto two = load(bytesOf(asciiStl({boxTris({0, 0, 0}, {10, 10, 10}), boxTris({0, 0, 15}, {10, 10, 25})})), "stl");
    CHECK(two->parts.size() == 2);
    CheckReport all = checkPrintability(*two, options(), Progress());
    auto is = first(all, CheckKind::Island);
    CHECK(is && is->part == 1);
    // Printing the floating part on its own: it sits on the bed.
    CheckOptions upper = options();
    upper.print.parts = {0, 1};
    CheckReport u = checkPrintability(*two, upper, Progress());
    CHECK(first(u, CheckKind::Island) == std::nullopt);
    CHECK_NEAR(u.bedZ, 15, 1e-4);
    CHECK_NEAR(u.height, 10, 1e-4);
}

FSV_TEST("printability: same answer every time, cancellable") {
    auto mush = boxes({{{-2, -2, 0}, {2, 2, 10}}, {{-10, -10, 10}, {10, 10, 12}}, {{20, 0, 0}, {20.2f, 10, 10}}});
    CheckReport a = checkPrintability(*mush, options(), Progress());
    CheckReport b = checkPrintability(*mush, options(), Progress());
    CHECK(a.issues.size() == b.issues.size() && !a.issues.empty());
    for (size_t i = 0; i < std::min(a.issues.size(), b.issues.size()); ++i) {
        CHECK(a.issues[i].kind == b.issues[i].kind && a.issues[i].severity == b.issues[i].severity);
        CHECK(a.issues[i].value == b.issues[i].value && a.issues[i].position.x == b.issues[i].position.x);
        CHECK(*a.issues[i].triangles == *b.issues[i].triangles);
    }
    bool cancelled = false;
    try {
        checkPrintability(*mush, options(), Progress([](float f) { return f < 0.3f; }));
    } catch (const CancelledError&) {
        cancelled = true;
    }
    CHECK(cancelled);
    // Highlight lists stay within the cap.
    CheckOptions few = options();
    few.maxTriangles = 3;
    for (const CheckIssue& is : checkPrintability(*mush, few, Progress()).issues) CHECK(is.triangles->size() <= 3);
}

FSV_TEST("printability: many tips become one entry") {
    // A plate with a grid of 1.5 mm round holes (16-gons).
    std::vector<float> tris = boxTris({0, 0, 0}, {1, 1, 1});
    tris.clear();
    const float H = 3;
    const int seg = 16;
    auto tri = [&](Vec3 p, Vec3 q, Vec3 r) { tris.insert(tris.end(), {p.x, p.y, p.z, q.x, q.y, q.z, r.x, r.y, r.z}); };
    // Each hole: a 6 x 6 mm tile with a round hole, built as a washer-like ring clipped by a square.
    for (int gx = 0; gx < 3; ++gx)
        for (int gy = 0; gy < 3; ++gy) {
            const Vec3 c(6.f * gx + 3, 6.f * gy + 3, 0);
            auto P = [&](int i, float z) {
                const float an = 2 * kPi * (i % seg) / seg;
                return Vec3(c.x + 0.75f * std::cos(an), c.y + 0.75f * std::sin(an), z);
            };
            auto S = [&](int i, float z) {  // matching point on the tile's square edge
                const float an = 2 * kPi * (i % seg) / seg;
                const float dx = std::cos(an), dy = std::sin(an), k = 3.f / std::max(std::fabs(dx), std::fabs(dy));
                return Vec3(c.x + dx * k, c.y + dy * k, z);
            };
            for (int i = 0; i < seg; ++i) {
                tri(P(i, 0), P(i, H), P(i + 1, H));  // hole wall, facing the axis
                tri(P(i, 0), P(i + 1, H), P(i + 1, 0));
                tri(P(i, H), S(i, H), S(i + 1, H));  // top
                tri(P(i, H), S(i + 1, H), P(i + 1, H));
                tri(P(i, 0), S(i + 1, 0), S(i, 0));  // bottom
                tri(P(i, 0), P(i + 1, 0), S(i + 1, 0));
            }
        }
    // The outer rim of the 18 x 18 plate.
    auto rim = boxTris({0, 0, 0}, {18, 18, H});
    for (size_t i = 0; i < rim.size(); i += 9) {
        const float nz = (rim[i + 2] == rim[i + 5] && rim[i + 5] == rim[i + 8]) ? 1 : 0;
        if (!nz) tris.insert(tris.end(), rim.begin() + i, rim.begin() + i + 9);  // side walls only
    }
    auto grid = load(binaryStl(tris), "stl");
    CheckReport r = checkPrintability(*grid, options(), Progress());
    CHECK(count(r, CheckKind::SmallHole, Severity::Tip) == 1);
    auto h = first(r, CheckKind::SmallHole);
    CHECK(h && h->count == 9);
    if (h) CHECK(h->value > 1.3f && h->value < 1.6f);
}

FSV_TEST("printability: speed against the estimate") {
    // A 60 mm box with finely split faces (~1 M triangles) and a hole through it.
    auto tris = gridBox({0, 0, 0}, {60, 60, 60}, 290);
    auto big = load(binaryStl(tris), "stl");
    CheckOptions o = options();
    auto t0 = std::chrono::steady_clock::now();
    PrintEstimate e = estimatePrint(*big, o.print, Progress());
    const double est = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    t0 = std::chrono::steady_clock::now();
    CheckReport r = checkPrintability(*big, o, Progress());
    const double chk = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("  check of %zu triangles, %d layers: %.0f ms (estimate %.0f ms, %.2fx)\n", big->triangleCount(), e.layers, chk, est, chk / est);
    CHECK(r.layers == e.layers);
    CHECK(chk < 1.3 * est + 50);
    CHECK(countAtLeast(r, Severity::Warning) == 0);
}
