// JNI entry points for io.github.doesthings.meshwise.engine.RepairNative.
#include <jni.h>

#include "jni_common.h"

using namespace fsvjni;

#define FSV_REPAIR_JNI(ret, name) extern "C" JNIEXPORT ret JNICALL Java_io_github_doesthings_meshwise_engine_RepairNative_##name

namespace fsvjni {
struct RepairSlot {};
}  // namespace fsvjni
