// JNI entry points for io.github.doesthings.meshwise.engine.CompareNative.
//
// The other version (B) lives in the engine's compare slot once Kotlin hands it over; a run
// compares the engine's shown model (A) with it. Results belong to the A they were computed
// for: once the shown model is replaced (turned, scaled, repaired, another file), every call
// that reads a result returns null/false until the next run.
#include <jni.h>

#include <chrono>

#include "compare.h"
#include "jni_common.h"

using namespace fsvjni;

#define FSV_COMPARE_JNI(ret, name) extern "C" JNIEXPORT ret JNICALL Java_io_github_doesthings_meshwise_engine_CompareNative_##name

namespace fsvjni {
struct CompareSlot {
    std::mutex mu;
    std::shared_ptr<const fsv::Model> other;            // B, as loaded
    std::shared_ptr<const fsv::CompareMesh> otherMesh;  // B prepared (kept across runs)
    std::shared_ptr<const fsv::CompareMesh> thisMesh;   // A prepared, while A stays on screen
    std::weak_ptr<const fsv::Model> thisMeshFor;
    std::shared_ptr<const fsv::CompareResult> result;
    std::shared_ptr<const std::vector<float>> deviationA, deviationB;  // per render vertex, given to the engine
    std::weak_ptr<const fsv::Model> resultFor;          // the A of `result`
    std::shared_ptr<const fsv::Model> resultOther;      // the B of `result`
};
}  // namespace fsvjni

namespace {

std::shared_ptr<CompareSlot> slotOf(EngineHandle* eh) {
    return eh->slot(&EngineHandle::compare, [] { return std::make_shared<CompareSlot>(); });
}

struct Current {
    std::shared_ptr<const fsv::CompareResult> result;
    std::shared_ptr<const fsv::Model> a, b;
    std::shared_ptr<const std::vector<float>> deviationA, deviationB;
};

// The stored result if it was computed for the model the engine shows now.
bool current(EngineHandle* eh, Current& c) {
    auto slot = slotOf(eh);
    std::lock_guard<std::mutex> lk(slot->mu);
    if (!slot->result) return false;
    auto a = slot->resultFor.lock();
    if (!a || a != eh->engine.model()) return false;
    c.result = slot->result;
    c.a = std::move(a);
    c.b = slot->resultOther;
    c.deviationA = slot->deviationA;
    c.deviationB = slot->deviationB;
    return c.b != nullptr;
}

jfloatArray floats(JNIEnv* env, const std::vector<float>& v) {
    jfloatArray out = env->NewFloatArray((jsize)v.size());
    if (out && !v.empty()) env->SetFloatArrayRegion(out, 0, (jsize)v.size(), v.data());
    return out;
}

// For calls made on the UI thread: never throws (a failure just reports false).
template <typename F>
jboolean quietly(F&& fn) {
    try {
        return fn() ? JNI_TRUE : JNI_FALSE;
    } catch (...) {
        return JNI_FALSE;
    }
}

void forget(CompareSlot& s) {
    s.otherMesh.reset();
    s.thisMesh.reset();
    s.thisMeshFor.reset();
    s.result.reset();
    s.deviationA.reset();
    s.deviationB.reset();
    s.resultFor.reset();
    s.resultOther.reset();
}

void putBox(std::vector<double>& v, const fsv::Box3& b) {
    const fsv::Box3 x = b.valid() ? b : fsv::Box3{fsv::Vec3(0, 0, 0), fsv::Vec3(0, 0, 0)};
    v.insert(v.end(), {x.min.x, x.min.y, x.min.z, x.max.x, x.max.y, x.max.z});
}

}  // namespace

// Hands the other version to the engine (the model handle is consumed; 0 forgets it).
FSV_COMPARE_JNI(void, nativeSetOther)(JNIEnv*, jclass, jlong h, jlong m) {
    std::shared_ptr<const fsv::Model> sp;
    if (m) {
        sp.reset(M(m)->model.release());
        delete M(m);
    }
    if (!h) return;
    auto slot = slotOf(E(h));
    std::lock_guard<std::mutex> lk(slot->mu);
    forget(*slot);
    slot->other = std::move(sp);
}

