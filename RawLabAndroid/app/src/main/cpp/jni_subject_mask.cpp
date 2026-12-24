#include "jni_internal.h"
#include "jni_utf8_helper.h"
#include "sony2fuji/ffi/sony2fuji_subject_mask.h"

#include <array>
#include <cstring>
#include <stdexcept>
#include <string>

using namespace rawlab::jni;

namespace {

// Kotlin 往这个直接缓冲区写 1 表示取消。缓冲区由本次调用的参数引用着，不需要另外管理生命周期。
int32_t isCancelled(void* context) {
    return __atomic_load_n(static_cast<const uint8_t*>(context), __ATOMIC_ACQUIRE);
}

struct ResultGuard {
    sony2fuji_subject_mask_result_v1 value{};
    ~ResultGuard() { sony2fuji_subject_mask_release(&value); }
};

}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_engine_SubjectMaskNative_nativeAvailable(JNIEnv*, jclass) {
    return sony2fuji_subject_mask_available() != 0;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_SubjectMaskNative_nativeCatalogKey(JNIEnv* env, jclass, jint level) {
    const char* key = sony2fuji_subject_mask_catalog_key(static_cast<sony2fuji_subject_level>(level));
    return key ? env->NewStringUTF(key) : nullptr;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_SubjectMaskNative_nativeDetect(
    JNIEnv* env, jclass, jobject bitmap, jint width, jint height, jint level, jfloatArray box,
    jobjectArray modelDirectories, jobject cancelFlag) {
    try {
        sony2fuji_subject_mask_request_v1 request{};
        request.version = SONY2FUJI_SUBJECT_MASK_REQUEST_VERSION;
        request.struct_size = sizeof(request);
        request.level = static_cast<sony2fuji_subject_level>(level);
        if (box) {
            if (env->GetArrayLength(box) != 4) throw std::invalid_argument("The box needs four values");
            request.has_box = 1;
            env->GetFloatArrayRegion(box, 0, 4, request.box);
        }
        std::array<std::string, SONY2FUJI_SUBJECT_LEVEL_COUNT> directories;
        if (env->GetArrayLength(modelDirectories) != SONY2FUJI_SUBJECT_LEVEL_COUNT)
            throw std::invalid_argument("One model directory per level is required");
        for (int i = 0; i < SONY2FUJI_SUBJECT_LEVEL_COUNT; ++i) {
            const LocalRef directory(env, env->GetObjectArrayElement(modelDirectories, i));
            directories[i] = rawlab::jni_domain::fromJString(env, static_cast<jstring>(directory.ref));
            request.model_directories[i] = directories[i].empty() ? nullptr : directories[i].c_str();
        }
        request.cancel_context = env->GetDirectBufferAddress(cancelFlag);
        if (!request.cancel_context || env->GetDirectBufferCapacity(cancelFlag) < 1)
            throw std::invalid_argument("A direct cancel flag is required");
        request.is_cancelled = isCancelled;

        ResultGuard result;
        {
            const BitmapPixels pixels(env, bitmap, width, height, SONY2FUJI_PIXEL_RGBA8, false);
            request.pixels = static_cast<const uint8_t*>(pixels.bytes);
            request.width = static_cast<uint32_t>(width);
            request.height = static_cast<uint32_t>(height);
            request.row_bytes = pixels.stride;
            request.pixel_format = SONY2FUJI_PIXEL_RGBA8;
            check(sony2fuji_subject_mask_detect(&request, &result.value));
        }
        const auto& value = result.value;
        const LocalRef data(env, value.data ? env->NewStringUTF(value.data) : nullptr);
        const LocalRef source(env, value.source ? env->NewStringUTF(value.source) : nullptr);
        const LocalRef message(env, value.message ? rawlab::jni_domain::toJString(env, value.message, std::strlen(value.message)) : nullptr);
        if (env->ExceptionCheck()) return nullptr;
        const LocalRef type(env, env->FindClass("com/rawlab/android/engine/SubjectMaskNativeResult"));
        if (!type.ref) return nullptr;
        const jmethodID create = env->GetMethodID(static_cast<jclass>(type.ref), "<init>",
            "(IIIILjava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
        if (!create) return nullptr;
        return env->NewObject(static_cast<jclass>(type.ref), create, static_cast<jint>(value.outcome), static_cast<jint>(value.level),
            static_cast<jint>(value.width), static_cast<jint>(value.height), data.ref, source.ref, message.ref);
    } catch (...) {
        handleSdrException(env, "Not enough memory to select the subject");
        return nullptr;
    }
}
