// fsv_compare: compares two versions of a model (native/core/compare.h) and prints what changed.
//
//   fsv_compare this.stl other.stl [options]
//
// Options:
//   --keep                use the files' own positions (default: line them up automatically)
//   --tol MM              tolerance; differences up to it count as the same (default 0.1)
//   --scale S             scale the other model by S first (25.4 for a file in inches)
//   --crease DEG          crease angle used when loading (default 35, as the app)
//   --scalars FILE        write this model's per-vertex deviation (float32, render-vertex order)
//                         for fsv_render --scalars FILE --mode deviation
//   --scalars-other FILE  the same for the other model, signed from this model's side like the
//                         app's "Other" view (fsv_render --overlay-scalars FILE
//                         --overlay-style solid --hide-main --mode deviation)
//   --quiet               only the summary lines
//
// The line "overlay-affine:" gives the 12 numbers for fsv_render --overlay-affine, which places
// the other model on this one.
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "compare.h"
#include "loaders.h"

using namespace fsv;

namespace {

using Clock = std::chrono::steady_clock;
double ms(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

std::unique_ptr<Model> loadFile(const std::string& path, float crease) {
    auto file = MappedFile::fromPath(path);
    LoadRequest req;
    req.name = path.substr(path.find_last_of('/') == std::string::npos ? 0 : path.find_last_of('/') + 1);
    const size_t dot = path.find_last_of('.');
    req.ext = dot == std::string::npos ? "" : path.substr(dot + 1);
    for (char& c : req.ext) c = (char)std::tolower((unsigned char)c);
    req.process.creaseAngleDeg = crease;
    return loadModel(*file, req, nullptr);
}

bool writeFloats(const std::string& path, const std::vector<float>& v) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(v.data(), sizeof(float), v.size(), f) == v.size();
    return std::fclose(f) == 0 && ok;
}

const char* where(const Vec3& p, const Box3& b) {
    const Vec3 c = b.center(), h = b.size() * 0.5f;
    float best = 0.33f;
    const char* word = "middle";
    const float rel[3] = {h.x > 0 ? (p.x - c.x) / h.x : 0, h.y > 0 ? (p.y - c.y) / h.y : 0, h.z > 0 ? (p.z - c.z) / h.z : 0};
    const char* names[3][2] = {{"left", "right"}, {"front", "back"}, {"bottom", "top"}};
    for (int i = 0; i < 3; ++i)
        if (std::fabs(rel[i]) > best) {
            best = std::fabs(rel[i]);
            word = names[i][rel[i] > 0 ? 1 : 0];
        }
    return word;
}

void usage() {
    std::fprintf(stderr,
                 "usage: fsv_compare this.stl other.stl [--keep] [--tol MM] [--scale S] [--crease DEG]\n"
                 "                   [--scalars FILE] [--scalars-other FILE] [--quiet]\n");
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::string> files;
    CompareOptions o;
    float crease = 35.f;
    std::string scalarsA, scalarsB;
    bool quiet = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> const char* {
            if (i + 1 >= argc) {
                usage();
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--keep") o.mode = AlignMode::KeepPositions;
        else if (a == "--tol") o.tolerance = std::strtof(next(), nullptr);
        else if (a == "--scale") o.scaleB = std::strtof(next(), nullptr);
        else if (a == "--crease") crease = std::strtof(next(), nullptr);
        else if (a == "--scalars") scalarsA = next();
        else if (a == "--scalars-other") scalarsB = next();
        else if (a == "--quiet") quiet = true;
        else if (a == "-h" || a == "--help") {
            usage();
            return 0;
        } else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            usage();
            return 2;
        } else files.push_back(a);
    }
    if (files.size() != 2) {
        usage();
        return 2;
    }
    try {
        auto t0 = Clock::now();
        auto a = loadFile(files[0], crease);
        auto b = loadFile(files[1], crease);
        const double loadMs = ms(t0);
        auto t1 = Clock::now();
        auto bvhA = std::make_shared<ModelBVH>();
        bvhA->build(*a, Progress());
        const double bvhMs = ms(t1);
        t1 = Clock::now();
        auto ma = prepareCompareMesh(*a, bvhA, Progress());
        const double prepAMs = ms(t1);
        t1 = Clock::now();
        auto mb = prepareCompareMesh(*b, nullptr, Progress());
        const double prepBMs = ms(t1);
        CompareResult r = compareModels(*a, *ma, *b, *mb, o, Progress());

        auto describe = [](const char* label, const std::string& name, const Model& m, const CompareMesh& cm) {
            const Vec3 s = m.bounds.size();
            std::printf("%s %s: %zu triangles, %.2f x %.2f x %.2f mm, volume %.1f mm3%s, %u shell%s, %zu hole%s\n", label, name.c_str(),
                        m.triangleCount(), s.x, s.y, s.z, cm.volume, cm.closed ? "" : " (not closed)", cm.shells, cm.shells == 1 ? "" : "s",
                        cm.holes.size(), cm.holes.size() == 1 ? "" : "s");
        };
        describe("this ", files[0], *a, *ma);
        describe("other", files[1], *b, *mb);
        std::printf("alignment: %s, RMS %.4f mm, %.1f %% of the other within %.3f mm\n",
                    r.filePositions ? (o.mode == AlignMode::KeepPositions ? "file positions" : "file positions already match")
                                    : "lined up automatically",
                    r.alignRms, 100.0 * r.alignWithin, o.tolerance);
        if (r.mirrored) std::printf("warning: the other version looks mirrored (compared without mirroring)\n");
        if (r.unitHint > 0) std::printf("warning: the other version looks like it needs scaling by %.4g (--scale %.4g)\n", r.unitHint, r.unitHint);
        std::printf("overlay-affine:");
        for (int i = 0; i < 12; ++i) std::printf("%s%.6g", i ? "," : " ", r.affine[i]);
        std::printf("\n");
        std::printf("differences: max added %+.3f mm, max missing -%.3f mm, mean %.4f, RMS %.4f, p95 %.4f, p99 %.4f, Hausdorff %.3f mm\n",
                    r.maxAdded, r.maxMissing, r.meanAbs, r.rms, r.p95, r.p99, r.hausdorff);
        std::printf("within ±%.3f mm: %.1f %% of the surface\n", o.tolerance, 100.0 * r.within);
        if (!quiet) {
            std::printf("changes: %u (largest %zu shown)\n", r.regionCount, r.regions.size());
            for (size_t i = 0; i < r.regions.size(); ++i) {
                const CompareRegion& g = r.regions[i];
                std::printf("  %2zu. %s %.3f mm  %.2f mm2  ~%.2f mm3  near the %s  at (%.1f, %.1f, %.1f)%s\n", i + 1,
                            g.sign > 0 ? "added  " : "missing", g.maxAbs, g.area, g.volume, where(g.centroid, r.boundsA), g.centroid.x,
                            g.centroid.y, g.centroid.z, g.onOther ? "  [only on the other version]" : "");
            }
            std::printf("holes: %zu here, %zu in the other\n", r.holesA.size(), r.holesB.size());
            for (const HoleMatch& h : r.holeMatches) {
                const HoleFeature* x = h.a >= 0 ? &r.holesA[(size_t)h.a] : nullptr;
                const HoleFeature* y = h.b >= 0 ? &r.holesB[(size_t)h.b] : nullptr;
                const HoleFeature* at = x ? x : y;
                const char* kind = h.kind == HoleChange::Same ? "same   " : h.kind == HoleChange::Changed ? "changed" : h.kind == HoleChange::New ? "new    " : "removed";
                std::printf("  %s  ", kind);
                if (x && y) std::printf("D %.3f -> %.3f mm (%+.3f), moved %.3f mm, depth %.2f -> %.2f mm", 2 * y->radius, 2 * x->radius, h.dDiameter,
                                        h.moved, y->depth, x->depth);
                else std::printf("D %.3f mm, depth %.2f mm", 2 * at->radius, at->depth);
                std::printf("  at (%.1f, %.1f, %.1f)%s\n", at->center.x, at->center.y, at->center.z,
                            at->through == 1 ? " through" : at->through == 0 ? " blind" : "");
            }
            const Vec3 sa = r.boundsA.size(), sb = r.boundsB.size();
            std::printf("size (lined up):  X %.3f vs %.3f (%+.3f)  Y %.3f vs %.3f (%+.3f)  Z %.3f vs %.3f (%+.3f) mm\n", sa.x, sb.x, sa.x - sb.x, sa.y,
                        sb.y, sa.y - sb.y, sa.z, sb.z, sa.z - sb.z);
            std::printf("volume: %.2f vs %.2f mm3 (%+.2f, %+.2f %%)   area: %.2f vs %.2f mm2   triangles: %llu vs %llu\n", r.volumeA, r.volumeB,
                        r.volumeA - r.volumeB, r.volumeB > 0 ? 100.0 * (r.volumeA - r.volumeB) / r.volumeB : 0.0, r.areaA, r.areaB,
                        (unsigned long long)r.trianglesA, (unsigned long long)r.trianglesB);
        }
        std::printf("timings: load %.0f ms, BVH (this) %.0f ms, prepare this %.0f ms, prepare other %.0f ms, align %.0f ms, measure %.0f ms, compare %.0f ms\n",
                    loadMs, bvhMs, prepAMs, prepBMs, r.msAlign, r.msMeasure, r.msTotal);
        if (!scalarsA.empty() && !writeFloats(scalarsA, r.deviationA)) std::fprintf(stderr, "could not write %s\n", scalarsA.c_str());
        if (!scalarsB.empty() && !writeFloats(scalarsB, r.deviationB)) std::fprintf(stderr, "could not write %s\n", scalarsB.c_str());
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
