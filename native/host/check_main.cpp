// fsv_check: printability report for a model (desktop host build of native/core/print_check.h).
//   fsv_check model.stl [--nozzle 0.4] [--layer 0.2] [--material pla] [--bed 256x256x256]
//                       [--supports] [--tris N out.u32] [--quiet]
// Prints the issues most severe first, then timings (and the plain estimate's, for comparison).
// --tris writes issue N's highlight triangles as raw uint32 (for fsv_render --highlight).
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <string>

#include "loaders.h"
#include "print_check.h"
#include "print_estimate.h"

using namespace fsv;

namespace {

struct Material {
    const char* name;
    float overhang, bridge, thermal;  // as in Estimate.kt (FilamentTraits)
};
const Material kMaterials[] = {
    {"pla", 55, 1.0f, 200}, {"petg", 50, 0.7f, 100}, {"abs", 50, 0.8f, 100}, {"asa", 50, 0.8f, 100},
    {"tpu", 45, 0.4f, 1000}, {"nylon", 50, 0.7f, 100}, {"pc", 50, 0.7f, 40},
};

const char* kKindNames[] = {"build volume", "layer height", "thin wall",   "small detail", "small hole", "thin plate", "floating",
                            "overhang",     "bridge",       "stability",   "warping",      "mesh",       "no printer"};
const char* kSeverity[] = {"CRITICAL", "warning ", "tip     "};

double ms(std::chrono::steady_clock::time_point a) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
}

