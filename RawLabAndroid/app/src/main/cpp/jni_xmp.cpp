#include "jni_utf8_helper.h"

#include <limits>
#include <string>

namespace {

constexpr const char* kXmpExceptionClass = "com/rawlab/android/engine/XmpNativeException";
constexpr const char* kXmpConversionResultClass = "com/rawlab/android/engine/XmpNativeConversionResult";

struct JByteArrayGuard {
    JNIEnv* env;
    jbyteArray array;
    jbyte* elements = nullptr;
    jsize length = 0;

    JByteArrayGuard(JNIEnv* e, jbyteArray arr) : env(e), array(arr) {
        if (array) {
            length = env->GetArrayLength(array);
            if (length > 0) {
                elements = env->GetByteArrayElements(array, nullptr);
            }
        }
    }

    ~JByteArrayGuard() {
        if (array && elements) {
            env->ReleaseByteArrayElements(array, elements, JNI_ABORT);
        }
    }

    JByteArrayGuard(const JByteArrayGuard&) = delete;
    JByteArrayGuard& operator=(const JByteArrayGuard&) = delete;
};

void throwXmpError(
    JNIEnv* env,
    sony2fuji_status status,
    const rawlab::jni_domain::BlobGuard& errBlob,
    const char* fallbackMessage
) {
    if (env->ExceptionCheck()) return;
    const std::string errJson = errBlob.toString();
    const std::string fallback = fallbackMessage
        ? std::string(fallbackMessage)
        : std::string(sony2fuji_status_message(status));

    jclass exCls = env->FindClass(kXmpExceptionClass);
    if (!exCls) {
        env->ExceptionClear();
        jclass ioCls = env->FindClass("java/io/IOException");
        if (ioCls) {
            env->ThrowNew(ioCls, fallback.c_str());
            env->DeleteLocalRef(ioCls);
        }
        return;
    }

    jmethodID ctor = env->GetMethodID(exCls, "<init>", "(ILjava/lang/String;Ljava/lang/String;)V");
    if (!ctor) {
        env->ExceptionClear();
        env->ThrowNew(exCls, fallback.c_str());
        env->DeleteLocalRef(exCls);
        return;
    }

    jstring jErrJson = rawlab::jni_domain::toJString(env, errJson);
    jstring jMsg = rawlab::jni_domain::toJString(env, fallback);
    if (env->ExceptionCheck()) {
        if (jErrJson) env->DeleteLocalRef(jErrJson);
        if (jMsg) env->DeleteLocalRef(jMsg);
        env->DeleteLocalRef(exCls);
        return;
    }
    jobject ex = env->NewObject(exCls, ctor, static_cast<jint>(status), jErrJson, jMsg);
    if (jErrJson) env->DeleteLocalRef(jErrJson);
    if (jMsg) env->DeleteLocalRef(jMsg);
    env->DeleteLocalRef(exCls);
    if (ex) {
        env->Throw(static_cast<jthrowable>(ex));
        env->DeleteLocalRef(ex);
    }
}

jobject makeConversionResult(
    JNIEnv* env,
    const rawlab::jni_domain::BlobGuard& cubeBlob,
    const rawlab::jni_domain::BlobGuard& jsonBlob
) {
    if (cubeBlob.value.size_bytes > static_cast<size_t>(std::numeric_limits<jsize>::max())) {
        rawlab::jni_domain::BlobGuard emptyErr;
        throwXmpError(env, SONY2FUJI_STATUS_OUT_OF_MEMORY, emptyErr, "Converted cube exceeds maximum array size");
        return nullptr;
    }
    jbyteArray cubeArr = cubeBlob.toByteArray(env);
    if (!cubeArr || env->ExceptionCheck()) {
        if (cubeArr) env->DeleteLocalRef(cubeArr);
        return nullptr;
    }
    jstring reportJson = rawlab::jni_domain::blobToJString(env, jsonBlob);
    if (!reportJson || env->ExceptionCheck()) {
        env->DeleteLocalRef(cubeArr);
        if (reportJson) env->DeleteLocalRef(reportJson);
        return nullptr;
    }
    jclass resCls = env->FindClass(kXmpConversionResultClass);
    if (!resCls) {
        env->DeleteLocalRef(cubeArr);
        env->DeleteLocalRef(reportJson);
        return nullptr;
    }
    jmethodID ctor = env->GetMethodID(resCls, "<init>", "([BLjava/lang/String;)V");
    if (!ctor) {
        env->DeleteLocalRef(resCls);
        env->DeleteLocalRef(cubeArr);
        env->DeleteLocalRef(reportJson);
        return nullptr;
    }
    jobject result = env->NewObject(resCls, ctor, cubeArr, reportJson);
    env->DeleteLocalRef(resCls);
    env->DeleteLocalRef(cubeArr);
    env->DeleteLocalRef(reportJson);
    return result;
}

} // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_NativeXmpBridge_inspectFile(
    JNIEnv* env,
    jclass,
    jstring path
) {
    rawlab::jni_domain::BlobGuard jsonBlob, errBlob;
    if (!path) {
        throwXmpError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, errBlob, "XMP path cannot be null");
        return nullptr;
    }
    const std::string pathUtf8 = rawlab::jni_domain::fromJString(env, path);
    sony2fuji_xmp_kind kind = SONY2FUJI_XMP_KIND_UNKNOWN;
    const sony2fuji_status st = sony2fuji_xmp_inspect_file(
        pathUtf8.c_str(),
        &kind,
        &jsonBlob.value,
        &errBlob.value
    );
    if (st != SONY2FUJI_STATUS_OK) {
        throwXmpError(env, st, errBlob, nullptr);
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, jsonBlob);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_NativeXmpBridge_inspectBytes(
    JNIEnv* env,
    jclass,
    jbyteArray xmlBytes,
    jstring sourceName
) {
    rawlab::jni_domain::BlobGuard jsonBlob, errBlob;
    if (!xmlBytes) {
        throwXmpError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, errBlob, "XMP bytes cannot be null");
        return nullptr;
    }
    JByteArrayGuard bytesGuard(env, xmlBytes);
    if (bytesGuard.length > 0 && !bytesGuard.elements) {
        throwXmpError(env, SONY2FUJI_STATUS_OUT_OF_MEMORY, errBlob, "Unable to read XMP byte array");
        return nullptr;
    }
    const std::string nameUtf8 = sourceName ? rawlab::jni_domain::fromJString(env, sourceName) : std::string();
    sony2fuji_xmp_kind kind = SONY2FUJI_XMP_KIND_UNKNOWN;
    const sony2fuji_status st = sony2fuji_xmp_inspect_bytes(
        bytesGuard.length > 0 ? bytesGuard.elements : nullptr,
        static_cast<size_t>(bytesGuard.length),
        nameUtf8.c_str(),
        &kind,
        &jsonBlob.value,
        &errBlob.value
    );
    if (st != SONY2FUJI_STATUS_OK) {
        throwXmpError(env, st, errBlob, nullptr);
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, jsonBlob);
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_NativeXmpBridge_convertEnhancedProfileFile(
    JNIEnv* env,
    jclass,
    jstring path
) {
    rawlab::jni_domain::BlobGuard cubeBlob, jsonBlob, errBlob;
    if (!path) {
        throwXmpError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, errBlob, "XMP path cannot be null");
        return nullptr;
    }
    const std::string pathUtf8 = rawlab::jni_domain::fromJString(env, path);
    const sony2fuji_status st = sony2fuji_xmp_convert_enhanced_profile_file(
        pathUtf8.c_str(),
        &cubeBlob.value,
        &jsonBlob.value,
        &errBlob.value
    );
    if (st != SONY2FUJI_STATUS_OK) {
        throwXmpError(env, st, errBlob, nullptr);
        return nullptr;
    }
    return makeConversionResult(env, cubeBlob, jsonBlob);
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_NativeXmpBridge_convertEnhancedProfileBytes(
    JNIEnv* env,
    jclass,
    jbyteArray xmlBytes,
    jstring sourceName
) {
    rawlab::jni_domain::BlobGuard cubeBlob, jsonBlob, errBlob;
    if (!xmlBytes) {
        throwXmpError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, errBlob, "XMP bytes cannot be null");
        return nullptr;
    }
    JByteArrayGuard bytesGuard(env, xmlBytes);
    if (bytesGuard.length > 0 && !bytesGuard.elements) {
        throwXmpError(env, SONY2FUJI_STATUS_OUT_OF_MEMORY, errBlob, "Unable to read XMP byte array");
        return nullptr;
    }
    const std::string nameUtf8 = sourceName ? rawlab::jni_domain::fromJString(env, sourceName) : std::string();
    const sony2fuji_status st = sony2fuji_xmp_convert_enhanced_profile_bytes(
        bytesGuard.length > 0 ? bytesGuard.elements : nullptr,
        static_cast<size_t>(bytesGuard.length),
        nameUtf8.c_str(),
        &cubeBlob.value,
        &jsonBlob.value,
        &errBlob.value
    );
    if (st != SONY2FUJI_STATUS_OK) {
        throwXmpError(env, st, errBlob, nullptr);
        return nullptr;
    }
    return makeConversionResult(env, cubeBlob, jsonBlob);
}
