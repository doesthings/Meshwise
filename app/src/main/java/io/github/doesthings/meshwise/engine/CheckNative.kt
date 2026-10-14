package io.github.doesthings.meshwise.engine

/** JNI surface for printability report (native/jni/jni_check.cpp). */
object CheckNative {
    init {
        NativeLib.ensureLoaded()
    }
}
