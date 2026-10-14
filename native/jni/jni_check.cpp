// JNI entry points for io.github.doesthings.meshwise.engine.CheckNative.
#include <jni.h>

#include "jni_common.h"

using namespace fsvjni;

#define FSV_CHECK_JNI(ret, name) extern "C" JNIEXPORT ret JNICALL Java_io_github_doesthings_meshwise_engine_CheckNative_##name

namespace fsvjni {
struct CheckSlot {};
}  // namespace fsvjni
