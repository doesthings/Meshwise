// Mesh repair (native/core/mesh_repair.h).
#include <algorithm>
#include <chrono>
#include <cstdio>

#include "exporters.h"
#include "mesh_repair.h"
#include "test_util.h"

using namespace fsv;

namespace {

int kindOf(RepairKind k) { return (int)k; }

// Triangle soup helpers (9 floats per triangle).
std::vector<float> dropTris(const std::vector<float>& t, std::initializer_list<int> drop) {
    std::vector<float> out;
    for (size_t i = 0; i < t.size() / 9; ++i)
        if (std::find(drop.begin(), drop.end(), (int)i) == drop.end()) out.insert(out.end(), t.begin() + i * 9, t.begin() + i * 9 + 9);
    return out;
}

std::vector<float> flipTris(std::vector<float> t, std::initializer_list<int> which) {
    for (int i : which)
        for (int k = 0; k < 3; ++k) std::swap(t[i * 9 + 3 + k], t[i * 9 + 6 + k]);
    return t;
}

std::vector<float> flipAll(std::vector<float> t) {
    for (size_t i = 0; i < t.size() / 9; ++i)
        for (int k = 0; k < 3; ++k) std::swap(t[i * 9 + 3 + k], t[i * 9 + 6 + k]);
    return t;
}

std::vector<float> join(std::initializer_list<std::vector<float>> parts) {
    std::vector<float> out;
    for (auto& p : parts) out.insert(out.end(), p.begin(), p.end());
    return out;
}

void tri(std::vector<float>& out, Vec3 a, Vec3 b, Vec3 c) { out.insert(out.end(), {a.x, a.y, a.z, b.x, b.y, b.z, c.x, c.y, c.z}); }

// A box whose faces are split into n x n squares (12 n^2 triangles), outward facing.
std::vector<float> gridBox(Vec3 mn, Vec3 mx, int n) {
    std::vector<float> out;
    out.reserve((size_t)n * n * 12 * 9);
    auto face = [&](Vec3 o, Vec3 u, Vec3 v) {  // o + s*u + t*v, normal = u x v
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j) {
                Vec3 a = o + u * ((float)i / n) + v * ((float)j / n), b = o + u * ((float)(i + 1) / n) + v * ((float)j / n);
                Vec3 c = o + u * ((float)(i + 1) / n) + v * ((float)(j + 1) / n), d = o + u * ((float)i / n) + v * ((float)(j + 1) / n);
                tri(out, a, b, c);
                tri(out, a, c, d);
            }
    };
    Vec3 s = mx - mn;
    Vec3 X(s.x, 0, 0), Y(0, s.y, 0), Z(0, 0, s.z);
    face(mn, Y, X);                                // bottom (-z)
    face(Vec3(mn.x, mn.y, mx.z), X, Y);            // top (+z)
    face(mn, X, Z);                                // front (-y)
    face(Vec3(mn.x, mx.y, mn.z), Z, X);            // back (+y)
    face(mn, Z, Y);                                // left (-x)
    face(Vec3(mx.x, mn.y, mn.z), Y, Z);            // right (+x)
    return out;
}

// A UV sphere, outward facing.
std::vector<float> sphere(Vec3 c, float r, int rings, int segs) {
    std::vector<float> out;
    auto P = [&](int i, int j) {
        float th = kPi * (float)i / rings, ph = 2.f * kPi * (float)(j % segs) / segs;
        return c + Vec3(std::sin(th) * std::cos(ph), std::sin(th) * std::sin(ph), std::cos(th)) * r;
    };
    for (int i = 0; i < rings; ++i)
        for (int j = 0; j < segs; ++j) {
            Vec3 a = P(i, j), b = P(i + 1, j), cc = P(i + 1, j + 1), d = P(i, j + 1);
            if (i > 0) tri(out, a, b, d);
            if (i < rings - 1) tri(out, b, cc, d);
        }
    return out;
}

// A closed cylinder (axis z) with fan caps, outward facing.
std::vector<float> cylinder(float r, float h, int segs, bool top = true) {
    std::vector<float> out;
    auto P = [&](int i, float z) {
        float a = 2.f * kPi * (float)(i % segs) / segs;
        return Vec3(r * std::cos(a), r * std::sin(a), z);
    };
    for (int i = 0; i < segs; ++i) {
        tri(out, P(i, 0), P(i + 1, 0), P(i + 1, h));
        tri(out, P(i, 0), P(i + 1, h), P(i, h));
        tri(out, Vec3(0, 0, 0), P(i + 1, 0), P(i, 0));
        if (top) tri(out, Vec3(0, 0, h), P(i, h), P(i + 1, h));
    }
    return out;
}

std::unique_ptr<Model> stl(const std::vector<float>& t) { return load(binaryStl(t), "stl"); }

struct Check {
    uint64_t open, nonManifold, flipped;
    uint32_t shells;
};

Check check(const Model& m) {
    auto t = computeTopology(m, 30.f, Progress());
    return {t->openEdges.size() / 2, t->nonManifoldEdges.size() / 2, t->flippedEdges, t->shellCount};
}

bool clean(const Model& m) {
    Check c = check(m);
    return c.open == 0 && c.nonManifold == 0 && c.flipped == 0;
}

