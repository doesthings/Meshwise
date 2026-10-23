#include "compare.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <exception>
#include <mutex>
#include <numeric>
#include <thread>

#include "parallel.h"

namespace fsv {

namespace {

constexpr uint32_t kNone = 0xFFFFFFFFu;
constexpr float kInf = std::numeric_limits<float>::max();
constexpr double kTrim = 0.85;       // trimmed ICP keeps the closest 85 % of pairs
constexpr float kNormalCos = 0.5f;   // and drops pairs whose normals differ by more than 60°

using Clock = std::chrono::steady_clock;
double msSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

// ---------------------------------------------------------------- threads

// Runs fn(begin, end) over [0, n) in chunks on all cores. Only the calling thread reports
// progress (that is where a cancel is noticed); errors in workers are rethrown here.
template <typename F>
void parallelChunks(size_t n, size_t chunk, Progress progress, F&& fn) {
    if (n == 0) return;
    chunk = std::max<size_t>(1, chunk);
    const unsigned threads = (unsigned)std::min<size_t>(workerCount(), (n + chunk - 1) / chunk);
    std::atomic<size_t> next{0}, done{0};
    std::atomic<bool> stop{false};
    std::exception_ptr error;
    std::mutex errorMu;
    auto fail = [&]() {
        std::lock_guard<std::mutex> lk(errorMu);
        if (!error) error = std::current_exception();
        stop = true;
    };
    auto worker = [&](bool reporter) {
        for (;;) {
            if (stop.load(std::memory_order_relaxed)) return;
            const size_t b = next.fetch_add(chunk);
            if (b >= n) return;
            const size_t e = std::min(n, b + chunk);
            try {
                fn(b, e);
            } catch (...) {
                fail();
                return;
            }
            const size_t d = done.fetch_add(e - b) + (e - b);
            if (reporter) {
                try {
                    progress.report((float)d / (float)n);
                } catch (...) {
                    fail();
                    return;
                }
            }
        }
    };
    std::vector<std::thread> pool;
    pool.reserve(threads);
    for (unsigned t = 1; t < threads; ++t) {
        try {
            pool.emplace_back(worker, false);
        } catch (...) {
            break;  // fewer threads; the work still gets done
        }
    }
    worker(true);
    for (auto& t : pool) t.join();
    if (error) std::rethrow_exception(error);
}

// Runs fn(i) for every i in [0, n) on all cores, without progress (short sections).
template <typename F>
void parallelEach(size_t n, F&& fn) {
    std::atomic<size_t> next{0};
    std::exception_ptr error;
    std::mutex errorMu;
    auto worker = [&]() {
        for (;;) {
            const size_t i = next.fetch_add(1);
            if (i >= n) return;
            try {
                fn(i);
            } catch (...) {
                std::lock_guard<std::mutex> lk(errorMu);
                if (!error) error = std::current_exception();
                next = n;
                return;
            }
        }
    };
    std::vector<std::thread> pool;
    const unsigned threads = (unsigned)std::min<size_t>(workerCount(), n);
    for (unsigned t = 1; t < threads; ++t) {
        try {
            pool.emplace_back(worker);
        } catch (...) {
            break;
        }
    }
    worker();
    for (auto& t : pool) t.join();
    if (error) std::rethrow_exception(error);
}

// ---------------------------------------------------------------- small linear algebra

using M3 = std::array<std::array<double, 3>, 3>;

M3 identity3() { return {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}; }

M3 mul(const M3& a, const M3& b) {
    M3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
    return r;
}

M3 transpose(const M3& a) {
    M3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r[i][j] = a[j][i];
    return r;
}

double det(const M3& a) {
    return a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
           a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
}

M3 inverse(const M3& a) {
    const double d = det(a);
    M3 r{};
    if (std::fabs(d) < 1e-300) return identity3();
    const double id = 1.0 / d;
    r[0][0] = (a[1][1] * a[2][2] - a[1][2] * a[2][1]) * id;
    r[0][1] = (a[0][2] * a[2][1] - a[0][1] * a[2][2]) * id;
    r[0][2] = (a[0][1] * a[1][2] - a[0][2] * a[1][1]) * id;
    r[1][0] = (a[1][2] * a[2][0] - a[1][0] * a[2][2]) * id;
    r[1][1] = (a[0][0] * a[2][2] - a[0][2] * a[2][0]) * id;
    r[1][2] = (a[0][2] * a[1][0] - a[0][0] * a[1][2]) * id;
    r[2][0] = (a[1][0] * a[2][1] - a[1][1] * a[2][0]) * id;
    r[2][1] = (a[0][1] * a[2][0] - a[0][0] * a[2][1]) * id;
    r[2][2] = (a[0][0] * a[1][1] - a[0][1] * a[1][0]) * id;
    return r;
}

// Rotation by the vector w (axis * angle), Rodrigues.
M3 rotation(double wx, double wy, double wz) {
    const double th = std::sqrt(wx * wx + wy * wy + wz * wz);
    if (th < 1e-15) return identity3();
    const double kx = wx / th, ky = wy / th, kz = wz / th, c = std::cos(th), s = std::sin(th), t = 1 - c;
    return {{{t * kx * kx + c, t * kx * ky - s * kz, t * kx * kz + s * ky},
             {t * kx * ky + s * kz, t * ky * ky + c, t * ky * kz - s * kx},
             {t * kx * kz - s * ky, t * ky * kz + s * kx, t * kz * kz + c}}};
}

// Eigen decomposition of a symmetric 3x3 matrix (cyclic Jacobi). Eigenvalues ascending;
// eigenvectors are the columns of `v`.
void eigenSym(const double in[3][3], double w[3], M3& v) {
    double A[3][3], V[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) A[i][j] = in[i][j];
    for (int sweep = 0; sweep < 60; ++sweep) {
        const double off = A[0][1] * A[0][1] + A[0][2] * A[0][2] + A[1][2] * A[1][2];
        const double scale = A[0][0] * A[0][0] + A[1][1] * A[1][1] + A[2][2] * A[2][2];
        if (off <= 1e-30 * std::max(scale, 1e-300)) break;
        for (int p = 0; p < 2; ++p)
            for (int q = p + 1; q < 3; ++q) {
                if (std::fabs(A[p][q]) < 1e-300) continue;
                const double theta = (A[q][q] - A[p][p]) / (2.0 * A[p][q]);
                const double t = (theta >= 0 ? 1.0 : -1.0) / (std::fabs(theta) + std::sqrt(theta * theta + 1.0));
                const double c = 1.0 / std::sqrt(t * t + 1.0), s = t * c;
                for (int k = 0; k < 3; ++k) {
                    const double akp = A[k][p], akq = A[k][q];
                    A[k][p] = c * akp - s * akq;
                    A[k][q] = s * akp + c * akq;
                }
                for (int k = 0; k < 3; ++k) {
                    const double apk = A[p][k], aqk = A[q][k];
                    A[p][k] = c * apk - s * aqk;
                    A[q][k] = s * apk + c * aqk;
                }
                for (int k = 0; k < 3; ++k) {
                    const double vkp = V[k][p], vkq = V[k][q];
                    V[k][p] = c * vkp - s * vkq;
                    V[k][q] = s * vkp + c * vkq;
                }
            }
    }
    int order[3] = {0, 1, 2};
    std::sort(order, order + 3, [&](int a, int b) { return A[a][a] < A[b][b]; });
    for (int i = 0; i < 3; ++i) {
        w[i] = A[order[i]][order[i]];
        double l = std::sqrt(V[0][order[i]] * V[0][order[i]] + V[1][order[i]] * V[1][order[i]] + V[2][order[i]] * V[2][order[i]]);
        for (int k = 0; k < 3; ++k) v[k][i] = l > 0 ? V[k][order[i]] / l : (k == i ? 1 : 0);
    }
}

// Solves the 6x6 system A x = b (Gaussian elimination with partial pivoting).
bool solve6(double A[6][6], double b[6], double x[6]) {
    for (int c = 0; c < 6; ++c) {
        int piv = c;
        for (int r = c + 1; r < 6; ++r)
            if (std::fabs(A[r][c]) > std::fabs(A[piv][c])) piv = r;
        if (std::fabs(A[piv][c]) < 1e-300) return false;
        if (piv != c) {
            std::swap(A[c], A[piv]);
            std::swap(b[c], b[piv]);
        }
        for (int r = c + 1; r < 6; ++r) {
            const double f = A[r][c] / A[c][c];
            for (int k = c; k < 6; ++k) A[r][k] -= f * A[c][k];
            b[r] -= f * b[c];
        }
    }
    for (int r = 5; r >= 0; --r) {
        double s = b[r];
        for (int k = r + 1; k < 6; ++k) s -= A[r][k] * x[k];
        x[r] = s / A[r][r];
    }
    return true;
}

// ---------------------------------------------------------------- transforms

// x_A = L x_B + t, with L a similarity (uniform scale times a rotation, maybe a reflection).
struct Xf {
    M3 L = identity3();
    M3 Li = identity3();  // inverse of L
    double t[3] = {0, 0, 0};
    double s = 1;         // uniform scale of L

