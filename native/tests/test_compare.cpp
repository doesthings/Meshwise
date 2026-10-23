// Tests for model version comparison (compare.h), the BVH closest-point query and the hole scan.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <random>

#include "bvh.h"
#include "compare.h"
#include "feature_finder.h"
#include "test_util.h"

using namespace fsv;

namespace {

using Tris = std::vector<float>;

void append(Tris& out, const Tris& more) { out.insert(out.end(), more.begin(), more.end()); }

void tri(Tris& out, Vec3 a, Vec3 b, Vec3 c) { out.insert(out.end(), {a.x, a.y, a.z, b.x, b.y, b.z, c.x, c.y, c.z}); }

// Quad abcd (counter-clockwise seen from outside) as two triangles.
void quad(Tris& out, Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
    tri(out, a, b, c);
    tri(out, a, c, d);
}

std::unique_ptr<Model> fromTris(const Tris& t) { return load(binaryStl(t), "stl"); }

Tris transformed(const Tris& t, const float A[12]) {
    Tris out(t.size());
    for (size_t i = 0; i < t.size(); i += 3) {
        const float x = t[i], y = t[i + 1], z = t[i + 2];
        out[i] = A[0] * x + A[1] * y + A[2] * z + A[3];
        out[i + 1] = A[4] * x + A[5] * y + A[6] * z + A[7];
        out[i + 2] = A[8] * x + A[9] * y + A[10] * z + A[11];
    }
    // A reflection turns the faces inside out; swap two corners to keep them outward.
    const float det = A[0] * (A[5] * A[10] - A[6] * A[9]) - A[1] * (A[4] * A[10] - A[6] * A[8]) + A[2] * (A[4] * A[9] - A[5] * A[8]);
    if (det < 0)
        for (size_t i = 0; i + 8 < out.size(); i += 9)
            for (int k = 0; k < 3; ++k) std::swap(out[i + 3 + k], out[i + 6 + k]);
    return out;
}

// Rotation about the unit axis k by `deg`, then a translation (row-major 3x4).
void rigid(float A[12], Vec3 k, float deg, Vec3 t) {
    const float a = deg * kPi / 180.f, c = std::cos(a), s = std::sin(a), u = 1 - c;
    k = normalize(k);
    const float R[9] = {u * k.x * k.x + c,       u * k.x * k.y - s * k.z, u * k.x * k.z + s * k.y,
                        u * k.x * k.y + s * k.z, u * k.y * k.y + c,       u * k.y * k.z - s * k.x,
                        u * k.x * k.z - s * k.y, u * k.y * k.z + s * k.x, u * k.z * k.z + c};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) A[i * 4 + j] = R[i * 3 + j];
        A[i * 4 + 3] = t[i];
    }
}

Vec3 applyAffine(const float A[12], const Vec3& p) {
    return {A[0] * p.x + A[1] * p.y + A[2] * p.z + A[3], A[4] * p.x + A[5] * p.y + A[6] * p.z + A[7],
            A[8] * p.x + A[9] * p.y + A[10] * p.z + A[11]};
}

// A shape with no symmetry at all: a slab with two different blocks on top at opposite corners.
Tris chiralTris() {
    Tris t = boxTris({0, 0, 0}, {40, 20, 10});
    append(t, boxTris({34, 14, 10}, {40, 20, 16}));
    append(t, boxTris({0, 0, 10}, {4, 4, 13}));
    return t;
}

// A solid disc (cylinder) with flat caps.
Tris discTris(float r, float h, int seg) {
    Tris out;
    auto P = [&](int i, float z) {
        const float a = 2.f * kPi * (float)(i % seg) / (float)seg;
        return Vec3(r * std::cos(a), r * std::sin(a), z);
    };
    for (int i = 0; i < seg; ++i) {
        tri(out, P(i, 0), P(i + 1, 0), P(i + 1, h));
        tri(out, P(i, 0), P(i + 1, h), P(i, h));
        tri(out, Vec3(0, 0, h), P(i, h), P(i + 1, h));
        tri(out, Vec3(0, 0, 0), P(i + 1, 0), P(i, 0));
    }
    return out;
}

