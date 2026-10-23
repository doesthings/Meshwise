// JNI entry points for io.github.doesthings.meshwise.engine.RepairNative.
//
// Repairs always start from the model as loaded (EngineHandle::pristine) and replace the base
// model (EngineHandle::original) that print transforms are built from, so turning or scaling
// after a repair keeps it. A repair is worked out on a background thread (nativeRepair) and
// then put in place on the main thread (nativeApply), the thread that also installs new files:
// a result for a file that is no longer open can never replace the new file's base model.
#include <jni.h>

#include <memory>
#include <mutex>
#include <vector>

#include "jni_common.h"
#include "mesh_repair.h"

using namespace fsv;
using namespace fsvjni;

#define FSV_REPAIR_JNI(ret, name) extern "C" JNIEXPORT ret JNICALL Java_io_github_doesthings_meshwise_engine_RepairNative_##name

namespace fsvjni {

struct RepairSlot {
    std::mutex mu;
    // A repair worked out for `source` (a pristine model): the repaired model (null when
    // nothing had to change) and the triangles of it that the repair added, turned or reshaped.
    struct Outcome {
        std::weak_ptr<const Model> source;
        std::shared_ptr<const Model> model;
        std::shared_ptr<const std::vector<uint32_t>> changed;
        uint64_t ticket = 0;  // which nativeRepair call made it (0: none)
    };
    // Triangles of the pristine model `problemsOf` with a problem (from the scan or a repair).
    std::weak_ptr<const Model> problemsOf;
    std::shared_ptr<const std::vector<uint32_t>> problems;
    Outcome pending;  // finished, not in place yet
    Outcome applied;  // what the base model is now (no ticket: the model as loaded)
    uint64_t tickets = 0;
};

}  // namespace fsvjni

namespace {

std::shared_ptr<RepairSlot> slotOf(jlong h) {
    return E(h)->slot(&EngineHandle::repair, [] { return std::make_shared<RepairSlot>(); });
}

bool sameModel(const std::weak_ptr<const Model>& w, const std::shared_ptr<const Model>& m) {
    auto s = w.lock();
    return s && s == m;
}

// Spots: 8 values each.
void putSpots(std::vector<double>& out, const std::vector<RepairSpot>& spots) {
    out.push_back((double)spots.size());
    for (const RepairSpot& s : spots)
        out.insert(out.end(), {(double)(int)s.kind, s.center.x, s.center.y, s.center.z, s.radius, (double)s.count, (double)s.part,
                               s.fixed ? 1.0 : 0.0});
}

jdoubleArray toJava(JNIEnv* env, const std::vector<double>& v) {
    jdoubleArray arr = env->NewDoubleArray((jsize)v.size());
    if (arr) env->SetDoubleArrayRegion(arr, 0, (jsize)v.size(), v.data());
    return arr;
}

}  // namespace

// What a repair would find in the model as loaded. Layout:
// [0..6] problems found per RepairKind, [7] triangles, [8] open edges, [9] non-manifold edges,
// [10] inconsistent edges, [11] pieces, [12] watertight (1/0), [13] problem triangles,
// [14] spot count n, then n spots of 8: kind, x, y, z, radius, count, part, fixed (model coordinates
// as loaded). Null without a model.
FSV_REPAIR_JNI(jdoubleArray, nativeScan)(JNIEnv* env, jclass, jlong h, jobject progress) {
    if (!h) return nullptr;
    return guarded(env, [&]() -> jdoubleArray {
        auto pristine = E(h)->pristine();
        if (!pristine) return nullptr;
        RepairScan s = scanRepairs(*pristine, Progress(makeProgress(env, progress)));
        auto problems = std::make_shared<const std::vector<uint32_t>>(std::move(s.problemTriangles));
        {
            auto slot = slotOf(h);
            std::lock_guard<std::mutex> lk(slot->mu);
            slot->problemsOf = pristine;
            slot->problems = problems;
        }
        std::vector<double> v;
        for (uint32_t f : s.found) v.push_back(f);
        v.insert(v.end(), {(double)s.triangles, (double)s.openEdges, (double)s.nonManifoldEdges, (double)s.flippedEdges,
                           (double)s.shells, s.watertight ? 1.0 : 0.0, (double)problems->size()});
        putSpots(v, s.spots);
        return toJava(env, v);
    }, (jdoubleArray) nullptr);
}