    void update() {
        Li = inverse(L);
        s = std::cbrt(std::fabs(det(L)));
        if (!(s > 0)) s = 1;
    }
    static Xf fromAffine(const float a[12], double scaleFirst) {
        Xf x;
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) x.L[i][j] = (double)a[i * 4 + j] * scaleFirst;
            x.t[i] = a[i * 4 + 3];
        }
        x.update();
        return x;
    }
    void toAffine(float out[12]) const {
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) out[i * 4 + j] = (float)L[i][j];
            out[i * 4 + 3] = (float)t[i];
        }
    }
    Vec3 apply(const Vec3& p) const {
        return {(float)(L[0][0] * p.x + L[0][1] * p.y + L[0][2] * p.z + t[0]), (float)(L[1][0] * p.x + L[1][1] * p.y + L[1][2] * p.z + t[1]),
                (float)(L[2][0] * p.x + L[2][1] * p.y + L[2][2] * p.z + t[2])};
    }
    Vec3 inverseApply(const Vec3& q) const {
        const double x = q.x - t[0], y = q.y - t[1], z = q.z - t[2];
        return {(float)(Li[0][0] * x + Li[0][1] * y + Li[0][2] * z), (float)(Li[1][0] * x + Li[1][1] * y + Li[1][2] * z),
                (float)(Li[2][0] * x + Li[2][1] * y + Li[2][2] * z)};
    }
    // Outward normals map with the inverse transpose (a reflection keeps them outward).
    Vec3 normal(const Vec3& n) const {
        return normalize(Vec3((float)(Li[0][0] * n.x + Li[1][0] * n.y + Li[2][0] * n.z), (float)(Li[0][1] * n.x + Li[1][1] * n.y + Li[2][1] * n.z),
                              (float)(Li[0][2] * n.x + Li[1][2] * n.y + Li[2][2] * n.z)));
    }
    // x -> dR (x - c) + c + v, applied after this transform.
    void compose(const M3& dR, const double c[3], const double v[3]) {
        L = mul(dR, L);
        double d[3] = {t[0] - c[0], t[1] - c[1], t[2] - c[2]};
        for (int i = 0; i < 3; ++i) t[i] = dR[i][0] * d[0] + dR[i][1] * d[1] + dR[i][2] * d[2] + c[i] + v[i];
        update();
    }
};

// ---------------------------------------------------------------- sampling

struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed) {}
    uint64_t next() {
        uint64_t z = (s += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    double uniform() { return (double)(next() >> 11) * (1.0 / 9007199254740992.0); }
};

struct Sample {
    Vec3 p, n;  // point and outward normal, in the model's own frame
};

// Area-uniform, stratified, deterministic surface samples.
std::vector<Sample> sampleSurface(const Model& m, const CompareMesh& cm, size_t count, uint64_t seed) {
    std::vector<Sample> out;
    const size_t nf = cm.faceArea.size();
    if (nf == 0 || count == 0) return out;
    std::vector<double> cdf(nf);
    double acc = 0;
    for (size_t f = 0; f < nf; ++f) {
        acc += cm.faceArea[f];
        cdf[f] = acc;
    }
    if (!(acc > 0)) return out;
    Rng rng(seed);
    out.reserve(count);
    const uint32_t* I = m.indices.data();
    for (size_t i = 0; i < count; ++i) {
        const double u = ((double)i + rng.uniform()) / (double)count * acc;
        size_t f = (size_t)(std::upper_bound(cdf.begin(), cdf.end(), u) - cdf.begin());
        if (f >= nf) f = nf - 1;
        const double r1 = std::sqrt(rng.uniform()), r2 = rng.uniform();
        const Vec3 a = m.vertex(I[3 * f]), b = m.vertex(I[3 * f + 1]), c = m.vertex(I[3 * f + 2]);
        const Vec3 p = a * (float)(1 - r1) + b * (float)(r1 * (1 - r2)) + c * (float)(r1 * r2);
        out.push_back({p, cm.faceNormal[f]});
    }
    return out;
}

uint32_t packDir(const Vec3& d) {
    auto q = [](float v) { return (uint32_t)(uint8_t)(int8_t)std::lround(std::clamp(v, -1.f, 1.f) * 127.f); };
    return q(d.x) | (q(d.y) << 8) | (q(d.z) << 16);
}

Vec3 unpackDir(uint32_t p) {
    auto u = [](uint32_t b) { return (float)(int8_t)(uint8_t)b / 127.f; };
    return {u(p & 255u), u((p >> 8) & 255u), u((p >> 16) & 255u)};
}

// Pseudonormal of the closest feature (Bærentzen & Aanæs): the sign of p - q along it says
// whether p is outside, also when q is on an edge or a corner.
Vec3 pseudoNormal(const Model& m, const CompareMesh& cm, const ClosestPoint& c) {
    const uint32_t t = c.triangle;
    Vec3 n = cm.faceNormal[t];
    if (c.feature >= ClosestPoint::kEdge01) {
        const uint32_t g = cm.adj.neighbors[3 * t + (c.feature - ClosestPoint::kEdge01)];
        if (g != kNone) n += cm.faceNormal[g];
    } else if (c.feature >= ClosestPoint::kVertex0) {
        n = cm.vertexNormal[m.posIds[m.indices[3 * t + (c.feature - ClosestPoint::kVertex0)]]];
    }
    if (length2(n) < 1e-24f) n = cm.vertexNormal[m.posIds[m.indices[3 * t]]];
    return n;
}

// Unsigned distances from samples of one model (placed by `xf` into the other's frame, or
// pulled back when `inverse`) to the other model, in the other model's units.
void sampleDistances(const Model& target, const CompareMesh& mt, const std::vector<Sample>& src, const Xf& xf, bool inverse,
                     std::vector<float>& d) {
    d.assign(src.size(), kInf);
    const float back = inverse ? (float)xf.s : 1.f;
    for (size_t i = 0; i < src.size(); ++i) {
        const Vec3 p = inverse ? xf.inverseApply(src[i].p) : xf.apply(src[i].p);
        ClosestPoint c = mt.bvh->closestPoint(target, p, kInf);
        if (c.valid()) d[i] = c.distance * back;
    }
}

struct Fit {
    double rms = std::numeric_limits<double>::max();  // trimmed
    double within = 0;                                  // fraction within the tolerance
};

Fit scoreDistances(std::vector<float> d, float tol) {
    Fit f;
    if (d.empty()) return f;
    size_t in = 0;
    for (float v : d) in += v <= tol ? 1 : 0;
    f.within = (double)in / (double)d.size();
    const size_t k = std::max<size_t>(1, (size_t)(kTrim * (double)d.size()));
    std::nth_element(d.begin(), d.begin() + (long)(k - 1), d.end());
    double ss = 0;
    for (size_t i = 0; i < k; ++i) ss += (double)d[i] * d[i];
    f.rms = std::sqrt(ss / (double)k);
    return f;
}

// ---------------------------------------------------------------- ICP

// Trimmed point-to-plane ICP (Low 2004, linearised small rotations) moving B's samples onto A.
// Returns the trimmed RMS of the last pairing.
double runIcp(const Model& a, const CompareMesh& ma, const std::vector<Sample>& src, Xf& xf, int iterations, bool parallel,
              Progress* progress) {
    const size_t n = src.size();
    if (n < 6) return std::numeric_limits<double>::max();
    std::vector<uint32_t> hint(n, kNone);
    std::vector<Vec3> pm(n), q(n), qn(n);
    std::vector<float> dist(n);
    std::vector<uint8_t> ok(n);
    std::vector<uint32_t> idx;
    idx.reserve(n);
    double prevRms = std::numeric_limits<double>::max(), rms = prevRms;
    // Converged when the fit stops improving: relative to the RMS, with a floor far below
    // anything printable (otherwise identical copies keep chasing rounding noise).
    const double floor = 1e-7 * std::max(1e-3, (double)length(a.bounds.size()));
    auto pairUp = [&](size_t b, size_t e) {
        for (size_t i = b; i < e; ++i) {
            pm[i] = xf.apply(src[i].p);
            ClosestPoint c = ma.bvh->closestPoint(a, pm[i], kInf, hint[i]);
            ok[i] = 0;
            if (!c.valid()) continue;
            hint[i] = c.triangle;
            const Vec3& nt = ma.faceNormal[c.triangle];
            if (length2(nt) < 0.5f || dot(xf.normal(src[i].n), nt) < kNormalCos) continue;
            ok[i] = 1;
            q[i] = c.point;
            qn[i] = nt;
            dist[i] = c.distance;
        }
    };
    for (int it = 0; it < iterations; ++it) {
        if (parallel) parallelFor(n, 2048, [&](size_t b, size_t e, unsigned) { pairUp(b, e); });
        else pairUp(0, n);
        idx.clear();
        for (size_t i = 0; i < n; ++i)
            if (ok[i]) idx.push_back((uint32_t)i);
        if (idx.size() < 6) return std::numeric_limits<double>::max();
        const size_t k = std::max<size_t>(6, (size_t)(kTrim * (double)idx.size()));
        if (k < idx.size())
            std::nth_element(idx.begin(), idx.begin() + (long)(k - 1), idx.end(), [&](uint32_t x, uint32_t y) {
                return dist[x] < dist[y] || (dist[x] == dist[y] && x < y);
            });
        double ss = 0, c[3] = {0, 0, 0};
        for (size_t j = 0; j < k; ++j) {
            const uint32_t i = idx[j];
            ss += (double)dist[i] * dist[i];
            c[0] += pm[i].x;
            c[1] += pm[i].y;
            c[2] += pm[i].z;
        }
        rms = std::sqrt(ss / (double)k);
        for (double& v : c) v /= (double)k;
        if (progress) progress->report((float)(it + 1) / (float)iterations);
        if (it == iterations - 1 || std::fabs(prevRms - rms) <= 1e-5 * rms + floor) break;
        prevRms = rms;
        // Minimise sum(((dR (p - c) + c + v) - q) . n)^2 with dR ~ I + [w]x.
        double A[6][6] = {}, bb[6] = {};
        for (size_t j = 0; j < k; ++j) {
            const uint32_t i = idx[j];
            const double px = pm[i].x - c[0], py = pm[i].y - c[1], pz = pm[i].z - c[2];
            const double nx = qn[i].x, ny = qn[i].y, nz = qn[i].z;
            const double row[6] = {py * nz - pz * ny, pz * nx - px * nz, px * ny - py * nx, nx, ny, nz};
            const double r = ((double)q[i].x - pm[i].x) * nx + ((double)q[i].y - pm[i].y) * ny + ((double)q[i].z - pm[i].z) * nz;
            for (int u = 0; u < 6; ++u) {
                for (int v = u; v < 6; ++v) A[u][v] += row[u] * row[v];
                bb[u] += row[u] * r;
            }
        }
        double tr = 0;
        for (int u = 0; u < 6; ++u) {
            for (int v = 0; v < u; ++v) A[u][v] = A[v][u];
            tr += A[u][u];
        }
        // A little damping keeps directions the shape doesn't pin down (turning a round part
        // about its axis) from wandering.
        for (int u = 0; u < 6; ++u) A[u][u] += 1e-9 * tr / 6.0 + 1e-30;
        double x[6];
        if (!solve6(A, bb, x)) break;
        const M3 dR = rotation(x[0], x[1], x[2]);
        const double v[3] = {x[3], x[4], x[5]};
        xf.compose(dR, c, v);
        const double step = std::fabs(x[0]) + std::fabs(x[1]) + std::fabs(x[2]);
        if (step < 1e-10 && std::fabs(x[3]) + std::fabs(x[4]) + std::fabs(x[5]) < 1e-9 * (1.0 + rms)) break;
    }
    return rms;
}

// ---------------------------------------------------------------- coarse alignment

struct Frame {
    Vec3 c;
    double w[3];
    M3 e;  // eigenvectors as columns, eigenvalues ascending
};

Frame frameOf(const CompareMesh::Moments& mo) {
    Frame f;
    f.c = mo.centroid;
    eigenSym(mo.m, f.w, f.e);
    return f;
}

M3 diag3(double a, double b, double c) { return {{{a, 0, 0}, {0, b, 0}, {0, 0, c}}}; }

M3 axisRotation(const M3& e, int col, double angle) {
    return rotation(e[0][col] * angle, e[1][col] * angle, e[2][col] * angle);
}

struct Candidate {
    Xf xf;
    bool proper = true;
    double score = std::numeric_limits<double>::max();  // lower is better
    double misfit = 1;  // fraction of samples further than the tolerance (after short ICP)
};

// Lines B up with A when the files' coordinates don't: principal-axes candidates scored by a
// quick fit, the best few refined by short ICP, the winner by full trimmed ICP. Reflections
// are scored too, only to tell whether B looks mirrored.
Xf alignAuto(const Model& a, const CompareMesh& ma, const Model& b, const CompareMesh& mb, const Xf& place, float tol,
             Progress progress, bool& mirrored) {
    const bool solid = ma.solid.valid && mb.solid.valid;
    const Frame fa = frameOf(solid ? ma.solid : ma.surface), fb = frameOf(solid ? mb.solid : mb.surface);
    const double sigma = det(place.L) < 0 ? -1.0 : 1.0;  // handedness of the file placement
    const double s = place.s;
    auto gap = [](const double w[3], int i) { return (w[i + 1] - w[i]) / std::max(std::fabs(w[i + 1]), 1e-30); };
    const bool loose01 = gap(fa.w, 0) < 0.08 || gap(fb.w, 0) < 0.08;
    const bool loose12 = gap(fa.w, 1) < 0.08 || gap(fb.w, 1) < 0.08;

    std::vector<Candidate> cands;
    auto addRotation = [&](const M3& R) {
        Candidate c;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) c.xf.L[i][j] = s * R[i][j];
        c.xf.update();
        const Vec3 cb = c.xf.apply(fb.c) - Vec3((float)c.xf.t[0], (float)c.xf.t[1], (float)c.xf.t[2]);
        c.xf.t[0] = fa.c.x - cb.x;
        c.xf.t[1] = fa.c.y - cb.y;
        c.xf.t[2] = fa.c.z - cb.z;
        c.proper = det(R) * sigma > 0;
        cands.push_back(c);
    };
    const M3 ebT = transpose(fb.e);
    if (loose01 && loose12) {
        // No preferred axes (cube- or sphere-like): every axis-aligned orientation of the frames.
        static const int perms[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
        for (const auto& p : perms)
            for (int sg = 0; sg < 8; ++sg) {
                M3 G{};
                for (int r = 0; r < 3; ++r) G[r][p[r]] = (sg >> r) & 1 ? -1.0 : 1.0;
                addRotation(mul(mul(fa.e, G), ebT));
            }
    } else if (loose01 || loose12) {
        // One stable axis: also turn about it in 15° steps.
        const int stable = loose01 ? 2 : 0, free0 = loose01 ? 0 : 1;
        for (int sg = 0; sg < 4; ++sg) {
            double S[3] = {1, 1, 1};
            S[stable] = sg & 1 ? -1 : 1;
            S[free0 == 0 ? 1 : 2] = sg & 2 ? -1 : 1;
            const M3 base = mul(mul(fa.e, diag3(S[0], S[1], S[2])), ebT);
            for (int k = 0; k < 24; ++k) addRotation(mul(axisRotation(fa.e, stable, k * kPi / 12.0), base));
        }
    } else {
        for (int sg = 0; sg < 8; ++sg)
            addRotation(mul(mul(fa.e, diag3(sg & 1 ? -1 : 1, sg & 2 ? -1 : 1, sg & 4 ? -1 : 1)), ebT));
    }
    // The file placement, and the file placement with the centres matched.
    {
        Candidate c;
        c.xf = place;
        cands.push_back(c);
        const Vec3 cb = place.apply(fb.c);
        c.xf.t[0] += fa.c.x - cb.x;
        c.xf.t[1] += fa.c.y - cb.y;
        c.xf.t[2] += fa.c.z - cb.z;
        cands.push_back(c);
    }

    // Candidates are ranked by a capped squared distance over all samples: unlike a trimmed
    // score it still sees small features (a notch that tells two ends of a part apart).
    const double cap = std::max(3.0 * tol, 0.02 * (double)length(a.bounds.size()));
    const std::vector<Sample> coarse = sampleSurface(b, mb, 256, 0x51A7E5u);
    parallelEach(cands.size(), [&](size_t i) {
        double sum = 0;
        for (const Sample& smp : coarse) {
            ClosestPoint c = ma.bvh->closestPoint(a, cands[i].xf.apply(smp.p), (float)cap);
            const double d = c.valid() ? std::min((double)c.distance, cap) : cap;
            sum += d * d;
        }
        cands[i].score = std::sqrt(sum / (double)std::max<size_t>(1, coarse.size()));
    });
    progress.report(0.15f);

    // Short ICP on the best few of each handedness, then a two-way check.
    std::vector<size_t> order(cands.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](size_t x, size_t y) { return cands[x].score < cands[y].score; });
    std::vector<size_t> shortlist;
    int proper = 0, improper = 0;
    for (size_t i : order) {
        if (cands[i].proper && proper < 4) {
            shortlist.push_back(i);
            ++proper;
        } else if (!cands[i].proper && improper < 2) {
            shortlist.push_back(i);
            ++improper;
        }
    }
    const std::vector<Sample> mid = sampleSurface(b, mb, 2000, 0x1C9u);
    const std::vector<Sample> back = sampleSurface(a, ma, 2000, 0x2D8u);
    parallelEach(shortlist.size(), [&](size_t k) {
        Candidate& c = cands[shortlist[k]];
        runIcp(a, ma, mid, c.xf, 10, false, nullptr);
        double sum = 0;
        size_t off = 0, n = 0;
        auto add = [&](double d) {
            sum += std::min(d, cap) * std::min(d, cap);
            off += d > tol ? 1 : 0;
            ++n;
        };
        // Distances beyond the cap count as the cap, so the searches can stop there.
        for (const Sample& smp : mid) {
            ClosestPoint q = ma.bvh->closestPoint(a, c.xf.apply(smp.p), (float)cap);
            add(q.valid() ? q.distance : cap);
        }
        const float capB = (float)(cap / c.xf.s);
        for (const Sample& smp : back) {
            ClosestPoint q = mb.bvh->closestPoint(b, c.xf.inverseApply(smp.p), capB);
            add(q.valid() ? q.distance * c.xf.s : cap);
        }
        c.score = std::sqrt(sum / (double)std::max<size_t>(1, n));
        c.misfit = (double)off / (double)std::max<size_t>(1, n);
    });
    progress.report(0.4f);
    const Candidate* bestProper = nullptr;
    const Candidate* bestImproper = nullptr;
    for (size_t i : shortlist) {
        const Candidate& c = cands[i];
        const Candidate*& slot = c.proper ? bestProper : bestImproper;
        if (!slot || c.score < slot->score) slot = &c;
    }
    if (!bestProper) return place;
    // Mirrored: the reflection fits well where the best real turn leaves a clear part off.
    mirrored = bestImproper && bestImproper->misfit < 0.1 && bestProper->misfit > 0.02 && bestImproper->misfit < 0.5 * bestProper->misfit;

    // Refine the winner.
    Xf xf = bestProper->xf;
    const std::vector<Sample> fine = sampleSurface(b, mb, 20000, 0xF17Eu);
    Progress refine = progress.sub(0.4f, 1.f);
    runIcp(a, ma, fine, xf, 40, true, &refine);
    return xf;
}

