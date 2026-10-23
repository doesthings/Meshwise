#include "mesh_repair.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <numeric>
#include <queue>
#include <thread>
#include <unordered_map>
#include <utility>

#include "parallel.h"

namespace fsv {

namespace {

constexpr uint32_t kNone = 0xFFFFFFFFu;
constexpr uint32_t kCentre = 0xFFFFFFFEu;  // a patch corner at the hole's centre (added later)
constexpr size_t kMaxSpotsPerKind = kRepairMaxSpotsPerKind;
constexpr uint32_t kSmallHoleEdges = 100;     // holes with at most this many edges are filled...
constexpr float kSmallHolePerimeter = 0.05f;  // ...and so are holes shorter than this share of the part diagonal
constexpr size_t kLiepaMaxEdges = 200;        // non-planar holes up to this size get the minimum-dihedral patch
constexpr size_t kEarClipMaxEdges = 5000;     // planar holes up to this size are ear-clipped in their plane
constexpr uint32_t kLooseFaces = 25;          // open pieces with fewer faces are debris...
constexpr double kDebrisArea = 0.005;         // ...and so are pieces this small next to the part's largest
constexpr double kDebrisVolume = 1e-4;
constexpr float kCrackShare = 0.25f;          // cracks are snapped shut when narrower than this share of the edges there

// Face flags.
enum : uint8_t {
    kDead = 1,      // removed
    kNew = 2,       // added by the repair (hole patches)
    kFlipped = 4,   // wound the other way than in the input
    kModified = 8,  // a corner moved, or the face was split
    kInert = 16,    // unusable (non-finite or repeated corners): kept as it is, ignored by topology
    kMark = 32,     // scratch marker within one step
};

struct UnionFind {
    std::vector<uint32_t> p;
    explicit UnionFind(size_t n = 0) : p(n) { std::iota(p.begin(), p.end(), 0u); }
    uint32_t find(uint32_t x) {
        while (p[x] != x) {
            p[x] = p[p[x]];
            x = p[x];
        }
        return x;
    }
    // The smaller root wins, so the result does not depend on the order of calls.
    void unite(uint32_t a, uint32_t b) {
        a = find(a);
        b = find(b);
        if (a == b) return;
        if (a < b) p[b] = a;
        else p[a] = b;
    }
};

// Runs fn(begin, end, thread) over [0, n) on the worker threads. The calling thread reports
// progress and notices cancellation; the others stop at their next chunk.
template <typename F>
void parallelChunks(size_t n, size_t minPerThread, Progress& prog, F&& fn) {
    std::atomic<bool> cancelled{false};
    parallelFor(n, minPerThread, [&](size_t b, size_t e, unsigned t) {
        const size_t step = 8192;
        for (size_t s = b; s < e; s += step) {
            if (cancelled.load(std::memory_order_relaxed)) return;
            fn(s, std::min(e, s + step), t);
            if (t == 0) {
                try {
                    prog.report((float)(std::min(e, s + step) - b) / (float)(e - b));
                } catch (const CancelledError&) {
                    cancelled = true;
                }
            }
        }
    });
    if (cancelled) throw CancelledError();
}

inline int cornerOf(const uint32_t* t, uint32_t v) { return t[0] == v ? 0 : t[1] == v ? 1 : t[2] == v ? 2 : -1; }

// +1 when face t runs a -> b, -1 when it runs b -> a, 0 when it has no edge a-b.
inline int edgeDir(const uint32_t* t, uint32_t a, uint32_t b) {
    int j = cornerOf(t, a);
    if (j < 0) return 0;
    if (t[(j + 1) % 3] == b) return 1;
    if (t[(j + 2) % 3] == b) return -1;
    return 0;
}

inline Vec3 triNormal(const Vec3& a, const Vec3& b, const Vec3& c) { return cross(b - a, c - a); }

// |(b - a) x (c - a)|^2 in double precision.
inline double cross2(const Vec3& a, const Vec3& b, const Vec3& c) {
    double ux = (double)b.x - a.x, uy = (double)b.y - a.y, uz = (double)b.z - a.z;
    double vx = (double)c.x - a.x, vy = (double)c.y - a.y, vz = (double)c.z - a.z;
    double x = uy * vz - uz * vy, y = uz * vx - ux * vz, z = ux * vy - uy * vx;
    return x * x + y * y + z * z;
}

struct Loop {
    std::vector<uint32_t> v;      // vertices in patch order: the patch runs v[i] -> v[i + 1]
    std::vector<uint32_t> owner;  // the face across edge v[i] -> v[i + 1]
    float perimeter = 0;
    bool large = false;
    bool filled = false;
};

struct Piece {  // a removed (or removable) loose piece
    Box3 box;
    uint32_t faces = 0;
    bool removed = false;
};

// One part being repaired: an indexed mesh over the part's welded positions.
struct Work {
    uint32_t part = 0, firstTri = 0, triCount = 0, posBase = 0, inputVerts = 0;
    float diag = 1.f;
    std::vector<Vec3> P;           // positions (input welded positions, then added vertices)
    std::vector<uint32_t> origin;  // P[inputVerts + i] was copied from vertex origin[i]
    std::vector<uint32_t> fwd;     // where a merged vertex went (fwd[v] == v while it stays)
    std::vector<uint32_t> T;       // 3 per face
    std::vector<uint32_t> src;     // input triangle (global index) each face comes from
    std::vector<uint8_t> flags;
    // Vertex -> faces, and per face edge k (corner k to k + 1): face count and the other face.
    std::vector<uint32_t> starOff, star;
    std::vector<uint8_t> cnt;
    std::vector<uint32_t> nb;
    bool starDirty = true, edgesDirty = true;
    std::vector<uint8_t> bfsFlip;  // orientation decisions not applied (Normals off)
    uint32_t found[kRepairKindCount] = {}, fixed[kRepairKindCount] = {};
    std::vector<uint32_t> affected[kRepairKindCount];  // input triangles involved, per kind
    std::vector<Loop> loops;
    std::vector<Piece> pieces;
    bool splits = false;    // vertices were split (cannot keep the CAD vertex layout)
    bool fallback = false;  // the repair would empty the part: it stays as it was
    bool watertight = false;
    uint64_t openEdges = 0, nonManifoldEdges = 0, flippedEdges = 0;
    uint32_t shells = 0;