// Forgets the other version and the result (the engine's overlay and per-vertex values are
// the caller's to clear).
FSV_COMPARE_JNI(void, nativeClear)(JNIEnv*, jclass, jlong h) {
    if (!h) return;
    auto slot = slotOf(E(h));
    std::lock_guard<std::mutex> lk(slot->mu);
    forget(*slot);
    slot->other.reset();
}

FSV_COMPARE_JNI(jboolean, nativeHasOther)(JNIEnv*, jclass, jlong h) {
    if (!h) return JNI_FALSE;
    auto slot = slotOf(E(h));
    std::lock_guard<std::mutex> lk(slot->mu);
    return slot->other ? JNI_TRUE : JNI_FALSE;
}

// Compares the shown model with the other version. mode: 0 line up automatically, 1 keep the
// file positions; tol in mm; scaleB scales the other model first; placement (12 floats,
// row-major 3x4, or null for identity) is where the other model's file coordinates put it in
// the shown model's frame (the print transform). Progress: 0-0.2 preparing, 0.2-0.56 lining
// up, 0.56-1 measuring. Returns null without a model or other version, or when the other
// version changed meanwhile. Layout (CompareNative.kt mirrors it):
//   [0] file positions used  [1] mirrored  [2] units hint (0 none)  [3] alignment RMS
//   [4] fraction of B within tol at alignment  [5] max added  [6] max missing  [7] mean |d|
//   [8] RMS  [9] p95  [10] p99  [11] Hausdorff  [12] fraction within tol
//   [13-18] A bounds (min xyz, max xyz)  [19-24] B bounds lined up  [25] volume A  [26] volume B
//   [27] area A  [28] area B  [29] triangles A  [30] triangles B  [31] shells A  [32] shells B
//   [33] A closed  [34] B closed  [35-46] affine B -> A (row-major 3x4)  [47] scale B
//   [48] number of change regions (before the cap)  [49] ms comparing  [50] ms in total
FSV_COMPARE_JNI(jdoubleArray, nativeRun)(JNIEnv* env, jclass, jlong h, jint mode, jfloat tol, jfloat scaleB, jfloatArray placement,
                                         jobject progress) {
    return guarded(env, [&]() -> jdoubleArray {
        if (!h) return nullptr;
        const auto start = std::chrono::steady_clock::now();
        EngineHandle* eh = E(h);
        auto slot = slotOf(eh);
        auto a = eh->engine.model();
        auto bvh = eh->engine.bvh();
        if (eh->engine.model() != a) bvh.reset();  // replaced in between: build our own
        std::shared_ptr<const fsv::Model> b;
        std::shared_ptr<const fsv::CompareMesh> ma, mb;
        {
            std::lock_guard<std::mutex> lk(slot->mu);
            b = slot->other;
            mb = slot->otherMesh;
            if (a && slot->thisMeshFor.lock() == a) ma = slot->thisMesh;
            else slot->thisMesh.reset();  // for a model no longer shown
        }
        if (!a || !b) return nullptr;
        fsv::CompareOptions o;
        o.mode = mode == 1 ? fsv::AlignMode::KeepPositions : fsv::AlignMode::Auto;
        o.tolerance = tol > 0 ? tol : 0.1f;
        o.scaleB = scaleB > 0 ? scaleB : 1.f;
        if (placement && env->GetArrayLength(placement) >= 12) env->GetFloatArrayRegion(placement, 0, 12, o.placement);
        fsv::Progress p(makeProgress(env, progress));
        // A is prepared once while it stays on screen (a new alignment or scale reuses it).
        if (!ma) {
            std::shared_ptr<const fsv::CompareMesh> built = fsv::prepareCompareMesh(*a, bvh, p.sub(0.f, mb ? 0.2f : 0.1f));
            ma = built;
            std::lock_guard<std::mutex> lk(slot->mu);
            if (slot->other == b) {
                slot->thisMesh = built;
                slot->thisMeshFor = a;
            }
        }
        if (!mb) {
            std::shared_ptr<const fsv::CompareMesh> built = fsv::prepareCompareMesh(*b, nullptr, p.sub(0.1f, 0.2f));
            mb = built;
            std::lock_guard<std::mutex> lk(slot->mu);
            if (slot->other == b) slot->otherMesh = built;
        }
        auto r = std::make_shared<fsv::CompareResult>(fsv::compareModels(*a, *ma, *b, *mb, o, p.sub(0.2f, 1.f)));
        auto devA = std::make_shared<const std::vector<float>>(std::move(r->deviationA));
        auto devB = std::make_shared<const std::vector<float>>(std::move(r->deviationB));
        {
            std::lock_guard<std::mutex> lk(slot->mu);
            if (slot->other != b) return nullptr;  // another version arrived meanwhile
            slot->result = r;
            slot->deviationA = devA;
            slot->deviationB = devB;
            slot->resultFor = a;
            slot->resultOther = b;
        }
        std::vector<double> v = {r->filePositions ? 1.0 : 0.0, r->mirrored ? 1.0 : 0.0, r->unitHint, r->alignRms, r->alignWithin, r->maxAdded,
                                 r->maxMissing, r->meanAbs, r->rms, r->p95, r->p99, r->hausdorff, r->within};
        putBox(v, r->boundsA);
        putBox(v, r->boundsB);
        v.insert(v.end(), {r->volumeA, r->volumeB, r->areaA, r->areaB, (double)r->trianglesA, (double)r->trianglesB, (double)r->shellsA,
                           (double)r->shellsB, r->closedA ? 1.0 : 0.0, r->closedB ? 1.0 : 0.0});
        for (float x : r->affine) v.push_back(x);
        v.push_back(r->scaleB);
        v.push_back(r->regionCount);
        v.push_back(r->msTotal);
        v.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        jdoubleArray out = env->NewDoubleArray((jsize)v.size());
        if (out) env->SetDoubleArrayRegion(out, 0, (jsize)v.size(), v.data());
        return out;
    }, (jdoubleArray) nullptr);
}

