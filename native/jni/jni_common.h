// Shared by the JNI translation units of libmeshwise.so: the engine and model handles that
// Kotlin holds as jlong, plus helpers for strings, progress callbacks and exceptions.
#pragma once

#include <jni.h>

#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

#include "analysis.h"
#include "engine.h"
#include "jni_strings.h"

namespace fsvjni {

// Per-feature state kept with the engine (defined by jni_repair.cpp, jni_compare.cpp and
// jni_check.cpp). Each is created on first use and lives until the engine is destroyed.
struct RepairSlot;
struct CompareSlot;
struct CheckSlot;

struct EngineHandle {
    fsv::Engine engine;

    // Written by analysis on a background thread, reset from the main thread.
    std::shared_ptr<const fsv::Topology> topology() const {
        std::lock_guard<std::mutex> lk(mu);
        return topo;
    }
    void setTopology(std::shared_ptr<const fsv::Topology> t) {
        std::lock_guard<std::mutex> lk(mu);
        topo = std::move(t);
    }
    void setThickness(std::shared_ptr<const fsv::ThicknessResult> t) {
        std::lock_guard<std::mutex> lk(mu);
        thickness = std::move(t);
    }
    std::shared_ptr<const fsv::ThicknessResult> thicknessResult() const {
        std::lock_guard<std::mutex> lk(mu);
        return thickness;
    }
    // The base model: as loaded, or as repaired. Re-orienting and scaling always start from it.
    std::shared_ptr<const fsv::Model> original() const {
        std::lock_guard<std::mutex> lk(mu);
        return orig;
    }
    void setOriginal(std::shared_ptr<const fsv::Model> m) {
        std::lock_guard<std::mutex> lk(mu);
        orig = std::move(m);
    }
    // The model exactly as loaded from the file, before any repair (repairs always start from it).
    std::shared_ptr<const fsv::Model> pristine() const {
        std::lock_guard<std::mutex> lk(mu);
        return pristineModel;
    }
    void setPristine(std::shared_ptr<const fsv::Model> m) {
        std::lock_guard<std::mutex> lk(mu);
        pristineModel = std::move(m);
    }

    // Feature slots; `make` builds the slot on first use.
    template <typename Slot, typename Make>
    std::shared_ptr<Slot> slot(std::shared_ptr<Slot> EngineHandle::*member, Make make) {
        std::lock_guard<std::mutex> lk(mu);
        auto& s = this->*member;
        if (!s) s = make();
        return s;
    }
    std::shared_ptr<RepairSlot> repair;
    std::shared_ptr<CompareSlot> compare;
    std::shared_ptr<CheckSlot> check;

private:
    mutable std::mutex mu;
    std::shared_ptr<const fsv::Topology> topo;
    std::shared_ptr<const fsv::ThicknessResult> thickness;
    std::shared_ptr<const fsv::Model> orig;
    std::shared_ptr<const fsv::Model> pristineModel;
};

struct ModelHandle {
    std::unique_ptr<fsv::Model> model;
};

inline EngineHandle* E(jlong h) { return reinterpret_cast<EngineHandle*>(h); }
inline ModelHandle* M(jlong h) { return reinterpret_cast<ModelHandle*>(h); }

inline std::string str(JNIEnv* env, jstring s) { return toUtf8(env, s); }

// Wraps a Kotlin NativeProgress (fun onProgress(Float): Boolean). Only call it from the thread
// that made the JNI call.
inline fsv::ProgressFn makeProgress(JNIEnv* env, jobject listener) {
    if (!listener) return nullptr;
    jclass cls = env->GetObjectClass(listener);
    jmethodID mid = env->GetMethodID(cls, "onProgress", "(F)Z");
    if (!mid) {
        env->ExceptionClear();
        return nullptr;
    }
    return [env, listener, mid](float f) -> bool {
        jboolean keep = env->CallBooleanMethod(listener, mid, (jfloat)f);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            return false;
        }
        return keep == JNI_TRUE;
    };
}

// Runs fn and turns C++ exceptions into Java ones: a cancel becomes CancellationException,
// anything else IOException (so Kotlin can show the message).
template <typename F>
auto guarded(JNIEnv* env, F&& fn, decltype(fn()) fallback) -> decltype(fn()) {
    try {
        return fn();
    } catch (const fsv::CancelledError&) {
        throwJava(env, "java/util/concurrent/CancellationException", "Cancelled");
    } catch (const std::bad_alloc&) {
        throwJava(env, "java/io/IOException", "Not enough memory for this model");
    } catch (const std::exception& e) {
        throwJava(env, "java/io/IOException", e.what());
    } catch (...) {
        throwJava(env, "java/io/IOException", "Unexpected error");
    }
    return fallback;
}

}  // namespace fsvjni