    size_t faceCount() const { return src.size(); }
    bool alive(size_t f) const { return !(flags[f] & (kDead | kInert)); }
    void dirty() { starDirty = edgesDirty = true; }
    uint32_t addVertex(const Vec3& p, uint32_t from) {
        P.push_back(p);
        origin.push_back(from);
        fwd.push_back((uint32_t)fwd.size());
        return (uint32_t)P.size() - 1;
    }
    uint32_t addFace(uint32_t a, uint32_t b, uint32_t c, uint32_t from, uint8_t fl) {
        T.insert(T.end(), {a, b, c});
        src.push_back(from);
        flags.push_back(fl);
        dirty();
        return (uint32_t)src.size() - 1;
    }
    uint32_t resolve(uint32_t v) {
        uint32_t r = v;
        while (fwd[r] != r) r = fwd[r];
        while (fwd[v] != r) {
            uint32_t n = fwd[v];
            fwd[v] = r;
            v = n;
        }
        return r;
    }
    void kill(uint32_t f) {
        flags[f] |= kDead;
        dirty();
    }
    void flip(uint32_t f) {
        std::swap(T[3 * f + 1], T[3 * f + 2]);
        flags[f] ^= kFlipped;
        dirty();
    }
    // Input triangle of face f, or kNone for faces the repair added.
    uint32_t inputOf(uint32_t f) const { return (flags[f] & kNew) ? kNone : src[f]; }
    void note(RepairKind k, uint32_t f) {
        uint32_t s = inputOf(f);
        if (s != kNone) affected[(int)k].push_back(s);
    }
};

// ---------------------------------------------------------------- topology helpers

void buildStar(Work& w) {
    if (!w.starDirty) return;
    const size_t nv = w.P.size(), nf = w.faceCount();
    w.starOff.assign(nv + 1, 0);
    for (size_t f = 0; f < nf; ++f) {
        if (!w.alive(f)) continue;
        for (int k = 0; k < 3; ++k) w.starOff[w.T[3 * f + k] + 1]++;
    }
    for (size_t i = 0; i < nv; ++i) w.starOff[i + 1] += w.starOff[i];
    w.star.resize(w.starOff[nv]);
    std::vector<uint32_t> fill(w.starOff.begin(), w.starOff.end() - 1);
    for (size_t f = 0; f < nf; ++f) {
        if (!w.alive(f)) continue;
        for (int k = 0; k < 3; ++k) w.star[fill[w.T[3 * f + k]]++] = (uint32_t)f;
    }
    w.starDirty = false;
}

// True when a live face already has the edge a-b (a new face there would make it non-manifold).
bool hasEdge(const Work& w, uint32_t a, uint32_t b) {
    if (a >= w.starOff.size() - 1) return false;
    for (uint32_t s = w.starOff[a]; s < w.starOff[a + 1]; ++s) {
        uint32_t g = w.star[s];
        if (w.alive(g) && cornerOf(&w.T[3 * g], b) >= 0) return true;
    }
    return false;
}

bool sharesFace(const Work& w, uint32_t a, uint32_t b) { return hasEdge(w, a, b); }

struct EdgeStats {
    uint64_t open = 0, nonManifold = 0, flipped = 0;
};

// Counts the faces on every edge and finds each face's neighbour across manifold edges.
EdgeStats edgePass(Work& w, Progress prog) {
    EdgeStats st;
    buildStar(w);
    const size_t nf = w.faceCount();
    if (!w.edgesDirty) {
        for (size_t f = 0; f < nf; ++f) {
            if (!w.alive(f)) continue;
            for (int k = 0; k < 3; ++k) {
                uint8_t c = w.cnt[3 * f + k];
                // Counted once, from the lowest face on the edge.
                uint32_t a = w.T[3 * f + k], b = w.T[3 * f + (k + 1) % 3];
                if (c == 1) st.open++;
                else if (c == 2) {
                    uint32_t g = w.nb[3 * f + k];
                    if (g > f && edgeDir(&w.T[3 * g], a, b) == 1) st.flipped++;
                } else {
                    bool lowest = true;
                    for (uint32_t s = w.starOff[a]; s < w.starOff[a + 1] && lowest; ++s) {
                        uint32_t g = w.star[s];
                        if (g < f && edgeDir(&w.T[3 * g], a, b) != 0) lowest = false;
                    }
                    if (lowest) st.nonManifold++;
                }
            }
        }
        return st;
    }
    w.cnt.assign(3 * nf, 0);
    w.nb.assign(3 * nf, kNone);
    const unsigned threads = workerCount();
    std::vector<EdgeStats> local(threads);
    parallelChunks(nf, 4096, prog, [&](size_t b0, size_t b1, unsigned t) {
        EdgeStats& L = local[t];
        for (size_t f = b0; f < b1; ++f) {
            if (!w.alive(f)) continue;
            for (int k = 0; k < 3; ++k) {
                const uint32_t a = w.T[3 * f + k], b = w.T[3 * f + (k + 1) % 3];
                uint32_t count = 1, other = kNone, lowest = (uint32_t)f;
                bool same = false;
                for (uint32_t s = w.starOff[a]; s < w.starOff[a + 1]; ++s) {
                    uint32_t g = w.star[s];
                    if (g == f) continue;
                    int d = edgeDir(&w.T[3 * g], a, b);
                    if (d == 0) continue;
                    ++count;
                    other = g;
                    same = d == 1;
                    lowest = std::min(lowest, g);
                }
                w.cnt[3 * f + k] = (uint8_t)std::min<uint32_t>(count, 255);
                if (count == 2) w.nb[3 * f + k] = other;
                if (lowest == f) {
                    if (count == 1) L.open++;
                    else if (count > 2) L.nonManifold++;
                    else if (same) L.flipped++;
                }
            }
        }
    });
    for (const EdgeStats& L : local) {
        st.open += L.open;
        st.nonManifold += L.nonManifold;
        st.flipped += L.flipped;
    }
    w.edgesDirty = false;
    return st;
}

// Number of separate open boundaries (connected groups of open edges).
uint32_t boundaryGroups(Work& w) {
    const size_t nf = w.faceCount();
    std::vector<std::pair<uint32_t, uint32_t>> edges;
    for (size_t f = 0; f < nf; ++f) {
        if (!w.alive(f)) continue;
        for (int k = 0; k < 3; ++k)
            if (w.cnt[3 * f + k] == 1) edges.push_back({w.T[3 * f + k], w.T[3 * f + (k + 1) % 3]});
    }
    if (edges.empty()) return 0;
    std::unordered_map<uint32_t, uint32_t> id;
    for (auto& e : edges) {
        id.emplace(e.first, (uint32_t)id.size());
        id.emplace(e.second, (uint32_t)id.size());
    }
    UnionFind uf(id.size());
    for (auto& e : edges) uf.unite(id[e.first], id[e.second]);
    uint32_t groups = 0;
    for (uint32_t i = 0; i < id.size(); ++i)
        if (uf.find(i) == i) ++groups;
    return groups;
}

// Connected pieces (faces sharing an edge).
uint32_t countPieces(Work& w, std::vector<uint32_t>* compOf) {
    const size_t nf = w.faceCount();
    UnionFind uf(nf);
    for (size_t f = 0; f < nf; ++f) {
        if (!w.alive(f)) continue;
        for (int k = 0; k < 3; ++k) {
            uint8_t c = w.cnt[3 * f + k];
            if (c == 2) uf.unite((uint32_t)f, w.nb[3 * f + k]);
            else if (c > 2) {
                uint32_t a = w.T[3 * f + k], b = w.T[3 * f + (k + 1) % 3];
                for (uint32_t s = w.starOff[a]; s < w.starOff[a + 1]; ++s) {
                    uint32_t g = w.star[s];
                    if (g != f && edgeDir(&w.T[3 * g], a, b) != 0) uf.unite((uint32_t)f, g);
                }
            }
        }
    }
    uint32_t pieces = 0;
    if (compOf) compOf->assign(nf, kNone);
    std::vector<uint32_t> label(nf, kNone);
    for (size_t f = 0; f < nf; ++f) {
        if (!w.alive(f)) continue;
        const uint32_t r = uf.find((uint32_t)f);
        if (label[r] == kNone) label[r] = pieces++;
        if (compOf) (*compOf)[f] = label[r];
    }
    return pieces;
}

// ---------------------------------------------------------------- reading a part

void prepare(const Model& m, uint32_t pi, Work& w) {
    const Part& part = m.parts[pi];
    w.part = pi;
    w.firstTri = part.firstIndex / 3;
    w.triCount = part.indexCount / 3;
    w.diag = std::max(1e-6f, length(part.bounds.size()));
    uint32_t lo = UINT32_MAX, hi = 0;
    for (uint32_t v = part.firstVertex; v < part.firstVertex + part.vertexCount; ++v) {
        lo = std::min(lo, m.posIds[v]);
        hi = std::max(hi, m.posIds[v]);
    }
    if (part.vertexCount == 0) lo = hi = 0;
    w.posBase = lo;
    const uint32_t nLocal = part.vertexCount ? hi - lo + 1 : 0;
    w.P.assign(nLocal, Vec3(0, 0, 0));
    for (uint32_t v = part.firstVertex; v < part.firstVertex + part.vertexCount; ++v) w.P[m.posIds[v] - lo] = m.vertex(v);
    w.inputVerts = nLocal;
    w.fwd.resize(nLocal);
    std::iota(w.fwd.begin(), w.fwd.end(), 0u);
    w.T.resize((size_t)w.triCount * 3);
    w.src.resize(w.triCount);
    w.flags.assign(w.triCount, 0);
    for (uint32_t t = 0; t < w.triCount; ++t) {
        const uint32_t g = w.firstTri + t;
        uint32_t c[3];
        bool finite = true;
        for (int k = 0; k < 3; ++k) {
            const uint32_t rv = m.indices[3 * (size_t)g + k];
            c[k] = m.posIds[rv] - lo;
            const float* p = &m.positions[3 * (size_t)rv];
            finite &= std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
        }
        w.T[3 * t] = c[0];
        w.T[3 * t + 1] = c[1];
        w.T[3 * t + 2] = c[2];
        w.src[t] = g;
        if (!finite || c[0] == c[1] || c[1] == c[2] || c[0] == c[2]) w.flags[t] = kInert;
    }
}

// ---------------------------------------------------------------- degenerate faces

// Fixes zero-area faces picked by `pick`: a needle (one tiny edge) collapses that edge, a cap
// (a corner lying on the opposite edge) is folded into the neighbour across that edge, which is
// split at the corner. Neither leaves a gap or a T-junction. Returns the faces found.
template <typename Pick>
uint32_t fixDegenerate(Work& w, Pick&& pick, bool apply, RepairKind noteAs, Progress prog) {
    const double area2 = 2e-12 * (double)w.diag * w.diag;  // twice the area threshold
    const double eps2 = area2 * area2;
    const float needle = 1e-5f * w.diag;
    auto zero = [&](size_t f) { return cross2(w.P[w.T[3 * f]], w.P[w.T[3 * f + 1]], w.P[w.T[3 * f + 2]]) <= eps2; };
    auto collect = [&](std::vector<uint32_t>& out) {
        out.clear();
        const size_t nf = w.faceCount();
        std::vector<std::vector<uint32_t>> local(workerCount());
        parallelChunks(nf, 20000, prog, [&](size_t b, size_t e, unsigned t) {
            for (size_t f = b; f < e; ++f)
                if (w.alive(f) && pick(f) && zero(f)) local[t].push_back((uint32_t)f);
        });
        for (auto& l : local) out.insert(out.end(), l.begin(), l.end());
    };
    std::vector<uint32_t> cand;
    collect(cand);
    const uint32_t found = (uint32_t)cand.size();
    for (uint32_t f : cand) w.note(noteAs, f);
    if (!apply || cand.empty()) return found;

    for (int round = 0; round < 8 && !cand.empty(); ++round) {
        buildStar(w);
        std::vector<uint8_t> busyFace(w.faceCount(), 0), busyVert(w.P.size(), 0);
        std::vector<std::pair<uint32_t, uint32_t>> merges;  // (gone, kept)
        auto markStar = [&](uint32_t v) {
            busyVert[v] = 1;
            for (uint32_t s = w.starOff[v]; s < w.starOff[v + 1]; ++s) busyFace[w.star[s]] = 1;
        };
        for (uint32_t c : cand) {
            if (!w.alive(c) || busyFace[c]) continue;
            const uint32_t* t = &w.T[3 * c];
            if (busyVert[t[0]] || busyVert[t[1]] || busyVert[t[2]] || !zero(c)) continue;
            float len[3];
            for (int k = 0; k < 3; ++k) len[k] = length(w.P[t[(k + 1) % 3]] - w.P[t[k]]);
            const int kmin = (int)(std::min_element(len, len + 3) - len);
            const int kmax = (int)(std::max_element(len, len + 3) - len);
            if (len[kmin] <= needle) {
                const uint32_t u = t[kmin], v = t[(kmin + 1) % 3];
                merges.push_back({std::max(u, v), std::min(u, v)});
                markStar(u);
                markStar(v);
                continue;
            }
            const uint32_t a = t[kmax], b = t[(kmax + 1) % 3], x = t[(kmax + 2) % 3];
            uint32_t g = kNone;
            int others = 0;
            for (uint32_t s = w.starOff[a]; s < w.starOff[a + 1]; ++s) {
                uint32_t h = w.star[s];
                if (h == c || !w.alive(h) || edgeDir(&w.T[3 * h], a, b) == 0) continue;
                g = h;
                ++others;
            }
            if (others == 1) {
                if (busyFace[g]) continue;
                const uint32_t* q = &w.T[3 * g];
                int j = 0;
                for (; j < 3; ++j) {
                    uint32_t p0 = q[j], p1 = q[(j + 1) % 3];
                    if ((p0 == a && p1 == b) || (p0 == b && p1 == a)) break;
                }
                const uint32_t p0 = q[j], p1 = q[(j + 1) % 3], r = q[(j + 2) % 3];
                w.kill(c);
                busyFace[c] = 1;
                if (r != x) {
                    // Split the neighbour at x: (p0, x, r) stays in its slot, (x, p1, r) is added.
                    w.T[3 * g] = p0;
                    w.T[3 * g + 1] = x;
                    w.T[3 * g + 2] = r;
                    w.flags[g] |= kModified;
                    w.addFace(x, p1, r, w.src[g], w.flags[g]);
                    busyFace.push_back(1);
                }
                busyFace[g] = 1;
                busyVert[a] = busyVert[b] = busyVert[x] = 1;
            } else {
                // On an open or non-manifold edge: the sliver goes (it covers no area).
                w.kill(c);
                busyFace[c] = 1;
                busyVert[a] = busyVert[b] = busyVert[x] = 1;
            }
        }
        if (!merges.empty()) {
            for (auto& mg : merges) w.fwd[mg.first] = mg.second;
            const size_t nf = w.faceCount();
            for (size_t f = 0; f < nf; ++f) {
                if (!w.alive(f)) continue;
                bool moved = false;
                for (int k = 0; k < 3; ++k) {
                    uint32_t r = w.resolve(w.T[3 * f + k]);
                    if (r != w.T[3 * f + k]) {
                        w.T[3 * f + k] = r;
                        moved = true;
                    }
                }
                if (!moved) continue;
                w.flags[f] |= kModified;
                const uint32_t* t = &w.T[3 * f];
                if (t[0] == t[1] || t[1] == t[2] || t[0] == t[2]) w.flags[f] |= kDead;
            }
            w.dirty();
        }
        collect(cand);
    }
    // Whatever is left (rare chains of slivers) is removed; hole filling closes the gap.
    for (uint32_t c : cand) w.kill(c);
    return found;
}

// ---------------------------------------------------------------- duplicate faces

// Faces with the same three corners: the same winding keeps one, opposite windings (a wall
// of zero thickness) remove both. With `onlyMarked`, only groups with a kMark face count.
uint32_t fixDuplicates(Work& w, bool apply, bool onlyMarked, Progress prog) {
    buildStar(w);
    const size_t nf = w.faceCount();
    std::vector<std::vector<uint32_t>> local(workerCount());  // per group: count, faces...
    parallelChunks(nf, 20000, prog, [&](size_t b, size_t e, unsigned t) {
        std::vector<uint32_t> members;
        for (size_t f = b; f < e; ++f) {
            if (!w.alive(f)) continue;
            uint32_t s0 = w.T[3 * f], s1 = w.T[3 * f + 1], s2 = w.T[3 * f + 2];
            uint32_t lo = std::min({s0, s1, s2}), hi = std::max({s0, s1, s2}), mid = s0 + s1 + s2 - lo - hi;
            bool leader = true;
            members.clear();
            for (uint32_t s = w.starOff[lo]; s < w.starOff[lo + 1]; ++s) {
                uint32_t g = w.star[s];
                if (g == f) continue;
                const uint32_t* q = &w.T[3 * g];
                if (cornerOf(q, mid) < 0 || cornerOf(q, hi) < 0) continue;
                if (g < f) {
                    leader = false;
                    break;
                }
                members.push_back(g);
            }
            if (!leader || members.empty()) continue;
            local[t].push_back((uint32_t)members.size() + 1);
            local[t].push_back((uint32_t)f);
            local[t].insert(local[t].end(), members.begin(), members.end());
        }
    });
    uint32_t removed = 0;
    std::vector<uint32_t> pos, neg;
    for (auto& l : local) {
        for (size_t i = 0; i < l.size();) {
            const uint32_t n = l[i];
            const uint32_t* g = &l[i + 1];
            i += n + 1;
            bool marked = false;
            pos.clear();
            neg.clear();
            const uint32_t lo = std::min({w.T[3 * g[0]], w.T[3 * g[0] + 1], w.T[3 * g[0] + 2]});
            for (uint32_t k = 0; k < n; ++k) {
                const uint32_t* q = &w.T[3 * g[k]];
                marked |= (w.flags[g[k]] & kMark) != 0;
                int j = cornerOf(q, lo);
                uint32_t next = q[(j + 1) % 3], prev = q[(j + 2) % 3];
                (next < prev ? pos : neg).push_back(g[k]);
            }
            if (onlyMarked && !marked) continue;
            std::sort(pos.begin(), pos.end());
            std::sort(neg.begin(), neg.end());
            // Opposite pairs cancel out; of the rest, the lowest face stays.
            std::vector<uint32_t>& more = pos.size() >= neg.size() ? pos : neg;
            std::vector<uint32_t>& fewer = pos.size() >= neg.size() ? neg : pos;
            const size_t keep = more.size() > fewer.size() ? 1 : 0;
            for (uint32_t f : fewer) {
                if (!onlyMarked) w.note(RepairKind::Duplicates, f);
                if (apply) w.kill(f);
                ++removed;
            }
            for (size_t k = keep; k < more.size(); ++k) {
                if (!onlyMarked) w.note(RepairKind::Duplicates, more[k]);
                if (apply) w.kill(more[k]);
                ++removed;
            }
        }
    }
    return removed;
}

// ---------------------------------------------------------------- stitching cracks

// Snaps open-boundary vertices that lie within eps of each other (cracks between surface
// patches that were meant to meet), unless the surface around them is finer than the gap (the
// tip of a cone or a sphere's pole, where real neighbours are that close). Marks the faces that
// moved. Returns the vertices moved.
uint32_t stitch(Work& w, float eps) {
    const size_t nf = w.faceCount();
    std::vector<uint8_t> isB(w.P.size(), 0);
    std::vector<uint32_t> bv;
    for (size_t f = 0; f < nf; ++f) {
        if (!w.alive(f)) continue;
        for (int k = 0; k < 3; ++k) {
            if (w.cnt[3 * f + k] != 1) continue;
            for (uint32_t v : {w.T[3 * f + k], w.T[3 * f + (k + 1) % 3]})
                if (!isB[v]) {
                    isB[v] = 1;
                    bv.push_back(v);
                }
        }
    }
    if (bv.size() < 2 || !(eps > 0)) return 0;
    std::sort(bv.begin(), bv.end());
    // The shortest edge at each boundary vertex: a gap only counts as a crack when it is much
    // smaller than the edges around it.
    std::vector<float> shortest(w.P.size(), std::numeric_limits<float>::max());
    for (size_t f = 0; f < nf; ++f) {
        if (!w.alive(f)) continue;
        for (int k = 0; k < 3; ++k) {
            const uint32_t a = w.T[3 * f + k], b = w.T[3 * f + (k + 1) % 3];
            if (!isB[a] && !isB[b]) continue;
            const float l2 = length2(w.P[a] - w.P[b]);
            if (isB[a]) shortest[a] = std::min(shortest[a], l2);
            if (isB[b]) shortest[b] = std::min(shortest[b], l2);
        }
    }
    Box3 box;
    for (uint32_t v : bv) box.expand(w.P[v]);
    const double inv = 1.0 / eps;
    auto cell = [&](const Vec3& p, int axis) { return (int64_t)std::floor(((double)p[axis] - box.min[axis]) * inv); };
    auto key = [](int64_t x, int64_t y, int64_t z) {
        return ((uint64_t)(x & 0x1FFFFF) << 42) | ((uint64_t)(y & 0x1FFFFF) << 21) | (uint64_t)(z & 0x1FFFFF);
    };
    std::vector<std::pair<uint64_t, uint32_t>> cells;
    cells.reserve(bv.size());
    for (uint32_t v : bv) cells.push_back({key(cell(w.P[v], 0), cell(w.P[v], 1), cell(w.P[v], 2)), v});
    std::sort(cells.begin(), cells.end());
    UnionFind uf(w.P.size());
    const float eps2 = eps * eps;
    for (uint32_t v : bv) {
        const Vec3& p = w.P[v];
        const int64_t cx = cell(p, 0), cy = cell(p, 1), cz = cell(p, 2);
        for (int dx = -1; dx <= 1; ++dx)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dz = -1; dz <= 1; ++dz) {
                    const uint64_t k = key(cx + dx, cy + dy, cz + dz);
                    auto it = std::lower_bound(cells.begin(), cells.end(), std::make_pair(k, 0u));
                    for (; it != cells.end() && it->first == k; ++it) {
                        const uint32_t u = it->second;
                        if (u <= v) continue;
                        const Vec3& q = w.P[u];
                        const float d2 = length2(q - p);
                        if (d2 > eps2) continue;
                        if (d2 > kCrackShare * kCrackShare * std::min(shortest[u], shortest[v])) continue;
                        if (q.x == p.x && q.y == p.y && q.z == p.z) continue;  // split on purpose
                        if (sharesFace(w, u, v)) continue;                       // would collapse an edge
                        uf.unite(u, v);
                    }
                }
    }
    uint32_t moved = 0;
    for (uint32_t v : bv) {
        uint32_t r = uf.find(v);
        if (r != v) {
            w.fwd[v] = r;
            ++moved;
        }
    }
    if (!moved) return 0;
    for (size_t f = 0; f < nf; ++f) {
        if (!w.alive(f)) continue;
        bool changed = false;
        for (int k = 0; k < 3; ++k) {
            uint32_t r = w.resolve(w.T[3 * f + k]);
            if (r != w.T[3 * f + k]) {
                w.T[3 * f + k] = r;
                changed = true;
            }
        }
        if (!changed) continue;
        w.flags[f] |= kModified | kMark;
        const uint32_t* t = &w.T[3 * f];
        if (t[0] == t[1] || t[1] == t[2] || t[0] == t[2]) w.flags[f] |= kDead;
    }
    w.dirty();
    return moved;
}

// ---------------------------------------------------------------- non-manifold edges and vertices

// Pairs up the faces around a non-manifold edge a-b: sorted by angle around the edge, each
// pair encloses a wedge of solid (a face wound b -> a followed by one wound a -> b), so each
// pair keeps a manifold copy of the edge. A face left over gets the edge to itself.
std::vector<std::pair<uint32_t, uint32_t>> pairAroundEdge(const Work& w, uint32_t a, uint32_t b,
                                                          const std::vector<uint32_t>& faces) {
    const Vec3 pa = w.P[a];
    const Vec3 d = normalize(w.P[b] - pa);
    const Vec3 helper = std::fabs(d.x) < 0.9f ? Vec3(1, 0, 0) : Vec3(0, 1, 0);
    const Vec3 e1 = normalize(cross(d, helper)), e2 = cross(d, e1);
    struct Around {
        double angle;
        int dir;
        uint32_t f;
    };
    std::vector<Around> ar;
    for (uint32_t f : faces) {
        const uint32_t* t = &w.T[3 * f];
        uint32_t c = t[0] != a && t[0] != b ? t[0] : t[1] != a && t[1] != b ? t[1] : t[2];
        Vec3 v = w.P[c] - pa;
        v -= d * dot(v, d);
        ar.push_back({std::atan2((double)dot(v, e2), (double)dot(v, e1)), edgeDir(t, a, b), f});
    }
    std::sort(ar.begin(), ar.end(), [](const Around& x, const Around& y) { return x.angle != y.angle ? x.angle < y.angle : x.f < y.f; });
    const size_t k = ar.size();
    auto score = [&](size_t off) {
        int s = 0;
        for (size_t i = 0; i + 1 < k; i += 2) {
            const Around& x = ar[(off + i) % k];
            const Around& y = ar[(off + i + 1) % k];
            if (x.dir == -1 && y.dir == 1) s += 3;
            else if (x.dir != y.dir) s += 1;
        }
        return s;
    };
    // Every rotation (with an odd count, each leaves a different face out).
    size_t off = 0;
    int bestScore = score(0);
    for (size_t o = 1; o < k; ++o) {
        const int s = score(o);
        if (s > bestScore) {
            bestScore = s;
            off = o;
        }
    }
    std::vector<std::pair<uint32_t, uint32_t>> pairs;
    for (size_t i = 0; i + 1 < k; i += 2) pairs.push_back({ar[(off + i) % k].f, ar[(off + i + 1) % k].f});
    return pairs;
}

inline uint64_t edgeKey(uint32_t a, uint32_t b) { return a < b ? ((uint64_t)a << 32) | b : ((uint64_t)b << 32) | a; }

// Gives every edge at most two faces and every vertex a single fan of faces. Faces at a
// non-manifold edge are paired by angle; vertices shared by separate fans (bow-ties, and the
// ends of split edges) get a copy per extra fan, nudged a hair into that fan so the split
// survives export. Returns the non-manifold edges plus bow-tie vertices found.
uint32_t fixNonManifold(Work& w, bool apply, Progress prog) {
    buildStar(w);
    const size_t nf = w.faceCount();
    // Non-manifold edges, each listed once with its faces.
    std::unordered_map<uint64_t, std::vector<std::pair<uint32_t, uint32_t>>> pairing;
    std::vector<uint8_t> nmEnd(w.P.size(), 0);
    uint32_t nmEdges = 0;
    std::vector<uint32_t> faces;
    for (size_t f = 0; f < nf; ++f) {
        if (!w.alive(f)) continue;
        for (int k = 0; k < 3; ++k) {
            if (w.cnt[3 * f + k] <= 2) continue;
            const uint32_t a = w.T[3 * f + k], b = w.T[3 * f + (k + 1) % 3];
            const uint64_t key = edgeKey(a, b);
            if (pairing.count(key)) continue;
            faces.clear();
            for (uint32_t s = w.starOff[a]; s < w.starOff[a + 1]; ++s) {
                uint32_t g = w.star[s];
                if (edgeDir(&w.T[3 * g], a, b) != 0) faces.push_back(g);
            }
            for (uint32_t g : faces) w.note(RepairKind::NonManifold, g);
            pairing[key] = pairAroundEdge(w, std::min(a, b), std::max(a, b), faces);
            nmEnd[a] = nmEnd[b] = 1;
            ++nmEdges;
        }
    }
    // Fans around every vertex.
    struct Split {
        uint32_t v;
        std::vector<uint32_t> faces, fan;  // faces at v and their fan (0 keeps v)
        uint32_t fans;
    };
    const size_t nv = w.P.size();
    std::vector<std::vector<Split>> local(workerCount());
    parallelChunks(nv, 20000, prog, [&](size_t b0, size_t b1, unsigned t) {
        std::vector<std::pair<uint32_t, uint32_t>> around;  // (other vertex, local face)
        std::vector<uint32_t> parent;
        for (size_t v = b0; v < b1; ++v) {
            const uint32_t s0 = w.starOff[v], s1 = w.starOff[v + 1], n = s1 - s0;
            if (n < 2) continue;
            around.clear();
            for (uint32_t i = 0; i < n; ++i) {
                const uint32_t* q = &w.T[3 * w.star[s0 + i]];
                int j = cornerOf(q, (uint32_t)v);
                around.push_back({q[(j + 1) % 3], i});
                around.push_back({q[(j + 2) % 3], i});
            }
            std::sort(around.begin(), around.end());
            parent.resize(n);
            std::iota(parent.begin(), parent.end(), 0u);
            auto find = [&](uint32_t x) {
                while (parent[x] != x) x = parent[x] = parent[parent[x]];
                return x;
            };
            auto unite = [&](uint32_t x, uint32_t y) {
                x = find(x);
                y = find(y);
                if (x != y) parent[std::max(x, y)] = std::min(x, y);
            };
            auto localOf = [&](uint32_t f) {
                return (uint32_t)(std::lower_bound(w.star.begin() + s0, w.star.begin() + s1, f) - (w.star.begin() + s0));
            };
            for (size_t i = 0; i < around.size();) {
                size_t j = i + 1;
                while (j < around.size() && around[j].first == around[i].first) ++j;
                if (j - i == 2) {
                    unite(around[i].second, around[i + 1].second);
                } else if (j - i > 2) {
                    auto it = pairing.find(edgeKey((uint32_t)v, around[i].first));
                    if (it != pairing.end())
                        for (auto& pr : it->second) unite(localOf(pr.first), localOf(pr.second));
                }
                i = j;
            }
            uint32_t fans = 0;
            for (uint32_t i = 0; i < n; ++i)
                if (find(i) == i) ++fans;
            if (fans < 2) continue;
            Split sp{(uint32_t)v, {}, {}, fans};
            std::vector<uint32_t> fanOfRoot(n, kNone);
            uint32_t next = 0;
            for (uint32_t i = 0; i < n; ++i) {
                uint32_t r = find(i);
                if (fanOfRoot[r] == kNone) fanOfRoot[r] = next++;
                sp.faces.push_back(w.star[s0 + i]);
                sp.fan.push_back(fanOfRoot[r]);
            }
            local[t].push_back(std::move(sp));
        }
    });
    uint32_t bowties = 0;
    for (auto& l : local)
        for (Split& sp : l)
            if (!nmEnd[sp.v]) {
                ++bowties;
                for (uint32_t f : sp.faces) w.note(RepairKind::NonManifold, f);
            }
    if (!apply) return nmEdges + bowties;
    for (auto& l : local) {
        for (Split& sp : l) {
            const Vec3 p = w.P[sp.v];
            for (uint32_t fan = 1; fan < sp.fans; ++fan) {
                // Nudge the copy towards the middle of its fan.
                Vec3 sum(0, 0, 0);
                float shortest = std::numeric_limits<float>::max();
                uint32_t count = 0;
                for (size_t i = 0; i < sp.faces.size(); ++i) {
                    if (sp.fan[i] != fan) continue;
                    const uint32_t* q = &w.T[3 * sp.faces[i]];
                    for (int k = 0; k < 3; ++k) {
                        if (q[k] == sp.v) continue;
                        sum += w.P[q[k]];
                        shortest = std::min(shortest, length(w.P[q[k]] - p));
                        ++count;
                    }
                }
                Vec3 to = count ? sum / (float)count - p : Vec3(0, 0, 0);
                const float len = length(to);
                // Far enough apart to stay two vertices in any file format, too close to see.
                const float mag = std::max({std::fabs(p.x), std::fabs(p.y), std::fabs(p.z), 1.f});
                const float step = std::min(std::max(1e-6f * w.diag, 64.f * mag * std::numeric_limits<float>::epsilon()), 0.05f * shortest);
                const Vec3 q = len > 0 && step > 0 ? p + to * (step / len) : p;
                const uint32_t nvtx = w.addVertex(q, sp.v);
                for (size_t i = 0; i < sp.faces.size(); ++i) {
                    if (sp.fan[i] != fan) continue;
                    uint32_t* t = &w.T[3 * sp.faces[i]];
                    t[cornerOf(t, sp.v)] = nvtx;
                    w.flags[sp.faces[i]] |= kModified;
                }
            }
            w.splits = true;
        }
    }
    w.dirty();
    return nmEdges + bowties;
}

// ---------------------------------------------------------------- orientation

// Decides per face whether to turn it so each connected piece is wound consistently (BFS
// across manifold edges, keeping the majority's winding). Returns the faces to turn.
uint32_t orientPieces(Work& w, std::vector<uint8_t>& flip) {
    const size_t nf = w.faceCount();
    flip.assign(nf, 0);
    std::vector<uint8_t> seen(nf, 0);
    std::vector<uint32_t> queue;
    uint32_t total = 0;
    for (size_t seed = 0; seed < nf; ++seed) {
        if (seen[seed] || !w.alive(seed)) continue;
        queue.clear();
        queue.push_back((uint32_t)seed);
        seen[seed] = 1;
        uint32_t flips = 0;
        for (size_t qi = 0; qi < queue.size(); ++qi) {
            const uint32_t f = queue[qi];
            for (int k = 0; k < 3; ++k) {
                const uint32_t g = w.nb[3 * f + k];
                if (g == kNone || seen[g]) continue;
                const uint32_t a = w.T[3 * f + k], b = w.T[3 * f + (k + 1) % 3];
                // Consistent neighbours run the shared edge the other way.
                flip[g] = (uint8_t)(flip[f] ^ (edgeDir(&w.T[3 * g], a, b) == 1 ? 1 : 0));
                seen[g] = 1;
                flips += flip[g];
                queue.push_back(g);
            }
        }
        if (2 * flips > queue.size()) {
            for (uint32_t f : queue) flip[f] ^= 1;
            flips = (uint32_t)queue.size() - flips;
        }
        total += flips;
    }
    return total;
}

// ---------------------------------------------------------------- holes

// Follows the open edges into closed loops in patch order (the reverse of the faces' winding),
// splitting loops that pass through a vertex twice.
void traceLoops(Work& w, std::vector<Loop>& loops) {
    struct BEdge {
        uint32_t from, to, face;  // patch direction from -> to
    };
    std::vector<BEdge> be;
    const size_t nf = w.faceCount();
    for (size_t f = 0; f < nf; ++f) {
        if (!w.alive(f)) continue;
        for (int k = 0; k < 3; ++k)
            if (w.cnt[3 * f + k] == 1) be.push_back({w.T[3 * f + (k + 1) % 3], w.T[3 * f + k], (uint32_t)f});
    }
    if (be.empty()) return;
    // Vertex -> incident open edges.
    std::unordered_map<uint32_t, std::vector<uint32_t>> at;
    for (uint32_t i = 0; i < be.size(); ++i) {
        at[be[i].from].push_back(i);
        at[be[i].to].push_back(i);
    }
    std::vector<uint8_t> used(be.size(), 0);
    std::unordered_map<uint32_t, uint32_t> inPath;
    std::vector<uint32_t> pv, pe;  // path vertices and the edge leaving each
    auto emit = [&](size_t from) {
        Loop L;
        for (size_t i = from; i < pv.size(); ++i) {
            L.v.push_back(pv[i]);
            L.owner.push_back(pe[i]);  // edge index for now
        }
        if (L.v.size() >= 3) loops.push_back(std::move(L));
    };
    for (uint32_t e0 = 0; e0 < be.size(); ++e0) {
        if (used[e0]) continue;
        pv.clear();
        pe.clear();
        inPath.clear();
        used[e0] = 1;
        pv.push_back(be[e0].from);
        pe.push_back(e0);
        inPath[be[e0].from] = 0;
        uint32_t cur = be[e0].to;
        for (;;) {
            auto hit = inPath.find(cur);
            if (hit != inPath.end()) {
                // Back at a vertex of the path: that part is a loop of its own.
                const size_t j = hit->second;
                emit(j);
                for (size_t i = j + 1; i < pv.size(); ++i) inPath.erase(pv[i]);
                pv.resize(j + 1);
                pe.resize(j + 1);
                pe.pop_back();
                if (j == 0) break;
                cur = pv[j];
                pv.pop_back();
                inPath.erase(cur);
            }
            // Next unused open edge at cur, preferring one that leaves it in patch direction.
            uint32_t next = kNone;
            for (uint32_t e : at[cur]) {
                if (used[e]) continue;
                if (be[e].from == cur) {
                    next = e;
                    break;
                }
                if (next == kNone) next = e;
            }
            if (next == kNone) break;  // dead end (only with tangled non-manifold edges)
            used[next] = 1;
            inPath[cur] = (uint32_t)pv.size();
            pv.push_back(cur);
            pe.push_back(next);
            cur = be[next].from == cur ? be[next].to : be[next].from;
        }
    }
    // Orientation by majority, then owners as faces.
    for (Loop& L : loops) {
        const size_t n = L.v.size();
        size_t agree = 0;
        for (size_t i = 0; i < n; ++i) agree += be[L.owner[i]].from == L.v[i];
        if (2 * agree < n) {
            std::vector<uint32_t> v(n), o(n);
            for (size_t i = 0; i < n; ++i) {
                v[i] = L.v[(n - i) % n];
                o[i] = L.owner[(2 * n - i - 1) % n];
            }
            L.v.swap(v);
            L.owner.swap(o);
        }
        for (uint32_t& o : L.owner) o = be[o].face;
        L.perimeter = 0;
        for (size_t i = 0; i < n; ++i) L.perimeter += length(w.P[L.v[(i + 1) % n]] - w.P[L.v[i]]);
    }
}

Vec3 unitOrZero(const Vec3& v) {
    float l = length(v);
    return l > 1e-30f ? v / l : Vec3(0, 0, 0);
}

// Unit normal of face f as wound.
Vec3 faceUnit(const Work& w, uint32_t f) {
    return unitOrZero(triNormal(w.P[w.T[3 * f]], w.P[w.T[3 * f + 1]], w.P[w.T[3 * f + 2]]));
}

// Ear clipping of a simple polygon given counter-clockwise in 2D. Triangles go to `out` as
// polygon indices. False when it gets stuck (self-overlapping input).
template <typename Blocked>
bool earClip(const std::vector<double>& xy, Blocked&& blocked, std::vector<uint32_t>& out) {
    const size_t n = xy.size() / 2;
    std::vector<uint32_t> prev(n), next(n);
    for (size_t i = 0; i < n; ++i) {
        prev[i] = (uint32_t)((i + n - 1) % n);
        next[i] = (uint32_t)((i + 1) % n);
    }
    auto X = [&](uint32_t i) { return xy[2 * i]; };
    auto Y = [&](uint32_t i) { return xy[2 * i + 1]; };
    auto orient = [&](uint32_t a, uint32_t b, uint32_t c) { return (X(b) - X(a)) * (Y(c) - Y(a)) - (Y(b) - Y(a)) * (X(c) - X(a)); };
    double scale = 0;
    for (size_t i = 0; i < n; ++i) scale = std::max({scale, std::fabs(xy[2 * i]), std::fabs(xy[2 * i + 1])});
    const double tiny = 1e-14 * scale * scale;
    auto isEar = [&](uint32_t i) {
        const uint32_t a = prev[i], c = next[i];
        if (orient(a, i, c) <= tiny) return false;
        for (uint32_t j = next[c]; j != a; j = next[j]) {
            if (orient(prev[j], j, next[j]) > tiny) continue;  // only reflex corners can be inside
            if ((X(j) == X(a) && Y(j) == Y(a)) || (X(j) == X(i) && Y(j) == Y(i)) || (X(j) == X(c) && Y(j) == Y(c))) continue;
            if (orient(a, i, j) >= 0 && orient(i, c, j) >= 0 && orient(c, a, j) >= 0) return false;
        }
        return !blocked(a, c);
    };
    size_t left = n;
    uint32_t i = 0;
    size_t miss = 0;
    while (left > 3) {
        if (isEar(i)) {
            out.insert(out.end(), {prev[i], i, next[i]});
            next[prev[i]] = next[i];
            prev[next[i]] = prev[i];
            --left;
            miss = 0;
            i = next[i];
            continue;
        }
        i = next[i];
        if (++miss > left) return false;
    }
    out.insert(out.end(), {prev[i], i, next[i]});
    return true;
}

// Minimum-weight triangulation of a hole (Liepa 2003): smallest worst bend between
// neighbouring triangles (the patch's and the surrounding faces'), then the smallest area.
template <typename Blocked>
bool fillLiepa(const Work& w, const Loop& L, const std::vector<Vec3>& ownerN, Blocked&& blocked, std::vector<uint32_t>& out) {
    const size_t n = L.v.size();
    struct Weight {
        float bend = -1.f, area = 0.f;  // bend < 0: no valid triangulation
    };
    std::vector<Weight> W(n * n);
    std::vector<uint16_t> best(n * n, 0);
    auto P = [&](size_t i) { return w.P[L.v[i]]; };
    for (size_t i = 0; i + 1 < n; ++i) W[i * n + i + 1] = {0.f, 0.f};
    auto unitTri = [&](size_t a, size_t b, size_t c) { return unitOrZero(triNormal(P(a), P(b), P(c))); };
    auto bendOf = [](const Vec3& x, const Vec3& y) {
        if (length2(x) == 0 || length2(y) == 0) return 2.f;
        return 1.f - dot(x, y);  // grows with the angle between the normals
    };
    for (size_t len = 2; len < n; ++len) {
        for (size_t i = 0; i + len < n; ++i) {
            const size_t k = i + len;
            if (!(i == 0 && k == n - 1) && blocked(i, k)) continue;
            Weight bw;
            size_t bm = 0;
            for (size_t m = i + 1; m < k; ++m) {
                const Weight& l = W[i * n + m];
                const Weight& r = W[m * n + k];
                if (l.bend < 0 || r.bend < 0) continue;
                const Vec3 nt = triNormal(P(i), P(m), P(k));
                const float area = 0.5f * length(nt);
                const Vec3 u = unitOrZero(nt);
                float bend = std::max(l.bend, r.bend);
                const Vec3 nl = m == i + 1 ? ownerN[i] : unitTri(i, best[i * n + m], m);
                const Vec3 nr = k == m + 1 ? ownerN[m] : unitTri(m, best[m * n + k], k);
                bend = std::max({bend, bendOf(u, nl), bendOf(u, nr)});
                if (i == 0 && k == n - 1) bend = std::max(bend, bendOf(u, ownerN[n - 1]));
                const float total = l.area + r.area + area;
                if (bw.bend < 0 || bend < bw.bend - 1e-6f || (bend <= bw.bend + 1e-6f && total < bw.area)) {
                    bw = {bend, total};
                    bm = m;
                }
            }
            W[i * n + k] = bw;
            best[i * n + k] = (uint16_t)bm;
        }
    }
    if (W[n - 1].bend < 0) return false;
    std::vector<std::pair<size_t, size_t>> stack{{0, n - 1}};
    while (!stack.empty()) {
        auto [i, k] = stack.back();
        stack.pop_back();
        if (k - i < 2) continue;
        const size_t m = best[i * n + k];
        out.insert(out.end(), {(uint32_t)i, (uint32_t)m, (uint32_t)k});
        stack.push_back({i, m});
        stack.push_back({m, k});
    }
    return true;
}

// Advancing front for large holes: repeatedly closes the sharpest corner of the hole.
template <typename Blocked>
bool fillGreedy(const Work& w, const Loop& L, const std::vector<Vec3>& ownerN, const Vec3& loopN, Blocked&& blocked,
                std::vector<uint32_t>& out) {
    const size_t n = L.v.size();
    std::vector<uint32_t> prev(n), next(n), version(n, 0);
    std::vector<Vec3> edgeN(ownerN);  // normal of the face across edge i -> next[i]
    for (size_t i = 0; i < n; ++i) {
        prev[i] = (uint32_t)((i + n - 1) % n);
        next[i] = (uint32_t)((i + 1) % n);
    }
    auto P = [&](uint32_t i) { return w.P[L.v[i]]; };
    auto angleAt = [&](uint32_t i) {
        Vec3 nl = unitOrZero(edgeN[prev[i]] + edgeN[i]);
        if (length2(nl) == 0) nl = loopN;
        const Vec3 e1 = P(next[i]) - P(i), e0 = P(prev[i]) - P(i);
        double a = std::atan2((double)dot(cross(e1, e0), nl), (double)dot(e1, e0));
        if (a < 0) a += 2 * kPi;
        return a;
    };
    using Item = std::pair<double, std::pair<uint32_t, uint32_t>>;  // (angle, (vertex, version))
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> heap;
    for (uint32_t i = 0; i < n; ++i) heap.push({angleAt(i), {i, 0}});
    std::vector<uint8_t> gone(n, 0);
    size_t left = n, stuck = 0;
    while (left > 3 && !heap.empty()) {
        auto [ang, iv] = heap.top();
        heap.pop();
        const uint32_t i = iv.first;
        if (gone[i] || iv.second != version[i]) continue;
        if (blocked(prev[i], next[i])) {
            if (++stuck > 2 * left) return false;
            version[i]++;
            heap.push({ang + 10.0, {i, version[i]}});
            continue;
        }
        stuck = 0;
        const uint32_t a = prev[i], c = next[i];
        out.insert(out.end(), {a, i, c});
        edgeN[a] = unitOrZero(triNormal(P(a), P(i), P(c)));
        next[a] = c;
        prev[c] = a;
        gone[i] = 1;
        --left;
        for (uint32_t j : {a, c}) {
            version[j]++;
            heap.push({angleAt(j), {j, version[j]}});
        }
    }
    if (left != 3) return false;
    uint32_t i = 0;
    while (gone[i]) ++i;
    out.insert(out.end(), {prev[i], i, next[i]});
    return true;
}

// Triangulates one hole. Patch corners are loop indices, kCentre for an added middle vertex.
std::vector<uint32_t> fillHole(const Work& w, const Loop& L) {
    const size_t n = L.v.size();
    std::vector<uint32_t> out;
    if (n == 3) return {0, 1, 2};
    // A diagonal must not repeat an edge that already exists.
    auto blocked = [&](size_t i, size_t k) {
        const size_t d = (k + n - i) % n;
        if (d == 1 || d == n - 1) return false;
        return hasEdge(w, L.v[i], L.v[k]);
    };
    std::vector<Vec3> ownerN(n);
    for (size_t i = 0; i < n; ++i) ownerN[i] = faceUnit(w, L.owner[i]);
    // Plane of the hole: Newell's normal follows the loop's winding.
    Vec3 c(0, 0, 0);
    double nx = 0, ny = 0, nz = 0;
    for (size_t i = 0; i < n; ++i) {
        const Vec3 a = w.P[L.v[i]], b = w.P[L.v[(i + 1) % n]];
        c += a;
        nx += ((double)a.y - b.y) * ((double)a.z + b.z);
        ny += ((double)a.z - b.z) * ((double)a.x + b.x);
        nz += ((double)a.x - b.x) * ((double)a.y + b.y);
    }
    c = c / (float)n;
    const Vec3 loopN = unitOrZero(Vec3((float)nx, (float)ny, (float)nz));
    bool planar = length2(loopN) > 0;
    if (planar) {
        float dev = 0;
        for (uint32_t v : L.v) dev = std::max(dev, std::fabs(dot(w.P[v] - c, loopN)));
        planar = dev < 1e-4f * w.diag;
    }
    if (planar && n <= kEarClipMaxEdges) {
        const Vec3 e1 = normalize(cross(loopN, std::fabs(loopN.x) < 0.9f ? Vec3(1, 0, 0) : Vec3(0, 1, 0)));
        const Vec3 e2 = cross(loopN, e1);
        std::vector<double> xy(2 * n);
        for (size_t i = 0; i < n; ++i) {
            const Vec3 d = w.P[L.v[i]] - c;
            xy[2 * i] = dot(d, e1);
            xy[2 * i + 1] = dot(d, e2);
        }
        if (earClip(xy, blocked, out)) return out;
        out.clear();
    }
    if (n <= kLiepaMaxEdges) {
        if (fillLiepa(w, L, ownerN, blocked, out)) return out;
        out.clear();
    }
    if (fillGreedy(w, L, ownerN, length2(loopN) > 0 ? loopN : unitOrZero(ownerN[0]), blocked, out)) return out;
    // Last resort: a fan around the middle of the hole.
    out.clear();
    for (size_t i = 0; i < n; ++i) out.insert(out.end(), {(uint32_t)i, (uint32_t)((i + 1) % n), kCentre});
    return out;
}

// ---------------------------------------------------------------- pieces and nesting

// Vertical-ray index: which faces lie above a point (for inside/outside tests).
class ZRays {
public:
    ZRays(const Work& w, const std::vector<uint32_t>& faces) : w_(w) {
        for (uint32_t f : faces)
            for (int k = 0; k < 3; ++k) box_.expand(w.P[w.T[3 * f + k]]);
        if (!box_.valid()) return;
        const Vec3 s = box_.size();
        const double cells = std::clamp((double)faces.size() / 2.0, 1.0, 262144.0);
        const double aspect = std::max(1e-3, (double)s.x / std::max(1e-9f, s.y));
        gx_ = std::clamp((int)std::sqrt(cells * aspect), 1, 1024);
        gy_ = std::clamp((int)(cells / gx_), 1, 1024);
        sx_ = gx_ / std::max(1e-9f, s.x);
        sy_ = gy_ / std::max(1e-9f, s.y);
        off_.assign((size_t)gx_ * gy_ + 1, 0);
        auto range = [&](uint32_t f, int& x0, int& x1, int& y0, int& y1) {
            Box3 b;
            for (int k = 0; k < 3; ++k) b.expand(w.P[w.T[3 * f + k]]);
            x0 = cx(b.min.x);
            x1 = cx(b.max.x);
            y0 = cy(b.min.y);
            y1 = cy(b.max.y);
            return (x1 - x0 + 1) * (y1 - y0 + 1);
        };
        for (uint32_t f : faces) {
            int x0, x1, y0, y1;
            if (range(f, x0, x1, y0, y1) > 256) continue;
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) off_[(size_t)y * gx_ + x + 1]++;
        }
        for (size_t i = 1; i < off_.size(); ++i) off_[i] += off_[i - 1];
        idx_.resize(off_.back());
        std::vector<uint32_t> fill(off_.begin(), off_.end() - 1);
        for (uint32_t f : faces) {
            int x0, x1, y0, y1;
            if (range(f, x0, x1, y0, y1) > 256) {
                big_.push_back(f);
                continue;
            }
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) idx_[fill[(size_t)y * gx_ + x]++] = f;
        }
    }

    // Calls hit(face) for every face the upward ray from p passes through.
    template <typename Hit>
    void cast(Vec3 p, Hit&& hit) const {
        if (!box_.valid()) return;
        // Off-grid nudge so the ray misses edges and corners.
        const float j = 1e-6f * std::max(1e-6f, length(box_.size()));
        p.x += j * 0.7548777f;
        p.y += j * 0.5698403f;
        auto test = [&](uint32_t f) {
            const Vec3 &a = w_.P[w_.T[3 * f]], &b = w_.P[w_.T[3 * f + 1]], &c = w_.P[w_.T[3 * f + 2]];
            const double d = ((double)b.x - a.x) * ((double)c.y - a.y) - ((double)b.y - a.y) * ((double)c.x - a.x);
            if (d == 0) return;
            const double u = (((double)b.x - p.x) * ((double)c.y - p.y) - ((double)b.y - p.y) * ((double)c.x - p.x)) / d;
            const double v = (((double)c.x - p.x) * ((double)a.y - p.y) - ((double)c.y - p.y) * ((double)a.x - p.x)) / d;
            const double t = 1.0 - u - v;
            if (u < 0 || v < 0 || t < 0) return;
            const double z = u * a.z + v * b.z + t * c.z;
            if (z > p.z) hit(f);
        };
        if (p.x >= box_.min.x && p.x <= box_.max.x && p.y >= box_.min.y && p.y <= box_.max.y) {
            const size_t cell = (size_t)cy(p.y) * gx_ + cx(p.x);
            for (uint32_t i = off_[cell]; i < off_[cell + 1]; ++i) test(idx_[i]);
        }
        for (uint32_t f : big_) test(f);
    }

