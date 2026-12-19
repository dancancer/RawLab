#include "jni_internal.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace {

using namespace rawlab::jni;

class OptionalUtfChars {
public:
    OptionalUtfChars(JNIEnv* env, jstring value) : env_(env), value_(value) {
        if (env_ && value_) {
            chars = env_->GetStringUTFChars(value_, nullptr);
        }
    }
    ~OptionalUtfChars() {
        if (env_ && value_ && chars) {
            env_->ReleaseStringUTFChars(value_, chars);
        }
    }
    OptionalUtfChars(const OptionalUtfChars&) = delete;
    OptionalUtfChars& operator=(const OptionalUtfChars&) = delete;

    const char* chars = nullptr;

private:
    JNIEnv* env_ = nullptr;
    jstring value_ = nullptr;
};

} // namespace

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_format_NativeFileDetect_nativeDetectFile(
    JNIEnv* env,
    jobject,
    jstring path,
    jstring hintName,
    jstring hintMime,
    jintArray outResult
) {
    if (!env || !path || !outResult || env->GetArrayLength(outResult) < 2) {
        return JNI_FALSE;
    }
    OptionalUtfChars pathUtf(env, path);
    if (!pathUtf.chars || !*pathUtf.chars) {
        return JNI_FALSE;
    }
    OptionalUtfChars nameUtf(env, hintName);
    OptionalUtfChars mimeUtf(env, hintMime);

    sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_UNKNOWN;
    sony2fuji_file_container container = SONY2FUJI_FILE_CONTAINER_UNKNOWN;
    const sony2fuji_status status = sony2fuji_detect_file_kind(
        pathUtf.chars,
        nameUtf.chars,
        mimeUtf.chars,
        &kind,
        &container);
    if (status != SONY2FUJI_STATUS_OK) {
        return JNI_FALSE;
    }
    const jint result[2] = {
        static_cast<jint>(kind),
        static_cast<jint>(container),
    };
    env->SetIntArrayRegion(outResult, 0, 2, result);
    return env->ExceptionCheck() ? JNI_FALSE : JNI_TRUE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_format_NativeFileDetect_nativeDetectBytes(
    JNIEnv* env,
    jobject,
    jbyteArray data,
    jint length,
    jstring hintName,
    jstring hintMime,
    jintArray outResult
) {
    if (!env || !outResult || env->GetArrayLength(outResult) < 2 || length < 0) {
        return JNI_FALSE;
    }
    std::vector<uint8_t> bytes;
    if (length > 0) {
        if (!data) return JNI_FALSE;
        const jsize arrayLen = env->GetArrayLength(data);
        const jsize copyLen = std::min<jsize>(arrayLen, static_cast<jsize>(length));
        if (copyLen > 0) {
            bytes.resize(static_cast<size_t>(copyLen));
            env->GetByteArrayRegion(
                data, 0, copyLen, reinterpret_cast<jbyte*>(bytes.data()));
            if (env->ExceptionCheck()) return JNI_FALSE;
        }
    }
    OptionalUtfChars nameUtf(env, hintName);
    OptionalUtfChars mimeUtf(env, hintMime);

    sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_UNKNOWN;
    sony2fuji_file_container container = SONY2FUJI_FILE_CONTAINER_UNKNOWN;
    const sony2fuji_status status = sony2fuji_detect_bytes_kind(
        bytes.empty() ? nullptr : bytes.data(),
        bytes.size(),
        nameUtf.chars,
        mimeUtf.chars,
        &kind,
        &container);
    if (status != SONY2FUJI_STATUS_OK) {
        return JNI_FALSE;
    }
    const jint result[2] = {
        static_cast<jint>(kind),
        static_cast<jint>(container),
    };
    env->SetIntArrayRegion(outResult, 0, 2, result);
    return env->ExceptionCheck() ? JNI_FALSE : JNI_TRUE;
}