// Change regions for tolerance `tol`, regrouped from the last result (no new measuring):
// [total before the cap, count, then per region 17 floats: sign (+1 added here, -1 missing
// here), on the other version (1/0), max |d|, area, volume, centroid xyz, normal xyz, bounds
// min xyz, bounds max xyz]. Null when there is no current result.
FSV_COMPARE_JNI(jfloatArray, nativeRegions)(JNIEnv* env, jclass, jlong h, jfloat tol) {
    return guarded(env, [&]() -> jfloatArray {
        if (!h) return nullptr;
        Current c;
        if (!current(E(h), c)) return nullptr;
        uint32_t total = 0;
        std::vector<fsv::CompareRegion> regions = fsv::compareRegions(*c.result, *c.a, *c.b, tol > 0 ? tol : 0.1f, &total);
        std::vector<float> v = {(float)total, (float)regions.size()};
        for (const fsv::CompareRegion& g : regions) {
            const fsv::Box3 bx = g.bounds.valid() ? g.bounds : fsv::Box3{g.centroid, g.centroid};
            v.insert(v.end(), {(float)g.sign, g.onOther ? 1.f : 0.f, g.maxAbs, (float)g.area, (float)g.volume, g.centroid.x, g.centroid.y,
                               g.centroid.z, g.normal.x, g.normal.y, g.normal.z, bx.min.x, bx.min.y, bx.min.z, bx.max.x, bx.max.y,
                               bx.max.z});
        }
        return floats(env, v);
    }, (jfloatArray) nullptr);
}

// Holes of both versions and how they pair up: [holes here, holes in the other, pairs, then
// per hole (here first, then the other's, in this model's frame) 10 floats: part, centre xyz,
// axis xyz, radius, depth, through (1 through, 0 blind, -1 unknown), then per pair 6 floats:
// kind (0 same, 1 changed, 2 new here, 3 removed here), hole here (-1 none), hole in the other
// (-1 none), diameter here - other, sideways move, depth here - other].
FSV_COMPARE_JNI(jfloatArray, nativeHoles)(JNIEnv* env, jclass, jlong h) {
    return guarded(env, [&]() -> jfloatArray {
        if (!h) return nullptr;
        Current c;
        if (!current(E(h), c)) return nullptr;
        const fsv::CompareResult& r = *c.result;
        std::vector<float> v = {(float)r.holesA.size(), (float)r.holesB.size(), (float)r.holeMatches.size()};
        for (const auto* list : {&r.holesA, &r.holesB})
            for (const fsv::HoleFeature& x : *list)
                v.insert(v.end(), {(float)x.part, x.center.x, x.center.y, x.center.z, x.axis.x, x.axis.y, x.axis.z, x.radius, x.depth,
                                   (float)x.through});
        for (const fsv::HoleMatch& m : r.holeMatches)
            v.insert(v.end(), {(float)m.kind, (float)m.a, (float)m.b, m.dDiameter, m.moved, m.dDepth});
        return floats(env, v);
    }, (jfloatArray) nullptr);
}

