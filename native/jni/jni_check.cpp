// JNI entry points for io.github.doesthings.meshwise.engine.CheckNative: the printability check
// (native/core/print_check.h) on the engine's shown model, and highlighting one issue on it.
#include <jni.h>

#include <algorithm>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <vector>

#include "jni_common.h"
#include "print_check.h"

using namespace fsv;
using namespace fsvjni;

#define FSV_CHECK_JNI(ret, name) extern "C" JNIEXPORT ret JNICALL Java_io_github_doesthings_meshwise_engine_CheckNative_##name

namespace fsvjni {
// Recent reports, each with the token Kotlin gave its run and the model it was worked out for.
// A run that was cancelled too late to stop still finishes and lands here; keying the reports by
// token keeps it from replacing the one the app shows. Kotlin names the report it shows with
// nativeKeep, which drops the others.
struct CheckSlot {
    struct Entry {
        jint token;
        std::shared_ptr<const Model> model;
        std::shared_ptr<const CheckReport> report;
    };
    std::mutex mu;
    std::vector<Entry> entries;  // oldest first
    jint kept = 0;               // 0: none
};
}  // namespace fsvjni

namespace {

constexpr size_t kMaxEntries = 4;  // the shown report plus a few that finished after a newer run started

std::shared_ptr<CheckSlot> slotOf(jlong h) {
    return E(h)->slot(&EngineHandle::check, [] { return std::make_shared<CheckSlot>(); });
}

// Packed report (CheckNative.kt reads the same layout):
//   header (kHeader floats): version, issue count, dropped, checked mask, layers, bed z, raster
//     cell, contact area, footprint size, footprint width, height, centre of mass x/y/z,
//     overhang area, surface area
//   then per issue (kStride floats): kind, severity, variant, value, limit, extra, count,
//     flags (1 located, 2 oriented), position x/y/z, normal x/y/z, part, box min x/y/z,
//     box max x/y/z, triangle count, size
constexpr int kVersion = 1, kHeader = 16, kStride = 23;

std::vector<float> pack(const CheckReport& r) {
    std::vector<float> out(kHeader + r.issues.size() * kStride, 0.f);
    const float head[kHeader] = {(float)kVersion, (float)r.issues.size(), (float)r.dropped, (float)r.checked, (float)r.layers,
                                 (float)r.bedZ, (float)r.cell, (float)r.contactArea, (float)r.footprintSize, (float)r.footprintWidth,
                                 (float)r.height, r.centerOfMass.x, r.centerOfMass.y, r.centerOfMass.z, (float)r.overhangArea,
                                 (float)r.surfaceArea};
    std::copy(head, head + kHeader, out.begin());
    for (size_t i = 0; i < r.issues.size(); ++i) {
        const CheckIssue& is = r.issues[i];
        const Box3 b = is.box.valid() ? is.box : Box3{is.position, is.position};
        const float v[kStride] = {(float)is.kind, (float)is.severity, (float)is.variant, is.value, is.limit, is.extra, (float)is.count,
                                  (float)((is.located ? 1 : 0) | (is.oriented ? 2 : 0)), is.position.x, is.position.y, is.position.z,
                                  is.normal.x, is.normal.y, is.normal.z, (float)is.part, b.min.x, b.min.y, b.min.z, b.max.x, b.max.y,
                                  b.max.z, (float)(is.triangles ? is.triangles->size() : 0), is.size};
        std::copy(v, v + kStride, out.begin() + kHeader + i * kStride);
    }
    return out;
}

}  // namespace