// ---------------------------------------------------------------- regions

struct UnionFind {
    std::vector<uint32_t> parent;
    explicit UnionFind(size_t n) : parent(n) { std::iota(parent.begin(), parent.end(), 0u); }
    uint32_t find(uint32_t x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    }
    void unite(uint32_t x, uint32_t y) {
        x = find(x);
        y = find(y);
        if (x != y) parent[std::max(x, y)] = std::min(x, y);
    }
};

struct RegionAcc {
    CompareRegion r;
    double cx = 0, cy = 0, cz = 0, cw = 0;
    double nx = 0, ny = 0, nz = 0;
};

// Connected patches of one model's surface (triangles sharing a corner, with a vertex beyond the
// tolerance, split by sign). `dev` and `dir` are per render vertex; values are in A's units and
// `areaScale` turns this model's areas into A's units. `faceRegion` (optional) receives each
// triangle's patch (its `id`, kNone for none).
std::vector<CompareRegion> regionsOn(const Model& m, const std::vector<float>& dev, const std::vector<uint32_t>& dir, float tol,
                                     double areaScale, std::vector<uint32_t>* faceRegion = nullptr) {
    std::vector<CompareRegion> out;
    const size_t nf = m.triangleCount();
    const size_t np = m.positionCount;
    if (faceRegion) faceRegion->assign(nf, kNone);
    if (nf == 0 || np == 0 || dev.size() != m.vertexCount() || dir.size() != dev.size()) return out;
    const uint32_t* I = m.indices.data();
    const uint32_t* PID = m.posIds.data();
    // Sign of each triangle: that of its vertex furthest off; 0 when all are within tolerance.
    std::vector<int8_t> sign(nf, 0);
    parallelFor(nf, 50000, [&](size_t b, size_t e, unsigned) {
        for (size_t f = b; f < e; ++f) {
            float best = 0;
            for (int k = 0; k < 3; ++k) {
                const float d = dev[I[3 * f + k]];
                if (std::fabs(d) > std::fabs(best)) best = d;
            }
            sign[f] = std::fabs(best) > tol ? (best > 0 ? 1 : -1) : 0;
        }
    });
    UnionFind uf[2] = {UnionFind(0), UnionFind(0)};
    bool any[2] = {false, false};
    for (size_t f = 0; f < nf; ++f) {
        if (!sign[f]) continue;
        const int s = sign[f] > 0 ? 0 : 1;
        if (!any[s]) {
            uf[s] = UnionFind(np);
            any[s] = true;
        }
        uf[s].unite(PID[I[3 * f]], PID[I[3 * f + 1]]);
        uf[s].unite(PID[I[3 * f]], PID[I[3 * f + 2]]);
    }
    std::vector<uint32_t> slot[2];
    std::vector<RegionAcc> acc;
    for (size_t f = 0; f < nf; ++f) {
        if (!sign[f]) continue;
        const int s = sign[f] > 0 ? 0 : 1;
        if (slot[s].empty()) slot[s].assign(np, kNone);
        const uint32_t root = uf[s].find(PID[I[3 * f]]);
        uint32_t& ri = slot[s][root];
        if (ri == kNone) {
            ri = (uint32_t)acc.size();
            acc.emplace_back();
            acc.back().r.sign = sign[f];
        }
        RegionAcc& R = acc[ri];
        if (faceRegion) (*faceRegion)[f] = ri;
        const Vec3 a = m.vertex(I[3 * f]), b = m.vertex(I[3 * f + 1]), c = m.vertex(I[3 * f + 2]);
        Vec3 cr = cross(b - a, c - a);
        const float l = length(cr);
        const double area = 0.5 * (double)l * areaScale;
        Vec3 n = l > 0 ? cr / l : Vec3(0, 0, 0);
        if (m.parts[m.partIds[I[3 * f]]].volume < 0) n = -n;
        // The part of the triangle beyond the tolerance, its depth and how squarely it moved.
        int count = 0;
        double depth = 0, facing = 0;
        for (int k = 0; k < 3; ++k) {
            const uint32_t v = I[3 * f + k];
            const float d = dev[v];
            if ((d > 0 ? 1 : -1) != sign[f] || std::fabs(d) <= tol) continue;
            ++count;
            depth += std::fabs(d);
            facing += std::fabs(dot(n, unpackDir(dir[v])));
            R.r.maxAbs = std::max(R.r.maxAbs, std::fabs(d));
        }
        if (count > 0) {
            depth /= count;
            facing = std::min(1.0, facing / count);
            const double share = area * count / 3.0;
            R.r.area += share * facing;
            R.r.volume += share * facing * depth;
            const Vec3 cen = (a + b + c) / 3.f;
            R.cx += share * cen.x;
            R.cy += share * cen.y;
            R.cz += share * cen.z;
            R.cw += share;
        }
        R.nx += area * n.x;
        R.ny += area * n.y;
        R.nz += area * n.z;
        R.r.bounds.expand(a);
        R.r.bounds.expand(b);
        R.r.bounds.expand(c);
        ++R.r.triangles;
    }
    out.reserve(acc.size());
    std::vector<uint32_t> idOf(acc.size(), kNone);
    for (size_t i = 0; i < acc.size(); ++i) {
        RegionAcc& R = acc[i];
        if (!(R.cw > 0) || !(R.r.area > 1e-9)) continue;
        R.r.centroid = Vec3((float)(R.cx / R.cw), (float)(R.cy / R.cw), (float)(R.cz / R.cw));
        R.r.normal = normalize(Vec3((float)R.nx, (float)R.ny, (float)R.nz));
        R.r.id = idOf[i] = (uint32_t)out.size();
        out.push_back(R.r);
    }
    if (faceRegion)
        for (uint32_t& g : *faceRegion)
            if (g != kNone) g = idOf[g];
    return out;
}

