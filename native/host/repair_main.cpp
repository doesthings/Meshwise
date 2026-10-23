// fsv_repair: finds and fixes mesh problems from the command line (native/core/mesh_repair.h).
//   fsv_repair model.stl [options]
//     --scan               report what a repair would find, change nothing
//     --all                also fill large holes (default: everything except large holes)
//     --without k1,k2      leave these repairs out; --only k1,k2 runs just these
//                          (kinds: degenerate, duplicates, nonmanifold, normals, holes, largeholes, shells)
//     --out file           write the repaired model (.stl, .obj, .3mf or .fsm)
//     --changed file       triangles the repair added or changed, as raw uint32 (for fsv_render --highlight)
//     --problems file      triangles of the input with a problem, as raw uint32
//     --crease deg         crease angle for rebuilt normals (default 35); --flat for flat shading
//     --places             list the places found (kind, centre, size) for markers in screenshots
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "exporters.h"
#include "loaders.h"
#include "mesh_repair.h"

using namespace fsv;
using Clock = std::chrono::steady_clock;

namespace {

const char* kNames[kRepairKindCount] = {"degenerate", "duplicates", "nonmanifold", "normals", "holes", "largeholes", "shells"};
const char* kFound[kRepairKindCount] = {"Degenerate faces", "Duplicate faces", "Non-manifold edges and corners", "Faces turned the wrong way",
                                        "Holes and cracks", "Large holes", "Loose pieces"};
const char* kFixed[kRepairKindCount] = {"Degenerate faces fixed", "Duplicate faces removed", "Non-manifold spots split",
                                        "Faces turned the right way", "Holes filled and cracks closed", "Large holes filled",
                                        "Loose pieces removed"};

double ms(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); }

uint32_t parseKinds(const char* list) {
    uint32_t mask = 0;
    std::string s(list);
    size_t start = 0;
    while (start <= s.size()) {
        size_t end = s.find(',', start);
        if (end == std::string::npos) end = s.size();
        std::string k = s.substr(start, end - start);
        bool known = false;
        for (int i = 0; i < kRepairKindCount; ++i)
            if (k == kNames[i]) {
                mask |= 1u << i;
                known = true;
            }
        if (!known && !k.empty()) {
            std::fprintf(stderr, "unknown repair kind '%s'\n", k.c_str());
            std::exit(2);
        }
        start = end + 1;
    }
    return mask;
}

bool writeFile(const std::string& path, const void* data, size_t size) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fwrite(data, 1, size, f) == size;
    return std::fclose(f) == 0 && ok;
}

std::string extOf(const std::string& path) {
    size_t dot = path.find_last_of('.');
    std::string e = dot == std::string::npos ? "" : path.substr(dot + 1);
    for (char& c : e) c = (char)std::tolower((unsigned char)c);
    return e;
}

std::string count(uint64_t n) {
    std::string s = std::to_string(n);
    for (int i = (int)s.size() - 3; i > 0; i -= 3) s.insert((size_t)i, ",");
    return s;
}

}  // namespace

