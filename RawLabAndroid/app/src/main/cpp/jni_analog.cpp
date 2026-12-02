#include "jni_internal.h"
#include "sony2fuji/ffi/analog_extension.h"

#include <string>

#ifdef RAWLAB_HAS_ANALOG_STATIC
extern "C" void rawlab_analog_set_assets_dir(const char* dir);
#endif

namespace {

using rawlab::jni::newUtf8String;

std::string toStdString(JNIEnv* env, jstring jstr) {
    if (!jstr) return {};
    const char* chars = env->GetStringUTFChars(jstr, nullptr);
    if (!chars) return {};
    std::string out(chars);
    env->ReleaseStringUTFChars(jstr, chars);
    return out;
}

} // namespace

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_engine_NativeAnalogBridge_nativeAvailable(JNIEnv*, jclass) {
    return sony2fuji_analog_available(nullptr) != 0 ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_rawlab_android_engine_NativeAnalogBridge_nativeCapabilities(JNIEnv*, jclass) {
    uint32_t caps = RAWLAB_ANALOG_CAP_NONE;
    (void)sony2fuji_analog_available(&caps);
    return static_cast<jint>(caps);
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_NativeAnalogBridge_nativeSetAssetsDir(JNIEnv* env, jclass, jstring jpath) {
    const std::string path = toStdString(env, jpath);
#ifdef RAWLAB_HAS_ANALOG_STATIC
    if (!path.empty()) {
        rawlab_analog_set_assets_dir(path.c_str());
    }
#else
    (void)path;
#endif
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_NativeAnalogBridge_nativeCopyCatalogJson(JNIEnv* env, jclass) {
    char* json = nullptr;
    if (sony2fuji_analog_copy_catalog_json(&json) != RAWLAB_ANALOG_OK || !json) {
        return nullptr;
    }
    jstring result = newUtf8String(env, json);
    sony2fuji_analog_free_string(json);
    return result;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_NativeAnalogBridge_nativeCopyLicenseStatusJson(JNIEnv* env, jclass) {
    char* json = nullptr;
    if (sony2fuji_analog_copy_license_status_json(&json) != RAWLAB_ANALOG_OK || !json) {
        return nullptr;
    }
    jstring result = newUtf8String(env, json);
    sony2fuji_analog_free_string(json);
    return result;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_engine_NativeAnalogBridge_nativeActivateLicense(JNIEnv* env, jclass, jstring jtoken) {
    const std::string token = toStdString(env, jtoken);
    if (token.empty()) return nullptr;
    char* statusJson = nullptr;
    (void)sony2fuji_analog_activate_license(token.c_str(), &statusJson);
    if (!statusJson) return nullptr;
    jstring result = newUtf8String(env, statusJson);
    sony2fuji_analog_free_string(statusJson);
    return result;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_engine_NativeAnalogBridge_nativeClearLicense(JNIEnv*, jclass) {
    return sony2fuji_analog_clear_license() == RAWLAB_ANALOG_OK ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_NativeAnalogBridge_nativeTrimMemory(JNIEnv*, jclass) {
    sony2fuji_analog_trim_memory();
}