Box3 transformBox(const Box3& b, const Xf& xf) {
    Box3 o;
    if (!b.valid()) return o;
    for (int i = 0; i < 8; ++i)
        o.expand(xf.apply(Vec3(i & 1 ? b.max.x : b.min.x, i & 2 ? b.max.y : b.min.y, i & 4 ? b.max.z : b.min.z)));
    return o;
}

bool overlaps(const Box3& x, const Box3& y, float pad) {
    return x.valid() && y.valid() && x.min.x - pad <= y.max.x && y.min.x - pad <= x.max.x && x.min.y - pad <= y.max.y &&
           y.min.y - pad <= x.max.y && x.min.z - pad <= y.max.z && y.min.z - pad <= x.max.z;
}

Xf xfOf(const CompareResult& r) {
    Xf x;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) x.L[i][j] = r.affine[i * 4 + j];
        x.t[i] = r.affine[i * 4 + 3];
    }
    x.update();
    return x;
}

// ---------------------------------------------------------------- holes

std::vector<HoleMatch> matchHoles(const std::vector<HoleFeature>& ha, const std::vector<HoleFeature>& hb, float tol) {
    struct Pair { float cost; int i, j; float moved; };
    std::vector<Pair> pairs;
    const float cosGate = std::cos(5.f * kPi / 180.f);
    for (size_t i = 0; i < ha.size(); ++i)
        for (size_t j = 0; j < hb.size(); ++j) {
            const HoleFeature &x = ha[i], &y = hb[j];
            const float c = std::fabs(dot(x.axis, y.axis));
            if (c < cosGate) continue;
            const float r = std::max(x.radius, y.radius);
            const float gate = std::max(1.f, 0.5f * r);
            const Vec3 d = y.center - x.center;
            const float off = length(d - x.axis * dot(d, x.axis));
            if (off > gate) continue;
            const float ta = dot(y.a - x.a, x.axis), tb = dot(y.b - x.a, x.axis);
            if (std::max(ta, tb) < -gate || std::min(ta, tb) > x.depth + gate) continue;  // no overlap along the axis
            const float angle = std::acos(std::min(1.f, c)) * 180.f / kPi;
            const float cost = angle / 5.f + off / gate + std::fabs(x.radius - y.radius) / std::max(r, 0.1f);
            pairs.push_back({cost, (int)i, (int)j, off});
        }
    std::stable_sort(pairs.begin(), pairs.end(), [](const Pair& p, const Pair& q) { return p.cost < q.cost; });
    std::vector<int> ofA(ha.size(), -1), ofB(hb.size(), -1);
    std::vector<HoleMatch> out;
    for (const Pair& p : pairs) {
        if (ofA[(size_t)p.i] >= 0 || ofB[(size_t)p.j] >= 0) continue;
        ofA[(size_t)p.i] = p.j;
        ofB[(size_t)p.j] = p.i;
    }
    for (size_t i = 0; i < ha.size(); ++i) {
        if (ofA[i] < 0) continue;
        const HoleFeature &x = ha[i], &y = hb[(size_t)ofA[i]];
        HoleMatch m;
        m.a = (int)i;
        m.b = ofA[i];
        m.dDiameter = 2.f * (x.radius - y.radius);
        const Vec3 d = y.center - x.center;
        m.moved = length(d - x.axis * dot(d, x.axis));
        m.dDepth = x.depth - y.depth;
        m.kind = classifyHole(m, tol);
        out.push_back(m);
    }
    for (size_t i = 0; i < ha.size(); ++i)
        if (ofA[i] < 0) {
            HoleMatch m;
            m.kind = HoleChange::New;
            m.a = (int)i;
            out.push_back(m);
        }
    for (size_t j = 0; j < hb.size(); ++j)
        if (ofB[j] < 0) {
            HoleMatch m;
            m.kind = HoleChange::Removed;
            m.b = (int)j;
            out.push_back(m);
        }
    return out;
}

// ---------------------------------------------------------------- measuring

struct Probe {
    float d = 0;       // signed distance, A's units
    uint32_t dir = 0;  // packed direction to the other surface
    bool ok = false;
};