int main(int argc, char** argv) {
    const bool help = argc >= 2 && (!std::strcmp(argv[1], "--help") || !std::strcmp(argv[1], "-h"));
    if (argc < 2 || help) {
        std::fprintf(help ? stdout : stderr,
                     "usage: fsv_repair model [options]\n"
                     "  --scan             report what a repair would find, change nothing\n"
                     "  --all              also fill large holes (default: every repair except large holes)\n"
                     "  --without k1,k2    leave these repairs out\n"
                     "  --only k1,k2       run just these repairs\n"
                     "  --out file         write the repaired model (.stl, .obj, .3mf or .fsm)\n"
                     "  --changed file     triangles of the result the repair added or changed, raw uint32\n"
                     "                     (fsv_render --highlight)\n"
                     "  --problems file    triangles of the input with a problem, raw uint32\n"
                     "                     (fsv_render --highlight on the input)\n"
                     "  --crease deg       crease angle for rebuilt normals (default 35)\n"
                     "  --flat             flat shading for rebuilt parts\n"
                     "  --places           list the places found (kind, centre, size, part)\n"
                     "kinds: degenerate, duplicates, nonmanifold, normals, holes, largeholes, shells\n");
        return help ? 0 : 2;
    }
    std::string path = argv[1], outPath, changedPath, problemsPath;
    uint32_t mask = kRepairDefault;
    bool scanOnly = false, places = false;
    RepairOptions opt;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "%s needs a value\n", a.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--scan") scanOnly = true;
        else if (a == "--places") places = true;
        else if (a == "--all") mask = kRepairAll;
        else if (a == "--without") mask &= ~parseKinds(next());
        else if (a == "--only") mask = parseKinds(next());
        else if (a == "--out") outPath = next();
        else if (a == "--changed") changedPath = next();
        else if (a == "--problems") problemsPath = next();
        else if (a == "--crease") opt.process.creaseAngleDeg = std::strtof(next(), nullptr);
        else if (a == "--flat") opt.process.smooth = false;
        else {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            return 2;
        }
    }

    auto t0 = Clock::now();
    std::unique_ptr<Model> m;
    try {
        auto file = MappedFile::fromPath(path);
        LoadRequest req;
        req.name = path;
        req.ext = extOf(path);
        req.process = opt.process;
        m = loadModel(*file, req, nullptr);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s: %s\n", path.c_str(), e.what());
        return 1;
    }
    auto t1 = Clock::now();
    RepairScan scan = scanRepairs(*m, Progress());
    auto t2 = Clock::now();

    std::printf("%s: %s triangles, %zu part%s, loaded in %.0f ms\n", path.c_str(), count(m->triangleCount()).c_str(), m->parts.size(),
                m->parts.size() == 1 ? "" : "s", ms(t0, t1));
    std::printf("Mesh check: %s open edges, %s non-manifold edges, %s inconsistent edges, %u pieces: %s\n",
                count(scan.openEdges).c_str(), count(scan.nonManifoldEdges).c_str(), count(scan.flippedEdges).c_str(), scan.shells,
                scan.watertight ? "watertight" : "not watertight");
    if (scan.healthy()) {
        std::printf("Nothing to repair. Scan took %.0f ms.\n", ms(t1, t2));
    } else {
        std::printf("Found (scan %.0f ms):\n", ms(t1, t2));
        for (int k = 0; k < kRepairKindCount; ++k)
            if (scan.found[k]) std::printf("  %-34s %u\n", kFound[k], scan.found[k]);
    }
    if (!problemsPath.empty()) {
        if (!writeFile(problemsPath, scan.problemTriangles.data(), scan.problemTriangles.size() * 4)) {
            std::fprintf(stderr, "could not write %s\n", problemsPath.c_str());
            return 1;
        }
        std::printf("Wrote %zu problem triangles to %s\n", scan.problemTriangles.size(), problemsPath.c_str());
    }
    auto listPlaces = [&](const std::vector<RepairSpot>& spots) {
        if (!places) return;
        for (const RepairSpot& sp : spots)
            std::printf("  place %-11s at (%.3f, %.3f, %.3f) size %.3f, %u %s, part %u%s\n", kNames[(int)sp.kind], sp.center.x,
                        sp.center.y, sp.center.z, sp.radius, sp.count,
                        sp.kind == RepairKind::Holes || sp.kind == RepairKind::LargeHoles ? "edges" : "faces", sp.part,
                        sp.fixed ? ", fixed" : "");
    };
    listPlaces(scan.spots);
    if (scanOnly) return 0;

    auto t3 = Clock::now();
    RepairResult r;
    try {
        r = repairModel(*m, mask, opt, Progress());
    } catch (const std::exception& e) {
        std::fprintf(stderr, "repair failed: %s\n", e.what());
        return 1;
    }
    auto t4 = Clock::now();
    std::printf("Repair (%.0f ms):\n", ms(t3, t4));
    bool any = false;
    for (int k = 0; k < kRepairKindCount; ++k) {
        const RepairStep& s = r.steps[k];
        if (!s.found) continue;
        any = true;
        if (mask & (1u << k)) std::printf("  %-34s %u of %u\n", kFixed[k], s.fixed, s.found);
        else std::printf("  %-34s %u (left alone)\n", kFound[k], s.found);
    }
    if (!any) std::printf("  nothing changed\n");
    listPlaces(r.spots);
    const Model& after = r.model ? *r.model : *m;
    std::printf("Triangles %s -> %s, volume %.2f -> %.2f mm3, %s\n", count(r.trianglesBefore).c_str(), count(r.trianglesAfter).c_str(),
                r.volumeBefore, r.volumeAfter, r.watertight ? "watertight" : "still not watertight");
    std::printf("Changed triangles: %s, spots: %zu\n", count(r.changedTriangles.size()).c_str(), r.spots.size());
    if (!changedPath.empty() && !writeFile(changedPath, r.changedTriangles.data(), r.changedTriangles.size() * 4)) {
        std::fprintf(stderr, "could not write %s\n", changedPath.c_str());
        return 1;
    }
    if (!outPath.empty()) {
        const std::string e = extOf(outPath);
        std::vector<uint8_t> bytes;
        ExportOptions eo;
        if (e == "obj") bytes = exportOBJ(after, eo);
        else if (e == "3mf") bytes = export3MF(after, eo);
        else if (e == "fsm") bytes = exportFSM(after, eo);
        else bytes = exportSTL(after, eo);
        if (!writeFile(outPath, bytes.data(), bytes.size())) {
            std::fprintf(stderr, "could not write %s\n", outPath.c_str());
            return 1;
        }
        std::printf("Wrote %s\n", outPath.c_str());
    }
    return 0;
}