RepairResult repair(const Model& m, uint32_t mask = kRepairDefault) { return repairModel(m, mask, RepairOptions(), Progress()); }

const Model& out(const RepairResult& r, const Model& in) { return r.model ? *r.model : in; }

uint32_t fixedOf(const RepairResult& r, RepairKind k) { return r.steps[kindOf(k)].fixed; }
uint32_t foundOf(const RepairResult& r, RepairKind k) { return r.steps[kindOf(k)].found; }

uint32_t totalFound(const RepairResult& r) {
    uint32_t n = 0;
    for (const RepairStep& s : r.steps) n += s.found;
    return n;
}

// Repairing the repaired model finds nothing.
void checkIdempotent(const RepairResult& r, uint32_t mask = kRepairDefault) {
    CHECK(r.model != nullptr);
    if (!r.model) return;
    RepairResult again = repair(*r.model, mask);
    CHECK(totalFound(again) == 0);
    CHECK(again.model == nullptr);
    if (totalFound(again) != 0)
        for (const RepairStep& s : again.steps)
            if (s.found) std::printf("    still found kind %d: %u\n", (int)s.kind, s.found);
}

}  // namespace

FSV_TEST("repair: a box missing a triangle is closed again") {
    auto m = stl(dropTris(boxTris({0, 0, 0}, {10, 10, 10}), {3}));
    CHECK(check(*m).open == 3);
    RepairScan scan = scanRepairs(*m, Progress());
    CHECK(scan.found[kindOf(RepairKind::Holes)] == 1);
    CHECK(scan.holes == 1);
    CHECK(scan.openEdges == 3);
    CHECK(!scan.watertight);
    CHECK(!scan.healthy());
    CHECK(scan.problemTriangles.size() == 3);  // the faces around the hole
    RepairResult r = repair(*m);
    CHECK(foundOf(r, RepairKind::Holes) == 1);
    CHECK(fixedOf(r, RepairKind::Holes) == 1);
    CHECK(r.model != nullptr);
    const Model& o = out(r, *m);
    CHECK(o.triangleCount() == 12);
    CHECK(clean(o));
    CHECK(r.watertight);
    CHECK_NEAR(o.totalVolume(), 1000.0, 1e-3);
    // The patch is the one changed triangle, and it sits where the hole was.
    CHECK(r.changedTriangles.size() == 1);
    if (r.changedTriangles.size() == 1) {
        uint32_t t = r.changedTriangles[0];
        Vec3 c = (o.vertex(o.indices[3 * t]) + o.vertex(o.indices[3 * t + 1]) + o.vertex(o.indices[3 * t + 2])) / 3.f;
        CHECK_NEAR(c.z, 10.0, 1e-4);  // triangle 3 of boxTris is on the top
    }
    // A spot at the hole, marked fixed.
    bool spot = false;
    for (const RepairSpot& s : r.spots) spot |= s.kind == RepairKind::Holes && s.fixed && std::fabs(s.center.z - 10.f) < 1e-3f;
    CHECK(spot);
    checkIdempotent(r);
}

FSV_TEST("repair: turned faces are turned back") {
    auto m = stl(flipTris(boxTris({0, 0, 0}, {10, 10, 10}), {0, 5, 7}));
    CHECK(check(*m).flipped > 0);
    RepairScan scan = scanRepairs(*m, Progress());
    CHECK(scan.found[kindOf(RepairKind::Normals)] == 3);
    RepairResult r = repair(*m);
    CHECK(fixedOf(r, RepairKind::Normals) == 3);
    const Model& o = out(r, *m);
    CHECK(clean(o));
    CHECK_NEAR(o.totalVolume(), 1000.0, 1e-3);
    CHECK(r.changedTriangles.size() == 3);
    checkIdempotent(r);
}

FSV_TEST("repair: an inside-out box is turned around") {
    auto m = stl(flipAll(boxTris({0, 0, 0}, {10, 10, 10})));
    CHECK(m->totalVolume() < 0);
    RepairResult r = repair(*m);
    CHECK(foundOf(r, RepairKind::Normals) == 12);
    CHECK(fixedOf(r, RepairKind::Normals) == 12);
    const Model& o = out(r, *m);
    CHECK_NEAR(o.totalVolume(), 1000.0, 1e-3);
    CHECK(clean(o));
    checkIdempotent(r);
}

FSV_TEST("repair: duplicate faces, same and opposite winding") {
    auto box = boxTris({0, 0, 0}, {10, 10, 10});
    // Face 0 twice the same way, face 4 once more the other way round.
    std::vector<float> extra(box.begin(), box.begin() + 9);
    auto opposite = flipTris(std::vector<float>(box.begin() + 36, box.begin() + 45), {0});
    auto m = load(bytesOf(asciiStl({join({box, extra, opposite})})), "stl");
    CHECK(m->triangleCount() == 14);
    RepairResult r = repair(*m);
    // One copy of face 0 goes; face 4 and its back-to-back twin both go (a zero-thickness wall).
    CHECK(foundOf(r, RepairKind::Duplicates) == 3);
    CHECK(fixedOf(r, RepairKind::Duplicates) == 3);
    const Model& o = out(r, *m);
    // Removing both copies of face 4 leaves a hole there, which is filled again.
    CHECK(fixedOf(r, RepairKind::Holes) == 1);
    CHECK(o.triangleCount() == 12);
    CHECK(clean(o));
    CHECK_NEAR(o.totalVolume(), 1000.0, 1e-3);
    checkIdempotent(r);
}

