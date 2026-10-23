// Model version comparison: aligns two models and measures where and how they differ.
//
// A is "this model" (the one on screen), B "the other version". Distances are signed from the
// point of view of the surface they are measured on: positive where that surface lies outside
// the other model, negative inside it. On A that reads "material added in this model" (+) or
// "missing in this model" (-).
#pragma once

#include <memory>
#include <vector>

#include "bvh.h"
#include "feature_finder.h"
#include "model.h"

namespace fsv {

enum class AlignMode : int { Auto = 0, KeepPositions = 1 };

struct CompareOptions {
    AlignMode mode = AlignMode::Auto;
    float tolerance = 0.1f;  // mm; differences up to this count as "the same"
    float scaleB = 1.f;      // uniform scale applied to B first (25.4 for a file in inches)
    // Where B sits in A's frame when the files' own coordinates are trusted (row-major 3x4,
    // applied after scaleB): identity, or the print transform A is shown with. KeepPositions
    // uses it as it is; Auto keeps it when the surfaces already match there.
    float placement[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
};

// What a comparison needs to know about one model on its own. Building it is most of the fixed
// cost, so it is kept for B while A is turned, repaired or compared again.
struct CompareMesh {
    std::shared_ptr<const ModelBVH> bvh;
    TriangleAdjacency adj;
    std::vector<Vec3> faceNormal;        // unit, outward (inside-out parts flipped); 0 if degenerate
    std::vector<float> faceArea;
    std::vector<Vec3> vertexNormal;      // per welded position: angle-weighted pseudonormal
    std::vector<uint32_t> positionVertex;  // welded position -> a render vertex (UINT32_MAX: unused)
    std::vector<uint32_t> vertexFace;    // render vertex -> its largest face (UINT32_MAX: none)
    std::vector<float> vertexArea;       // a third of the area of each render vertex's faces
    std::vector<HoleFeature> holes;
    // Mass properties for the coarse alignment, of the surface and (when closed) of the solid;
    // both are exact integrals, so they don't depend on how finely the mesh is tessellated.
    struct Moments {
        Vec3 centroid;
        double m[3][3] = {};  // central second moments per unit mass
        bool valid = false;
    } surface, solid;
    double gyration = 0;  // surface radius of gyration (for spotting a units mismatch)
    double area = 0, volume = 0;
    bool closed = false;  // every edge has exactly two faces
    uint32_t shells = 0;
};

// Prepares `m` for comparing. `bvh` may be one already built for `m` (null: built here).
// Progress and cancellation as everywhere; multi-threaded.
std::shared_ptr<CompareMesh> prepareCompareMesh(const Model& m, std::shared_ptr<const ModelBVH> bvh, Progress progress);

// A connected patch where the two versions differ by more than the tolerance.
struct CompareRegion {
    int sign = 0;          // +1: material added in this model (A), -1: missing in this model
    bool onOther = false;  // found on B's surface (a feature A lacks altogether); still in A's frame
    float maxAbs = 0;      // largest |distance|, mm
    double area = 0;       // mm², footprint of the change (area across the direction it moved)
    double volume = 0;     // mm³, approximate
    Vec3 centroid, normal; // A's frame; normal points out of the surface the change is on
    Box3 bounds;           // A's frame
    uint32_t triangles = 0;
    uint32_t id = 0;       // which patch of its surface (for compareRegionTriangles)
};

enum class HoleChange : int { Same = 0, Changed = 1, New = 2, Removed = 3 };

// A hole of A paired with one of B (`a`, `b` index holesA / holesB; -1 when unpaired).
struct HoleMatch {
    HoleChange kind = HoleChange::Same;
    int a = -1, b = -1;
    float dDiameter = 0;  // A - B, mm
    float moved = 0;      // axis offset sideways, mm
    float dDepth = 0;     // A - B, mm
};

// Holes match when their axes are within 5° and max(1 mm, r/2) of each other and overlap along
// the axis; a pair counts as changed when the diameter differs by more than max(0.05, tol/2),
// the axis moved by more than tol, or the depth changed by more than max(0.1, tol).
HoleChange classifyHole(const HoleMatch& m, float tolerance);

struct CompareResult {
    float affine[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};  // B -> A's frame (includes scaleB)
    float scaleB = 1;
    bool filePositions = false;  // B placed by options.placement (asked for, or found to match)
    bool mirrored = false;       // B fits much better mirrored (it is not mirrored here)
    float unitHint = 0;          // B looks like it needs scaling by this (25.4, 10, 1/25.4, 1/10); 0: no
    float alignRms = 0;          // mm, trimmed RMS of B's samples to A after alignment
    float alignWithin = 0;       // fraction of B's samples within the tolerance of A