private:
    int cx(float x) const { return std::clamp((int)((x - box_.min.x) * sx_), 0, gx_ - 1); }
    int cy(float y) const { return std::clamp((int)((y - box_.min.y) * sy_), 0, gy_ - 1); }

    const Work& w_;
    Box3 box_;
    int gx_ = 1, gy_ = 1;
    float sx_ = 1, sy_ = 1;
    std::vector<uint32_t> off_, idx_, big_;
};

struct Comp {
    uint32_t faces = 0;
    double area = 0, volume = 0;  // volume with the decided orientation
    bool closed = true;
    bool remove = false, flip = false;
    Box3 box;
    std::vector<uint32_t> list;
};

// ---------------------------------------------------------------- the pipeline

struct Pipeline {
    const Model& m;
    uint32_t mask;
    std::vector<Work> works;
    uint32_t loopsBefore = 0;

    bool on(RepairKind k) const { return (mask & repairBit(k)) != 0; }

    void prepareAll(Progress ph);
    void facesStage(Work& w, Progress pp);
    void edgesStage(Work& w, Progress pp);
    void orientStage(Work& w, Progress pp);
    void holesStage(Work& w, Progress pp);
    void shellsStage(Work& w, Progress pp);
};

void Pipeline::facesStage(Work& w, Progress pp) {
    // Faces that are not even triangles (non-finite or repeated corners).
    uint32_t bad = 0;
    for (size_t f = 0; f < w.faceCount(); ++f)
        if (w.flags[f] & kInert) {
            ++bad;
            w.affected[(int)RepairKind::Degenerate].push_back(w.src[f]);
            if (on(RepairKind::Degenerate)) w.flags[f] = kDead;
        }
    if (bad && on(RepairKind::Degenerate)) w.dirty();
    const uint32_t zero = fixDegenerate(w, [](size_t) { return true; }, on(RepairKind::Degenerate), RepairKind::Degenerate,
                                        pp.sub(0.f, 0.5f));
    w.found[(int)RepairKind::Degenerate] += bad + zero;
    if (on(RepairKind::Degenerate)) w.fixed[(int)RepairKind::Degenerate] += bad + zero;
    const uint32_t dups = fixDuplicates(w, on(RepairKind::Duplicates), false, pp.sub(0.5f, 1.f));
    w.found[(int)RepairKind::Duplicates] += dups;
    if (on(RepairKind::Duplicates)) w.fixed[(int)RepairKind::Duplicates] += dups;
}

