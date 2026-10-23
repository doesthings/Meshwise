// Printability report: checks a model against a printer, nozzle, material and layer height.
// The model is sliced the way the print estimate slices it (print_estimate.h), with each layer
// noting what could print badly; findings that continue through neighbouring layers become one
// issue with a place on the model. Whole-model checks (build volume, layer height, stability,
// warping, mesh) are added on top.
#pragma once

#include <memory>
#include <vector>

#include "model.h"
#include "print_estimate.h"

namespace fsv {

enum class CheckKind : int {
    BuildVolume = 0,  // variant: 0 too big, 1 fits only turned 90°, 2 little room at the edge, 3 more room turned
    LayerSettings,    // variant: 0 thicker than the nozzle, 1 over 75 % of it, 2 under 25 % of it
    ThinWall,         // value: thinnest wall (mm), limit: what prints; extra: length of the thin part (mm)
    SmallDetail,      // variant: 0 narrower than a line, 1 a pin under two lines wide (a tip); value: width (mm)
    SmallHole,        // value: diameter (mm, typical over its height), extra: smallest diameter
    ThinPlate,        // variant: 0 thinner than a layer (value: at most this thick), 1 one layer thick
    Island,           // starts in mid-air; value: area (mm²)
    Overhang,         // value: area (mm²), limit: the material's overhang angle (° from vertical), extra: reach (mm)
    Bridge,           // value: longest span (mm)
    Stability,        // variant: 0 weight outside the base, 1 tall and narrow, 2 small contact, 3 could use a brim
    Warping,          // value: footprint size (mm), limit: the material's warp length (mm)
    Mesh,             // variant: 0 open edges, 1 non-manifold edges; value: how many
    NoPrinter,        // no printer chosen, so the build volume isn't checked
    Count
};

enum class Severity : int { Critical = 0, Warning = 1, Tip = 2 };

struct CheckOptions {
    PrintSettings print;                  // slicer settings: layer height, line widths, which parts print
    float nozzle = 0.4f;                  // mm
    float bedX = 0, bedY = 0, bedZ = 0;   // build volume (mm); 0: no printer chosen
    float overhangAngle = 55;             // steepest overhang (° from vertical) the material prints without support
    float bridgeFactor = 1;               // bridging ability relative to PLA; the bridge limits scale with it
    float thermalLength = 200;            // footprint size (mm) from which the material tends to warp
    bool supports = false;                // the print will have supports
    int64_t openEdges = -1, nonManifoldEdges = -1;  // from the mesh check; -1: not known
    int maxIssues = 100;
    int maxTriangles = 50000;             // per issue (for the highlight)
};

struct CheckIssue {
    CheckKind kind = CheckKind::Mesh;
    Severity severity = Severity::Tip;
    int variant = 0;
    float value = 0, limit = 0, extra = 0;
    int count = 1;                        // similar places merged into this issue
    bool located = false;                 // position is meaningful
    bool oriented = false;                // normal is meaningful
    Vec3 position, normal;
    int part = -1;                        // the part it is in (most of its triangles), -1 when not known
    Box3 box;                             // where it is (model space)
    float size = 0;                       // how much of the model it concerns (mm², for ordering)
    std::shared_ptr<const std::vector<uint32_t>> triangles;  // model triangles to highlight (sorted, capped)
};

struct CheckReport {
    std::vector<CheckIssue> issues;       // most severe first
    int dropped = 0;                      // issues left out to keep the list short
    uint32_t checked = 0;                 // bit (1 << kind) for each check that ran
    int layers = 0;
    double bedZ = 0, cell = 0;            // lowest printed point; raster cell size (mm)
    double contactArea = 0;               // mm² on the bed
    double footprintSize = 0;             // longest distance across the first layer (mm)
    double footprintWidth = 0;            // narrowest width of the first layer's convex hull (mm)
    double height = 0;                    // printed height (mm)
    Vec3 centerOfMass;
    double overhangArea = 0;              // mm² the slicer would support (beyond the overhang angle)
    double surfaceArea = 0;               // mm² of the printed parts
};

// Throws CancelledError when progress says stop.
CheckReport checkPrintability(const Model& m, const CheckOptions& o, Progress progress);

}  // namespace fsv
