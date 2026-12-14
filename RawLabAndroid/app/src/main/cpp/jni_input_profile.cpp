#include "jni_utf8_helper.h"

#include <cstring>
#include <string>

namespace {

constexpr const char* kInputProfileExceptionClass =
    "com/rawlab/android/engine/CameraInputProfileNativeException";
constexpr const char* kInputProfileProbeResultClass =
    "com/rawlab/android/engine/CameraInputProfileProbeNativeResult";

void throwInputProfileError(
    JNIEnv* env,
    sony2fuji_status status,
    uint32_t errorCode,
    const char* fallbackMessage
) {
    if (env->ExceptionCheck()) return;
    const std::string msg = fallbackMessage
        ? std::string(fallbackMessage)
        : std::string(sony2fuji_status_message(status));

    jclass exCls = env->FindClass(kInputProfileExceptionClass);
    if (!exCls) {
        env->ExceptionClear();
        jclass ioCls = env->FindClass("java/io/IOException");
        if (ioCls) {
            env->ThrowNew(ioCls, msg.c_str());
            env->DeleteLocalRef(ioCls);
        }
        return;
    }

    jmethodID ctor = env->GetMethodID(exCls, "<init>", "(IILjava/lang/String;)V");
    if (!ctor) {
        env->ExceptionClear();
        env->ThrowNew(exCls, msg.c_str());
        env->DeleteLocalRef(exCls);
        return;
    }

    jstring jMsg = rawlab::jni_domain::toJString(env, msg);
    if (env->ExceptionCheck()) {
        if (jMsg) env->DeleteLocalRef(jMsg);
        env->DeleteLocalRef(exCls);
        return;
    }
    jobject ex = env->NewObject(
        exCls,
        ctor,
        static_cast<jint>(status),
        static_cast<jint>(errorCode),
        jMsg
    );
    if (jMsg) env->DeleteLocalRef(jMsg);
    env->DeleteLocalRef(exCls);
    if (ex) {
        env->Throw(static_cast<jthrowable>(ex));
        env->DeleteLocalRef(ex);
    }
}

std::string boundedCString(const char* buf, size_t capacity) {
    if (!buf || capacity == 0) return {};
    size_t len = 0;
    while (len < capacity && buf[len] != '\0') ++len;
    return std::string(buf, len);
}

} // namespace

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_NativeCameraInputProfileBridge_probe(
    JNIEnv* env,
    jclass,
    jstring jDcpPath,
    jstring jRawPath
) {
    const std::string dcpPath = rawlab::jni_domain::fromJString(env, jDcpPath);
    if (env->ExceptionCheck()) return nullptr;
    const std::string rawPath = jRawPath ? rawlab::jni_domain::fromJString(env, jRawPath) : std::string();
    if (env->ExceptionCheck()) return nullptr;
    if (dcpPath.empty()) {
        throwInputProfileError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, SONY2FUJI_INPUT_PROFILE_MALFORMED, "Empty DCP path");
        return nullptr;
    }

    sony2fuji_camera_input_profile_info info{};
    info.version = SONY2FUJI_CAMERA_INPUT_PROFILE_INFO_VERSION;
    info.struct_size = static_cast<uint32_t>(sizeof(info));

    const sony2fuji_status status = sony2fuji_probe_camera_input_profile(
        dcpPath.c_str(),
        rawPath.empty() ? nullptr : rawPath.c_str(),
        &info
    );
    if (status != SONY2FUJI_STATUS_OK) {
        throwInputProfileError(env, status, info.error_code, sony2fuji_status_message(status));
        return nullptr;
    }

    jclass resultCls = env->FindClass(kInputProfileProbeResultClass);
    if (!resultCls) return nullptr;
    jmethodID ctor = env->GetMethodID(
        resultCls,
        "<init>",
        "(IIIIIZIIFLjava/lang/String;Ljava/lang/String;Ljava/lang/String;)V"
    );
    if (!ctor) {
        env->DeleteLocalRef(resultCls);
        return nullptr;
    }

    jstring jSha256 = rawlab::jni_domain::toJString(env, boundedCString(info.sha256_hex, sizeof(info.sha256_hex)));
    jstring jModel = rawlab::jni_domain::toJString(env, boundedCString(info.unique_camera_model, sizeof(info.unique_camera_model)));
    jstring jName = rawlab::jni_domain::toJString(env, boundedCString(info.profile_name, sizeof(info.profile_name)));
    if (env->ExceptionCheck()) {
        if (jSha256) env->DeleteLocalRef(jSha256);
        if (jModel) env->DeleteLocalRef(jModel);
        if (jName) env->DeleteLocalRef(jName);
        env->DeleteLocalRef(resultCls);
        return nullptr;
    }

    jobject result = env->NewObject(
        resultCls,
        ctor,
        static_cast<jint>(info.error_code),
        static_cast<jint>(info.calibration_count),
        static_cast<jint>(info.illuminant_1),
        static_cast<jint>(info.illuminant_2),
        static_cast<jint>(info.flags),
        static_cast<jboolean>(info.matches_raw != 0 ? JNI_TRUE : JNI_FALSE),
        static_cast<jint>(info.raw_error_code),
        static_cast<jint>(info.default_black_render),
        static_cast<jfloat>(info.baseline_exposure_offset),
        jSha256,
        jModel,
        jName
    );
    if (jSha256) env->DeleteLocalRef(jSha256);
    if (jModel) env->DeleteLocalRef(jModel);
    if (jName) env->DeleteLocalRef(jName);
    env->DeleteLocalRef(resultCls);
    return result;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_NativeCameraInputProfileBridge_listDngEmbeddedProfiles(
    JNIEnv* env,
    jclass,
    jstring jDngPath
) {
    const std::string dngPath = rawlab::jni_domain::fromJString(env, jDngPath);
    if (env->ExceptionCheck()) return nullptr;
    if (dngPath.empty()) {
        throwInputProfileError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, 0, "Empty DNG path");
        return nullptr;
    }

    rawlab::jni_domain::BlobGuard jsonBlob;
    const sony2fuji_status status = sony2fuji_list_dng_embedded_profiles(dngPath.c_str(), &jsonBlob.value);
    if (status != SONY2FUJI_STATUS_OK) {
        throwInputProfileError(env, status, 0, sony2fuji_status_message(status));
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, jsonBlob);
}