void Pipeline::edgesStage(Work& w, Progress pp) {
    edgePass(w, pp.sub(0.f, 0.3f));
    // Cracks: snap open-boundary vertices that nearly touch (part of filling holes).
    if (on(RepairKind::Holes)) {
        const uint32_t before = boundaryGroups(w);
        const float eps = std::min(w.diag * 1e-4f, 0.02f);
        if (before && stitch(w, eps)) {
            // Snapping can squash faces or stack them: tidy up just those.
            fixDegenerate(w, [&](size_t f) { return (w.flags[f] & kMark) != 0; }, true, RepairKind::Holes, pp.sub(0.3f, 0.4f));
            fixDuplicates(w, true, true, pp.sub(0.4f, 0.5f));
            for (uint8_t& fl : w.flags) fl &= (uint8_t)~kMark;
            edgePass(w, pp.sub(0.5f, 0.6f));
            const uint32_t after = boundaryGroups(w);
            const uint32_t closed = before > after ? before - after : 0;
            w.found[(int)RepairKind::Holes] += closed;
            w.fixed[(int)RepairKind::Holes] += closed;
        }
    }
    const uint32_t nm = fixNonManifold(w, on(RepairKind::NonManifold), pp.sub(0.6f, 0.9f));
    w.found[(int)RepairKind::NonManifold] += nm;
    if (on(RepairKind::NonManifold)) w.fixed[(int)RepairKind::NonManifold] += nm;
    edgePass(w, pp.sub(0.9f, 1.f));
}