    // Per render vertex, for the Deviation shading: A's signed distance to B (the heat map), and
    // B's to A with the sign turned, so both read from A's side (+ material A has and B lacks).
    std::vector<float> deviationA, deviationB;
    // Per render vertex of each model, signed from its own side, with the direction to the other
    // surface packed as 3 int8 (in the model's own frame); statistics come from these, and the
    // regions are regrouped from them when the tolerance changes. A vertex reads the larger of
    // the distance where it sits and halfway into its largest face, so on coarse meshes a face
    // that moved shows even where its corners touch an unchanged neighbour.
    std::vector<float> vertexDevA, vertexDevB;
    std::vector<uint32_t> vertexDirA, vertexDirB;

    // Over both surfaces, area-weighted (B's in A's units).
    float maxAdded = 0;    // mm, material this model has and the other does not
    float maxMissing = 0;  // mm, the other way round
    float meanAbs = 0, rms = 0, p95 = 0, p99 = 0;
    float hausdorff = 0;   // symmetric max distance
    float within = 0;      // fraction of area within options.tolerance
    // Area fractions of |d| in log-spaced bins from histLo to histHi; histUnder below histLo.
    float histLo = 0, histHi = 0;
    double histUnder = 0;
    std::vector<double> histogram;

    std::vector<CompareRegion> regions;  // largest first, at most kMaxRegions
    uint32_t regionCount = 0;            // before the cap
    std::vector<HoleFeature> holesA, holesB;  // B's moved into A's frame
    std::vector<HoleMatch> holeMatches;  // pairs first, then new, then removed holes

    // Sizes: A's bounds, B's bounds in A's frame after alignment.
    Box3 boundsA, boundsB;
    double volumeA = 0, volumeB = 0, areaA = 0, areaB = 0;
    bool closedA = false, closedB = false;
    uint64_t trianglesA = 0, trianglesB = 0;
    uint32_t shellsA = 0, shellsB = 0;

    double msAlign = 0, msMeasure = 0, msTotal = 0;
};

constexpr size_t kMaxRegions = 12;
constexpr int kHistogramBins = 256;

// Compares A with B. Progress: 0-0.45 lining up, 0.45-1 measuring. Throws CancelledError.
// Multi-threaded; deterministic.
CompareResult compareModels(const Model& a, const CompareMesh& ma, const Model& b, const CompareMesh& mb,
                            const CompareOptions& o, Progress progress);
// Convenience: prepares both models first.
CompareResult compareModels(const Model& a, const Model& b, const CompareOptions& o, Progress progress);

// Regroups the differences of `r` into regions for another tolerance (no new measuring).
std::vector<CompareRegion> compareRegions(const CompareResult& r, const Model& a, const Model& b, float tolerance,
                                          uint32_t* total = nullptr);

// The triangles of region `index` of compareRegions(r, a, b, tolerance): on A, or on B when
// the region was found there (`onOther` says which). Empty when there is no such region.
std::vector<uint32_t> compareRegionTriangles(const CompareResult& r, const Model& a, const Model& b, float tolerance, size_t index,
                                             bool* onOther = nullptr);

// Fraction of the compared area whose |difference| is within `tolerance` (from the histogram).
double fractionWithin(const CompareResult& r, float tolerance);

}  // namespace fsv