// Repairs the model as loaded with the repairs in `mask` (bit 1 << RepairKind); `crease` and
// `smooth` shade rebuilt parts as when loading. The result waits for nativeApply. Layout:
// [0] mask, [1..7] found per kind, [8..14] fixed per kind, [15] triangles before, [16] after,
// [17] volume before (mm³), [18] after, [19] watertight (1/0), [20] changed triangles,
// [21] problem triangles, [22] a new model was built (1/0), [23] ticket for nativeApply and
// nativeDiscard, [24] spot count n, then n spots as in nativeScan. Null without a model; throws
// CancellationException when cancelled.
FSV_REPAIR_JNI(jdoubleArray, nativeRepair)(JNIEnv* env, jclass, jlong h, jint mask, jfloat crease, jboolean smooth,
                                           jobject progress) {
    if (!h) return nullptr;
    return guarded(env, [&]() -> jdoubleArray {
        auto pristine = E(h)->pristine();
        if (!pristine) return nullptr;
        RepairOptions opt;
        opt.process.creaseAngleDeg = crease;
        opt.process.smooth = smooth == JNI_TRUE;
        RepairResult r = repairModel(*pristine, (uint32_t)mask, opt, Progress(makeProgress(env, progress)));
        const size_t changed = r.changedTriangles.size(), problems = r.problemTriangles.size();
        const bool built = r.model != nullptr;
        uint64_t ticket = 0;
        {
            auto slot = slotOf(h);
            std::lock_guard<std::mutex> lk(slot->mu);
            slot->problemsOf = pristine;
            slot->problems = std::make_shared<const std::vector<uint32_t>>(std::move(r.problemTriangles));
            slot->pending.source = pristine;
            slot->pending.model = std::shared_ptr<const Model>(std::move(r.model));
            slot->pending.changed = std::make_shared<const std::vector<uint32_t>>(std::move(r.changedTriangles));
            slot->pending.ticket = ticket = ++slot->tickets;
        }
        std::vector<double> v;
        v.push_back((double)r.mask);
        for (const RepairStep& s : r.steps) v.push_back(s.found);
        for (const RepairStep& s : r.steps) v.push_back(s.fixed);
        v.insert(v.end(), {(double)r.trianglesBefore, (double)r.trianglesAfter, r.volumeBefore, r.volumeAfter,
                           r.watertight ? 1.0 : 0.0, (double)changed, (double)problems, built ? 1.0 : 0.0, (double)ticket});
        putSpots(v, r.spots);
        return toJava(env, v);
    }, (jdoubleArray) nullptr);
}

// Main thread: makes the nativeRepair result with this ticket the base model. Returns 0 when
// there is nothing to put in place (a newer repair replaced it, or it was for another file), 1
// when it is in place and the base model stayed the same, 2 when the base model changed
// (rebuild the shown model).
FSV_REPAIR_JNI(jint, nativeApply)(JNIEnv*, jclass, jlong h, jlong ticket) {
    if (!h) return 0;
    EngineHandle* eh = E(h);
    auto pristine = eh->pristine();
    auto slot = slotOf(h);
    std::lock_guard<std::mutex> lk(slot->mu);
    if (!slot->pending.ticket || slot->pending.ticket != (uint64_t)ticket) return 0;
    RepairSlot::Outcome next = std::move(slot->pending);
    slot->pending = RepairSlot::Outcome();
    if (!pristine || !sameModel(next.source, pristine)) return 0;
    auto base = next.model ? next.model : pristine;
    const bool changed = eh->original() != base;
    eh->setOriginal(base);
    slot->applied = std::move(next);
    return changed ? 2 : 1;
}

// Drops the finished repair with this ticket if it is still waiting (it was cancelled late).
FSV_REPAIR_JNI(void, nativeDiscard)(JNIEnv*, jclass, jlong h, jlong ticket) {
    if (!h) return;
    auto slot = slotOf(h);
    std::lock_guard<std::mutex> lk(slot->mu);
    if (slot->pending.ticket == (uint64_t)ticket) slot->pending = RepairSlot::Outcome();
}

// Main thread: the model as loaded becomes the base model again (undo every repair). Returns
// true when the base model changed (rebuild the shown model).
FSV_REPAIR_JNI(jboolean, nativeRestore)(JNIEnv*, jclass, jlong h) {
    if (!h) return JNI_FALSE;
    EngineHandle* eh = E(h);
    auto pristine = eh->pristine();
    auto slot = slotOf(h);
    std::lock_guard<std::mutex> lk(slot->mu);
    slot->pending = RepairSlot::Outcome();
    slot->applied = RepairSlot::Outcome();
    if (!pristine || eh->original() == pristine) return JNI_FALSE;
    eh->setOriginal(pristine);
    return JNI_TRUE;
}