FSV_TEST("repair: a zero-area cap is folded into its neighbour") {
    // The top of a box with a corner (mid) on the diagonal 4-6: the faces on one side use it,
    // the face on the other side does not (a T-junction), and a zero-area face closes the gap.
    std::vector<float> t = dropTris(boxTris({0, 0, 0}, {10, 10, 10}), {2, 3});  // top: (4,5,6), (4,6,7)
    Vec3 p4(0, 0, 10), p5(10, 0, 10), p6(10, 10, 10), p7(0, 10, 10), mid(5, 5, 10);
    tri(t, p4, p5, mid);
    tri(t, p5, p6, mid);
    tri(t, p4, p6, p7);
    tri(t, p4, mid, p6);  // the cap
    auto m = stl(t);
    CHECK(clean(*m));  // closed, but with a zero-area face
    RepairScan scan = scanRepairs(*m, Progress());
    CHECK(scan.found[kindOf(RepairKind::Degenerate)] == 1);
    CHECK(scan.problemTriangles.size() == 1);
    RepairResult r = repair(*m);
    CHECK(fixedOf(r, RepairKind::Degenerate) == 1);
    const Model& o = out(r, *m);
    CHECK(o.triangleCount() == 14);  // the cap went, its neighbour was split in two
    CHECK(clean(o));
    CHECK(r.watertight);
    CHECK_NEAR(o.totalVolume(), 1000.0, 1e-3);
    checkIdempotent(r);
}

FSV_TEST("repair: a zero-area needle is collapsed") {
    // A corner (q) a hair from corner 4 on the diagonal 4-6, with a needle face 4-q-6.
    std::vector<float> t = dropTris(boxTris({0, 0, 0}, {10, 10, 10}), {2});  // keep (4,6,7)
    Vec3 p4(0, 0, 10), p5(10, 0, 10), p6(10, 10, 10), q(1e-5f, 1e-5f, 10);
    tri(t, q, p5, p6);
    tri(t, p4, p5, q);  // a thin but proper sliver
    tri(t, p4, q, p6);  // the needle: no area, one tiny edge
    auto m = stl(t);
    CHECK(clean(*m));
    RepairResult r = repair(*m);
    CHECK(foundOf(r, RepairKind::Degenerate) == 1);
    CHECK(fixedOf(r, RepairKind::Degenerate) == 1);
    const Model& o = out(r, *m);
    CHECK(o.triangleCount() == 12);  // q merged into 4: the needle and the sliver are gone
    CHECK(clean(o));
    CHECK_NEAR(o.totalVolume(), 1000.0, 1e-2);
    checkIdempotent(r);
}

FSV_TEST("repair: a fin on an edge (three faces) leaves a manifold box") {
    auto t = boxTris({0, 0, 0}, {10, 10, 10});
    // A single triangle hanging off the top front edge (0,0,10)-(10,0,10).
    tri(t, Vec3(0, 0, 10), Vec3(10, 0, 10), Vec3(5, -5, 15));
    auto m = stl(t);
    CHECK(check(*m).nonManifold == 1);
    RepairScan scan = scanRepairs(*m, Progress());
    CHECK(scan.found[kindOf(RepairKind::NonManifold)] >= 1);
    CHECK(scan.nonManifoldEdges == 1);
    RepairResult r = repair(*m);
    CHECK(fixedOf(r, RepairKind::NonManifold) >= 1);
    const Model& o = out(r, *m);
    Check c = check(o);
    CHECK(c.nonManifold == 0);
    // The fin is cut loose and goes as a loose piece; the box stays whole.
    CHECK(fixedOf(r, RepairKind::Shells) == 1);
    CHECK(clean(o));
    CHECK(o.triangleCount() == 12);
    CHECK_NEAR(o.totalVolume(), 1000.0, 1e-2);
    checkIdempotent(r);
}

FSV_TEST("repair: two boxes sharing an edge are split apart, not merged") {
    auto t = join({boxTris({0, 0, 0}, {10, 10, 10}), boxTris({10, 10, 0}, {20, 20, 10})});
    auto m = stl(t);
    CHECK(check(*m).nonManifold == 1);
    RepairResult r = repair(*m);
    CHECK(foundOf(r, RepairKind::NonManifold) == 1);
    const Model& o = out(r, *m);
    CHECK(clean(o));
    CHECK(check(o).shells == 2);
    CHECK(o.triangleCount() == 24);
    CHECK_NEAR(o.totalVolume(), 2000.0, 1e-2);  // the copies move by far less than a micron
    // The split survives an STL round trip (the copies are a hair apart).
    auto again = stl([&] {
        std::vector<float> s;
        for (size_t f = 0; f < o.triangleCount(); ++f)
            for (int k = 0; k < 3; ++k) {
                Vec3 p = o.vertex(o.indices[3 * f + k]);
                s.insert(s.end(), {p.x, p.y, p.z});
            }
        return s;
    }());
    CHECK(check(*again).nonManifold == 0);
    checkIdempotent(r);
}