// Area fractions of |difference| over both surfaces: [lo, hi, fraction below lo, then
// log-spaced bins from lo to hi]. Lets the tolerance change without measuring again.
FSV_COMPARE_JNI(jfloatArray, nativeHistogram)(JNIEnv* env, jclass, jlong h) {
    return guarded(env, [&]() -> jfloatArray {
        if (!h) return nullptr;
        Current c;
        if (!current(E(h), c)) return nullptr;
        const fsv::CompareResult& r = *c.result;
        std::vector<float> v = {r.histLo, r.histHi, (float)r.histUnder};
        for (double x : r.histogram) v.push_back((float)x);
        return floats(env, v);
    }, (jfloatArray) nullptr);
}

// Gives the engine this model's signed differences as per-vertex values (for the Deviation
// shading). False when there is no current result. Cheap (the values are shared, not copied).
FSV_COMPARE_JNI(jboolean, nativeShowScalars)(JNIEnv*, jclass, jlong h) {
    if (!h) return JNI_FALSE;
    return quietly([&] {
        Current c;
        if (!current(E(h), c) || !c.deviationA || c.deviationA->size() != c.a->vertexCount()) return false;
        return E(h)->engine.setScalars(c.deviationA, c.a.get());
    });
}

// Draws the other version lined up with this one: style 0 see-through, 1 solid; argb its
// colour; withScalars colours it by its differences instead (with the Deviation shading; signed
// from this model's side, like the heat map). False when there is no current result. Cheap.
FSV_COMPARE_JNI(jboolean, nativeShowOverlay)(JNIEnv*, jclass, jlong h, jint style, jint argb, jboolean withScalars) {
    if (!h) return JNI_FALSE;
    return quietly([&] {
        Current c;
        if (!current(E(h), c)) return false;
        std::shared_ptr<const std::vector<float>> scalars;
        if (withScalars == JNI_TRUE && c.deviationB && c.deviationB->size() == c.b->vertexCount()) scalars = c.deviationB;
        E(h)->engine.setOverlay(c.b, c.result->affine, fsv::argbToRgba((uint32_t)argb),
                                style == 1 ? fsv::Engine::kOverlaySolid : fsv::Engine::kOverlayGhost, scalars);
        return true;
    });
}

// Tints the triangles of change region `index` (as listed by nativeRegions for `tol`): on this
// model, or on the other version when the region was found there (that needs the other version
// shown with nativeShowOverlay). False when there is nothing to tint. Linear in the triangles;
// call it off the UI thread for big models.
FSV_COMPARE_JNI(jboolean, nativeHighlightRegion)(JNIEnv* env, jclass, jlong h, jfloat tol, jint index, jint argb) {
    return guarded(env, [&]() -> jboolean {
        if (!h || index < 0) return JNI_FALSE;
        Current c;
        if (!current(E(h), c)) return JNI_FALSE;
        bool onOther = false;
        auto tris = std::make_shared<const std::vector<uint32_t>>(
            fsv::compareRegionTriangles(*c.result, *c.a, *c.b, tol > 0 ? tol : 0.1f, (size_t)index, &onOther));
        if (tris->empty()) return JNI_FALSE;
        const fsv::Model* owner = onOther ? c.b.get() : c.a.get();
        return E(h)->engine.setHighlight(tris, fsv::argbToRgba((uint32_t)argb), owner) ? JNI_TRUE : JNI_FALSE;
    }, (jboolean)JNI_FALSE);
}

// What the engine shows besides the model, for tests: [overlay shown, shown model hidden,
// highlight shown]. Null with a released engine.
FSV_COMPARE_JNI(jbooleanArray, nativeViewState)(JNIEnv* env, jclass, jlong h) {
    if (!h) return nullptr;
    const fsv::Engine& e = E(h)->engine;
    const jboolean v[3] = {(jboolean)e.hasOverlay(), (jboolean)e.hideMain(), (jboolean)e.hasHighlight()};
    jbooleanArray out = env->NewBooleanArray(3);
    if (out) env->SetBooleanArrayRegion(out, 0, 3, v);
    return out;
}