int usage() {
    std::fprintf(stderr,
                 "usage: fsv_check model [--nozzle 0.4] [--layer 0.2] [--material pla|petg|abs|asa|tpu|nylon|pc]\n"
                 "                       [--bed XxYxZ] [--supports] [--tris N out.u32] [--quiet]\n");
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || std::strcmp(argv[1], "--help") == 0 || std::strcmp(argv[1], "-h") == 0) return usage();
    std::string path = argv[1];
    float nozzle = 0.4f, layer = 0.2f;
    const Material* mat = &kMaterials[0];
    float bed[3] = {0, 0, 0};
    bool supports = false, quiet = false;
    int trisIssue = -1;
    std::string trisOut;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        if (a == "--nozzle") {
            const char* v = next();
            if (!v) return usage();
            nozzle = std::strtof(v, nullptr);
        } else if (a == "--layer") {
            const char* v = next();
            if (!v) return usage();
            layer = std::strtof(v, nullptr);
        } else if (a == "--material") {
            const char* v = next();
            if (!v) return usage();
            mat = nullptr;
            for (const Material& m : kMaterials)
                if (std::strcmp(m.name, v) == 0) mat = &m;
            if (!mat) return usage();
        } else if (a == "--bed") {
            const char* v = next();
            if (!v || std::sscanf(v, "%fx%fx%f", &bed[0], &bed[1], &bed[2]) != 3) return usage();
        } else if (a == "--supports") {
            supports = true;
        } else if (a == "--quiet") {
            quiet = true;
        } else if (a == "--tris") {
            const char* n = next();
            const char* f = next();
            if (!n || !f) return usage();
            trisIssue = std::atoi(n);
            trisOut = f;
        } else {
            return usage();
        }
    }

    auto t0 = std::chrono::steady_clock::now();
    std::unique_ptr<Model> m;
    try {
        auto file = MappedFile::fromPath(path);
        LoadRequest req;
        req.name = path;
        size_t dot = path.find_last_of('.');
        req.ext = dot == std::string::npos ? "" : path.substr(dot + 1);
        m = loadModel(*file, req, nullptr);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "cannot load %s: %s\n", path.c_str(), e.what());
        return 1;
    }
    if (!m || m->triangleCount() == 0) {
        std::fprintf(stderr, "no triangles in %s\n", path.c_str());
        return 1;
    }
    const double loadMs = ms(t0);

    CheckOptions o;
    // The app's generic printer profile, line widths scaled to the nozzle (Printers.estimateSettings).
    const float k = nozzle / 0.4f;
    PrintSettings& s = o.print;
    s.layerHeight = layer;
    s.outerWidth = 0.42f * k;
    s.innerWidth = s.infillWidth = 0.45f * k;
    s.solidWidth = s.topWidth = s.supportWidth = 0.42f * k;
    s.firstLayerWidth = 0.5f * k;
    s.supports = supports;
    o.nozzle = nozzle;
    o.bedX = bed[0];
    o.bedY = bed[1];
    o.bedZ = bed[2];
    o.overhangAngle = mat->overhang;
    o.bridgeFactor = mat->bridge;
    o.thermalLength = mat->thermal;
    o.supports = supports;
    t0 = std::chrono::steady_clock::now();
    auto topo = computeTopology(*m, 30.f, Progress());
    o.openEdges = (int64_t)topo->openEdges.size() / 2;
    o.nonManifoldEdges = (int64_t)topo->nonManifoldEdges.size() / 2;
    const double topoMs = ms(t0);

    t0 = std::chrono::steady_clock::now();
    const PrintEstimate e = estimatePrint(*m, s, Progress());
    const double estMs = ms(t0);
    t0 = std::chrono::steady_clock::now();
    const CheckReport r = checkPrintability(*m, o, Progress());
    const double checkMs = ms(t0);

    int counts[3] = {0, 0, 0};
    for (const CheckIssue& is : r.issues) counts[(int)is.severity] += is.count;
    std::printf("%s: %zu triangles, %d layers of %.2f mm, raster cell %.3f mm\n", path.c_str(), m->triangleCount(), r.layers, layer, r.cell);
    if (bed[0] > 0) std::printf("printer %g x %g x %g mm, ", bed[0], bed[1], bed[2]);
    else std::printf("no printer, ");
    std::printf("nozzle %.2f mm (line %.2f mm), %s, supports %s\n", nozzle, s.outerWidth, mat->name, supports ? "on" : "off");
    std::printf("height %.2f mm, on the bed %.1f mm2 (footprint %.1f mm across, %.1f mm narrowest), overhangs %.1f mm2\n", r.height,
                r.contactArea, r.footprintSize, r.footprintWidth, r.overhangArea);
    std::printf("verdict: %s - %d critical, %d warnings, %d tips%s\n",
                counts[0] ? "won't print as it is" : counts[1] ? "prints, with warnings" : "ready to print", counts[0], counts[1], counts[2],
                r.dropped ? (" (" + std::to_string(r.dropped) + " more not listed)").c_str() : "");
    if (!quiet)
        for (size_t i = 0; i < r.issues.size(); ++i) {
            const CheckIssue& is = r.issues[i];
            std::printf("%3zu. %s %-13s v%d value %8.3f limit %7.3f extra %7.3f", i, kSeverity[(int)is.severity], kKindNames[(int)is.kind], is.variant,
                        is.value, is.limit, is.extra);
            if (is.count > 1) std::printf(" x%d", is.count);
            if (is.located) std::printf("  at (%.1f, %.1f, %.1f)", is.position.x, is.position.y, is.position.z);
            std::printf("  part %d  %zu tris\n", is.part, is.triangles ? is.triangles->size() : (size_t)0);
        }
    std::printf("checked:");
    for (int k2 = 0; k2 < (int)CheckKind::Count; ++k2)
        if (r.checked & (1u << k2)) std::printf(" %s;", kKindNames[k2]);
    std::printf("\ntimings: load %.0f ms, mesh check %.0f ms, estimate %.0f ms, printability check %.0f ms (%.2fx the estimate)\n", loadMs, topoMs,
                estMs, checkMs, checkMs / std::max(estMs, 1e-3));
    (void)e;

    if (trisIssue >= 0) {
        if (trisIssue >= (int)r.issues.size()) {
            std::fprintf(stderr, "no issue %d\n", trisIssue);
            return 1;
        }
        FILE* f = std::fopen(trisOut.c_str(), "wb");
        if (!f) {
            std::fprintf(stderr, "cannot write %s\n", trisOut.c_str());
            return 1;
        }
        const auto& t = *r.issues[trisIssue].triangles;
        std::fwrite(t.data(), sizeof(uint32_t), t.size(), f);
        std::fclose(f);
        std::printf("wrote %zu triangles of issue %d to %s\n", t.size(), trisIssue, trisOut.c_str());
    }
    return 0;
}