FSV_TEST("repair: two cones touching at a tip (bow-tie) get a vertex each") {
    std::vector<float> t;
    auto cone = [&](float dir) {
        Vec3 tip(0, 0, 0), base(0, 0, 10 * dir);
        const int n = 12;
        for (int i = 0; i < n; ++i) {
            float a0 = 2 * kPi * i / n, a1 = 2 * kPi * (i + 1) / n;
            Vec3 p0 = base + Vec3(5 * std::cos(a0), 5 * std::sin(a0), 0), p1 = base + Vec3(5 * std::cos(a1), 5 * std::sin(a1), 0);
            if (dir > 0) {
                tri(t, tip, p1, p0);
                tri(t, base, p0, p1);
            } else {
                tri(t, tip, p0, p1);
                tri(t, base, p1, p0);
            }
        }
    };
    cone(1);
    cone(-1);
    auto m = stl(t);
    CHECK(m->totalVolume() > 0);
    RepairResult r = repair(*m);
    CHECK(foundOf(r, RepairKind::NonManifold) == 1);
    const Model& o = out(r, *m);
    CHECK(clean(o));
    CHECK(check(o).shells == 2);
    checkIdempotent(r);
}

FSV_TEST("repair: stray triangles go, a second box and a cavity stay") {
    auto big = boxTris({0, 0, 0}, {20, 20, 20});
    auto second = boxTris({30, 0, 0}, {40, 10, 10});
    auto cavity = flipAll(boxTris({5, 5, 5}, {10, 10, 10}));  // inside the big box, facing in
    std::vector<float> stray;
    tri(stray, Vec3(50, 50, 50), Vec3(50.1f, 50, 50), Vec3(50, 50.1f, 50));
    tri(stray, Vec3(60, 50, 50), Vec3(60.1f, 50, 50), Vec3(60, 50.1f, 50));
    auto m = stl(join({big, second, cavity, stray}));
    RepairScan scan = scanRepairs(*m, Progress());
    CHECK(scan.found[kindOf(RepairKind::Shells)] == 2);
    CHECK(scan.found[kindOf(RepairKind::Normals)] == 0);  // the cavity faces in on purpose
    RepairResult r = repair(*m);
    CHECK(fixedOf(r, RepairKind::Shells) == 2);
    CHECK(fixedOf(r, RepairKind::Normals) == 0);
    const Model& o = out(r, *m);
    CHECK(o.triangleCount() == 36);
    CHECK(clean(o));
    CHECK_NEAR(o.totalVolume(), 8000.0 + 1000.0 - 125.0, 1e-2);
    checkIdempotent(r);
}

FSV_TEST("repair: a cavity facing outwards is turned to face in") {
    auto big = boxTris({0, 0, 0}, {20, 20, 20});
    auto inner = boxTris({5, 5, 5}, {10, 10, 10});  // wrongly facing out
    auto m = stl(join({big, inner}));
    RepairResult r = repair(*m);
    CHECK(fixedOf(r, RepairKind::Normals) == 12);
    CHECK(fixedOf(r, RepairKind::Shells) == 0);
    CHECK_NEAR(out(r, *m).totalVolume(), 8000.0 - 125.0, 1e-2);
    checkIdempotent(r);
}

FSV_TEST("repair: overlapping shells are not mistaken for cavities") {
    auto a = boxTris({0, 0, 0}, {10, 10, 10});
    auto b = boxTris({5, 5, 5}, {15, 15, 15});
    auto m = stl(join({a, b}));
    RepairResult r = repair(*m);
    CHECK(totalFound(r) == 0);
    CHECK(r.model == nullptr);
}

FSV_TEST("repair: parts keep their count, order, names and colours") {
    // Three parts: a box with a hole, a clean box, and a turned box.
    auto withHole = dropTris(boxTris({0, 0, 0}, {10, 10, 10}), {0});
    auto cleanBox = boxTris({20, 0, 0}, {30, 10, 10});
    auto turned = flipAll(boxTris({40, 0, 0}, {50, 10, 10}));
    auto m = load(bytesOf(asciiStl({withHole, cleanBox, turned})), "stl");
    CHECK(m->parts.size() == 3);
    m->parts[1].color = 0xFF0000FFu;
    m->parts[1].hasFileColor = true;
    std::vector<std::string> names;
    std::vector<uint32_t> colors;
    for (const Part& p : m->parts) {
        names.push_back(p.name);
        colors.push_back(p.color);
    }
    RepairResult r = repair(*m);
    CHECK(fixedOf(r, RepairKind::Holes) == 1);
    CHECK(fixedOf(r, RepairKind::Normals) == 12);
    const Model& o = out(r, *m);
    CHECK(o.parts.size() == 3);
    for (size_t i = 0; i < o.parts.size() && i < 3; ++i) {
        CHECK(o.parts[i].name == names[i]);
        CHECK(o.parts[i].color == colors[i]);
        CHECK_NEAR(o.parts[i].volume, 1000.0, 1e-2);
    }
    CHECK(o.parts[1].hasFileColor);
    CHECK(clean(o));
    // Changed triangles: the patch in part 0 and the twelve turned faces of part 2.
    CHECK(r.changedTriangles.size() == 13);
    for (uint32_t t : r.changedTriangles) CHECK(o.partIds[o.indices[3 * t]] != 1);
    // Each spot knows its part (markers follow exploded parts).
    int holeSpots = 0, turnedSpots = 0;
    for (const RepairSpot& s : r.spots) {
        if (s.kind == RepairKind::Holes) holeSpots += s.part == 0 ? 1 : 100;
        if (s.kind == RepairKind::Normals) turnedSpots += s.part == 2 ? 1 : 100;
    }
    CHECK(holeSpots == 1);
    CHECK(turnedSpots == 1);
    checkIdempotent(r);
}

