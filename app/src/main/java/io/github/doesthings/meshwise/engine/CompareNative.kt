package io.github.doesthings.meshwise.engine

/** JNI surface for model version comparison (native/jni/jni_compare.cpp). */
object CompareNative {
    init {
        NativeLib.ensureLoaded()
    }
}