void Pipeline::orientStage(Work& w, Progress pp) {
    std::vector<uint8_t> flip;
    orientPieces(w, flip);
    pp.report(0.5f);
    if (on(RepairKind::Normals)) {
        for (size_t f = 0; f < flip.size(); ++f)
            if (flip[f]) w.flip((uint32_t)f);
        edgePass(w, pp.sub(0.5f, 1.f));
    } else {
        w.bfsFlip = std::move(flip);
    }
}

void Pipeline::holesStage(Work& w, Progress pp) {
    std::vector<Loop> traced;
    traceLoops(w, traced);
    if (traced.empty()) return;
    pp.report(0.05f);
    // The piece around each hole: loose bits are left to the loose-piece step (capping a stray
    // triangle would only make a flat pillow), and a flat open sheet is not capped unasked.
    std::vector<uint32_t> compOf;
    const uint32_t nc = countPieces(w, &compOf);
    std::vector<uint32_t> faces(nc, 0), loopsOf(nc, 0);
    std::vector<uint8_t> open(nc, 0);
    std::vector<double> area(nc, 0.0);
    for (size_t f = 0; f < w.faceCount(); ++f) {
        if (!w.alive(f)) continue;
        const uint32_t c = compOf[f];
        faces[c]++;
        area[c] += 0.5 * std::sqrt(cross2(w.P[w.T[3 * f]], w.P[w.T[3 * f + 1]], w.P[w.T[3 * f + 2]]));
        for (int k = 0; k < 3; ++k) open[c] |= w.cnt[3 * f + k] == 1;
    }
    for (const Loop& L : traced) loopsOf[compOf[L.owner[0]]]++;
    uint32_t largest = 0;
    for (uint32_t c = 1; c < nc; ++c)
        if (area[c] > area[largest]) largest = c;
    pp.report(0.1f);
    const float maxPerimeter = kSmallHolePerimeter * w.diag;
    for (Loop& L : traced) {
        const uint32_t c = compOf[L.owner[0]];
        // A flat sheet: one rim, and no more surface than the cap would add.
        bool sheet = false;
        if (loopsOf[c] == 1) {
            double nx = 0, ny = 0, nz = 0;
            const size_t n = L.v.size();
            for (size_t i = 0; i < n; ++i) {
                const Vec3 a = w.P[L.v[i]], b = w.P[L.v[(i + 1) % n]];
                nx += ((double)a.y - b.y) * ((double)a.z + b.z);
                ny += ((double)a.z - b.z) * ((double)a.x + b.x);
                nz += ((double)a.x - b.x) * ((double)a.y + b.y);
            }
            sheet = area[c] <= 1.02 * 0.5 * std::sqrt(nx * nx + ny * ny + nz * nz);
        }
        if (sheet && open[c] && faces[c] < kLooseFaces && c != largest) continue;  // a loose bit
        L.large = sheet || (L.v.size() > kSmallHoleEdges && L.perimeter >= maxPerimeter);
        const RepairKind kind = L.large ? RepairKind::LargeHoles : RepairKind::Holes;
        w.found[(int)kind]++;
        for (uint32_t o : L.owner) w.note(kind, o);
        w.loops.push_back(std::move(L));
    }
    if (w.loops.empty()) return;
    std::vector<uint32_t> todo;
    for (uint32_t i = 0; i < w.loops.size(); ++i)
        if (on(w.loops[i].large ? RepairKind::LargeHoles : RepairKind::Holes)) todo.push_back(i);
    if (todo.empty()) return;
    // Holes are independent: fill them in parallel, add the patches in loop order.
    std::vector<std::vector<uint32_t>> patches(todo.size());
    std::atomic<size_t> next{0};
    std::atomic<bool> cancelled{false};
    auto worker = [&](bool reporter) {
        for (;;) {
            if (cancelled) return;
            const size_t i = next.fetch_add(1);
            if (i >= todo.size()) return;
            patches[i] = fillHole(w, w.loops[todo[i]]);
            if (reporter) {
                try {
                    pp.report(0.1f + 0.7f * (float)(i + 1) / (float)todo.size());
                } catch (const CancelledError&) {
                    cancelled = true;
                }
            }
        }
    };
    const unsigned threads = std::min<unsigned>(workerCount(), (unsigned)todo.size());
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < threads; ++t) pool.emplace_back(worker, false);
    worker(true);
    for (auto& th : pool) th.join();
    if (cancelled) throw CancelledError();
    for (size_t i = 0; i < todo.size(); ++i) {
        Loop& L = w.loops[todo[i]];
        const auto& tri = patches[i];
        uint32_t centre = kNone;
        auto vert = [&](uint32_t c) {
            if (c != kCentre) return L.v[c];
            if (centre == kNone) {
                Vec3 sum(0, 0, 0);
                for (uint32_t v : L.v) sum += w.P[v];
                centre = w.addVertex(sum / (float)L.v.size(), L.v[0]);
            }
            return centre;
        };
        const uint32_t from = w.src[L.owner[0]];
        for (size_t k = 0; k + 2 < tri.size(); k += 3) w.addFace(vert(tri[k]), vert(tri[k + 1]), vert(tri[k + 2]), from, kNew);
        L.filled = true;
        w.fixed[(int)(L.large ? RepairKind::LargeHoles : RepairKind::Holes)]++;
    }
    // A patch across a crack can contain slivers: fold them into their neighbours.
    fixDegenerate(w, [&](size_t f) { return (w.flags[f] & kNew) != 0; }, true, RepairKind::Holes, pp.sub(0.8f, 0.9f));
    edgePass(w, pp.sub(0.9f, 1.f));
}