FSV_TEST("repair: masks leave the repairs that are off") {
    auto m = stl(flipTris(dropTris(boxTris({0, 0, 0}, {10, 10, 10}), {3}), {0}));
    RepairResult all = repair(*m);
    CHECK(fixedOf(all, RepairKind::Holes) == 1);
    CHECK(fixedOf(all, RepairKind::Normals) == 1);
    CHECK(clean(out(all, *m)));

    RepairResult noHoles = repair(*m, kRepairDefault & ~repairBit(RepairKind::Holes));
    CHECK(foundOf(noHoles, RepairKind::Holes) == 1);
    CHECK(fixedOf(noHoles, RepairKind::Holes) == 0);
    CHECK(fixedOf(noHoles, RepairKind::Normals) == 1);
    CHECK(check(out(noHoles, *m)).open == 3);
    CHECK(check(out(noHoles, *m)).flipped == 0);
    CHECK(!noHoles.watertight);

    RepairResult noNormals = repair(*m, kRepairDefault & ~repairBit(RepairKind::Normals));
    CHECK(foundOf(noNormals, RepairKind::Normals) == 1);
    CHECK(fixedOf(noNormals, RepairKind::Normals) == 0);
    CHECK(check(out(noNormals, *m)).open == 0);
    CHECK(check(out(noNormals, *m)).flipped > 0);

    RepairResult none = repair(*m, 0);
    CHECK(none.model == nullptr);
    CHECK(foundOf(none, RepairKind::Holes) == 1);
}

FSV_TEST("repair: a clean mesh finds nothing") {
    auto m = stl(washerTris(10, 4, 3, 48));
    RepairScan scan = scanRepairs(*m, Progress());
    CHECK(scan.healthy());
    CHECK(scan.watertight);
    CHECK(scan.problemTriangles.empty());
    RepairResult r = repair(*m);
    CHECK(totalFound(r) == 0);
    CHECK(r.model == nullptr);
    CHECK(r.trianglesAfter == m->triangleCount());
    CHECK(r.changedTriangles.empty());
}

FSV_TEST("repair: large holes are filled only when asked") {
    // An open-topped cylinder: a 160-edge rim is a large hole.
    auto m = stl(cylinder(20, 10, 160, false));
    RepairScan scan = scanRepairs(*m, Progress());
    CHECK(scan.largeHoles == 1);
    CHECK(scan.holes == 0);
    RepairResult r = repair(*m);
    CHECK(foundOf(r, RepairKind::LargeHoles) == 1);
    CHECK(fixedOf(r, RepairKind::LargeHoles) == 0);
    CHECK(r.model == nullptr);
    CHECK(!r.watertight);
    RepairResult big = repair(*m, kRepairAll);
    CHECK(fixedOf(big, RepairKind::LargeHoles) == 1);
    const Model& o = out(big, *m);
    CHECK(clean(o));
    CHECK(big.watertight);
    const double vol = kPi * 20 * 20 * 10 * (160 / (2 * kPi)) * std::sin(2 * kPi / 160);  // the polygon prism
    CHECK_NEAR(o.totalVolume(), vol, 1.0);
    checkIdempotent(big, kRepairAll);
}

FSV_TEST("repair: a hole in a curved surface gets a smooth patch") {
    // Remove a cap of 12 triangles from a sphere: a non-planar hole.
    auto s = sphere({0, 0, 0}, 10, 16, 24);
    auto m = stl(dropTris(s, {300, 301, 302, 303, 304, 305, 324, 325, 326}));
    RepairResult r = repair(*m);
    CHECK(fixedOf(r, RepairKind::Holes) >= 1);
    const Model& o = out(r, *m);
    CHECK(clean(o));
    // The patch hugs the sphere: the volume is close to the full sphere's mesh volume.
    auto full = stl(s);
    CHECK(std::fabs(o.totalVolume() - full->totalVolume()) < 0.01 * full->totalVolume());
    checkIdempotent(r);
}