// Signed distances of one model's render vertices to the other model. Each vertex is measured
// where it sits and halfway into its largest face and keeps the larger of the two: on coarse
// meshes (CAD exports with long thin triangles) a corner shared with an unchanged neighbour
// would otherwise read 0 and hide that its face moved. Both points are on the surface, so a
// perfect match still reads 0 everywhere.
template <typename P>
void measureSurface(const Model& x, const CompareMesh& mx, P&& probe, Progress progress, std::vector<float>& dev, std::vector<uint32_t>& dir) {
    const size_t np = x.positionCount, nv = x.vertexCount();
    std::vector<float> d0(np, 0.f);
    std::vector<uint32_t> dir0(np, 0u);
    parallelChunks(np, 2048, progress.sub(0.f, 0.45f), [&](size_t b0, size_t e0) {
        uint32_t hint = kNone;
        for (size_t pid = b0; pid < e0; ++pid) {
            const uint32_t v = mx.positionVertex[pid];
            if (v == kNone) continue;
            const Probe r = probe(x.vertex(v), hint);
            d0[pid] = r.d;
            dir0[pid] = r.dir;
        }
    });
    dev.assign(nv, 0.f);
    dir.assign(nv, 0u);
    const uint32_t* I = x.indices.data();
    const uint32_t* PID = x.posIds.data();
    parallelChunks(nv, 2048, progress.sub(0.45f, 1.f), [&](size_t b0, size_t e0) {
        uint32_t hint = kNone;
        for (size_t v = b0; v < e0; ++v) {
            float d = d0[PID[v]];
            uint32_t g = dir0[PID[v]];
            const uint32_t f = mx.vertexFace[v];
            if (f != kNone) {
                const Vec3 p = x.vertex((uint32_t)v);
                const Vec3 c = (x.vertex(I[3 * f]) + x.vertex(I[3 * f + 1]) + x.vertex(I[3 * f + 2])) / 3.f;
                const Probe r = probe(p + (c - p) * 0.5f, hint);
                if (r.ok && std::fabs(r.d) > std::fabs(d)) {
                    d = r.d;
                    g = r.dir;
                }
            }
            dev[v] = d;
            dir[v] = g;
        }
    });
}

}  // namespace

// ---------------------------------------------------------------- preparation

std::shared_ptr<CompareMesh> prepareCompareMesh(const Model& m, std::shared_ptr<const ModelBVH> bvh, Progress progress) {
    auto cm = std::make_shared<CompareMesh>();
    const size_t nf = m.triangleCount();
    const uint32_t np = m.positionCount;
    const bool haveBvh = bvh && bvh->partCount() == m.parts.size();
    if (!haveBvh) {
        auto built = std::make_shared<ModelBVH>();
        built->build(m, progress.sub(0.f, 0.45f));
        bvh = std::move(built);
    }
    cm->bvh = std::move(bvh);
    auto adj = buildAdjacency(m, progress.sub(haveBvh ? 0.f : 0.45f, 0.7f));
    cm->adj = std::move(*adj);
    const uint32_t* I = m.indices.data();
    const uint32_t* PID = m.posIds.data();

    // Faces: outward unit normal, area and the angles at their corners.
    cm->faceNormal.resize(nf);
    cm->faceArea.resize(nf);
    std::vector<float> corner(3 * nf, 0.f);
    parallelFor(nf, 50000, [&](size_t b, size_t e, unsigned) {
        for (size_t f = b; f < e; ++f) {
            const Vec3 p[3] = {m.vertex(I[3 * f]), m.vertex(I[3 * f + 1]), m.vertex(I[3 * f + 2])};
            const Vec3 cr = cross(p[1] - p[0], p[2] - p[0]);
            const float l = length(cr);
            const bool flip = m.parts[m.partIds[I[3 * f]]].volume < 0;
            const bool ok = l > 0.f && std::isfinite(l);
            cm->faceArea[f] = ok ? 0.5f * l : 0.f;
            cm->faceNormal[f] = ok ? cr / (flip ? -l : l) : Vec3(0, 0, 0);
            if (!ok) continue;
            for (int k = 0; k < 3; ++k) {
                const Vec3 e1 = normalize(p[(k + 1) % 3] - p[k]), e2 = normalize(p[(k + 2) % 3] - p[k]);
                corner[3 * f + k] = std::acos(std::clamp(dot(e1, e2), -1.f, 1.f));
            }
        }
    });
    cm->vertexNormal.assign(np, Vec3(0, 0, 0));
    cm->vertexFace.assign(m.vertexCount(), kNone);
    cm->vertexArea.assign(m.vertexCount(), 0.f);
    for (size_t f = 0; f < nf; ++f) {
        const float area = cm->faceArea[f];
        if (!(area > 0.f)) continue;
        for (int k = 0; k < 3; ++k) {
            const uint32_t v = I[3 * f + k];
            cm->vertexNormal[PID[v]] += cm->faceNormal[f] * corner[3 * f + k];
            cm->vertexArea[v] += area / 3.f;
            uint32_t& vf = cm->vertexFace[v];
            if (vf == kNone || area > cm->faceArea[vf]) vf = (uint32_t)f;
        }
    }
    corner = std::vector<float>();
    for (Vec3& n : cm->vertexNormal)
        if (length2(n) > 0) n = normalize(n);
    cm->positionVertex.assign(np, kNone);
    for (size_t v = 0; v < m.vertexCount(); ++v) {
        uint32_t& pv = cm->positionVertex[PID[v]];
        if (pv == kNone) pv = (uint32_t)v;
    }
    progress.report(0.75f);

    // Closed? Every edge with exactly one neighbour across it.
    size_t open = 0;
    for (uint32_t g : cm->adj.neighbors) open += g == kNone ? 1 : 0;
    cm->closed = nf > 0 && open == 0;
    for (const Part& p : m.parts) {
        cm->area += p.area;
        cm->volume += std::fabs(p.volume);
    }

    // Shells: faces connected through shared corners.
    {
        UnionFind uf(np);
        std::vector<uint8_t> used(np, 0);
        for (size_t f = 0; f < nf; ++f) {
            if (cm->faceArea[f] <= 0) continue;
            const uint32_t a = PID[I[3 * f]], b = PID[I[3 * f + 1]], c = PID[I[3 * f + 2]];
            uf.unite(a, b);
            uf.unite(a, c);
            used[a] = used[b] = used[c] = 1;
        }
        for (uint32_t p = 0; p < np; ++p) cm->shells += used[p] && uf.find(p) == p ? 1 : 0;
    }

    // Moments of the surface and, when closed, of the solid (relative to the box centre for
    // precision; inside-out parts count with their sign turned).
    {
        const Vec3 ref = m.bounds.valid() ? m.bounds.center() : Vec3(0, 0, 0);
        const unsigned threads = workerCount();
        struct Acc { double mass = 0, c[3] = {0, 0, 0}, s[3][3] = {}; };
        std::vector<Acc> surf(threads), vol(threads);
        parallelFor(nf, 50000, [&](size_t b, size_t e, unsigned tid) {
            Acc& S = surf[tid];
            Acc& V = vol[tid];
            for (size_t f = b; f < e; ++f) {
                const double area = cm->faceArea[f];
                if (area <= 0) continue;
                const Vec3 p[3] = {m.vertex(I[3 * f]) - ref, m.vertex(I[3 * f + 1]) - ref, m.vertex(I[3 * f + 2]) - ref};
                const double sum[3] = {(double)p[0].x + p[1].x + p[2].x, (double)p[0].y + p[1].y + p[2].y, (double)p[0].z + p[1].z + p[2].z};
                double outer[3][3];
                for (int i = 0; i < 3; ++i)
                    for (int j = 0; j < 3; ++j) {
                        double o = sum[i] * sum[j];
                        for (int k = 0; k < 3; ++k) o += (double)p[k][i] * p[k][j];
                        outer[i][j] = o;
                    }
                // Triangle: integral of x x^T dA = A/12 (sum v v^T + s s^T).
                S.mass += area;
                for (int i = 0; i < 3; ++i) {
                    S.c[i] += area * sum[i] / 3.0;
                    for (int j = 0; j < 3; ++j) S.s[i][j] += area / 12.0 * outer[i][j];
                }
                // Tetrahedron with the origin: integral of x x^T dV = V/20 (sum v v^T + s s^T).
                const double sign = m.parts[m.partIds[I[3 * f]]].volume < 0 ? -1.0 : 1.0;
                const double v6 = (double)p[0].x * ((double)p[1].y * p[2].z - (double)p[1].z * p[2].y) -
                                  (double)p[0].y * ((double)p[1].x * p[2].z - (double)p[1].z * p[2].x) +
                                  (double)p[0].z * ((double)p[1].x * p[2].y - (double)p[1].y * p[2].x);
                const double vol6 = sign * v6 / 6.0;
                V.mass += vol6;
                for (int i = 0; i < 3; ++i) {
                    V.c[i] += vol6 * sum[i] / 4.0;
                    for (int j = 0; j < 3; ++j) V.s[i][j] += vol6 / 20.0 * outer[i][j];
                }
            }
        });
        auto finish = [&](const std::vector<Acc>& parts, CompareMesh::Moments& out) {
            Acc t;
            for (const Acc& a : parts) {
                t.mass += a.mass;
                for (int i = 0; i < 3; ++i) {
                    t.c[i] += a.c[i];
                    for (int j = 0; j < 3; ++j) t.s[i][j] += a.s[i][j];
                }
            }
            if (!(t.mass > 0)) return;
            const double c[3] = {t.c[0] / t.mass, t.c[1] / t.mass, t.c[2] / t.mass};
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j) out.m[i][j] = t.s[i][j] / t.mass - c[i] * c[j];
            out.centroid = ref + Vec3((float)c[0], (float)c[1], (float)c[2]);
            out.valid = true;
        };
        finish(surf, cm->surface);
        if (cm->closed) finish(vol, cm->solid);
        if (cm->surface.valid) cm->gyration = std::sqrt(std::max(0.0, cm->surface.m[0][0] + cm->surface.m[1][1] + cm->surface.m[2][2]));
    }
    progress.report(0.8f);
    cm->holes = findHoles(m, &cm->adj, cm->bvh.get(), progress.sub(0.8f, 1.f));
    progress.report(1.f);
    return cm;
}