// f, n: the slicer settings (EstimateSettings.floats()/ints()); parts: which parts print (null:
// all); params: nozzle, bed x/y/z (0: no printer), overhang angle, bridge factor, warp length;
// options: supports (0/1), open edges, non-manifold edges (-1: not known), max issues, max
// triangles per issue; token: names this run for nativeShowIssue/nativeKeep (not 0). Returns the
// packed report, or null without a model.
FSV_CHECK_JNI(jfloatArray, nativeRunCheck)(JNIEnv* env, jclass, jlong h, jfloatArray f, jintArray n, jbooleanArray parts,
                                           jfloatArray params, jintArray options, jint token, jobject progress) {
    if (!h || !f || !n || !params || !options) return nullptr;
    return guarded(env, [&]() -> jfloatArray {
        auto model = E(h)->engine.model();
        if (!model) return nullptr;
        std::vector<float> fv(env->GetArrayLength(f)), pv(env->GetArrayLength(params));
        std::vector<jint> nv(env->GetArrayLength(n)), ov(env->GetArrayLength(options));
        env->GetFloatArrayRegion(f, 0, (jsize)fv.size(), fv.data());
        env->GetIntArrayRegion(n, 0, (jsize)nv.size(), nv.data());
        env->GetFloatArrayRegion(params, 0, (jsize)pv.size(), pv.data());
        env->GetIntArrayRegion(options, 0, (jsize)ov.size(), ov.data());
        CheckOptions o;
        if (!readPrintSettings(o.print, fv.data(), fv.size(), nv.data(), nv.size()) || pv.size() < 7 || ov.size() < 5)
            throw std::runtime_error("bad check settings");
        if (parts) {
            std::vector<jboolean> bv(env->GetArrayLength(parts));
            env->GetBooleanArrayRegion(parts, 0, (jsize)bv.size(), bv.data());
            o.print.parts.assign(bv.begin(), bv.end());
        }
        o.nozzle = pv[0];
        o.bedX = pv[1];
        o.bedY = pv[2];
        o.bedZ = pv[3];
        o.overhangAngle = pv[4];
        o.bridgeFactor = pv[5];
        o.thermalLength = pv[6];
        o.supports = ov[0] != 0;
        o.openEdges = ov[1];
        o.nonManifoldEdges = ov[2];
        o.maxIssues = std::max(1, (int)ov[3]);
        o.maxTriangles = std::max(1, (int)ov[4]);
        auto report = std::make_shared<const CheckReport>(checkPrintability(*model, o, Progress(makeProgress(env, progress))));
        const std::vector<float> out = pack(*report);
        {
            auto slot = slotOf(h);
            std::lock_guard<std::mutex> lk(slot->mu);
            auto& es = slot->entries;
            es.erase(std::remove_if(es.begin(), es.end(), [&](const CheckSlot::Entry& e) { return e.token == token; }), es.end());
            es.push_back({token, model, report});
            // Drop the oldest beyond the limit, never the one the app shows.
            for (size_t i = 0; es.size() > kMaxEntries && i < es.size();) {
                if (es[i].token != slot->kept) es.erase(es.begin() + (ptrdiff_t)i);
                else ++i;
            }
        }
        jfloatArray arr = env->NewFloatArray((jsize)out.size());
        if (arr) env->SetFloatArrayRegion(arr, 0, (jsize)out.size(), out.data());
        return arr;
    }, (jfloatArray) nullptr);
}

// The app shows the report of run `token`: the others are dropped.
FSV_CHECK_JNI(void, nativeKeep)(JNIEnv*, jclass, jlong h, jint token) {
    if (!h) return;
    auto slot = slotOf(h);
    std::lock_guard<std::mutex> lk(slot->mu);
    auto& es = slot->entries;
    es.erase(std::remove_if(es.begin(), es.end(), [&](const CheckSlot::Entry& e) { return e.token != token; }), es.end());
    slot->kept = token;
}

// Highlights issue `index` of run `token`'s report on the shown model in `argb` (alpha included).
// False (and nothing changes) when that report is gone or for another model, the index is out of
// range or the issue has no triangles.
FSV_CHECK_JNI(jboolean, nativeShowIssue)(JNIEnv*, jclass, jlong h, jint token, jint index, jint argb) {
    if (!h) return JNI_FALSE;
    auto shown = E(h)->engine.model();
    if (!shown) return JNI_FALSE;
    std::shared_ptr<const std::vector<uint32_t>> tris;
    {
        auto slot = slotOf(h);
        std::lock_guard<std::mutex> lk(slot->mu);
        for (const CheckSlot::Entry& e : slot->entries) {
            if (e.token != token) continue;
            if (e.model != shown || index < 0 || index >= (jint)e.report->issues.size()) return JNI_FALSE;
            tris = e.report->issues[(size_t)index].triangles;
        }
    }
    if (!tris || tris->empty()) return JNI_FALSE;
    return E(h)->engine.setHighlight(tris, argbToRgba((uint32_t)argb), shown.get()) ? JNI_TRUE : JNI_FALSE;
}

// Forgets every report (frees their triangle lists).
FSV_CHECK_JNI(void, nativeClear)(JNIEnv*, jclass, jlong h) {
    if (!h) return;
    auto slot = slotOf(h);
    std::lock_guard<std::mutex> lk(slot->mu);
    slot->entries.clear();
    slot->kept = 0;
}