FSV_TEST("repair: a crack between two halves is snapped shut") {
    // A box cut in two at z = 5 with the top half lifted by 0.0005 mm.
    auto lower = boxTris({0, 0, 0}, {10, 10, 5});
    auto upper = boxTris({0, 0, 5.0005f}, {10, 10, 10});
    // Drop the inner caps so the halves form one open-ended tube each.
    auto m = stl(join({dropTris(lower, {2, 3}), dropTris(upper, {0, 1})}));
    CHECK(check(*m).open == 8);
    RepairScan scan = scanRepairs(*m, Progress());
    CHECK(scan.found[kindOf(RepairKind::Holes)] >= 1);
    RepairResult r = repair(*m);
    const Model& o = out(r, *m);
    CHECK(clean(o));
    CHECK(o.triangleCount() == 20);  // nothing added: the edges were joined
    CHECK_NEAR(o.totalVolume(), 1000.0, 0.1);
    checkIdempotent(r);
}

FSV_TEST("repair: CAD models keep their edges and normals") {
    // A CAD-style part: per-face vertices with given normals and CAD edges; one face missing.
    auto box = dropTris(boxTris({0, 0, 0}, {10, 10, 10}), {3});
    RawModel raw;
    raw.format = "FSM";
    RawPart rp;
    rp.name = "Bracket";
    for (size_t i = 0; i < box.size() / 9; ++i) {
        Vec3 a(box[i * 9], box[i * 9 + 1], box[i * 9 + 2]), b(box[i * 9 + 3], box[i * 9 + 4], box[i * 9 + 5]),
            c(box[i * 9 + 6], box[i * 9 + 7], box[i * 9 + 8]);
        Vec3 n = normalize(cross(b - a, c - a));
        for (Vec3 p : {a, b, c}) {
            rp.positions.insert(rp.positions.end(), {p.x, p.y, p.z});
            rp.normals.insert(rp.normals.end(), {n.x, n.y, n.z});
            rp.indices.push_back((uint32_t)rp.indices.size());
        }
    }
    rp.edges = {0, 1, 1, 2};
    raw.parts.push_back(std::move(rp));
    auto m = buildModel(std::move(raw), ProcessOptions(), Progress());
    CHECK(!m->cadEdges.empty());
    RepairResult r = repair(*m);
    CHECK(fixedOf(r, RepairKind::Holes) == 1);
    const Model& o = out(r, *m);
    CHECK(clean(o));
    CHECK(o.cadEdges.size() == 4);
    CHECK(o.triangleCount() == 12);
    // Every corner keeps a face normal (flat CAD shading), the patch included.
    bool flat = true;
    for (size_t f = 0; f < o.triangleCount(); ++f) {
        Vec3 a = o.vertex(o.indices[3 * f]), b = o.vertex(o.indices[3 * f + 1]), c = o.vertex(o.indices[3 * f + 2]);
        Vec3 n = normalize(cross(b - a, c - a));
        for (int k = 0; k < 3; ++k) flat &= dot(n, o.normal(o.indices[3 * f + k])) > 0.999f;
    }
    CHECK(flat);
    checkIdempotent(r);
}

FSV_TEST("repair: face colours stay with their faces") {
    // OFF with a red top and a grey rest, the front face missing.
    std::string off = "OFF\n8 11 0\n0 0 0\n10 0 0\n10 10 0\n0 10 0\n0 0 10\n10 0 10\n10 10 10\n0 10 10\n";
    int f[12][3] = {{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7}, {0, 1, 5}, {0, 5, 4},
                    {1, 2, 6}, {1, 6, 5}, {2, 3, 7}, {2, 7, 6}, {3, 0, 4}, {3, 4, 7}};
    for (int i = 0; i < 12; ++i) {
        if (i == 4) continue;  // a hole in the front
        bool top = i == 2 || i == 3;
        off += "3 " + std::to_string(f[i][0]) + " " + std::to_string(f[i][1]) + " " + std::to_string(f[i][2]) +
               (top ? " 255 0 0\n" : " 128 128 128\n");
    }
    auto m = load(bytesOf(off), "off");
    CHECK(m->parts[0].hasVertexColors);
    RepairResult r = repair(*m);
    const Model& o = out(r, *m);
    CHECK(clean(o));
    CHECK(o.parts[0].hasVertexColors);
    int red = 0;
    for (size_t t = 0; t < o.triangleCount(); ++t) {
        uint32_t c = o.colors[o.indices[3 * t]];
        Vec3 a = o.vertex(o.indices[3 * t]), b = o.vertex(o.indices[3 * t + 1]), cc = o.vertex(o.indices[3 * t + 2]);
        bool top = a.z == 10 && b.z == 10 && cc.z == 10;
        if ((c & 0xFF) == 255 && ((c >> 8) & 0xFF) == 0) {
            ++red;
            CHECK(top);
        }
    }
    CHECK(red == 2);
}

FSV_TEST("repair: dropped faces from loading count as fixed") {
    auto box = boxTris({0, 0, 0}, {10, 10, 10});
    // ASCII STL keeps count of faces it drops (two corners the same).
    std::vector<float> bad = {1, 1, 1, 1, 1, 1, 2, 2, 2};
    auto m = load(bytesOf(asciiStl({join({box, bad})})), "stl");
    CHECK(m->droppedFaces == 1);
    RepairResult r = repair(*m);
    CHECK(foundOf(r, RepairKind::Degenerate) == 1);
    CHECK(fixedOf(r, RepairKind::Degenerate) == 1);
    CHECK(r.model != nullptr);
    if (r.model) CHECK(r.model->droppedFaces == 0);
    RepairResult keep = repair(*m, kRepairDefault & ~repairBit(RepairKind::Degenerate));
    CHECK(keep.model == nullptr);
}

