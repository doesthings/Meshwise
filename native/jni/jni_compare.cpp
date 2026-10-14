// JNI entry points for io.github.doesthings.meshwise.engine.CompareNative.
#include <jni.h>

#include "jni_common.h"

using namespace fsvjni;

#define FSV_COMPARE_JNI(ret, name) extern "C" JNIEXPORT ret JNICALL Java_io_github_doesthings_meshwise_engine_CompareNative_##name

namespace fsvjni {
struct CompareSlot {};
}  // namespace fsvjni
