#include "jni_utf8_helper.h"

#include <string>

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_NativeProcessor_nativeExtractCaptureMetadataJson(
    JNIEnv* env, jclass, jstring input) {
    try {
        if (!input) return nullptr;
        const std::string path = rawlab::jni_domain::fromJString(env, input);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            return nullptr;
        }
        if (path.empty()) return nullptr;
        rawlab::jni_domain::BlobGuard jsonBlob;
        const sony2fuji_status status = sony2fuji_extract_capture_metadata_json(path.c_str(), &jsonBlob.value);
        if (status != SONY2FUJI_STATUS_OK || !jsonBlob.value.data || jsonBlob.value.size_bytes == 0) {
            return nullptr;
        }
        jstring out = rawlab::jni_domain::blobToJString(env, jsonBlob);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            return nullptr;
        }
        return out;
    } catch (...) {
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    return nullptr;
}