// A 20 mm cube with a 4 x 4 x `depth` pocket in the middle of its top face.
Tris pocketBoxTris(float depth) {
    Tris out = boxTris({0, 0, 0}, {20, 20, 20});
    out.erase(out.begin() + 18, out.begin() + 36);  // boxTris' faces 2 and 3 are the top
    const float g[4] = {0, 8, 12, 20};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            if (i == 1 && j == 1) continue;
            quad(out, {g[i], g[j], 20}, {g[i + 1], g[j], 20}, {g[i + 1], g[j + 1], 20}, {g[i], g[j + 1], 20});
        }
    const float z0 = 20 - depth;
    quad(out, {8, 8, z0}, {12, 8, z0}, {12, 12, z0}, {8, 12, z0});  // floor, facing up
    quad(out, {8, 8, 20}, {8, 8, z0}, {8, 12, z0}, {8, 12, 20});    // walls, facing into the pocket
    quad(out, {12, 12, 20}, {12, 12, z0}, {12, 8, z0}, {12, 8, 20});
    quad(out, {12, 8, 20}, {12, 8, z0}, {8, 8, z0}, {8, 8, 20});
    quad(out, {8, 12, 20}, {8, 12, z0}, {12, 12, z0}, {12, 12, 20});
    return out;
}

// A lumpy torus with nu x nv quads (2 nu nv triangles); `lump` deforms it without symmetry.
Tris torusTris(float R, float r, int nu, int nv, float lump) {
    Tris out;
    out.reserve((size_t)nu * nv * 18);
    auto P = [&](int i, int j) {
        const float u = 2.f * kPi * (float)(i % nu) / (float)nu, v = 2.f * kPi * (float)(j % nv) / (float)nv;
        const float rr = r * (1.f + lump * (0.15f * std::sin(u + 0.3f) * std::cos(2.f * v) + 0.1f * std::cos(3.f * u) + 0.08f * std::sin(v)));
        return Vec3((R + rr * std::cos(v)) * std::cos(u), (R + rr * std::cos(v)) * std::sin(u), rr * std::sin(v));
    };
    for (int i = 0; i < nu; ++i)
        for (int j = 0; j < nv; ++j) {
            tri(out, P(i, j), P(i + 1, j), P(i + 1, j + 1));
            tri(out, P(i, j), P(i + 1, j + 1), P(i, j + 1));
        }
    return out;
}

ClosestPoint bruteClosest(const Model& m, const Vec3& p) {
    ClosestPoint best;
    for (uint32_t t = 0; t < m.triangleCount(); ++t) {
        int f;
        Vec3 q = closestOnTriangle(p, m.vertex(m.indices[3 * t]), m.vertex(m.indices[3 * t + 1]), m.vertex(m.indices[3 * t + 2]), f);
        float d = length(q - p);
        if (d < best.distance) {
            best.distance = d;
            best.triangle = t;
            best.point = q;
            best.feature = f;
        }
    }
    return best;
}

CompareOptions keep() {
    CompareOptions o;
    o.mode = AlignMode::KeepPositions;
    return o;
}

const HoleMatch* findMatch(const CompareResult& r, HoleChange kind) {
    for (const HoleMatch& m : r.holeMatches)
        if (m.kind == kind) return &m;
    return nullptr;
}

}  // namespace