void Pipeline::shellsStage(Work& w, Progress pp) {
    edgePass(w, pp.sub(0.f, 0.1f));
    const size_t nf = w.faceCount();
    std::vector<uint32_t> compOf;
    const uint32_t nc = countPieces(w, &compOf);
    if (nc == 0) return;
    // Orientation as decided (applied, or still pending when turning faces is off).
    auto turned = [&](size_t f) { return f < w.bfsFlip.size() && w.bfsFlip[f]; };
    std::vector<Comp> comps(nc);
    Vec3 ref(0, 0, 0);  // volumes relative to the part's middle (better precision)
    {
        Box3 b;
        for (size_t f = 0; f < nf; ++f)
            if (w.alive(f))
                for (int k = 0; k < 3; ++k) b.expand(w.P[w.T[3 * f + k]]);
        if (b.valid()) ref = b.center();
    }
    for (size_t f = 0; f < nf; ++f) {
        if (!w.alive(f)) continue;
        Comp& c = comps[compOf[f]];
        c.faces++;
        c.list.push_back((uint32_t)f);
        const Vec3 a = w.P[w.T[3 * f]] - ref, b = w.P[w.T[3 * f + 1]] - ref, d = w.P[w.T[3 * f + 2]] - ref;
        c.area += 0.5 * std::sqrt(cross2(a, b, d));
        double v6 = (double)a.x * ((double)b.y * d.z - (double)b.z * d.y) - (double)a.y * ((double)b.x * d.z - (double)b.z * d.x) +
                    (double)a.z * ((double)b.x * d.y - (double)b.y * d.x);
        c.volume += turned(f) ? -v6 / 6.0 : v6 / 6.0;
        for (int k = 0; k < 3; ++k) {
            if (w.cnt[3 * f + k] != 2) c.closed = false;
            c.box.expand(w.P[w.T[3 * f + k]]);
        }
    }
    pp.report(0.3f);
    // The part's main piece: the largest by area.
    uint32_t main = 0;
    for (uint32_t i = 1; i < nc; ++i)
        if (comps[i].area > comps[main].area) main = i;
    const double mainArea = comps[main].area, mainVolume = std::fabs(comps[main].volume);
    std::vector<uint32_t> candidates;
    for (uint32_t i = 0; i < nc; ++i) {
        if (i == main) continue;
        const Comp& c = comps[i];
        const bool tiny = c.area < kDebrisArea * mainArea && std::fabs(c.volume) < kDebrisVolume * std::max(mainVolume, 1e-12);
        if ((!c.closed && c.faces < kLooseFaces) || tiny) candidates.push_back(i);
    }
    // Which closed pieces lie inside which: a piece is inside another when every sample
    // point of it is (rays upwards cross the other an odd number of times).
    std::vector<uint32_t> closedIds;
    for (uint32_t i = 0; i < nc; ++i)
        if (comps[i].closed) closedIds.push_back(i);
    std::vector<std::vector<uint32_t>> inside(nc);  // containers of each closed piece
    if (closedIds.size() >= 2) {
        std::vector<uint32_t> faces;
        for (uint32_t i : closedIds) faces.insert(faces.end(), comps[i].list.begin(), comps[i].list.end());
        ZRays rays(w, faces);
        std::vector<uint32_t> crossings(nc, 0), touched;
        for (uint32_t i : closedIds) {
            const Comp& c = comps[i];
            const size_t samples = std::min<size_t>(8, c.list.size());
            std::vector<uint32_t> odd;  // pieces every sample so far is inside
            for (size_t s = 0; s < samples; ++s) {
                const uint32_t f = c.list[s * c.list.size() / samples];
                const Vec3 p = (w.P[w.T[3 * f]] + w.P[w.T[3 * f + 1]] + w.P[w.T[3 * f + 2]]) / 3.f;
                touched.clear();
                rays.cast(p, [&](uint32_t g) {
                    const uint32_t cg = compOf[g];
                    if (cg == i) return;
                    if (crossings[cg]++ == 0) touched.push_back(cg);
                });
                std::vector<uint32_t> now;
                for (uint32_t cg : touched)
                    if (crossings[cg] % 2 == 1) now.push_back(cg);
                for (uint32_t cg : touched) crossings[cg] = 0;
                std::sort(now.begin(), now.end());
                if (s == 0) odd = now;
                else {
                    std::vector<uint32_t> both;
                    std::set_intersection(odd.begin(), odd.end(), now.begin(), now.end(), std::back_inserter(both));
                    odd.swap(both);
                }
                if (odd.empty()) break;
            }
            inside[i] = odd;
        }
    }
    pp.report(0.7f);
    // Loose debris, but never a cavity or a piece inside another one.
    uint32_t debris = 0;
    for (uint32_t i : candidates) {
        Comp& c = comps[i];
        if (c.closed && !inside[i].empty()) continue;
        c.remove = true;
        ++debris;
        Piece pc;
        pc.box = c.box;
        pc.faces = c.faces;
        pc.removed = on(RepairKind::Shells);
        w.pieces.push_back(pc);
        for (uint32_t f : c.list) w.note(RepairKind::Shells, f);
    }
    w.found[(int)RepairKind::Shells] += debris;
    if (on(RepairKind::Shells)) {
        w.fixed[(int)RepairKind::Shells] += debris;
        for (Comp& c : comps)
            if (c.remove)
                for (uint32_t f : c.list) w.kill(f);
    }
    // Outward orientation: closed pieces by volume, with cavities (inside an odd number of
    // other pieces) facing in; open pieces by whether their outermost points face out.
    const float cos85 = 0.0871557f;
    for (uint32_t i = 0; i < nc; ++i) {
        Comp& c = comps[i];
        if (c.remove && on(RepairKind::Shells)) continue;
        if (c.closed) {
            uint32_t depth = 0;
            for (uint32_t o : inside[i])
                if (!(comps[o].remove && on(RepairKind::Shells))) ++depth;
            const bool wantPositive = depth % 2 == 0;
            if (c.volume != 0 && (c.volume > 0) != wantPositive) c.flip = true;
            continue;
        }
        int votes = 0;
        for (int axis = 0; axis < 3; ++axis)
            for (int sgn = -1; sgn <= 1; sgn += 2) {
                // The outermost corner along this direction, and the faces there.
                uint32_t best = kNone;
                float bestD = -std::numeric_limits<float>::max();
                for (uint32_t f : c.list)
                    for (int k = 0; k < 3; ++k) {
                        const float d = sgn * w.P[w.T[3 * f + k]][axis];
                        if (d > bestD) {
                            bestD = d;
                            best = w.T[3 * f + k];
                        }
                    }
                Vec3 sum(0, 0, 0);
                for (uint32_t s = w.starOff[best]; s < w.starOff[best + 1]; ++s) {
                    const uint32_t g = w.star[s];
                    if (compOf[g] != i) continue;
                    const Vec3 nrm = triNormal(w.P[w.T[3 * g]], w.P[w.T[3 * g + 1]], w.P[w.T[3 * g + 2]]);
                    sum += turned(g) ? -nrm : nrm;
                }
                const float l = length(sum);
                if (l <= 0) continue;
                const float along = sgn * sum[axis] / l;
                if (along > cos85) ++votes;
                else if (along < -cos85) --votes;
            }
        if (votes < 0) c.flip = true;
    }
    // Count (and with Normals on, apply) the turned faces.
    uint32_t turnedFaces = 0;
    for (uint32_t i = 0; i < nc; ++i) {
        Comp& c = comps[i];
        if (c.remove && on(RepairKind::Shells)) continue;
        for (uint32_t f : c.list) {
            if (on(RepairKind::Normals)) {
                if (c.flip) w.flip(f);
                if ((w.flags[f] & kFlipped) && !(w.flags[f] & kNew)) {
                    ++turnedFaces;
                    w.note(RepairKind::Normals, f);
                }
            } else if ((turned(f) != c.flip) && !(w.flags[f] & kNew)) {
                ++turnedFaces;
                w.note(RepairKind::Normals, f);
            }
        }
    }
    w.found[(int)RepairKind::Normals] += turnedFaces;
    if (on(RepairKind::Normals)) w.fixed[(int)RepairKind::Normals] += turnedFaces;
    pp.report(0.9f);
    // Watertight: every edge left has exactly two faces.
    bool tight = true;
    for (size_t f = 0; f < nf && tight; ++f) {
        if (!w.alive(f)) continue;
        for (int k = 0; k < 3; ++k)
            if (w.cnt[3 * f + k] != 2) tight = false;
    }
    w.watertight = tight;
    pp.report(1.f);
}