// ---------------------------------------------------------------- comparing

HoleChange classifyHole(const HoleMatch& m, float tol) {
    if (m.a < 0) return HoleChange::Removed;
    if (m.b < 0) return HoleChange::New;
    const bool changed = std::fabs(m.dDiameter) > std::max(0.05f, 0.5f * tol) || m.moved > tol || std::fabs(m.dDepth) > std::max(0.1f, tol);
    return changed ? HoleChange::Changed : HoleChange::Same;
}

double fractionWithin(const CompareResult& r, float tol) {
    if (r.histogram.empty() || !(r.histHi > r.histLo) || r.histLo <= 0) return r.within;
    if (tol < r.histLo) return r.histUnder;
    double f = r.histUnder;
    const double l0 = std::log(r.histLo), span = std::log(r.histHi) - l0;
    const double pos = (std::log(tol) - l0) / span * (double)r.histogram.size();
    const size_t full = (size_t)std::clamp(pos, 0.0, (double)r.histogram.size());
    for (size_t i = 0; i < full; ++i) f += r.histogram[i];
    if (full < r.histogram.size()) f += r.histogram[full] * std::clamp(pos - (double)full, 0.0, 1.0);
    return std::min(1.0, f);
}

std::vector<CompareRegion> compareRegions(const CompareResult& r, const Model& a, const Model& b, float tol, uint32_t* total) {
    tol = std::max(tol, 1e-4f);
    std::vector<CompareRegion> ra = regionsOn(a, r.vertexDevA, r.vertexDirA, tol, 1.0);
    std::vector<CompareRegion> rb = regionsOn(b, r.vertexDevB, r.vertexDirB, tol, (double)r.scaleB * r.scaleB);
    const Xf xf = xfOf(r);
    std::vector<CompareRegion> out = ra;
    for (CompareRegion& g : rb) {
        // Seen from A: B sticking out means material missing here, and the other way round.
        g.sign = -g.sign;
        g.onOther = true;
        g.centroid = xf.apply(g.centroid);
        g.normal = xf.normal(g.normal);
        g.bounds = transformBox(g.bounds, xf);
        // Most changes show on both surfaces; keep B's patch only where A has none like it.
        bool counterpart = false;
        for (const CompareRegion& x : ra)
            if (x.sign == g.sign && overlaps(x.bounds, g.bounds, tol + g.maxAbs)) {
                counterpart = true;
                break;
            }
        if (!counterpart) out.push_back(g);
    }
    std::stable_sort(out.begin(), out.end(), [](const CompareRegion& x, const CompareRegion& y) {
        if (x.volume != y.volume) return x.volume > y.volume;
        return x.area > y.area;
    });
    if (total) *total = (uint32_t)out.size();
    if (out.size() > kMaxRegions) out.resize(kMaxRegions);
    return out;
}

std::vector<uint32_t> compareRegionTriangles(const CompareResult& r, const Model& a, const Model& b, float tol, size_t index, bool* onOther) {
    tol = std::max(tol, 1e-4f);
    std::vector<uint32_t> tris;
    const std::vector<CompareRegion> regions = compareRegions(r, a, b, tol);
    if (onOther) *onOther = false;
    if (index >= regions.size()) return tris;
    const CompareRegion& g = regions[index];
    if (onOther) *onOther = g.onOther;
    std::vector<uint32_t> faceRegion;
    if (g.onOther) regionsOn(b, r.vertexDevB, r.vertexDirB, tol, (double)r.scaleB * r.scaleB, &faceRegion);
    else regionsOn(a, r.vertexDevA, r.vertexDirA, tol, 1.0, &faceRegion);
    tris.reserve(g.triangles);
    for (size_t f = 0; f < faceRegion.size(); ++f)
        if (faceRegion[f] == g.id) tris.push_back((uint32_t)f);
    return tris;
}

