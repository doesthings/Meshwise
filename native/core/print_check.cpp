#include "print_check.h"

#include <algorithm>
#include <climits>
#include <cmath>

#include "parallel.h"

namespace fsv {

namespace {

struct Rect {
    float x0, y0, x1, y1;
};

struct UnionFind {
    std::vector<int> p;
    explicit UnionFind(size_t n) : p(n) {
        for (size_t i = 0; i < n; ++i) p[i] = (int)i;
    }
    int find(int i) {
        while (p[i] != i) i = p[i] = p[p[i]];
        return i;
    }
    void unite(int a, int b) {
        a = find(a);
        b = find(b);
        if (a != b) p[std::max(a, b)] = std::min(a, b);
    }
};

bool overlaps(const Rect& a, const Rect& b, float tol) {
    return a.x0 <= b.x1 + tol && b.x0 <= a.x1 + tol && a.y0 <= b.y1 + tol && b.y0 <= a.y1 + tol;
}

// Calls pair(i, j) for every box i of A and j of B that overlap once grown by `tol`. Small
// lists are compared directly; bigger ones through a grid of B's typical box size.
template <typename F>
void overlapping(const std::vector<Rect>& A, const std::vector<Rect>& B, float tol, F&& pair) {
    if (A.empty() || B.empty()) return;
    if (A.size() * B.size() <= 4096) {
        for (size_t i = 0; i < A.size(); ++i)
            for (size_t j = 0; j < B.size(); ++j)
                if (overlaps(A[i], B[j], tol)) pair(i, j);
        return;
    }
    float lx = 1e30f, ly = 1e30f, hx = -1e30f, hy = -1e30f;
    double sizeSum = 0;
    for (const Rect& r : B) {
        lx = std::min(lx, r.x0 - tol);
        ly = std::min(ly, r.y0 - tol);
        hx = std::max(hx, r.x1 + tol);
        hy = std::max(hy, r.y1 + tol);
        sizeSum += (r.x1 - r.x0) + (r.y1 - r.y0);
    }
    double cell = std::max({(double)tol, sizeSum / (2.0 * B.size()), 1e-3});
    while (((hx - lx) / cell + 1) * ((hy - ly) / cell + 1) > 4.0 * B.size() + 64) cell *= 1.5;
    const int nx = (int)((hx - lx) / cell) + 1, ny = (int)((hy - ly) / cell) + 1;
    auto cx = [&](float x) { return std::clamp((int)((x - lx) / cell), 0, nx - 1); };
    auto cy = [&](float y) { return std::clamp((int)((y - ly) / cell), 0, ny - 1); };
    std::vector<uint32_t> start((size_t)nx * ny + 1, 0), items, big;
    for (int pass = 0; pass < 2; ++pass) {
        if (pass == 1) {
            for (size_t i = 1; i < start.size(); ++i) start[i] += start[i - 1];
            items.resize(start.back());
        }
        for (uint32_t j = 0; j < B.size(); ++j) {
            const Rect& r = B[j];
            const int x0 = cx(r.x0 - tol), x1 = cx(r.x1 + tol), y0 = cy(r.y0 - tol), y1 = cy(r.y1 + tol);
            if ((size_t)(x1 - x0 + 1) * (y1 - y0 + 1) > 64) {
                if (pass == 0) big.push_back(j);
                continue;
            }
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) {
                    const size_t c = (size_t)y * nx + x;
                    if (pass == 0) ++start[c + 1];
                    else items[start[c]++] = j;
                }
        }
    }
    for (size_t i = start.size() - 1; i > 0; --i) start[i] = start[i - 1];
    start[0] = 0;
    std::vector<uint32_t> seen(B.size(), UINT32_MAX);
    for (uint32_t i = 0; i < A.size(); ++i) {
        const Rect& a = A[i];
        for (uint32_t j : big)
            if (overlaps(a, B[j], tol)) pair(i, j);
        for (int y = cy(a.y0); y <= cy(a.y1); ++y)
            for (int x = cx(a.x0); x <= cx(a.x1); ++x) {
                const size_t c = (size_t)y * nx + x;
                for (uint32_t q = start[c]; q < start[c + 1]; ++q) {
                    const uint32_t j = items[q];
                    if (seen[j] == i) continue;
                    seen[j] = i;
                    if (overlaps(a, B[j], tol)) pair(i, j);
                }
            }
    }
}

// Findings of one kind that continue through neighbouring layers, joined.
struct Track {
    int k0 = INT_MAX, k1 = -1, layers = 0;
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
    double area = 0, extent = 0;     // Σ area (mm²); Σ aux × layer height (thin walls: their side area)
    double sx = 0, sy = 0, sw = 0;   // area-weighted centre
    float worst = 0;                 // smallest value (or largest, see tracksOf)
    int worstK = 0;
    float wx = 0, wy = 0;
    float bigArea = -1;              // the layer where it is largest
    int bigK = 0;
    float maxAux = 0;
    std::vector<float> values;
    std::vector<uint32_t> tris;