FSV_TEST("compare: BVH closest point agrees with brute force") {
    Tris t = washerTris(10, 3, 5, 40);
    append(t, boxTris({12, -4, 0}, {20, 4, 9}));
    append(t, transformed(boxTris({-3, -3, -3}, {3, 3, 3}), [] {
        static float A[12];
        rigid(A, {1, 2, 3}, 33, {-15, 6, 4});
        return A;
    }()));
    auto m = fromTris(t);
    ModelBVH bvh;
    bvh.build(*m, Progress());
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> ux(-25, 28), uy(-15, 15), uz(-8, 14);
    int bad = 0, badHint = 0;
    uint32_t hint = UINT32_MAX;
    for (int i = 0; i < 2000; ++i) {
        Vec3 p(ux(rng), uy(rng), uz(rng));
        ClosestPoint ref = bruteClosest(*m, p);
        ClosestPoint got = bvh.closestPoint(*m, p, 1e30f);
        if (!got.valid() || std::fabs(got.distance - ref.distance) > 1e-4f || length(got.point - p) - got.distance > 1e-4f) ++bad;
        ClosestPoint hinted = bvh.closestPoint(*m, p, 1e30f, hint);
        if (!hinted.valid() || std::fabs(hinted.distance - ref.distance) > 1e-4f) ++badHint;
        hint = got.triangle;
    }
    CHECK(bad == 0);
    CHECK(badHint == 0);
    // Nothing within reach: an invalid answer.
    CHECK(!bvh.closestPoint(*m, Vec3(0, 0, 100), 5.f).valid());
    // Corners, edges and faces are told apart.
    auto box = fromTris(boxTris({0, 0, 0}, {10, 10, 10}));
    ModelBVH bb;
    bb.build(*box, Progress());
    CHECK(bb.closestPoint(*box, Vec3(3, 6, 12), 1e30f).feature == ClosestPoint::kFace);
    int corner = bb.closestPoint(*box, Vec3(12, 12, 12), 1e30f).feature;
    CHECK(corner >= ClosestPoint::kVertex0 && corner <= ClosestPoint::kVertex2);
    ClosestPoint edge = bb.closestPoint(*box, Vec3(5, 12, 12), 1e30f);
    CHECK_NEAR(edge.distance, std::sqrt(8.0), 1e-4);
    CHECK(edge.feature >= ClosestPoint::kEdge01);
    // A point on a long thin triangle (a CAD hole wall facet) is on it, to well under a micrometre.
    const Vec3 a(-10.7329f, 13.0038f, 0), b(-10.7329f, 13.0038f, 10), c(-10.7457f, 12.8328f, 10);
    float worstThin = 0;
    for (float s : {0.1f, 0.3f, 0.5f, 0.7f})
        for (float t : {0.05f, 0.2f, 0.4f}) {
            const Vec3 p = a + (b - a) * s + (c - a) * (t * (1 - s));
            int f;
            worstThin = std::max(worstThin, length(closestOnTriangle(p, a, b, c, f) - p));
        }
    CHECK(worstThin < 1e-5f);
}

FSV_TEST("compare: hole scan finds round holes, not bosses or boxes") {
    auto washer = fromTris(washerTris(10, 3, 5, 48));
    ModelBVH bvh;
    bvh.build(*washer, Progress());
    auto holes = findHoles(*washer, nullptr, &bvh, Progress());
    CHECK(holes.size() == 1);
    if (holes.size() == 1) {
        CHECK_NEAR(holes[0].radius, 3.0, 0.01);
        CHECK_NEAR(holes[0].depth, 5.0, 1e-3);
        CHECK_NEAR(std::fabs(holes[0].axis.z), 1.0, 1e-3);
        CHECK_NEAR(holes[0].center.z, 2.5, 1e-3);
        CHECK(holes[0].through == 1);
        CHECK(holes[0].coverageDeg > 350.f);
    }
    // Coarse holes (8 sides, 45° per facet) are still found.
    auto coarse = fromTris(washerTris(10, 2, 4, 8));
    auto ch = findHoles(*coarse, nullptr, nullptr, Progress());
    CHECK(ch.size() == 1);
    if (ch.size() == 1) CHECK(ch[0].through == -1);
    // A solid cylinder is a boss, a box has no round walls at all.
    CHECK(findHoles(*fromTris(discTris(6, 4, 48)), nullptr, nullptr, Progress()).empty());
    CHECK(findHoles(*fromTris(boxTris({0, 0, 0}, {10, 10, 10})), nullptr, nullptr, Progress()).empty());
    // A blind hole: a cup (a washer closed at the bottom by a disc) is open at one end only.
    Tris cup = washerTris(10, 3, 5, 48);
    Tris floor;
    for (int i = 0; i < 48; ++i) {
        const float a0 = 2.f * kPi * i / 48.f, a1 = 2.f * kPi * (i + 1) / 48.f;
        tri(floor, Vec3(0, 0, 0), Vec3(3 * std::cos(a1), 3 * std::sin(a1), 0), Vec3(3 * std::cos(a0), 3 * std::sin(a0), 0));
    }
    append(cup, floor);
    auto cm = fromTris(cup);
    ModelBVH cb;
    cb.build(*cm, Progress());
    auto blind = findHoles(*cm, nullptr, &cb, Progress());
    CHECK(blind.size() == 1);
    if (blind.size() == 1) CHECK(blind[0].through == 0);
}

