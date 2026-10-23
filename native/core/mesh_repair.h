// Automatic mesh repair: finds and fixes flipped normals, holes, loose shells, degenerate
// triangles and non-manifold edges, one undoable step at a time.
//
// Every repair works on the model as loaded and is a pure function of (model, mask): undoing
// one repair means running again with its bit cleared. Parts are repaired one by one and
// never welded or joined to each other; their number, order, names and colours stay the same.
// Self-intersections are not repaired.
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "model.h"

namespace fsv {

// The repairs, in the order the pipeline runs them. Bit (1 << kind) in a mask enables one.
enum class RepairKind : int {
    Degenerate = 0,   // zero-area faces (and faces the loader already had to drop)
    Duplicates = 1,   // the same face twice (one kept), or back to back (both removed)
    NonManifold = 2,  // edges with more than two faces, and vertices joining separate fans
    Normals = 3,      // faces wound against their neighbours, and inside-out shells
    Holes = 4,        // small holes, plus cracks closed by snapping nearby boundary vertices
    LargeHoles = 5,   // holes too large to fill without asking
    Shells = 6,       // tiny loose pieces
};
constexpr int kRepairKindCount = 7;
constexpr uint32_t repairBit(RepairKind k) { return 1u << (int)k; }
constexpr uint32_t kRepairAll = (1u << kRepairKindCount) - 1;
// Everything except filling large holes, which changes the shape noticeably and is asked for first.
constexpr uint32_t kRepairDefault = kRepairAll & ~repairBit(RepairKind::LargeHoles);

// Progress layout: repairModel reports the finding-and-fixing stages below, then rebuilds the
// model from kRepairStageRebuild to 1. scanRepairs runs the same stages stretched over [0, 1].
constexpr float kRepairStageFaces = 0.08f;        // degenerate and duplicate faces
constexpr float kRepairStageEdges = 0.16f;        // non-manifold edges and vertices
constexpr float kRepairStageOrient = 0.26f;       // face orientation
constexpr float kRepairStageHoles = 0.34f;        // hole filling
constexpr float kRepairStageShells = 0.46f;       // loose pieces, outward orientation
constexpr float kRepairStageRebuild = 0.55f;      // normals, statistics (repairModel only)

struct RepairOptions {
    ProcessOptions process;  // crease angle and smoothing for rebuilt parts (as when loading)
};

struct RepairStep {
    RepairKind kind = RepairKind::Degenerate;
    uint32_t found = 0;  // problems of this kind in the model (also when the repair is off)
    uint32_t fixed = 0;  // how many of them the repair fixed (0 when it is off)
};

// A place worth pointing at: a hole, a group of turned faces, a removed piece. Model coordinates.
struct RepairSpot {
    RepairKind kind = RepairKind::Degenerate;
    Vec3 center;
    float radius = 0;    // rough size of the area
    uint32_t count = 0;  // faces involved (for holes: edges around the hole)
    uint32_t part = 0;   // the part it is in
    bool fixed = false;
};

struct RepairResult {
    std::unique_ptr<Model> model;  // the repaired model; null when nothing had to change
    RepairStep steps[kRepairKindCount];
    // Triangles of `model` that the repair added, turned or reshaped (ascending).
    std::vector<uint32_t> changedTriangles;
    // Triangles of the input that have a problem the repair finds (ascending, capped).
    std::vector<uint32_t> problemTriangles;
    // Places to point at, by kind in pipeline order, biggest first, at most kRepairMaxSpotsPerKind each.
    std::vector<RepairSpot> spots;
    uint32_t mask = 0;
    double volumeBefore = 0, volumeAfter = 0;  // signed, mm^3
    uint64_t trianglesBefore = 0, trianglesAfter = 0;
    bool watertight = false;  // no open and no non-manifold edges afterwards
    // The input's edges before anything was changed (same rules as computeTopology).
    uint64_t openEdges = 0, nonManifoldEdges = 0, flippedEdges = 0;
    uint32_t shells = 0;  // connected pieces in the input
};

// What a repair would find, measured on the model as loaded.
struct RepairScan {
    uint32_t found[kRepairKindCount] = {};  // per kind, as repairModel(kRepairDefault) would count them
    uint64_t triangles = 0;
    uint64_t openEdges = 0, nonManifoldEdges = 0, flippedEdges = 0;
    uint32_t shells = 0;
    uint32_t holes = 0, largeHoles = 0, looseShells = 0, degenerate = 0, duplicates = 0;
    bool watertight = false;                 // no open and no non-manifold edges
    std::vector<uint32_t> problemTriangles;  // ascending, at most kRepairMaxProblemTriangles
    std::vector<RepairSpot> spots;
    bool healthy() const {
        for (uint32_t f : found)
            if (f) return false;
        return true;
    }
};

constexpr size_t kRepairMaxProblemTriangles = 200000;
constexpr size_t kRepairMaxSpotsPerKind = 32;

// Finds what repairModel would fix (a dry run without rebuilding the model).
RepairScan scanRepairs(const Model& m, Progress progress);

// Repairs a copy of `m` with the repairs in `mask`. Deterministic, and repairing the result
// again finds nothing (except large holes left open). Throws CancelledError when cancelled.
RepairResult repairModel(const Model& m, uint32_t mask, const RepairOptions& options, Progress progress);

}  // namespace fsv