    float median() {
        if (values.empty()) return worst;
        std::nth_element(values.begin(), values.begin() + values.size() / 2, values.end());
        return values[values.size() / 2];
    }
};

// Joins the findings of `kind` whose boxes overlap (grown by `tol`) within `maxGap` layers.
// `similar` may refuse a join. The worst value is the smallest, or the largest with `worstIsMax`.
template <typename Similar>
std::vector<Track> tracksOf(const PrintReport& rep, uint8_t kind, float tol, int maxGap, bool sameLayer, bool worstIsMax, Similar&& similar) {
    const int nL = (int)rep.layers.size();
    std::vector<std::vector<uint32_t>> idx(nL);  // per layer: the items of this kind
    std::vector<std::vector<Rect>> rects(nL);
    std::vector<uint32_t> base(nL + 1, 0);
    for (int k = 0; k < nL; ++k) {
        base[k + 1] = base[k];
        const auto& items = rep.layers[k].items;
        for (uint32_t i = 0; i < items.size(); ++i) {
            if (items[i].kind != kind) continue;
            idx[k].push_back(i);
            rects[k].push_back({items[i].x0, items[i].y0, items[i].x1, items[i].y1});
            ++base[k + 1];
        }
    }
    const size_t n = base[nL];
    if (n == 0) return {};
    UnionFind uf(n);
    for (int k = 0; k < nL; ++k) {
        for (int j = sameLayer ? 0 : 1; j <= maxGap && k - j >= 0; ++j) {
            const int kb = k - j;
            overlapping(rects[k], rects[kb], tol, [&](size_t a, size_t b) {
                if (j == 0 && a <= b) return;
                const LayerFinding& fa = rep.layers[k].items[idx[k][a]];
                const LayerFinding& fb = rep.layers[kb].items[idx[kb][b]];
                if (!similar(fa, fb)) return;
                uf.unite((int)(base[k] + a), (int)(base[kb] + b));
            });
        }
    }
    std::vector<int> trackOf(n, -1);
    std::vector<Track> tracks;
    for (int k = 0; k < nL; ++k) {
        const double h = rep.layerH[k];
        for (size_t a = 0; a < idx[k].size(); ++a) {
            const int root = uf.find((int)(base[k] + a));
            if (trackOf[root] < 0) {
                trackOf[root] = (int)tracks.size();
                tracks.emplace_back();
            }
            Track& t = tracks[trackOf[root]];
            const LayerFindings& lf = rep.layers[k];
            const LayerFinding& f = lf.items[idx[k][a]];
            if (k > t.k1) ++t.layers;  // layers come in order
            t.k0 = std::min(t.k0, k);
            t.k1 = std::max(t.k1, k);
            t.x0 = std::min(t.x0, f.x0);
            t.y0 = std::min(t.y0, f.y0);
            t.x1 = std::max(t.x1, f.x1);
            t.y1 = std::max(t.y1, f.y1);
            t.area += f.area;
            t.extent += f.aux * h;
            const double wgt = std::max(1e-6f, f.area);
            t.sx += wgt * f.x;
            t.sy += wgt * f.y;
            t.sw += wgt;
            const bool worse = t.values.empty() || (worstIsMax ? f.value > t.worst : f.value < t.worst);
            if (worse) {
                t.worst = f.value;
                t.worstK = k;
                t.wx = f.x;
                t.wy = f.y;
            }
            if (f.area > t.bigArea) {
                t.bigArea = f.area;
                t.bigK = k;
            }
            t.maxAux = std::max(t.maxAux, f.aux);
            t.values.push_back(f.value);
            t.tris.insert(t.tris.end(), lf.triangles.begin() + f.triBegin, lf.triangles.begin() + f.triBegin + f.triCount);
        }
    }
    return tracks;
}

// Keeps at most `cap` triangles, spread evenly over the list.
std::shared_ptr<const std::vector<uint32_t>> capped(std::vector<uint32_t> t, int cap) {
    std::sort(t.begin(), t.end());
    t.erase(std::unique(t.begin(), t.end()), t.end());
    if (cap > 0 && t.size() > (size_t)cap) {
        std::vector<uint32_t> keep;
        keep.reserve(cap);
        const double stride = (double)t.size() / cap;
        for (int i = 0; i < cap; ++i) keep.push_back(t[(size_t)(i * stride)]);
        t.swap(keep);
    }
    return std::make_shared<const std::vector<uint32_t>>(std::move(t));
}

// Display order within a severity.
int kindOrder(CheckKind k) {
    static const CheckKind order[] = {CheckKind::BuildVolume, CheckKind::LayerSettings, CheckKind::Island, CheckKind::ThinPlate,
                                      CheckKind::ThinWall, CheckKind::SmallDetail, CheckKind::SmallHole, CheckKind::Stability,
                                      CheckKind::Overhang, CheckKind::Bridge, CheckKind::Warping, CheckKind::Mesh, CheckKind::NoPrinter};
    for (int i = 0; i < (int)(sizeof(order) / sizeof(order[0])); ++i)
        if (order[i] == k) return i;
    return 99;
}

// Triangles picked for an issue by place and facing: centroid inside (or, with `outside`,
// outside) the box, normal z between nzLo and nzHi.
struct Select {
    size_t issue;
    Box3 box;
    float nzLo = -1, nzHi = 1;
    bool outside = false;
};

}  // namespace

