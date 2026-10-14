// Print time and material estimate: slices the mesh into layers like a slicer, splits each
// layer into walls, top/bottom skins, internal bridges, sparse infill and (optionally) support,
// works out how long each kind of line is, then times the moves with acceleration, corner
// speed limits, the hotend's flow limit and the minimum layer time. No G-code is generated.
#pragma once

#include <vector>

#include "model.h"

namespace fsv {

// All lengths in mm, speeds in mm/s, accelerations in mm/s², densities as fractions.
struct PrintSettings {
    std::vector<uint8_t> parts;  // which of the model's parts to print (empty: all)
    float layerHeight = 0.2f, firstLayerHeight = 0.2f;
    float outerWidth = 0.42f, innerWidth = 0.45f, infillWidth = 0.45f, solidWidth = 0.42f, topWidth = 0.42f;
    float firstLayerWidth = 0.5f, supportWidth = 0.42f;
    int walls = 2, topLayers = 4, bottomLayers = 3;
    float topThickness = 0.6f, bottomThickness = 0.f;  // shells grow to at least this thickness
    bool topOneWall = true;                            // top surfaces get only the outer wall
    float infillDensity = 0.15f;
    enum InfillPattern { kLines = 0, kGrid = 1, kCubic = 2, kGyroid = 3 };  // cubic: also triangles
    int infillPattern = kGrid;
    float infillOverlap = 0.15f;  // infill reaches into the innermost wall by this share of a line
    float infillAnchor = 1.8f;    // anchor along the wall at each end of a sparse infill line
    float minSparseArea = 15;     // sparse regions smaller than this (mm²) are printed solid

    float outerSpeed = 200, innerSpeed = 300, infillSpeed = 270, solidSpeed = 250, topSpeed = 200;
    float firstLayerSpeed = 50, firstLayerInfillSpeed = 105, travelSpeed = 500, bridgeSpeed = 50, supportSpeed = 150;
    // Outer wall slowdown by how much of the line hangs over the layer below: 25–50 %,
    // 50–75 % and 75 % or more of the line width; 0 = no slowdown.
    float overhangSpeed[3] = {50, 30, 10};
    float smallPerimeterFactor = 0.5f, smallPerimeterRadius = 6.5f;

    float outerAccel = 5000, innerAccel = 10000, infillAccel = 10000, solidAccel = 10000, topAccel = 2000;
    float travelAccel = 10000, firstLayerAccel = 500;
    float jerk = 9;  // classic jerk: largest instant speed change per axis at a corner

    float maxVolumetricSpeed = 21;  // mm³/s the hotend can melt
    float minLayerTime = 5, minSpeed = 20;
    float retractLength = 0.8f, retractSpeed = 30, retractMinTravel = 1, zHop = 0.4f, zSpeed = 20;
    int skirtLoops = 1;
    float skirtDistance = 2;

    bool supports = false, treeSupports = false;
    float supportAngle = 30;  // overhangs flatter than this (from the horizontal) get support
    float supportSpacing = 2.5f, supportInterfaceSpacing = 0.5f;  // gaps between support lines
    float supportInterfaceSpeed = 80;
    int supportInterfaceLayers = 3;

    float filamentDiameter = 1.75f;
    float flowRatio = 0.98f;  // the filament profile's flow multiplier
};

struct PrintEstimate {
    double seconds = 0;         // printing time of the model (no heating, homing or calibration)
    double volumeMm3 = 0;       // extruded plastic, support and skirt included
    double filamentMm = 0;
    double supportMm3 = 0;
    double supportAreaMm2 = 0;  // overhang area (projected) that needs support
    int layers = 0;
    // Time (s) and line length (mm) per feature.
    double outerWall = 0, innerWall = 0, sparseInfill = 0, solidInfill = 0, topSurface = 0, bottomSurface = 0;
    double bridge = 0, support = 0, skirt = 0, travel = 0;
    double outerWallMm = 0, innerWallMm = 0, sparseInfillMm = 0, solidInfillMm = 0, topSurfaceMm = 0, bottomSurfaceMm = 0;
    double bridgeMm = 0, supportMm = 0, skirtMm = 0, travelMm = 0;
    int travels = 0, retracts = 0;
};

// ---------------------------------------------------------------- printability findings
// The printability check (print_check.h) runs the slicing pass with a report: each layer then
// also records what could print badly. Nothing of this runs for a plain estimate.

struct PrintReportParams {
    float thinWidth = 0.42f;    // walls thinner than this are recorded (mm; the line width)
    float holeDiameter = 2.f;   // round vertical holes narrower than this are recorded (mm)
    float detailArea = 0.7f;    // outer contours smaller than this are recorded as details (mm²)
    float plateArea = 2.f;      // smallest one-layer plate worth recording (mm²)
    bool geometryOnly = true;   // skip the time and material model (the report doesn't need it)
};

// One thing found in one layer. Coordinates are model space (mm); `x, y` is the worst place
// (thin walls) or the centre (everything else).
struct LayerFinding {
    enum Kind : uint8_t {
        kThin = 0,   // a wall thinner than thinWidth; value: its typical thickness (mm), aux: length (mm)
        kDetail,     // a whole outer contour smaller than detailArea; value: width (mm), aux: circularity
        kHole,       // a round hole narrower than holeDiameter; value: diameter (mm), aux: circularity
        kIsland,     // solid with nothing under it within the support angle's reach (starts in mid-air)
        kOverhang,   // overhang beyond the support angle, held on one side; value: reach from the support (mm)
        kBridge,     // overhang held on both sides; value: the span a slicer would bridge (mm)
        kPlate,      // a new surface over air that is gone again in the next layer (one layer thick)
        kVanish,     // a top surface with no slice under it (the material is thinner than a layer); value: at most this thick (mm)
        kKinds
    };
    uint8_t kind = 0;
    float value = 0, aux = 0;
    float area = 0;               // mm²
    float x = 0, y = 0;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // bounding box
    uint32_t triBegin = 0, triCount = 0;   // the model triangles it comes from, in LayerFindings::triangles (when known)
};

struct LayerFindings {
    std::vector<LayerFinding> items;
    std::vector<uint32_t> triangles;
};

struct PrintReport {
    PrintReportParams params;
    // Filled by estimatePrint:
    double cell = 0;                    // raster cell size (mm); smaller features may be missed by raster-based findings
    double bedZ = 0;                    // lowest point of the printed parts
    std::vector<double> layerZ, layerH; // slice height (mid-layer) and thickness of each layer
    std::vector<LayerFindings> layers;
    double contactArea = 0;             // mm² of the first layer (what touches the bed)
    std::vector<Vec2> footprint;        // convex hull of the first layer (counter-clockwise)
};

// With `report`, the layers also record printability findings (see PrintReport). With
// report->params.geometryOnly the returned estimate only has `layers` and `supportAreaMm2`.
PrintEstimate estimatePrint(const Model& m, const PrintSettings& s, Progress progress, PrintReport* report = nullptr);

// Reads the settings from the flat layout the app sends (Estimate.kt floats() and ints()).
// Returns false when the arrays are too short.
bool readPrintSettings(PrintSettings& s, const float* f, size_t nf, const int32_t* n, size_t nn);

// Flow cross-section of an extruded line (PrusaSlicer's rounded-rectangle model).
inline float extrusionArea(float height, float width) { return height * (width - height * (1.f - kPi / 4.f)); }

}  // namespace fsv
