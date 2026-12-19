#include <jni.h>
#include "base/gpu_memory_budget.h"

#include <cstdint>

extern "C" {

JNIEXPORT void JNICALL Java_com_rawlab_android_engine_NativeMemoryHintBridge_nativeSetMemoryHint(
    JNIEnv*, jclass, jlong availMemBytes, jlong thresholdBytes, jlong totalMemBytes,
    jboolean lowMemory, jint trimLevel) {
    sony2fuji::AndroidMemoryHint hint;
    hint.valid = true;
    hint.availMemBytes = availMemBytes > 0 ? static_cast<uint64_t>(availMemBytes) : 0u;
    hint.thresholdBytes = thresholdBytes > 0 ? static_cast<uint64_t>(thresholdBytes) : 0u;
    hint.totalMemBytes = totalMemBytes > 0 ? static_cast<uint64_t>(totalMemBytes) : 0u;
    hint.lowMemory = (lowMemory == JNI_TRUE);
    hint.trimLevel = trimLevel > 0 ? static_cast<int32_t>(trimLevel) : 0;
    sony2fuji::setAndroidMemoryHint(hint);
}

JNIEXPORT void JNICALL Java_com_rawlab_android_engine_NativeMemoryHintBridge_nativeSetTrimLevel(
    JNIEnv*, jclass, jint trimLevel) {
    sony2fuji::setAndroidMemoryTrimLevel(trimLevel > 0 ? static_cast<int32_t>(trimLevel) : 0);
}

JNIEXPORT void JNICALL Java_com_rawlab_android_engine_NativeMemoryHintBridge_nativeClearMemoryHint(
    JNIEnv*, jclass) {
    sony2fuji::clearAndroidMemoryHint();
}

} // extern "C"