CheckReport checkPrintability(const Model& m, const CheckOptions& o, Progress progress) {
    CheckReport r;
    const PrintSettings& user = o.print;
    auto included = [&](size_t part) { return user.parts.empty() || (part < user.parts.size() && user.parts[part]); };
    Box3 bb;
    double volume = 0, surface = 0;
    Vec3 com(0, 0, 0);
    for (size_t i = 0; i < m.parts.size(); ++i) {
        if (!included(i) || !m.parts[i].bounds.valid()) continue;
        const Part& p = m.parts[i];
        bb.expand(p.bounds);
        const double v = std::fabs(p.volume);
        volume += v;
        surface += p.area;
        com += p.centroid * (float)v;
    }
    if (!bb.valid() || m.triangleCount() == 0) return r;
    com = volume > 0 ? com / (float)volume : bb.center();

    const float d = std::max(0.05f, o.nozzle);
    const float w = std::max(0.05f, user.outerWidth);  // the line width walls are printed with
    const float h = std::max(0.02f, user.layerHeight);
    const double H = bb.max.z - bb.min.z;
    r.bedZ = bb.min.z;
    r.height = H;
    r.centerOfMass = com;
    r.surfaceArea = surface;

    // Slice once, recording findings. Supports are only where they would go (no support material is
    // worked out), at the material's overhang angle.
    PrintSettings s = user;
    s.supports = s.treeSupports = false;
    s.supportAngle = std::clamp(90.f - o.overhangAngle, 1.f, 89.f);
    const float holeTip = std::max(2.f, 2 * w + 0.01f);
    PrintReport rep;
    rep.params.thinWidth = w;
    rep.params.holeDiameter = holeTip;
    rep.params.detailArea = 4 * w * w;
    rep.params.plateArea = 2.f;
    rep.params.geometryOnly = true;
    const PrintEstimate e = estimatePrint(m, s, progress.sub(0.f, 0.85f), &rep);
    r.layers = e.layers;
    r.cell = rep.cell;
    r.overhangArea = e.supportAreaMm2;
    const float c = (float)rep.cell;
    auto layerBottom = [&](int k) { return (float)(rep.layerZ[k] - 0.5 * rep.layerH[k]); };
    auto layerTop = [&](int k) { return (float)(rep.layerZ[k] + 0.5 * rep.layerH[k]); };

    std::vector<CheckIssue> issues;
    std::vector<Select> selects;            // issues whose triangles are picked by place
    std::vector<std::vector<uint32_t>> exact;  // per issue: triangles known from the slices
    auto add = [&](CheckIssue is, std::vector<uint32_t> tris = {}) {
        issues.push_back(std::move(is));
        exact.push_back(std::move(tris));
        return issues.size() - 1;
    };
    auto trackIssue = [&](CheckKind kind, Severity sev, const Track& t, float z) {
        CheckIssue is;
        is.kind = kind;
        is.severity = sev;
        is.located = true;
        is.position = Vec3(t.wx, t.wy, z);
        is.box.expand(Vec3(t.x0, t.y0, layerBottom(t.k0)));
        is.box.expand(Vec3(t.x1, t.y1, layerTop(t.k1)));
        is.size = (float)t.area;
        return is;
    };
    auto centre = [&](const Track& t) { return t.sw > 0 ? Vec3((float)(t.sx / t.sw), (float)(t.sy / t.sw), 0) : Vec3(t.wx, t.wy, 0); };
    auto noFilter = [](const LayerFinding&, const LayerFinding&) { return true; };
    for (int k = 0; k < (int)CheckKind::Count; ++k)
        if (k != (int)CheckKind::NoPrinter && k != (int)CheckKind::BuildVolume && k != (int)CheckKind::Mesh) r.checked |= 1u << k;

    // ---- thin walls: the same wall continues through the layers; a sharp corner gives only a
    // short thin stretch and is left out. Under half a line width the classic wall generators
    // leave a wall out (Arachne prints it as one line much wider than drawn): critical. Under
    // one line width it is printed as a single thin line at best: a warning.
    const float minLength = std::max(1.f, 2 * w);
    const float dropWidth = 0.5f * w;
    for (Track& t : tracksOf(rep, LayerFinding::kThin, std::max(c, 0.5f * w), 2, false, false, noFilter)) {
        if (t.layers < 2 || t.maxAux < minLength) continue;
        const bool critical = t.worst < dropWidth;
        CheckIssue is = trackIssue(CheckKind::ThinWall, critical ? Severity::Critical : Severity::Warning, t, (float)rep.layerZ[t.worstK]);
        is.value = t.worst;
        is.limit = critical ? dropWidth : w;
        is.extra = t.maxAux;
        is.size = (float)t.extent;
        add(is, std::move(t.tris));
    }

    // ---- small details: whole contours smaller than (2 lines)².
    for (Track& t : tracksOf(rep, LayerFinding::kDetail, std::max(c, 0.5f * w), 2, false, false, noFilter)) {
        if (t.layers < 2) continue;
        const float width = t.median();
        CheckIssue is = trackIssue(CheckKind::SmallDetail, Severity::Warning, t, (float)rep.layerZ[t.worstK]);
        const Vec3 cc = centre(t);
        is.position = Vec3(cc.x, cc.y, 0.5f * (layerBottom(t.k0) + layerTop(t.k1)));
        is.value = width;
        if (width < dropWidth) {
            is.severity = Severity::Critical;
            is.limit = dropWidth;
        } else if (width < w) {
            is.limit = w;
        } else if (t.layers >= 3) {
            // A pin or spike under two lines wide prints, but weak: a tip.
            is.severity = Severity::Tip;
            is.variant = 1;
            is.limit = 2 * w;
        } else {
            continue;
        }
        is.size = (float)(t.area * h);
        add(is, std::move(t.tris));
    }

    // ---- small round holes, followed up through the layers (a hole keeps its size).
    auto sameHole = [&](const LayerFinding& a, const LayerFinding& b) {
        return std::fabs(a.value - b.value) <= 0.25f * std::max(a.value, b.value) + 0.5f * c;
    };
    for (Track& t : tracksOf(rep, LayerFinding::kHole, 0.05f, 2, false, false, sameHole)) {
        if (t.layers < 2) continue;
        const float dia = t.median();  // a countersink or the tip of a cone doesn't decide
        Severity sev;
        float limit;
        if (dia < w) {
            sev = Severity::Critical;
            limit = w;
        } else if (dia < 2 * w) {
            sev = Severity::Warning;
            limit = 2 * w;
        } else if (dia < holeTip) {
            sev = Severity::Tip;
            limit = holeTip;
        } else {
            continue;
        }
        CheckIssue is = trackIssue(CheckKind::SmallHole, sev, t, 0);
        const Vec3 cc = centre(t);
        is.position = Vec3(cc.x, cc.y, 0.5f * (layerBottom(t.k0) + layerTop(t.k1)));
        is.value = dia;
        is.limit = limit;
        is.extra = t.worst;
        is.size = (float)(kPi * dia * (layerTop(t.k1) - layerBottom(t.k0)));
        add(is, std::move(t.tris));
    }

    // ---- thinner than a layer (the slicer skips it) and one layer thick (weak).
    for (Track& t : tracksOf(rep, LayerFinding::kVanish, 0.1f, 0, true, true, noFilter)) {
        if (t.area < std::max(0.5f, w * w)) continue;
        CheckIssue is = trackIssue(CheckKind::ThinPlate, Severity::Critical, t, 0);
        const Vec3 cc = centre(t);
        float zs = 0;
        for (uint32_t tri : t.tris) zs += (m.vertex(m.indices[3 * tri]).z + m.vertex(m.indices[3 * tri + 1]).z + m.vertex(m.indices[3 * tri + 2]).z) / 3.f;
        is.position = Vec3(cc.x, cc.y, t.tris.empty() ? (float)rep.layerZ[t.k0] : zs / t.tris.size());
        is.normal = Vec3(0, 0, 1);
        is.oriented = true;
        is.value = std::min(t.worst, h);
        is.limit = h;
        is.box = Box3();
        for (uint32_t tri : t.tris)
            for (int q = 0; q < 3; ++q) is.box.expand(m.vertex(m.indices[3 * tri + q]));
        add(is, std::move(t.tris));
    }
    for (Track& t : tracksOf(rep, LayerFinding::kPlate, std::max(c, 0.25f), 1, false, false, noFilter)) {
        if (t.bigArea < rep.params.plateArea) continue;
        CheckIssue is = trackIssue(CheckKind::ThinPlate, Severity::Warning, t, (float)rep.layerZ[t.bigK]);
        const Vec3 cc = centre(t);
        is.position.x = cc.x;
        is.position.y = cc.y;
        is.normal = Vec3(0, 0, -1);
        is.oriented = true;
        is.variant = 1;
        is.value = (float)rep.layerH[t.bigK];
        is.limit = 2 * is.value;
        const size_t at = add(is);
        Select sel{at, issues[at].box, -1, 1, false};
        sel.box.min = sel.box.min - Vec3(c, c, h);
        sel.box.max = sel.box.max + Vec3(c, c, h);
        sel.nzLo = -1;
        sel.nzHi = 1;
        selects.push_back(sel);
    }

    // ---- islands: something starts in mid-air.
    for (Track& t : tracksOf(rep, LayerFinding::kIsland, std::max(2 * c, 0.5f), 2, false, false, noFilter)) {
        if (t.bigArea < 0.1f) continue;
        CheckIssue is = trackIssue(CheckKind::Island, o.supports ? Severity::Tip : Severity::Critical, t, layerBottom(t.k0));
        const Vec3 cc = centre(t);
        is.position.x = cc.x;
        is.position.y = cc.y;
        is.normal = Vec3(0, 0, -1);
        is.oriented = true;
        is.value = t.bigArea;
        is.extra = (float)(layerBottom(t.k0) - bb.min.z);
        const size_t at = add(is);
        Select sel{at, issues[at].box, -1, -0.2f, false};
        sel.box.min = sel.box.min - Vec3(c, c, h);
        sel.box.max = Vec3(sel.box.max.x + c, sel.box.max.y + c, layerBottom(t.k0) + 2 * h);
        selects.push_back(sel);
    }

    // ---- overhangs (held on one side) and bridges (held on both).
    const float overhangWarn = (float)std::max(10.0, std::min(200.0, 0.05 * surface));
    const float overhangTip = std::max(5.f, 0.25f * overhangWarn);
    const float overhangNz = -std::sin((std::clamp(o.overhangAngle, 5.f, 85.f) - 5.f) * kPi / 180.f);
    for (Track& t : tracksOf(rep, LayerFinding::kOverhang, std::max(2 * c, 0.5f), 2, true, true, noFilter)) {
        Severity sev;
        if (t.area >= overhangWarn) sev = o.supports ? Severity::Tip : Severity::Warning;
        else if (!o.supports && t.area >= overhangTip) sev = Severity::Tip;
        else continue;
        CheckIssue is = trackIssue(CheckKind::Overhang, sev, t, (float)rep.layerZ[t.bigK]);
        const Vec3 cc = centre(t);
        is.position.x = cc.x;
        is.position.y = cc.y;
        is.normal = Vec3(0, 0, -1);
        is.oriented = true;
        is.value = (float)t.area;
        is.limit = o.overhangAngle;
        is.extra = t.worst;
        const size_t at = add(is);
        Select sel{at, issues[at].box, -1, overhangNz, false};
        sel.box.min = sel.box.min - Vec3(c, c, h);
        sel.box.max = sel.box.max + Vec3(c, c, h);
        selects.push_back(sel);
    }
    const float bridgeTip = 5 * std::max(0.2f, o.bridgeFactor), bridgeWarn = 10 * std::max(0.2f, o.bridgeFactor);
    for (Track& t : tracksOf(rep, LayerFinding::kBridge, std::max(c, 0.25f), 2, false, true, noFilter)) {
        if (t.worst <= bridgeTip) continue;
        CheckIssue is = trackIssue(CheckKind::Bridge, t.worst > bridgeWarn ? Severity::Warning : Severity::Tip, t, (float)rep.layerZ[t.worstK]);
        const Vec3 cc = centre(t);
        is.position.x = cc.x;
        is.position.y = cc.y;
        is.normal = Vec3(0, 0, -1);
        is.oriented = true;
        is.value = t.worst;
        is.limit = t.worst > bridgeWarn ? bridgeWarn : bridgeTip;
        const size_t at = add(is);
        Select sel{at, issues[at].box, -1, -0.9f, false};
        sel.box.min = sel.box.min - Vec3(c, c, h);
        sel.box.max = sel.box.max + Vec3(c, c, h);
        selects.push_back(sel);
    }

    // ---- what stands on the bed: stability and warping.
    const std::vector<Vec2>& hull = rep.footprint;
    double hullW = 0, hullD = 0;
    Vec3 hullC(bb.center().x, bb.center().y, (float)bb.min.z);
    if (hull.size() >= 3) {
        hullW = 1e30;
        for (size_t i = 0; i < hull.size(); ++i) {
            const Vec2& a = hull[i];
            const Vec2& b = hull[(i + 1) % hull.size()];
            const double ex = b.x - a.x, ey = b.y - a.y, el = std::sqrt(ex * ex + ey * ey);
            if (el < 1e-9) continue;
            double far = 0;
            for (const Vec2& q : hull) far = std::max(far, std::fabs((q.x - a.x) * ey - (q.y - a.y) * ex) / el);
            hullW = std::min(hullW, far);
            for (const Vec2& q : hull) hullD = std::max(hullD, (double)std::hypot(q.x - a.x, q.y - a.y));
        }
        if (hullW > 1e29) hullW = 0;
        double ax = 0, ay = 0, a2 = 0;
        for (size_t i = 0; i < hull.size(); ++i) {
            const Vec2& a = hull[i];
            const Vec2& b = hull[(i + 1) % hull.size()];
            const double cr = (double)a.x * b.y - (double)b.x * a.y;
            a2 += cr;
            ax += (a.x + b.x) * cr;
            ay += (a.y + b.y) * cr;
        }
        if (std::fabs(a2) > 1e-9) hullC = Vec3((float)(ax / (3 * a2)), (float)(ay / (3 * a2)), (float)bb.min.z);
    }
    r.contactArea = rep.contactArea;
    r.footprintSize = hullD;
    r.footprintWidth = hullW;
    auto insideHull = [&](float x, float y) {
        if (hull.size() < 3) return false;
        for (size_t i = 0; i < hull.size(); ++i) {
            const Vec2& a = hull[i];
            const Vec2& b = hull[(i + 1) % hull.size()];
            if ((b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x) < 0) return false;  // counter-clockwise hull
        }
        return true;
    };
    auto bottomFaces = [&](size_t at) {
        Select sel{at, Box3(), -1, -0.5f, false};
        sel.box.min = Vec3(bb.min.x - 1, bb.min.y - 1, bb.min.z - 1);
        sel.box.max = Vec3(bb.max.x + 1, bb.max.y + 1, (float)bb.min.z + std::max(user.firstLayerHeight, h) * 0.75f);
        selects.push_back(sel);
    };
    {
        CheckIssue is;
        is.kind = CheckKind::Stability;
        is.located = true;
        is.box = bb;
        is.size = (float)rep.contactArea;
        const double ratio = hullW > 1e-6 ? H / hullW : 1e9;
        const bool outside = !insideHull(com.x, com.y);
        bool found = true;
        if (outside && H > 20) {
            is.severity = Severity::Critical;
            is.variant = 0;
            is.position = com;
            is.value = (float)H;
        } else if (rep.contactArea < 0.01 * surface) {
            is.severity = Severity::Warning;
            is.variant = 2;
            is.position = hullC;
            is.value = (float)rep.contactArea;
            is.limit = (float)(0.01 * surface);
        } else if (ratio > 4) {
            is.severity = Severity::Warning;
            is.variant = 1;
            is.position = Vec3(hullC.x, hullC.y, (float)(bb.min.z + 0.5 * H));
            is.value = (float)H;
            is.limit = (float)hullW;
            is.extra = (float)ratio;
        } else if (ratio > 2.5) {
            is.severity = Severity::Tip;
            is.variant = 3;
            is.position = Vec3(hullC.x, hullC.y, (float)(bb.min.z + 0.5 * H));
            is.value = (float)H;
            is.limit = (float)hullW;
            is.extra = (float)ratio;
        } else {
            found = false;
        }
        if (found) bottomFaces(add(is));
    }
    if (hullD > 0.5 * o.thermalLength) {
        CheckIssue is;
        is.kind = CheckKind::Warping;
        is.severity = hullD > o.thermalLength ? Severity::Warning : Severity::Tip;
        is.located = true;
        is.position = hullC;
        is.box = bb;
        is.value = (float)hullD;
        is.limit = o.thermalLength;
        is.size = (float)rep.contactArea;
        bottomFaces(add(is));
    }

    // ---- the printer's build volume (turning 90° on the bed is allowed; a brim or skirt needs
    // a little room around it).
    const Vec3 sz = bb.size();
    if (o.bedX > 0 && o.bedY > 0 && o.bedZ > 0) {
        r.checked |= 1u << (int)CheckKind::BuildVolume;
        const float X = o.bedX, Y = o.bedY, Z = o.bedZ, margin = 3;
        const bool tall = sz.z > Z;
        const bool straight = sz.x <= X && sz.y <= Y, turned = sz.x <= Y && sz.y <= X;
        const float roomStraight = std::min(X - sz.x, Y - sz.y) * 0.5f, roomTurned = std::min(Y - sz.x, X - sz.y) * 0.5f;
        CheckIssue is;
        is.kind = CheckKind::BuildVolume;
        is.located = is.oriented = true;
        is.box = bb;
        is.size = (float)(sz.x * sz.y);
        // The bed centred under the model, as is or turned.
        auto bedBox = [&](bool turn, float inset) {
            Box3 b;
            const float bx = (turn ? Y : X) * 0.5f - inset, by = (turn ? X : Y) * 0.5f - inset;
            const Vec3 ctr = bb.center();
            b.min = Vec3(ctr.x - bx, ctr.y - by, bb.min.z - 1);
            b.max = Vec3(ctr.x + bx, ctr.y + by, bb.min.z + Z);
            return b;
        };
        // The side that sticks out most (or has least room), for the marker.
        auto worstSide = [&](bool turn) {
            const float ox = sz.x - (turn ? Y : X), oy = sz.y - (turn ? X : Y), oz = sz.z - Z;
            const Vec3 ctr = bb.center();
            if (oz >= ox && oz >= oy && oz > 0) {
                is.position = Vec3(ctr.x, ctr.y, bb.max.z);
                is.normal = Vec3(0, 0, 1);
            } else if (ox >= oy) {
                is.position = Vec3(bb.max.x, ctr.y, ctr.z);
                is.normal = Vec3(1, 0, 0);
            } else {
                is.position = Vec3(ctr.x, bb.max.y, ctr.z);
                is.normal = Vec3(0, 1, 0);
            }
        };
        bool report = true;
        bool turnSel = false;
        float inset = 0;
        if (tall || (!straight && !turned)) {
            is.severity = Severity::Critical;
            is.variant = 0;
            // Turned or not, whichever sticks out less.
            turnSel = (!straight && turned) || std::max(sz.x - Y, sz.y - X) < std::max(sz.x - X, sz.y - Y);
            worstSide(turnSel);
            const float ex = std::max(sz.x, 1e-6f), ey = std::max(sz.y, 1e-6f), ez = std::max(sz.z, 1e-6f);
            is.value = std::min(std::max(std::min(X / ex, Y / ey), std::min(Y / ex, X / ey)), Z / ez);  // uniform scale that fits
        } else if (!straight) {
            is.severity = Severity::Warning;
            is.variant = 1;
            worstSide(false);
            is.value = roomTurned;
        } else if (roomStraight < margin) {
            is.severity = Severity::Warning;
            const bool better = turned && roomTurned >= margin;
            is.variant = better ? 3 : 2;
            worstSide(false);
            is.value = std::max(0.f, roomStraight);
            is.limit = margin;
            inset = margin;
        } else {
            report = false;
        }
        if (report) {
            const size_t at = add(is);
            Select sel{at, bedBox(turnSel, inset), -1, 1, true};
            selects.push_back(sel);
        }
    } else {
        CheckIssue is;
        is.kind = CheckKind::NoPrinter;
        is.severity = Severity::Tip;
        add(is);
    }

    // ---- layer height for the nozzle.
    {
        CheckIssue is;
        is.kind = CheckKind::LayerSettings;
        is.value = h;
        if (h > d) {
            is.severity = Severity::Critical;
            is.variant = 0;
            is.limit = d;
        } else if (h > 0.75f * d) {
            is.severity = Severity::Warning;
            is.variant = 1;
            is.limit = 0.75f * d;
        } else if (h < 0.25f * d) {
            is.severity = Severity::Tip;
            is.variant = 2;
            is.limit = 0.25f * d;
        }
        if (is.limit > 0) add(is);
    }

    // ---- the mesh itself.
    if (o.openEdges >= 0) {
        r.checked |= 1u << (int)CheckKind::Mesh;
        if (o.openEdges > 0 || o.nonManifoldEdges > 0) {
            CheckIssue is;
            is.kind = CheckKind::Mesh;
            is.severity = Severity::Warning;
            is.variant = o.openEdges > 0 ? 0 : 1;
            is.value = (float)(o.openEdges > 0 ? o.openEdges : o.nonManifoldEdges);
            add(is);
        }
    }
    progress.report(0.88f);

    // ---- triangles for the issues found from the raster: one pass over the model.
    if (!selects.empty()) {
        // Coarse grid of the selections' boxes so each triangle looks at a few.
        const int G = 16;
        Box3 gb = bb;
        gb.min = gb.min - Vec3(1, 1, 1);
        gb.max = gb.max + Vec3(1, 1, 1);
        const Vec3 gs = gb.size();
        auto cell = [&](float v, int axis) { return std::clamp((int)((v - gb.min[axis]) / std::max(gs[axis], 1e-6f) * G), 0, G - 1); };
        std::vector<std::vector<uint32_t>> grid((size_t)G * G * G);
        std::vector<uint32_t> everywhere;  // "outside" selections
        for (uint32_t si = 0; si < selects.size(); ++si) {
            const Select& sel = selects[si];
            if (sel.outside) {
                everywhere.push_back(si);
                continue;
            }
            for (int z = cell(sel.box.min.z, 2); z <= cell(sel.box.max.z, 2); ++z)
                for (int y = cell(sel.box.min.y, 1); y <= cell(sel.box.max.y, 1); ++y)
                    for (int x = cell(sel.box.min.x, 0); x <= cell(sel.box.max.x, 0); ++x) grid[((size_t)z * G + y) * G + x].push_back(si);
        }
        const unsigned threads = workerCount();
        std::vector<std::vector<std::vector<uint32_t>>> picked(threads, std::vector<std::vector<uint32_t>>(selects.size()));
        parallelFor(m.triangleCount(), 20000, [&](size_t b, size_t e, unsigned ti) {
            auto& mine = picked[ti];
            for (size_t q = b; q < e; ++q) {
                const uint32_t t = (uint32_t)q;
                const uint16_t part = m.partIds[m.indices[3 * t]];
                if (!included(part)) continue;
                const Vec3 A = m.vertex(m.indices[3 * t]), B = m.vertex(m.indices[3 * t + 1]), C = m.vertex(m.indices[3 * t + 2]);
                const Vec3 ctr = (A + B + C) / 3.f;
                Vec3 n = cross(B - A, C - A);
                const float nl = length(n);
                if (nl < 1e-12f) continue;
                n = n / nl;
                if (m.parts[part].volume < 0) n = -n;
                auto test = [&](uint32_t si) {
                    const Select& sel = selects[si];
                    if (n.z < sel.nzLo || n.z > sel.nzHi) return;
                    const Box3& bx = sel.box;
                    const bool in = ctr.x >= bx.min.x && ctr.x <= bx.max.x && ctr.y >= bx.min.y && ctr.y <= bx.max.y && ctr.z >= bx.min.z &&
                                    ctr.z <= bx.max.z;
                    if (in != sel.outside) mine[si].push_back(t);
                };
                for (uint32_t si : grid[((size_t)cell(ctr.z, 2) * G + cell(ctr.y, 1)) * G + cell(ctr.x, 0)]) test(si);
                for (uint32_t si : everywhere) test(si);
            }
        });
        for (uint32_t si = 0; si < selects.size(); ++si) {
            auto& dst = exact[selects[si].issue];
            for (unsigned ti = 0; ti < threads; ++ti) dst.insert(dst.end(), picked[ti][si].begin(), picked[ti][si].end());
        }
    }
    progress.report(0.95f);

    // ---- triangles, part and order.
    for (size_t i = 0; i < issues.size(); ++i) {
        CheckIssue& is = issues[i];
        is.triangles = capped(std::move(exact[i]), o.maxTriangles);
        if (m.parts.size() > 1 && !is.triangles->empty()) {
            std::vector<uint32_t> votes(m.parts.size(), 0);
            for (uint32_t t : *is.triangles) ++votes[m.partIds[m.indices[3 * t]]];
            is.part = (int)(std::max_element(votes.begin(), votes.end()) - votes.begin());
        } else if (m.parts.size() == 1) {
            is.part = 0;
        }
    }
    auto before = [](const CheckIssue& a, const CheckIssue& b) {
        if (a.severity != b.severity) return a.severity < b.severity;
        if (a.kind != b.kind) return kindOrder(a.kind) < kindOrder(b.kind);
        return a.size > b.size;
    };
    std::stable_sort(issues.begin(), issues.end(), before);

    // Many tips of one kind become one entry ("12 small holes"); every kind keeps at most a dozen
    // entries per severity, and the list at most maxIssues.
    std::vector<CheckIssue> list;
    for (size_t i = 0; i < issues.size();) {
        size_t j = i;
        while (j < issues.size() && issues[j].kind == issues[i].kind && issues[j].severity == issues[i].severity) ++j;
        const size_t n = j - i;
        if (issues[i].severity == Severity::Tip && n > 3 && issues[i].located) {
            CheckIssue g = issues[i];
            std::vector<uint32_t> all;
            Vec3 sum(0, 0, 0);
            float lo = g.value, hi = g.value;
            g.count = 0;
            g.size = 0;
            for (size_t q = i; q < j; ++q) {
                const CheckIssue& is = issues[q];
                g.count += is.count;
                g.size += is.size;
                g.box.expand(is.box);
                sum += is.position;
                lo = std::min(lo, is.value);
                hi = std::max(hi, is.value);
                all.insert(all.end(), is.triangles->begin(), is.triangles->end());
                if (is.part != g.part) g.part = -1;
            }
            g.value = lo;
            g.extra = hi;
            g.position = sum / (float)n;
            g.oriented = false;
            g.triangles = capped(std::move(all), o.maxTriangles);
            list.push_back(std::move(g));
        } else {
            const size_t keep = std::min<size_t>(n, 12);
            for (size_t q = i; q < i + keep; ++q) list.push_back(std::move(issues[q]));
            r.dropped += (int)(n - keep);
        }
        i = j;
    }
    if ((int)list.size() > o.maxIssues) {
        r.dropped += (int)list.size() - o.maxIssues;
        list.resize(o.maxIssues);
    }
    r.issues = std::move(list);
    progress.report(1.f);
    return r;
}

}  // namespace fsv