FSV_TEST("compare: a model against itself has no differences") {
    auto a = fromTris(chiralTris());
    auto b = fromTris(chiralTris());
    CompareResult r = compareModels(*a, *b, CompareOptions(), Progress());
    CHECK(r.filePositions);
    CHECK(!r.mirrored);
    CHECK(r.unitHint == 0.f);
    CHECK(r.maxAdded < 1e-4f && r.maxMissing < 1e-4f);
    CHECK(r.hausdorff < 1e-4f);
    CHECK_NEAR(r.within, 1.0, 1e-6);
    CHECK(r.regions.empty() && r.regionCount == 0);
    CHECK(r.deviationA.size() == a->vertexCount());
    CHECK(r.deviationB.size() == b->vertexCount());
    for (int i = 0; i < 12; ++i) CHECK_NEAR(r.affine[i], (i % 5 == 0) ? 1.0 : 0.0, 1e-6);
    CHECK_NEAR(r.volumeA, r.volumeB, 1e-3);
    CHECK_NEAR(r.boundsB.size().x, 40.0, 1e-4);
    CHECK(r.closedA && r.closedB);
    CHECK(r.shellsA == 1 && r.shellsB == 1);  // the blocks share a corner with the slab
}

FSV_TEST("compare: lines up a turned and moved copy") {
    Tris t = chiralTris();
    float A[12];
    rigid(A, {0.3f, -1.f, 0.6f}, 127.f, {55, -20, 7});
    auto a = fromTris(t);
    auto b = fromTris(transformed(t, A));
    CompareOptions o;
    o.tolerance = 0.05f;
    CompareResult r = compareModels(*a, *b, o, Progress());
    CHECK(!r.filePositions);
    CHECK(!r.mirrored);
    CHECK(r.alignRms < 0.01f);
    CHECK(r.alignWithin > 0.99f);
    CHECK(r.hausdorff < 0.02f);
    CHECK(r.regions.empty());
    // The affine undoes the move: B's copy of each corner lands on A's.
    float worst = 0;
    for (Vec3 p : {Vec3(0, 0, 0), Vec3(40, 20, 16), Vec3(4, 4, 13), Vec3(40, 0, 10)})
        worst = std::max(worst, length(applyAffine(r.affine, applyAffine(A, p)) - p));
    CHECK(worst < 0.01f);
    // Keeping the file positions leaves B where it is: everything differs.
    CompareResult k = compareModels(*a, *b, keep(), Progress());
    CHECK(k.filePositions);
    for (int i = 0; i < 12; ++i) CHECK_NEAR(k.affine[i], (i % 5 == 0) ? 1.0 : 0.0, 1e-6);
    CHECK(k.within < 0.5f);
    // ...unless the placement given says where B belongs.
    CompareOptions placed = keep();
    float inv[12];
    {
        // Inverse of a rigid transform: R^T, -R^T t.
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) inv[i * 4 + j] = A[j * 4 + i];
        for (int i = 0; i < 3; ++i) inv[i * 4 + 3] = -(inv[i * 4] * A[3] + inv[i * 4 + 1] * A[7] + inv[i * 4 + 2] * A[11]);
    }
    std::copy(inv, inv + 12, placed.placement);
    CompareResult p = compareModels(*a, *b, placed, Progress());
    CHECK(p.hausdorff < 0.01f);
}