// ---------------------------------------------------------------- building the result

bool touched(const Work& w) {
    if (w.faceCount() != w.triCount) return true;
    for (uint8_t f : w.flags)
        if (f & (kDead | kNew | kFlipped | kModified)) return true;
    return false;
}

// The part exactly as it was (render vertices, normals, colours and CAD edges kept).
void emitCopy(const Model& m, const Part& p, const std::vector<uint32_t>& partEdges, RawPart& rp) {
    rp.positions.assign(m.positions.begin() + (size_t)p.firstVertex * 3, m.positions.begin() + (size_t)(p.firstVertex + p.vertexCount) * 3);
    rp.normals.assign(m.normals.begin() + (size_t)p.firstVertex * 3, m.normals.begin() + (size_t)(p.firstVertex + p.vertexCount) * 3);
    rp.indices.resize(p.indexCount);
    for (uint32_t i = 0; i < p.indexCount; ++i) rp.indices[i] = m.indices[p.firstIndex + i] - p.firstVertex;
    for (uint32_t e : partEdges) rp.edges.push_back(e - p.firstVertex);
    if (p.hasVertexColors && !m.colors.empty())
        rp.vertexColors.assign(m.colors.begin() + p.firstVertex, m.colors.begin() + p.firstVertex + p.vertexCount);
}

// A repaired part as an indexed mesh; normals are worked out again from the crease angle.
void emitMesh(const Model& m, const Part& p, Work& w, RawPart& rp, std::vector<uint32_t>& outFaces) {
    const size_t nf = w.faceCount();
    std::vector<uint32_t> remap(w.P.size(), kNone);
    for (size_t f = 0; f < nf; ++f) {
        if (!w.alive(f)) continue;
        outFaces.push_back((uint32_t)f);
        for (int k = 0; k < 3; ++k) remap[w.T[3 * f + k]] = 0;
    }
    uint32_t next = 0;
    for (size_t v = 0; v < remap.size(); ++v)
        if (remap[v] == 0) {
            remap[v] = next++;
            rp.positions.insert(rp.positions.end(), {w.P[v].x, w.P[v].y, w.P[v].z});
        }
    rp.indices.reserve(outFaces.size() * 3);
    for (uint32_t f : outFaces)
        for (int k = 0; k < 3; ++k) rp.indices.push_back(remap[w.T[3 * f + k]]);
    rp.welded = true;
    if (!p.hasVertexColors || m.colors.empty()) return;
    // Colours per position when every copy of a position has the same colour, else per face.
    std::vector<uint32_t> posColor(w.inputVerts, 0);
    std::vector<uint8_t> seen(w.inputVerts, 0);
    bool perPosition = true;
    for (uint32_t v = p.firstVertex; v < p.firstVertex + p.vertexCount && perPosition; ++v) {
        const uint32_t id = m.posIds[v] - w.posBase;
        if (!seen[id]) {
            seen[id] = 1;
            posColor[id] = m.colors[v];
        } else if (posColor[id] != m.colors[v]) {
            perPosition = false;
        }
    }
    if (perPosition) {
        rp.vertexColors.resize(next);
        for (size_t v = 0; v < remap.size(); ++v) {
            if (remap[v] == kNone) continue;
            uint32_t o = (uint32_t)v;
            while (o >= w.inputVerts) o = w.origin[o - w.inputVerts];
            rp.vertexColors[remap[v]] = seen[o] ? posColor[o] : 0xFFFFFFFFu;
        }
    } else {
        rp.faceColors.reserve(outFaces.size());
        for (uint32_t f : outFaces) rp.faceColors.push_back(m.colors[m.indices[3 * (size_t)w.src[f]]]);
    }
}

// A repaired part keeping the input's render vertices (CAD normals and edges) wherever a face
// is unchanged; turned faces get mirrored normals, new corners flat ones.
void emitCad(const Model& m, const Part& p, Work& w, const std::vector<uint32_t>& partEdges, RawPart& rp,
             std::vector<uint32_t>& outFaces) {
    const bool colors = p.hasVertexColors && !m.colors.empty();
    struct FlatKey {
        uint32_t v, nx, ny, nz;
        bool operator==(const FlatKey& o) const { return v == o.v && nx == o.nx && ny == o.ny && nz == o.nz; }
    };
    struct FlatHash {
        size_t operator()(const FlatKey& k) const {
            uint64_t h = (uint64_t)k.v * 0x9E3779B97F4A7C15ull;
            h ^= ((uint64_t)k.nx * 0xC2B2AE3D27D4EB4Full) + (h >> 29);
            h ^= ((uint64_t)k.ny * 0x165667B19E3779F9ull) + (h >> 31);
            h ^= (uint64_t)k.nz + (h >> 27);
            return (size_t)h;
        }
    };
    std::unordered_map<uint64_t, uint32_t> copies;
    std::unordered_map<FlatKey, uint32_t, FlatHash> flats;
    auto emitVertex = [&](const Vec3& pos, const Vec3& n, uint32_t col) {
        rp.positions.insert(rp.positions.end(), {pos.x, pos.y, pos.z});
        rp.normals.insert(rp.normals.end(), {n.x, n.y, n.z});
        if (colors) rp.vertexColors.push_back(col);
        return (uint32_t)(rp.positions.size() / 3 - 1);
    };
    auto copyOf = [&](uint32_t rv, bool turned) {
        const uint64_t key = (uint64_t)rv * 2 + (turned ? 1 : 0);
        auto it = copies.find(key);
        if (it != copies.end()) return it->second;
        const Vec3 pos = w.P[w.resolve(m.posIds[rv] - w.posBase)];
        const Vec3 n = turned ? -m.normal(rv) : m.normal(rv);
        const uint32_t id = emitVertex(pos, n, colors ? m.colors[rv] : 0);
        copies.emplace(key, id);
        return id;
    };
    auto flatOf = [&](uint32_t v, const Vec3& n, uint32_t col) {
        FlatKey key{v, 0, 0, 0};
        std::memcpy(&key.nx, &n.x, 4);
        std::memcpy(&key.ny, &n.y, 4);
        std::memcpy(&key.nz, &n.z, 4);
        auto it = flats.find(key);
        if (it != flats.end()) return it->second;
        const uint32_t id = emitVertex(w.P[v], n, col);
        flats.emplace(key, id);
        return id;
    };
    const size_t nf = w.faceCount();
    for (size_t f = 0; f < nf; ++f) {
        if (w.flags[f] & kDead) continue;
        outFaces.push_back((uint32_t)f);
        const uint32_t s = w.src[f];
        if (w.flags[f] & kInert) {
            for (int k = 0; k < 3; ++k) rp.indices.push_back(copyOf(m.indices[3 * (size_t)s + k], false));
            continue;
        }
        const bool isNew = (w.flags[f] & kNew) != 0, turned = (w.flags[f] & kFlipped) != 0;
        const Vec3 fn = normalize(triNormal(w.P[w.T[3 * f]], w.P[w.T[3 * f + 1]], w.P[w.T[3 * f + 2]]));
        const uint32_t col = colors ? m.colors[m.indices[3 * (size_t)s]] : 0;
        for (int k = 0; k < 3; ++k) {
            const uint32_t v = w.T[3 * f + k];
            uint32_t out = kNone;
            if (!isNew)
                for (int j = 0; j < 3 && out == kNone; ++j) {
                    const uint32_t rv = m.indices[3 * (size_t)s + j];
                    if (w.resolve(m.posIds[rv] - w.posBase) == v) out = copyOf(rv, turned);
                }
            if (out == kNone) out = flatOf(v, fn, col);
            rp.indices.push_back(out);
        }
    }
    for (size_t i = 0; i + 1 < partEdges.size(); i += 2) {
        uint32_t ends[2];
        bool ok = true;
        for (int k = 0; k < 2 && ok; ++k) {
            const uint64_t rv = partEdges[i + k];
            auto it = copies.find(rv * 2);
            if (it == copies.end()) it = copies.find(rv * 2 + 1);
            if (it == copies.end()) ok = false;
            else ends[k] = it->second;
        }
        if (ok) rp.edges.insert(rp.edges.end(), {ends[0], ends[1]});
    }
}

// Groups the input triangles of one kind into spots (pieces of surface joined at corners).
void addSpots(const Model& m, RepairKind kind, std::vector<uint32_t> tris, bool fixed, std::vector<RepairSpot>& out) {
    if (tris.empty()) return;
    std::sort(tris.begin(), tris.end());
    tris.erase(std::unique(tris.begin(), tris.end()), tris.end());
    std::unordered_map<uint32_t, uint32_t> parent;
    auto find = [&](uint32_t x) {
        auto it = parent.find(x);
        if (it == parent.end()) {
            parent.emplace(x, x);
            return x;
        }
        uint32_t r = x;
        while (parent[r] != r) r = parent[r];
        while (parent[x] != r) {
            uint32_t n = parent[x];
            parent[x] = r;
            x = n;
        }
        return r;
    };
    for (uint32_t t : tris) {
        uint32_t a = find(m.posIds[m.indices[3 * (size_t)t]]);
        for (int k = 1; k < 3; ++k) {
            const uint32_t b = find(m.posIds[m.indices[3 * (size_t)t + k]]);
            if (a == b) continue;
            parent[std::max(a, b)] = std::min(a, b);
            a = std::min(a, b);
        }
    }
    struct Group {
        Vec3 sum;
        Box3 box;
        uint32_t count = 0, first = 0;
    };
    std::unordered_map<uint32_t, Group> groups;
    for (uint32_t t : tris) {
        Group& g = groups[find(m.posIds[m.indices[3 * (size_t)t]])];
        if (g.count == 0) g.first = t;
        Vec3 c(0, 0, 0);
        for (int k = 0; k < 3; ++k) {
            const Vec3 p = m.vertex(m.indices[3 * (size_t)t + k]);
            c += p;
            g.box.expand(p);
        }
        g.sum += c / 3.f;
        g.count++;
    }
    std::vector<Group> list;
    for (auto& kv : groups) list.push_back(kv.second);
    std::sort(list.begin(), list.end(), [](const Group& a, const Group& b) { return a.count != b.count ? a.count > b.count : a.first < b.first; });
    for (size_t i = 0; i < list.size() && i < kMaxSpotsPerKind; ++i) {
        RepairSpot s;
        s.kind = kind;
        s.center = list[i].sum / (float)list[i].count;
        s.radius = std::max(1e-3f, list[i].box.radius());
        s.count = list[i].count;
        s.part = m.partIds[m.indices[3 * (size_t)list[i].first]];
        s.fixed = fixed;
        out.push_back(s);
    }
}