FSV_TEST("repair: deterministic") {
    auto t = flipTris(dropTris(sphere({0, 0, 0}, 10, 20, 30), {50, 51, 52, 200, 201}), {10, 400, 401});
    t = join({t, boxTris({30, 0, 0}, {31, 1, 1})});
    auto m = stl(t);
    RepairResult a = repair(*m), b = repair(*m);
    CHECK(a.model && b.model);
    if (a.model && b.model) {
        CHECK(a.model->indices == b.model->indices);
        CHECK(a.model->positions == b.model->positions);
        CHECK(a.changedTriangles == b.changedTriangles);
    }
    for (int k = 0; k < kRepairKindCount; ++k) CHECK(a.steps[k].fixed == b.steps[k].fixed);
    checkIdempotent(a);
}

FSV_TEST("repair: the scan agrees with the repair") {
    auto t = flipTris(dropTris(sphere({0, 0, 0}, 10, 20, 30), {50, 51, 52}), {10, 400});
    tri(t, Vec3(40, 0, 0), Vec3(40.1f, 0, 0), Vec3(40, 0.1f, 0));
    auto m = stl(t);
    RepairScan s = scanRepairs(*m, Progress());
    RepairResult r = repair(*m);
    for (int k = 0; k < kRepairKindCount; ++k) CHECK(s.found[k] == r.steps[k].found);
    CHECK(s.problemTriangles == r.problemTriangles);
}

FSV_TEST("repair: a randomly damaged sphere comes out closed") {
    // Faces deleted, turned and doubled at random: holes that touch at corners, turned
    // faces next to holes, duplicates next to both.
    auto s = sphere({0, 0, 0}, 10, 40, 60);
    const size_t n = s.size() / 9;
    uint32_t seed = 12345;
    auto rnd = [&]() {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 8) % 1000;
    };
    std::vector<float> t;
    std::vector<float> extra;
    for (size_t i = 0; i < n; ++i) {
        std::vector<float> f(s.begin() + i * 9, s.begin() + i * 9 + 9);
        const uint32_t r = rnd();
        if (r < 40) continue;                    // 4 % deleted
        if (r < 80) f = flipTris(f, {0});        // 4 % turned
        if (r >= 990) extra.insert(extra.end(), f.begin(), f.end());  // 1 % doubled
        t.insert(t.end(), f.begin(), f.end());
    }
    t.insert(t.end(), extra.begin(), extra.end());
    auto m = stl(t);
    RepairResult r = repair(*m, kRepairAll);
    const Model& o = out(r, *m);
    CHECK(clean(o));
    CHECK(r.watertight);
    CHECK(o.totalVolume() > 0);
    auto full = stl(s);
    CHECK(std::fabs(o.totalVolume() - full->totalVolume()) < 0.02 * full->totalVolume());
    checkIdempotent(r, kRepairAll);
}

FSV_TEST("repair: an unwelded triangle soup is stitched into a closed box") {
    // Every triangle has its own slightly-off copies of the corners (a bad exporter).
    auto box = gridBox({0, 0, 0}, {10, 10, 10}, 3);
    uint32_t seed = 7;
    for (float& v : box) {
        seed = seed * 1664525u + 1013904223u;
        v += ((float)((seed >> 8) % 1000) / 1000.f - 0.5f) * 2e-4f;
    }
    auto m = stl(box);
    CHECK(check(*m).open > 0);
    RepairResult r = repair(*m);
    const Model& o = out(r, *m);
    CHECK(clean(o));
    CHECK(r.watertight);
    CHECK(o.triangleCount() == box.size() / 9);
    CHECK_NEAR(o.totalVolume(), 1000.0, 1.0);
    checkIdempotent(r);
}

FSV_TEST("repair: holes at a fine pole are filled, not snapped shut") {
    // Near the pole of a finely split sphere neighbouring vertices are closer than the crack
    // tolerance; snapping them together would wreck the surface. Every third face around both
    // poles is missing (holes meeting at the pole, which is split and the holes joined).
    auto s = sphere({0, 0, 0}, 10, 200, 600);
    std::vector<float> t;
    for (size_t i = 0; i < s.size() / 9; ++i) {
        const bool atPole = i < 600 || i >= s.size() / 9 - 600;  // the fans around both poles
        if (atPole && i % 3 == 0) continue;
        t.insert(t.end(), s.begin() + i * 9, s.begin() + i * 9 + 9);
    }
    auto m = stl(t);
    RepairResult r = repair(*m, kRepairAll);
    const Model& o = out(r, *m);
    CHECK(r.watertight);
    CHECK(clean(o));
    CHECK(foundOf(r, RepairKind::Holes) + foundOf(r, RepairKind::LargeHoles) > 0);
    CHECK(fixedOf(r, RepairKind::Holes) == foundOf(r, RepairKind::Holes));
    CHECK(fixedOf(r, RepairKind::LargeHoles) == foundOf(r, RepairKind::LargeHoles));
    auto full = stl(s);
    CHECK(std::fabs(o.totalVolume() - full->totalVolume()) < 1e-3 * full->totalVolume());
    checkIdempotent(r, kRepairAll);
}