FSV_TEST("compare: a bump is material added, a pocket material missing") {
    Tris box = boxTris({0, 0, 0}, {20, 20, 20});
    Tris bumped = box;
    append(bumped, boxTris({8, 8, 20}, {12, 12, 22}));
    auto plain = fromTris(box);
    auto withBump = fromTris(bumped);
    CompareResult r = compareModels(*withBump, *plain, CompareOptions(), Progress());
    CHECK(r.filePositions);
    CHECK(r.regions.size() == 1);
    if (!r.regions.empty()) {
        const CompareRegion& g = r.regions[0];
        CHECK(g.sign == 1);
        CHECK(!g.onOther);
        CHECK_NEAR(g.maxAbs, 2.0, 1e-3);
        CHECK_NEAR(g.area, 16.0, 1.0);    // the footprint, not the side walls
        CHECK_NEAR(g.volume, 32.0, 3.0);  // 4 x 4 x 2
        CHECK_NEAR(g.centroid.x, 10.0, 0.5);
        CHECK(g.centroid.z > 20.5f);
        CHECK(g.normal.z > 0.9f);
    }
    CHECK_NEAR(r.maxAdded, 2.0, 1e-3);
    CHECK(r.maxMissing < 1e-3f);
    // The region's triangles: all on the bump, as many as the region counts.
    bool other = true;
    std::vector<uint32_t> tris = compareRegionTriangles(r, *withBump, *plain, 0.1f, 0, &other);
    CHECK(!other);
    CHECK(!tris.empty() && !r.regions.empty() && tris.size() == r.regions[0].triangles);
    bool onBump = true;
    for (uint32_t t : tris)
        for (int k = 0; k < 3; ++k) onBump = onBump && withBump->vertex(withBump->indices[3 * t + k]).z > 19.99f;
    CHECK(onBump);
    CHECK(compareRegionTriangles(r, *withBump, *plain, 0.1f, 1).empty());
    CHECK(compareRegionTriangles(r, *withBump, *plain, 5.f, 0).empty());

    // The other way round the bump is on the other version only: material missing here.
    CompareResult m = compareModels(*plain, *withBump, CompareOptions(), Progress());
    CHECK(m.regions.size() == 1);
    if (!m.regions.empty()) {
        CHECK(m.regions[0].sign == -1);
        CHECK(m.regions[0].onOther);
        CHECK_NEAR(m.regions[0].maxAbs, 2.0, 1e-3);
        CHECK(m.regions[0].centroid.z > 20.5f);
    }
    CHECK_NEAR(m.maxMissing, 2.0, 1e-3);
    // Found on the other version: its triangles are the other's, and the other's values read
    // from this model's side (negative: material missing here).
    other = false;
    tris = compareRegionTriangles(m, *plain, *withBump, 0.1f, 0, &other);
    CHECK(other);
    CHECK(!tris.empty());
    onBump = true;
    for (uint32_t t : tris)
        for (int k = 0; k < 3; ++k) onBump = onBump && withBump->vertex(withBump->indices[3 * t + k]).z > 19.99f;
    CHECK(onBump);
    CHECK_NEAR(*std::min_element(m.deviationB.begin(), m.deviationB.end()), -2.0, 1e-3);
    CHECK(*std::max_element(m.deviationB.begin(), m.deviationB.end()) < 1e-3f);

    // A pocket in this model: missing material, found on this model's own surface.
    auto pocket = fromTris(pocketBoxTris(3));
    CompareResult d = compareModels(*pocket, *plain, CompareOptions(), Progress());
    CHECK(d.regions.size() == 1);
    if (!d.regions.empty()) {
        CHECK(d.regions[0].sign == -1);
        CHECK(!d.regions[0].onOther);
        CHECK_NEAR(d.regions[0].maxAbs, 3.0, 1e-3);
        CHECK_NEAR(d.regions[0].volume, 48.0, 6.0);  // 4 x 4 x 3
    }
    // Regrouping for a looser tolerance drops the change.
    uint32_t total = 99;
    CHECK(compareRegions(d, *pocket, *plain, 5.f, &total).empty());
    CHECK(total == 0);
    CHECK(fractionWithin(d, 5.f) > 0.999);
    CHECK(fractionWithin(d, 0.05f) < fractionWithin(d, 5.f));
}