// Forgets results and problem triangles (a new file, or the file was closed).
FSV_REPAIR_JNI(void, nativeReset)(JNIEnv*, jclass, jlong h) {
    if (!h) return;
    auto slot = slotOf(h);
    std::lock_guard<std::mutex> lk(slot->mu);
    slot->problemsOf.reset();
    slot->problems.reset();
    slot->pending = RepairSlot::Outcome();
    slot->applied = RepairSlot::Outcome();
}

// "Before": hides the shown model and draws the model as loaded in its place (solid,
// `modelArgb`), placed with `affine` (row-major 3x4, the print transform; null = identity),
// with its problem triangles tinted `problemArgb` (alpha 0: none). False without a model.
FSV_REPAIR_JNI(jboolean, nativeShowBefore)(JNIEnv* env, jclass, jlong h, jfloatArray affine, jint modelArgb, jint problemArgb) {
    if (!h) return JNI_FALSE;
    EngineHandle* eh = E(h);
    auto pristine = eh->pristine();
    if (!pristine) return JNI_FALSE;
    float A[12];
    const bool hasAffine = affine && env->GetArrayLength(affine) == 12;
    if (hasAffine) env->GetFloatArrayRegion(affine, 0, 12, A);
    std::shared_ptr<const std::vector<uint32_t>> problems;
    {
        auto slot = slotOf(h);
        std::lock_guard<std::mutex> lk(slot->mu);
        if (sameModel(slot->problemsOf, pristine)) problems = slot->problems;
    }
    eh->engine.setOverlay(pristine, hasAffine ? A : nullptr, argbToRgba((uint32_t)modelArgb), Engine::kOverlaySolid);
    eh->engine.setHideMain(true);
    if (problems && !problems->empty() && ((uint32_t)problemArgb >> 24) != 0)
        eh->engine.setHighlight(problems, argbToRgba((uint32_t)problemArgb), pristine.get());
    else eh->engine.clearHighlight();
    return JNI_TRUE;
}

// "After": shows the repaired model with the triangles the repair added, turned or reshaped
// tinted `argb`. The shown model must be built from the repaired base (print transforms keep
// the triangle order); otherwise nothing is tinted and false is returned.
FSV_REPAIR_JNI(jboolean, nativeShowAfter)(JNIEnv*, jclass, jlong h, jint argb) {
    if (!h) return JNI_FALSE;
    EngineHandle* eh = E(h);
    eh->engine.clearOverlay();
    eh->engine.setHideMain(false);
    auto pristine = eh->pristine();
    auto base = eh->original();
    auto shown = eh->engine.model();
    std::shared_ptr<const std::vector<uint32_t>> changed;
    {
        auto slot = slotOf(h);
        std::lock_guard<std::mutex> lk(slot->mu);
        const RepairSlot::Outcome& a = slot->applied;
        if (a.ticket && a.model && a.model == base && pristine && sameModel(a.source, pristine)) changed = a.changed;
    }
    if (!changed || changed->empty() || !shown || shown->triangleCount() != base->triangleCount()) {
        eh->engine.clearHighlight();
        return JNI_FALSE;
    }
    return eh->engine.setHighlight(changed, argbToRgba((uint32_t)argb), shown.get()) ? JNI_TRUE : JNI_FALSE;
}

// Tints the problem triangles on the shown model while it is still the model as loaded (no
// repair in place; print transforms keep the triangle order). False when there is nothing to
// tint or a repair is in place.
FSV_REPAIR_JNI(jboolean, nativeShowProblems)(JNIEnv*, jclass, jlong h, jint argb) {
    if (!h) return JNI_FALSE;
    EngineHandle* eh = E(h);
    eh->engine.clearOverlay();
    eh->engine.setHideMain(false);
    auto pristine = eh->pristine();
    auto shown = eh->engine.model();
    std::shared_ptr<const std::vector<uint32_t>> problems;
    {
        auto slot = slotOf(h);
        std::lock_guard<std::mutex> lk(slot->mu);
        if (pristine && sameModel(slot->problemsOf, pristine)) problems = slot->problems;
    }
    if (!problems || problems->empty() || !shown || eh->original() != pristine || shown->triangleCount() != pristine->triangleCount()) {
        eh->engine.clearHighlight();
        return JNI_FALSE;
    }
    return eh->engine.setHighlight(problems, argbToRgba((uint32_t)argb), shown.get()) ? JNI_TRUE : JNI_FALSE;
}