FSV_TEST("repair: rim vertices closer than the crack tolerance are not snapped together") {
    // A thin cylinder with 2000 segments: its rim vertices are closer to each other than the
    // crack tolerance. Two missing side faces three segments apart must be filled as they are,
    // not closed by pulling the rim vertices between them together.
    auto c = cylinder(0.5f, 50.f, 2000);
    const size_t n = c.size() / 9;
    auto m = stl(dropTris(c, {4 * 100, 4 * 103}));
    RepairResult r = repair(*m);
    const Model& o = out(r, *m);
    CHECK(r.watertight);
    CHECK(clean(o));
    CHECK(fixedOf(r, RepairKind::Holes) == 2);
    CHECK(o.triangleCount() == n);
    CHECK(r.changedTriangles.size() == 2);
    auto full = stl(c);
    CHECK_NEAR(o.totalVolume(), full->totalVolume(), 1e-6 * full->totalVolume());
    checkIdempotent(r);
}

FSV_TEST("repair: places are capped per kind, biggest first") {
    // 60 one-triangle holes and one square hole (two triangles) on a finely split box.
    auto box = gridBox({0, 0, 0}, {10, 10, 10}, 20);
    std::vector<float> t;
    for (size_t i = 0; i < box.size() / 9; ++i) {
        const bool small = i % 80 == 2 && i < 80 * 60;  // apart from each other and from the face edges
        const bool square = i == 4420 || i == 4421;    // one whole grid square in the middle of the last face
        if (!small && !square) t.insert(t.end(), box.begin() + i * 9, box.begin() + i * 9 + 9);
    }
    auto m = stl(t);
    RepairScan s = scanRepairs(*m, Progress());
    CHECK(s.found[kindOf(RepairKind::Holes)] == 61);
    std::vector<RepairSpot> holes;
    for (const RepairSpot& sp : s.spots)
        if (sp.kind == RepairKind::Holes) holes.push_back(sp);
    CHECK(holes.size() == kRepairMaxSpotsPerKind);
    CHECK(!holes.empty() && holes[0].count == 4);
    for (size_t i = 1; i < holes.size(); ++i) CHECK(holes[i].count <= holes[i - 1].count);
    // Kinds stay in pipeline order.
    for (size_t i = 1; i < s.spots.size(); ++i) CHECK((int)s.spots[i].kind >= (int)s.spots[i - 1].kind);
    RepairResult r = repair(*m);
    CHECK(fixedOf(r, RepairKind::Holes) == 61);
    CHECK(clean(out(r, *m)));
}

FSV_TEST("repair: cancelling stops with CancelledError") {
    auto m = stl(dropTris(gridBox({0, 0, 0}, {10, 10, 10}, 40), {5}));
    for (float at : {0.05f, 0.3f, 0.7f}) {
        bool threw = false;
        try {
            repairModel(*m, kRepairDefault, RepairOptions(), Progress([at](float f) { return f < at; }));
        } catch (const CancelledError&) {
            threw = true;
        }
        CHECK(threw);
    }
    bool threw = false;
    try {
        scanRepairs(*m, Progress([](float f) { return f < 0.5f; }));
    } catch (const CancelledError&) {
        threw = true;
    }
    CHECK(threw);
}

FSV_TEST("repair: progress runs forward to the end") {
    auto m = stl(dropTris(gridBox({0, 0, 0}, {10, 10, 10}, 20), {5}));
    float last = 0, maxSeen = 0;
    bool forward = true;
    repairModel(*m, kRepairDefault, RepairOptions(), Progress([&](float f) {
        forward &= f + 1e-4f >= last;
        last = f;
        maxSeen = std::max(maxSeen, f);
        return true;
    }));
    CHECK(forward);
    CHECK_NEAR(maxSeen, 1.0, 1e-3);
}

FSV_TEST("repair: 1M triangles (timing)") {
    using Clock = std::chrono::steady_clock;
    auto tris = gridBox({0, 0, 0}, {100, 100, 100}, 290);  // 1,009,200 triangles
    auto broken = flipTris(dropTris(tris, {1000, 1001, 500000}), {7, 8, 9, 600000});
    auto m = stl(broken);
    auto t0 = Clock::now();
    RepairScan scan = scanRepairs(*m, Progress());
    auto t1 = Clock::now();
    RepairResult r = repair(*m);
    auto t2 = Clock::now();
    auto ms = [](Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    std::printf("    %zu triangles: scan %.0f ms, repair %.0f ms\n", m->triangleCount(), ms(t0, t1), ms(t1, t2));
    CHECK(scan.found[kindOf(RepairKind::Holes)] == 2);
    CHECK(scan.found[kindOf(RepairKind::Normals)] == 4);
    CHECK(clean(out(r, *m)));
    CHECK_NEAR(out(r, *m).totalVolume(), 1e6, 1.0);
    auto clean1m = stl(tris);
    auto t3 = Clock::now();
    RepairScan cs = scanRepairs(*clean1m, Progress());
    auto t4 = Clock::now();
    std::printf("    clean scan %.0f ms\n", ms(t3, t4));
    CHECK(cs.healthy());
}