FSV_TEST("compare: a part made longer keeps its file position") {
    // The same origin, 10 mm longer: less than 85 % of the surface still meets, but lining it
    // up would put 5 mm at each end. The change stays at the end that moved.
    auto a = fromTris(boxTris({0, 0, 0}, {20, 20, 20}));
    auto b = fromTris(boxTris({0, 0, 0}, {30, 20, 20}));
    CompareResult r = compareModels(*a, *b, CompareOptions(), Progress());
    CHECK(r.filePositions);
    CHECK_NEAR(r.maxMissing, 10.0, 1e-3);
    CHECK(r.maxAdded < 1e-3f);
    CHECK(r.regions.size() == 1);
    if (!r.regions.empty()) CHECK(r.regions[0].centroid.x > 19.f);
    // Moved as well, it is lined up instead.
    float A[12];
    rigid(A, {0, 0, 1}, 90, {50, 0, 0});
    auto moved = fromTris(transformed(boxTris({0, 0, 0}, {30, 20, 20}), A));
    CHECK(!compareModels(*a, *moved, CompareOptions(), Progress()).filePositions);
}

FSV_TEST("compare: sizes and volumes") {
    auto a = fromTris(boxTris({0, 0, 0}, {20, 20, 20}));
    auto b = fromTris(boxTris({0, 0, 0}, {20, 20, 22}));
    CompareResult r = compareModels(*a, *b, keep(), Progress());
    CHECK_NEAR(r.volumeA, 8000.0, 1e-2);
    CHECK_NEAR(r.volumeB, 8800.0, 1e-2);
    CHECK_NEAR(r.areaB - r.areaA, 160.0, 1e-2);
    CHECK_NEAR(r.boundsB.size().z, 22.0, 1e-4);
    // The top face is two triangles whose corners touch the other's (unchanged) sides; it still
    // reads -2 on this model, not 0 from its corners.
    CHECK_NEAR(*std::min_element(r.deviationA.begin(), r.deviationA.end()), -2.0, 1e-3);
    CHECK(r.regions.size() == 1);
    if (!r.regions.empty()) {
        CHECK(!r.regions[0].onOther);
        CHECK(r.regions[0].sign == -1);  // this model's top is 2 mm lower
        CHECK_NEAR(r.regions[0].maxAbs, 2.0, 1e-3);
        CHECK_NEAR(r.regions[0].area, 400.0, 5.0);
        CHECK_NEAR(r.regions[0].volume, 800.0, 10.0);
    }
}

FSV_TEST("compare: holes are matched, resized, new and removed") {
    auto small = fromTris(washerTris(10, 3, 5, 48));
    auto big = fromTris(washerTris(10, 3.5f, 5, 48));
    auto solid = fromTris(discTris(10, 5, 48));
    CompareResult r = compareModels(*big, *small, CompareOptions(), Progress());
    CHECK(r.holesA.size() == 1 && r.holesB.size() == 1);
    const HoleMatch* m = findMatch(r, HoleChange::Changed);
    CHECK(m != nullptr);
    if (m) {
        CHECK_NEAR(m->dDiameter, 1.0, 0.02);
        CHECK(m->moved < 0.01f);
        CHECK_NEAR(m->dDepth, 0.0, 1e-3);
    }
    CHECK(classifyHole(*m, 0.1f) == HoleChange::Changed);
    HoleMatch same = *m;
    same.dDiameter = 0.02f;
    CHECK(classifyHole(same, 0.1f) == HoleChange::Same);

    CompareResult n = compareModels(*small, *solid, CompareOptions(), Progress());
    CHECK(findMatch(n, HoleChange::New) != nullptr);
    CHECK(n.holeMatches.size() == 1);
    CompareResult x = compareModels(*solid, *small, CompareOptions(), Progress());
    CHECK(findMatch(x, HoleChange::Removed) != nullptr);
    if (const HoleMatch* rm = findMatch(x, HoleChange::Removed)) CHECK_NEAR(x.holesB[(size_t)rm->b].radius, 3.0, 0.01);
}