RepairResult run(const Model& m, uint32_t mask, const RepairOptions& opt, bool build, Progress progress) {
    RepairResult r;
    r.mask = mask & kRepairAll;
    r.trianglesBefore = m.triangleCount();
    r.volumeBefore = m.totalVolume();
    for (int k = 0; k < kRepairKindCount; ++k) r.steps[k].kind = (RepairKind)k;
    Pipeline pl{m, r.mask, {}, 0};
    const size_t np = m.parts.size();
    pl.works.resize(np);
    std::vector<float> cum(np + 1, 0.f);
    {
        double total = 0;
        for (const Part& p : m.parts) total += (double)p.indexCount + 1;
        double acc = 0;
        for (size_t i = 0; i < np; ++i) {
            acc += (double)m.parts[i].indexCount + 1;
            cum[i + 1] = (float)(acc / total);
        }
    }
    const float stretch = build ? 1.f : 1.f / kRepairStageRebuild;
    auto stage = [&](float b, float e) { return progress.sub(b * stretch, std::min(1.f, e * stretch)); };
    auto forParts = [&](float b, float e, auto&& fn) {
        Progress ph = stage(b, e);
        for (size_t i = 0; i < np; ++i) {
            Progress pp = ph.sub(cum[i], cum[i + 1]);
            fn(pl.works[i], pp);
            pp.report(1.f);
        }
    };

    forParts(0.f, kRepairStageFaces, [&](Work& w, Progress pp) {
        prepare(m, (uint32_t)(&w - pl.works.data()), w);
        pp.report(0.3f);
        // The input as it is: open, non-manifold and inconsistent edges, connected pieces.
        EdgeStats st = edgePass(w, pp.sub(0.3f, 0.9f));
        w.openEdges = st.open;
        w.nonManifoldEdges = st.nonManifold;
        w.flippedEdges = st.flipped;
        w.shells = countPieces(w, nullptr);
    });
    forParts(kRepairStageFaces, kRepairStageEdges, [&](Work& w, Progress pp) { pl.facesStage(w, pp); });
    forParts(kRepairStageEdges, kRepairStageOrient, [&](Work& w, Progress pp) { pl.edgesStage(w, pp); });
    forParts(kRepairStageOrient, kRepairStageHoles, [&](Work& w, Progress pp) { pl.orientStage(w, pp); });
    forParts(kRepairStageHoles, kRepairStageShells, [&](Work& w, Progress pp) { pl.holesStage(w, pp); });
    forParts(kRepairStageShells, kRepairStageRebuild, [&](Work& w, Progress pp) { pl.shellsStage(w, pp); });

    // A part the repair would empty (say, nothing but a double-sided sheet) stays as it was.
    for (Work& w : pl.works) {
        bool any = false;
        for (size_t f = 0; f < w.faceCount() && !any; ++f) any = !(w.flags[f] & kDead);
        if (!any && w.triCount) {
            w.fallback = true;
            std::fill(std::begin(w.fixed), std::end(w.fixed), 0u);
        }
    }

    // Totals, problem triangles and spots.
    bool watertight = true;
    std::vector<uint32_t> problems;
    for (Work& w : pl.works) {
        for (int k = 0; k < kRepairKindCount; ++k) {
            r.steps[k].found += w.found[k];
            r.steps[k].fixed += w.fixed[k];
        }
        r.openEdges += w.openEdges;
        r.nonManifoldEdges += w.nonManifoldEdges;
        r.flippedEdges += w.flippedEdges;
        r.shells += w.shells;
        watertight &= w.fallback ? (w.openEdges == 0 && w.nonManifoldEdges == 0) : w.watertight;
        for (int k = 0; k < kRepairKindCount; ++k) problems.insert(problems.end(), w.affected[k].begin(), w.affected[k].end());
    }
    // Faces the loader already dropped count as degenerate faces fixed (the result has none).
    if (m.droppedFaces) {
        const uint32_t d = (uint32_t)std::min<uint64_t>(m.droppedFaces, UINT32_MAX);
        r.steps[(int)RepairKind::Degenerate].found += d;
        if (r.mask & repairBit(RepairKind::Degenerate)) r.steps[(int)RepairKind::Degenerate].fixed += d;
    }
    std::sort(problems.begin(), problems.end());
    problems.erase(std::unique(problems.begin(), problems.end()), problems.end());
    if (problems.size() > kRepairMaxProblemTriangles) problems.resize(kRepairMaxProblemTriangles);
    r.problemTriangles = std::move(problems);
    for (RepairKind k : {RepairKind::Degenerate, RepairKind::Duplicates, RepairKind::NonManifold, RepairKind::Normals}) {
        std::vector<uint32_t> tris;
        for (Work& w : pl.works) tris.insert(tris.end(), w.affected[(int)k].begin(), w.affected[(int)k].end());
        addSpots(m, k, std::move(tris), (r.mask & repairBit(k)) != 0, r.spots);
    }
    for (Work& w : pl.works) {
        for (const Loop& L : w.loops) {
            RepairSpot s;
            s.kind = L.large ? RepairKind::LargeHoles : RepairKind::Holes;
            Vec3 c(0, 0, 0);
            for (uint32_t v : L.v) c += w.P[v];
            s.center = c / (float)L.v.size();
            for (uint32_t v : L.v) s.radius = std::max(s.radius, length(w.P[v] - s.center));
            s.count = (uint32_t)L.v.size();
            s.part = w.part;
            s.fixed = L.filled && !w.fallback;
            r.spots.push_back(s);
        }
        for (const Piece& pc : w.pieces) {
            RepairSpot s;
            s.kind = RepairKind::Shells;
            s.center = pc.box.center();
            s.radius = std::max(1e-3f, pc.box.radius());
            s.count = pc.faces;
            s.part = w.part;
            s.fixed = pc.removed && !w.fallback;
            r.spots.push_back(s);
        }
    }
    // The places are for pointing at, not for counting: keep the biggest few of each kind.
    std::stable_sort(r.spots.begin(), r.spots.end(), [](const RepairSpot& a, const RepairSpot& b) {
        return a.kind != b.kind ? (int)a.kind < (int)b.kind : a.count > b.count;
    });
    {
        size_t kept = 0, run = 0;
        for (size_t i = 0; i < r.spots.size(); ++i) {
            run = (i > 0 && r.spots[i].kind == r.spots[i - 1].kind) ? run + 1 : 0;
            if (run < kMaxSpotsPerKind) r.spots[kept++] = r.spots[i];
        }
        r.spots.resize(kept);
    }
    r.watertight = watertight;
    r.trianglesAfter = r.trianglesBefore;
    r.volumeAfter = r.volumeBefore;
    if (!build) return r;

    bool anyTouched = false;
    for (Work& w : pl.works) anyTouched |= !w.fallback && touched(w);
    const bool dropDropped = m.droppedFaces > 0 && (r.mask & repairBit(RepairKind::Degenerate));
    if (!anyTouched && !dropDropped) return r;
    progress.report(kRepairStageRebuild);
    if (!anyTouched) {
        // Only the loader's dropped-face count goes away.
        r.model = std::make_unique<Model>(m);
        r.model->droppedFaces = 0;
        return r;
    }

    // Rebuild: unchanged parts are copied as they were, repaired ones rebuilt.
    std::vector<std::vector<uint32_t>> partEdges(np);
    for (size_t i = 0; i + 1 < m.cadEdges.size(); i += 2) {
        const uint32_t a = m.cadEdges[i];
        if (a < m.partIds.size()) {
            auto& pe = partEdges[m.partIds[a]];
            pe.push_back(m.cadEdges[i]);
            pe.push_back(m.cadEdges[i + 1]);
        }
    }
    RawModel raw;
    raw.format = m.format;
    raw.warnings = m.warnings;
    raw.parts.resize(np);
    std::vector<std::vector<uint32_t>> outFaces(np);
    std::vector<uint8_t> copied(np, 0);
    for (size_t i = 0; i < np; ++i) {
        Work& w = pl.works[i];
        const Part& p = m.parts[i];
        RawPart& rp = raw.parts[i];
        rp.name = p.name;
        rp.color = p.hasFileColor ? p.color : 0;
        if (w.fallback || !touched(w)) {
            emitCopy(m, p, partEdges[i], rp);
            copied[i] = 1;
        } else if (!w.splits && !m.cadEdges.empty()) {
            emitCad(m, p, w, partEdges[i], rp, outFaces[i]);
        } else {
            // Faces that are not triangles cannot be rebuilt: they go (counted as fixed).
            uint32_t inert = 0;
            for (size_t f = 0; f < w.faceCount(); ++f) inert += (w.flags[f] & kInert) ? 1 : 0;
            r.steps[(int)RepairKind::Degenerate].fixed += inert;
            emitMesh(m, p, w, rp, outFaces[i]);
        }
    }
    auto model = buildModel(std::move(raw), opt.process, stage(kRepairStageRebuild, 1.f));
    if (model->parts.size() != np) throw std::runtime_error("The repair would lose a part");
    model->name = m.name;
    model->fileSize = m.fileSize;
    model->droppedFaces = dropDropped ? 0 : m.droppedFaces;
    for (size_t i = 0; i < np; ++i) {
        Part& p = model->parts[i];
        p.name = m.parts[i].name;
        p.color = m.parts[i].color;
        p.hasFileColor = m.parts[i].hasFileColor;
        if (copied[i]) continue;
        const Work& w = pl.works[i];
        const uint32_t first = p.firstIndex / 3;
        if (p.indexCount / 3 != outFaces[i].size()) continue;  // never expected; no highlight then
        for (size_t k = 0; k < outFaces[i].size(); ++k)
            if (w.flags[outFaces[i][k]] & (kNew | kFlipped | kModified)) r.changedTriangles.push_back(first + (uint32_t)k);
    }
    r.trianglesAfter = model->triangleCount();
    r.volumeAfter = model->totalVolume();
    r.model = std::move(model);
    return r;
}

}  // namespace

RepairScan scanRepairs(const Model& m, Progress progress) {
    RepairResult r = run(m, kRepairDefault, RepairOptions(), false, std::move(progress));
    RepairScan s;
    for (int k = 0; k < kRepairKindCount; ++k) s.found[k] = r.steps[k].found;
    s.triangles = r.trianglesBefore;
    s.openEdges = r.openEdges;
    s.nonManifoldEdges = r.nonManifoldEdges;
    s.flippedEdges = r.flippedEdges;
    s.shells = r.shells;
    s.holes = s.found[(int)RepairKind::Holes];
    s.largeHoles = s.found[(int)RepairKind::LargeHoles];
    s.looseShells = s.found[(int)RepairKind::Shells];
    s.degenerate = s.found[(int)RepairKind::Degenerate];
    s.duplicates = s.found[(int)RepairKind::Duplicates];
    s.watertight = r.openEdges == 0 && r.nonManifoldEdges == 0;
    s.problemTriangles = std::move(r.problemTriangles);
    s.spots = std::move(r.spots);
    for (RepairSpot& sp : s.spots) sp.fixed = false;
    return s;
}

RepairResult repairModel(const Model& m, uint32_t mask, const RepairOptions& options, Progress progress) {
    return run(m, mask, options, true, std::move(progress));
}

}  // namespace fsv
