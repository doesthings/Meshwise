package io.github.doesthings.meshwise.engine

/** JNI surface for automatic mesh repair (native/jni/jni_repair.cpp). */
object RepairNative {
    init {
        NativeLib.ensureLoaded()
    }
}