FSV_TEST("compare: spots a file in inches and a mirrored copy") {
    Tris t = chiralTris();
    const float inch = 1.f / 25.4f;
    float S[12] = {inch, 0, 0, 0, 0, inch, 0, 0, 0, 0, inch, 0};
    auto a = fromTris(t);
    auto b = fromTris(transformed(t, S));
    CompareResult r = compareModels(*a, *b, keep(), Progress());
    CHECK_NEAR(r.unitHint, 25.4, 1e-3);
    CompareOptions fixed = keep();
    fixed.scaleB = 25.4f;
    CompareResult f = compareModels(*a, *b, fixed, Progress());
    CHECK(f.unitHint == 0.f);
    CHECK(f.hausdorff < 0.01f);
    CHECK_NEAR(f.volumeB, f.volumeA, 1.0);
    CHECK_NEAR(f.affine[0], 25.4, 1e-3);

    float M[12] = {-1, 0, 0, 3, 0, 1, 0, 1, 0, 0, 1, 0};
    auto mirror = fromTris(transformed(t, M));
    CompareResult mr = compareModels(*a, *mirror, CompareOptions(), Progress());
    CHECK(mr.mirrored);
    float det = mr.affine[0] * (mr.affine[5] * mr.affine[10] - mr.affine[6] * mr.affine[9]) -
                mr.affine[1] * (mr.affine[4] * mr.affine[10] - mr.affine[6] * mr.affine[8]) +
                mr.affine[2] * (mr.affine[4] * mr.affine[9] - mr.affine[5] * mr.affine[8]);
    CHECK(det > 0);  // never mirrored silently
    CompareResult same = compareModels(*a, *fromTris(t), CompareOptions(), Progress());
    CHECK(!same.mirrored);
}

FSV_TEST("compare: deterministic and cancellable") {
    Tris t = chiralTris();
    float A[12];
    rigid(A, {1, 1, 0}, 71, {3, 4, 5});
    auto a = fromTris(t);
    auto b = fromTris(transformed(t, A));
    CompareResult r1 = compareModels(*a, *b, CompareOptions(), Progress());
    CompareResult r2 = compareModels(*a, *b, CompareOptions(), Progress());
    bool same = std::equal(r1.affine, r1.affine + 12, r2.affine) && r1.deviationA == r2.deviationA && r1.within == r2.within;
    CHECK(same);
    bool cancelled = false;
    try {
        compareModels(*a, *b, CompareOptions(), Progress([](float f) { return f < 0.5f; }));
    } catch (const CancelledError&) {
        cancelled = true;
    }
    CHECK(cancelled);
    cancelled = false;
    try {
        compareModels(*a, *b, CompareOptions(), Progress([](float) { return false; }));
    } catch (const CancelledError&) {
        cancelled = true;
    }
    CHECK(cancelled);
}

FSV_TEST("compare: two 500k-triangle models (timing)") {
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); };
    Tris ta = torusTris(40, 12, 500, 500, 1.f);
    float A[12];
    rigid(A, {0.2f, 0.4f, 1.f}, 40, {5, -3, 2});
    Tris tb = transformed(torusTris(40, 12, 500, 500, 1.02f), A);
    auto a = fromTris(ta);
    auto b = fromTris(tb);
    CHECK(a->triangleCount() == 500000 && b->triangleCount() == 500000);
    auto t0 = Clock::now();
    auto ma = prepareCompareMesh(*a, nullptr, Progress());
    const double prepA = ms(t0);
    t0 = Clock::now();
    auto mb = prepareCompareMesh(*b, nullptr, Progress());
    const double prepB = ms(t0);
    t0 = Clock::now();
    CompareResult r = compareModels(*a, *ma, *b, *mb, CompareOptions(), Progress());
    const double cmp = ms(t0);
    std::printf("  compare 2 x 500k: prepare %.0f + %.0f ms, align %.0f ms, measure %.0f ms, total %.0f ms; rms %.3f\n", prepA, prepB,
                r.msAlign, r.msMeasure, prepA + prepB + cmp, r.alignRms);
    CHECK(!r.filePositions);
    CHECK(r.alignRms < 0.2f);
    CHECK(r.maxAdded > 0.05f);
}
