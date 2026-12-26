#include "jni_internal.h"
#include "jni_utf8_helper.h"
#include "sony2fuji/ffi/sony2fuji_object_mask.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

using namespace rawlab::jni;

namespace {

// Kotlin 往这个直接缓冲区写 1 表示取消。缓冲区由本次调用的参数引用着，不需要另外管理生命周期。
int32_t isCancelled(void* context) {
    return __atomic_load_n(static_cast<const uint8_t*>(context), __ATOMIC_ACQUIRE);
}

struct ResultGuard {
    sony2fuji_object_result_v1 value{};
    ~ResultGuard() { sony2fuji_object_result_release(&value); }
};

struct SessionOwner {
    sony2fuji_object_session* pointer = nullptr;
    ~SessionOwner() {
        if (pointer) sony2fuji_object_session_close(pointer);
    }
    jlong release() {
        auto* released = pointer;
        pointer = nullptr;
        return static_cast<jlong>(reinterpret_cast<intptr_t>(released));
    }
};

void* requireCancelFlag(JNIEnv* env, jobject cancelFlag) {
    void* address = cancelFlag ? env->GetDirectBufferAddress(cancelFlag) : nullptr;
    if (!address || env->GetDirectBufferCapacity(cancelFlag) < 1)
        throw std::invalid_argument("A direct cancel flag is required");
    return address;
}

void fillPrompt(JNIEnv* env, jfloatArray box, jfloatArray pointCoords, jintArray pointAdds, jobject cancelFlag,
                sony2fuji_object_prompt_v1& prompt, std::vector<sony2fuji_object_point>& points) {
    prompt = {};
    prompt.version = SONY2FUJI_OBJECT_MASK_VERSION;
    prompt.struct_size = sizeof(prompt);
    if (box) {
        if (env->GetArrayLength(box) != 4) throw std::invalid_argument("The box needs four values");
        prompt.has_box = 1;
        env->GetFloatArrayRegion(box, 0, 4, prompt.box);
    }
    const jsize count = pointAdds ? env->GetArrayLength(pointAdds) : 0;
    if (count > 0) {
        if (count > static_cast<jsize>(SONY2FUJI_OBJECT_MAX_POINTS))
            throw std::invalid_argument("Too many object prompt points");
        if (!pointCoords || env->GetArrayLength(pointCoords) != count * 2)
            throw std::invalid_argument("Point coordinates and flags must match");
        std::vector<jfloat> coords(static_cast<size_t>(count) * 2);
        std::vector<jint> adds(static_cast<size_t>(count));
        env->GetFloatArrayRegion(pointCoords, 0, count * 2, coords.data());
        env->GetIntArrayRegion(pointAdds, 0, count, adds.data());
        points.resize(static_cast<size_t>(count));
        for (jsize i = 0; i < count; ++i) {
            points[static_cast<size_t>(i)] = {coords[static_cast<size_t>(i) * 2],
                                              coords[static_cast<size_t>(i) * 2 + 1], adds[static_cast<size_t>(i)]};
        }
        prompt.points = points.data();
        prompt.point_count = static_cast<uint32_t>(count);
    }
    prompt.cancel_context = requireCancelFlag(env, cancelFlag);
    prompt.is_cancelled = isCancelled;
}

jobject toJavaResult(JNIEnv* env, jlong sessionHandle, const sony2fuji_object_result_v1& value) {
    LocalRef rect(env, nullptr);
    if (value.outcome == SONY2FUJI_SUBJECT_OK && value.width > 0 && value.height > 0) {
        jfloatArray array = env->NewFloatArray(4);
        if (!array) return nullptr;
        env->SetFloatArrayRegion(array, 0, 4, value.rect);
        rect.reset(array);
    }
    LocalRef pixels(env, nullptr);
    if (value.pixels && value.width > 0 && value.height > 0) {
        const jsize size = static_cast<jsize>(static_cast<uint64_t>(value.width) * value.height);
        jbyteArray array = env->NewByteArray(size);
        if (!array) return nullptr;
        env->SetByteArrayRegion(array, 0, size, reinterpret_cast<const jbyte*>(value.pixels));
        pixels.reset(array);
    }
    const LocalRef data(env, value.data ? env->NewStringUTF(value.data) : nullptr);
    const LocalRef source(env, value.source ? env->NewStringUTF(value.source) : nullptr);
    const LocalRef message(env, value.message ? rawlab::jni_domain::toJString(env, value.message, std::strlen(value.message)) : nullptr);
    if (env->ExceptionCheck()) return nullptr;
    const LocalRef type(env, env->FindClass("com/rawlab/android/engine/ObjectMaskNativeResult"));
    if (!type.ref) return nullptr;
    const jmethodID create = env->GetMethodID(
        static_cast<jclass>(type.ref), "<init>",
        "(JIIII[FLjava/lang/String;Ljava/lang/String;[BLjava/lang/String;)V");
    if (!create) return nullptr;
    return env->NewObject(
        static_cast<jclass>(type.ref), create, sessionHandle, static_cast<jint>(value.outcome),
        static_cast<jint>(value.edge), static_cast<jint>(value.width), static_cast<jint>(value.height),
        rect.ref, data.ref, source.ref, pixels.ref, message.ref);
}

}  // namespace

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_engine_ObjectMaskNative_nativeAvailable(JNIEnv*, jclass) {
    return sony2fuji_object_mask_available() != 0;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_ObjectMaskNative_nativeCatalogKey(JNIEnv* env, jclass) {
    const char* key = sony2fuji_object_mask_catalog_key();
    return key ? env->NewStringUTF(key) : nullptr;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_ObjectMaskNative_nativeOpen(
    JNIEnv* env, jclass, jobject bitmap, jint width, jint height, jstring modelDirectory, jobject cancelFlag) {
    try {
        sony2fuji_object_open_request_v1 request{};
        request.version = SONY2FUJI_OBJECT_MASK_VERSION;
        request.struct_size = sizeof(request);
        const std::string directory = rawlab::jni_domain::fromJString(env, modelDirectory);
        request.model_directory = directory.empty() ? nullptr : directory.c_str();
        request.ai_device = nullptr;
        request.cancel_context = requireCancelFlag(env, cancelFlag);
        request.is_cancelled = isCancelled;

        SessionOwner session;
        ResultGuard result;
        {
            const BitmapPixels pixels(env, bitmap, width, height, SONY2FUJI_PIXEL_RGBA8, false);
            request.pixels = static_cast<const uint8_t*>(pixels.bytes);
            request.width = static_cast<uint32_t>(width);
            request.height = static_cast<uint32_t>(height);
            request.row_bytes = pixels.stride;
            request.pixel_format = SONY2FUJI_PIXEL_RGBA8;
            check(sony2fuji_object_session_open(&request, &session.pointer, &result.value));
        }
        const jlong handle = static_cast<jlong>(reinterpret_cast<intptr_t>(session.pointer));
        jobject javaResult = toJavaResult(env, handle, result.value);
        if (javaResult && !env->ExceptionCheck()) session.release();
        return javaResult;
    } catch (...) {
        handleSdrException(env, "Not enough memory to open the object session");
        return nullptr;
    }
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_ObjectMaskNative_nativeSelect(
    JNIEnv* env, jclass, jlong handle, jfloatArray box, jfloatArray pointCoords, jintArray pointAdds, jobject cancelFlag) {
    try {
        auto* session = reinterpret_cast<sony2fuji_object_session*>(static_cast<intptr_t>(handle));
        if (!session) throw std::invalid_argument("Object session is closed");
        sony2fuji_object_prompt_v1 prompt{};
        std::vector<sony2fuji_object_point> points;
        fillPrompt(env, box, pointCoords, pointAdds, cancelFlag, prompt, points);
        ResultGuard result;
        check(sony2fuji_object_session_select(session, &prompt, &result.value));
        return toJavaResult(env, 0, result.value);
    } catch (...) {
        handleSdrException(env, "Not enough memory to select the object");
        return nullptr;
    }
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_ObjectMaskNative_nativeRefine(
    JNIEnv* env, jclass, jlong handle, jfloatArray box, jfloatArray pointCoords, jintArray pointAdds,
    jobjectArray fineDirectories, jint fineLevel, jlong freePixels, jlong freeChars, jobject cancelFlag) {
    try {
        auto* session = reinterpret_cast<sony2fuji_object_session*>(static_cast<intptr_t>(handle));
        if (!session) throw std::invalid_argument("Object session is closed");
        sony2fuji_object_prompt_v1 prompt{};
        std::vector<sony2fuji_object_point> points;
        fillPrompt(env, box, pointCoords, pointAdds, cancelFlag, prompt, points);

        sony2fuji_object_refine_options_v1 options{};
        options.version = SONY2FUJI_OBJECT_MASK_VERSION;
        options.struct_size = sizeof(options);
        options.fine_level = static_cast<sony2fuji_subject_level>(fineLevel);
        options.free_pixels = freePixels > 0 ? static_cast<uint64_t>(freePixels) : 0u;
        options.free_chars = freeChars > 0 ? static_cast<uint64_t>(freeChars) : 0u;
        std::array<std::string, SONY2FUJI_SUBJECT_LEVEL_COUNT> directories;
        if (fineDirectories) {
            if (env->GetArrayLength(fineDirectories) != SONY2FUJI_SUBJECT_LEVEL_COUNT)
                throw std::invalid_argument("One model directory per level is required");
            for (int i = 0; i < SONY2FUJI_SUBJECT_LEVEL_COUNT; ++i) {
                const LocalRef directory(env, env->GetObjectArrayElement(fineDirectories, i));
                directories[i] = rawlab::jni_domain::fromJString(env, static_cast<jstring>(directory.ref));
                options.fine_model_directories[i] = directories[i].empty() ? nullptr : directories[i].c_str();
            }
        }

        ResultGuard result;
        check(sony2fuji_object_session_refine(session, &prompt, &options, &result.value));
        return toJavaResult(env, 0, result.value);
    } catch (...) {
        handleSdrException(env, "Not enough memory to refine the object mask");
        return nullptr;
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_ObjectMaskNative_nativeIdle(JNIEnv*, jclass, jlong handle) {
    if (handle != 0) sony2fuji_object_session_idle(reinterpret_cast<sony2fuji_object_session*>(static_cast<intptr_t>(handle)));
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_ObjectMaskNative_nativeClose(JNIEnv*, jclass, jlong handle) {
    if (handle != 0) sony2fuji_object_session_close(reinterpret_cast<sony2fuji_object_session*>(static_cast<intptr_t>(handle)));
}