CompareResult compareModels(const Model& a, const CompareMesh& ma, const Model& b, const CompareMesh& mb, const CompareOptions& o,
                            Progress progress) {
    const auto start = Clock::now();
    CompareResult r;
    const float tol = std::max(o.tolerance, 1e-4f);
    const float sB = o.scaleB > 0 && std::isfinite(o.scaleB) ? o.scaleB : 1.f;
    r.scaleB = sB;
    r.trianglesA = a.triangleCount();
    r.trianglesB = b.triangleCount();
    if (a.triangleCount() == 0 || b.triangleCount() == 0) throw std::runtime_error("A model has no triangles to compare");
    const Xf place = Xf::fromAffine(o.placement, sB);

    // Units: the same shape in inches or centimetres is 25.4 or 10 times smaller.
    if (ma.gyration > 0 && mb.gyration > 0) {
        const double ratio = ma.gyration / (mb.gyration * place.s);
        for (double f : {25.4, 10.0, 1.0 / 25.4, 1.0 / 10.0})
            if (std::fabs(ratio / f - 1.0) < 0.03) r.unitHint = (float)f;
    }

    // ---- lining up
    Progress align = progress.sub(0.f, 0.45f);
    Xf xf = place;
    r.filePositions = true;
    if (o.mode == AlignMode::Auto) {
        // Keep the files' own positions when the surfaces already meet there: versions of one
        // CAD project share a datum, and best-fitting would spread a real change over the part
        // (a part made 10 mm longer would show 5 mm at each end).
        const std::vector<Sample> sa = sampleSurface(a, ma, 2000, 0xA11u);
        auto fitAt = [&](const Xf& x) {
            std::vector<float> d;
            sampleDistances(b, mb, sa, x, true, d);
            return scoreDistances(std::move(d), tol);
        };
        const Fit atFile = fitAt(place);
        align.report(0.05f);
        if (!(atFile.rms <= 2.0 * tol && atFile.within >= 0.85)) {
            bool mirrored = false;
            const Xf fitted = alignAuto(a, ma, b, mb, place, tol, align.sub(0.05f, 0.97f), mirrored);
            const Fit atFit = fitAt(fitted);
            // A big change can leave less than 85 % in place; the file positions still win while
            // they explain as much of the surface as the best fit does.
            if (!(atFile.within >= 0.5 && atFile.within + 0.02 >= atFit.within)) {
                r.filePositions = false;
                r.mirrored = mirrored;
                xf = fitted;
            }
        }
    }
    align.report(1.f);
    xf.toAffine(r.affine);
    {
        const std::vector<Sample> sb = sampleSurface(b, mb, 4000, 0xB22u);
        std::vector<float> d;
        sampleDistances(a, ma, sb, xf, false, d);
        const Fit fit = scoreDistances(std::move(d), tol);
        r.alignRms = (float)fit.rms;
        r.alignWithin = (float)fit.within;
    }
    r.msAlign = msSince(start);

    // ---- signed distances per render vertex, both ways
    const auto measureStart = Clock::now();
    // A's points are pulled back into B's frame; distances in A's units, directions in A's frame.
    auto probeA = [&](const Vec3& p, uint32_t& hint) -> Probe {
        const Vec3 pb = xf.inverseApply(p);
        const ClosestPoint c = mb.bvh->closestPoint(b, pb, kInf, hint);
        if (!c.valid()) return {};
        hint = c.triangle;
        const Vec3 n = pseudoNormal(b, mb, c);
        const float sign = dot(pb - c.point, n) >= 0.f ? 1.f : -1.f;
        const Vec3 back = p - xf.apply(c.point);
        const float l = length(back);
        return {sign * c.distance * (float)xf.s, packDir(l > 1e-12f ? back / l : xf.normal(n) * sign), true};
    };
    // B's points are placed in A's frame; directions go back to B's own frame (its regions are
    // worked out there).
    auto probeB = [&](const Vec3& own, uint32_t& hint) -> Probe {
        const Vec3 p = xf.apply(own);
        const ClosestPoint c = ma.bvh->closestPoint(a, p, kInf, hint);
        if (!c.valid()) return {};
        hint = c.triangle;
        const Vec3 n = pseudoNormal(a, ma, c);
        const float sign = dot(p - c.point, n) >= 0.f ? 1.f : -1.f;
        const Vec3 back = p - c.point;
        const float l = length(back);
        return {sign * c.distance, packDir(normalize(xf.inverseApply(p + (l > 1e-12f ? back / l : n * sign)) - own)), true};
    };
    measureSurface(a, ma, probeA, progress.sub(0.45f, 0.7f), r.vertexDevA, r.vertexDirA);
    measureSurface(b, mb, probeB, progress.sub(0.7f, 0.92f), r.vertexDevB, r.vertexDirB);
    r.deviationA = r.vertexDevA;
    r.deviationB.resize(r.vertexDevB.size());
    for (size_t v = 0; v < r.vertexDevB.size(); ++v) r.deviationB[v] = -r.vertexDevB[v];

    // ---- statistics, area-weighted over both surfaces
    {
        const size_t nvA = a.vertexCount(), nvB = b.vertexCount();
        const double areaB = (double)sB * sB;
        double wsum = 0, abssum = 0, sqsum = 0, maxAbs = 0;
        for (size_t p = 0; p < nvA; ++p) {
            const double w = ma.vertexArea[p], d = r.vertexDevA[p];
            if (!(w > 0)) continue;
            r.maxAdded = std::max(r.maxAdded, (float)d);
            r.maxMissing = std::max(r.maxMissing, (float)-d);
            wsum += w;
            abssum += w * std::fabs(d);
            sqsum += w * d * d;
            maxAbs = std::max(maxAbs, std::fabs(d));
        }
        for (size_t p = 0; p < nvB; ++p) {
            const double w = mb.vertexArea[p] * areaB, d = r.vertexDevB[p];
            if (!(w > 0)) continue;
            r.maxAdded = std::max(r.maxAdded, (float)-d);
            r.maxMissing = std::max(r.maxMissing, (float)d);
            wsum += w;
            abssum += w * std::fabs(d);
            sqsum += w * d * d;
            maxAbs = std::max(maxAbs, std::fabs(d));
        }
        r.hausdorff = (float)maxAbs;
        if (wsum > 0) {
            r.meanAbs = (float)(abssum / wsum);
            r.rms = (float)std::sqrt(sqsum / wsum);
        }
        r.histLo = 0.001f;
        r.histHi = (float)std::max(maxAbs * 1.0001, (double)r.histLo * 10.0);
        r.histogram.assign(kHistogramBins, 0.0);
        const double l0 = std::log((double)r.histLo), scale = kHistogramBins / (std::log((double)r.histHi) - l0);
        auto add = [&](double d, double w) {
            const double ad = std::fabs(d);
            if (ad < r.histLo) {
                r.histUnder += w;
                return;
            }
            const int k = std::clamp((int)((std::log(ad) - l0) * scale), 0, kHistogramBins - 1);
            r.histogram[(size_t)k] += w;
        };
        for (size_t p = 0; p < nvA; ++p)
            if (ma.vertexArea[p] > 0) add(r.vertexDevA[p], ma.vertexArea[p]);
        for (size_t p = 0; p < nvB; ++p)
            if (mb.vertexArea[p] > 0) add(r.vertexDevB[p], mb.vertexArea[p] * areaB);
        if (wsum > 0) {
            r.histUnder /= wsum;
            for (double& h : r.histogram) h /= wsum;
        }
        auto quantile = [&](double q) -> float {
            double acc = r.histUnder;
            if (acc >= q) return r.histLo;
            for (int k = 0; k < kHistogramBins; ++k) {
                const double h = r.histogram[(size_t)k];
                if (acc + h >= q && h > 0) {
                    const double frac = (q - acc) / h;
                    return (float)std::exp(l0 + ((double)k + frac) / scale);
                }
                acc += h;
            }
            return r.histHi;
        };
        r.p95 = std::min(quantile(0.95), (float)maxAbs);
        r.p99 = std::min(quantile(0.99), (float)maxAbs);
        r.within = (float)fractionWithin(r, tol);
    }
    progress.report(0.94f);

    // ---- regions, holes and sizes
    r.regions = compareRegions(r, a, b, tol, &r.regionCount);
    r.holesA = ma.holes;
    r.holesB.reserve(mb.holes.size());
    for (HoleFeature h : mb.holes) {
        h.center = xf.apply(h.center);
        h.a = xf.apply(h.a);
        h.b = xf.apply(h.b);
        h.axis = xf.normal(h.axis);  // a similarity turns directions like normals
        h.radius *= (float)xf.s;
        h.depth *= (float)xf.s;
        h.fitError *= (float)xf.s;
        h.area *= xf.s * xf.s;
        r.holesB.push_back(h);
    }
    r.holeMatches = matchHoles(r.holesA, r.holesB, tol);
    r.boundsA = a.bounds;
    {
        const unsigned threads = workerCount();
        std::vector<Box3> boxes(threads);
        parallelFor(b.positionCount, 50000, [&](size_t b0, size_t e0, unsigned tid) {
            for (size_t p = b0; p < e0; ++p)
                if (mb.positionVertex[p] != kNone) boxes[tid].expand(xf.apply(b.vertex(mb.positionVertex[p])));
        });
        for (const Box3& x : boxes) r.boundsB.expand(x);
    }
    r.volumeA = ma.volume;
    r.volumeB = mb.volume * xf.s * xf.s * xf.s;
    r.areaA = ma.area;
    r.areaB = mb.area * xf.s * xf.s;
    r.closedA = ma.closed;
    r.closedB = mb.closed;
    r.shellsA = ma.shells;
    r.shellsB = mb.shells;
    r.msMeasure = msSince(measureStart);
    r.msTotal = msSince(start);
    progress.report(1.f);
    return r;
}

CompareResult compareModels(const Model& a, const Model& b, const CompareOptions& o, Progress progress) {
    auto ma = prepareCompareMesh(a, nullptr, progress.sub(0.f, 0.12f));
    auto mb = prepareCompareMesh(b, nullptr, progress.sub(0.12f, 0.25f));
    return compareModels(a, *ma, b, *mb, o, progress.sub(0.25f, 1.f));
}

}  // namespace fsv
