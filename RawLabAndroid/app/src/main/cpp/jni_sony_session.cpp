#include "jni_utf8_helper.h"

namespace {

constexpr const char* kSonySessionExceptionClass = "com/rawlab/android/camera/SonySessionNativeException";

sony2fuji_sony_session* toSession(jlong handle) {
    return reinterpret_cast<sony2fuji_sony_session*>(static_cast<uintptr_t>(handle));
}

void throwSessionError(
    JNIEnv* env,
    sony2fuji_status status,
    const sony2fuji_sony_session* session,
    const char* fallback) {
    const char* raw = session ? sony2fuji_sony_session_last_error(session) : nullptr;
    std::string msg = (raw && *raw) ? std::string(raw) : std::string(fallback ? fallback : sony2fuji_status_message(status));
    rawlab::jni_domain::throwNativeException(env, kSonySessionExceptionClass, status, msg);
}

} // namespace

extern "C" JNIEXPORT jlong JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeCreate(
    JNIEnv* env, jclass, jint purpose, jbyteArray clientGuid16, jstring clientName) {
    if (!clientGuid16 || env->GetArrayLength(clientGuid16) != 16 || !clientName) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Invalid Sony session create arguments");
        return 0;
    }
    uint8_t guid[16]{};
    env->GetByteArrayRegion(clientGuid16, 0, 16, reinterpret_cast<jbyte*>(guid));
    if (env->ExceptionCheck()) return 0;
    const std::string nameUtf8 = rawlab::jni_domain::fromJString(env, clientName);
    sony2fuji_sony_session* session = nullptr;
    const sony2fuji_status st = sony2fuji_sony_session_create(
        static_cast<sony2fuji_sony_session_purpose>(purpose), guid, nameUtf8.c_str(), &session);
    if (st != SONY2FUJI_STATUS_OK || !session) {
        throwSessionError(env, st, session, "Failed to create Sony session");
        if (session) sony2fuji_sony_session_destroy(session);
        return 0;
    }
    return static_cast<jlong>(reinterpret_cast<uintptr_t>(session));
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeDestroy(JNIEnv*, jclass, jlong handle) {
    if (handle != 0) sony2fuji_sony_session_destroy(toSession(handle));
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeBeginHandshake(
    JNIEnv* env, jclass, jlong handle, jlong nowMs) {
    auto* session = toSession(handle);
    if (!session) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Session is closed");
        return;
    }
    const sony2fuji_status st = sony2fuji_sony_session_begin_handshake(session, static_cast<uint64_t>(nowMs));
    if (st != SONY2FUJI_STATUS_OK) throwSessionError(env, st, session, "begin_handshake failed");
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeBeginListAssets(JNIEnv* env, jclass, jlong handle) {
    auto* session = toSession(handle);
    if (!session) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Session is closed");
        return;
    }
    const sony2fuji_status st = sony2fuji_sony_session_begin_list_assets(session);
    if (st != SONY2FUJI_STATUS_OK) throwSessionError(env, st, session, "begin_list_assets failed");
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeBeginKeepAlive(JNIEnv* env, jclass, jlong handle) {
    auto* session = toSession(handle);
    if (!session) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Session is closed");
        return;
    }
    const sony2fuji_status st = sony2fuji_sony_session_begin_keep_alive(session);
    if (st != SONY2FUJI_STATUS_OK) throwSessionError(env, st, session, "begin_keep_alive failed");
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeBeginFinish(JNIEnv* env, jclass, jlong handle) {
    auto* session = toSession(handle);
    if (!session) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Session is closed");
        return;
    }
    const sony2fuji_status st = sony2fuji_sony_session_begin_finish(session);
    if (st != SONY2FUJI_STATUS_OK) throwSessionError(env, st, session, "begin_finish failed");
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeBeginPreview(
    JNIEnv* env, jclass, jlong handle, jint content, jint file, jint slot, jboolean large) {
    auto* session = toSession(handle);
    if (!session) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Session is closed");
        return;
    }
    const sony2fuji_status st = sony2fuji_sony_session_begin_preview(
        session, static_cast<uint32_t>(content), static_cast<uint32_t>(file),
        static_cast<uint32_t>(slot), large ? 1 : 0);
    if (st != SONY2FUJI_STATUS_OK) throwSessionError(env, st, session, "begin_preview failed");
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeBeginDownload(
    JNIEnv* env, jclass, jlong handle, jint content, jint file, jint slot, jlong sizeBytes) {
    auto* session = toSession(handle);
    if (!session || sizeBytes < 0) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, session, "Invalid begin_download arguments");
        return;
    }
    const sony2fuji_status st = sony2fuji_sony_session_begin_download(
        session, static_cast<uint32_t>(content), static_cast<uint32_t>(file),
        static_cast<uint32_t>(slot), static_cast<uint64_t>(sizeBytes));
    if (st != SONY2FUJI_STATUS_OK) throwSessionError(env, st, session, "begin_download failed");
}

extern "C" JNIEXPORT jlongArray JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeStep(
    JNIEnv* env, jclass, jlong handle, jlong nowMs) {
    auto* session = toSession(handle);
    if (!session) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Session is closed");
        return nullptr;
    }
    sony2fuji_sony_session_action action = SONY2FUJI_SONY_SESSION_ACTION_ERROR;
    size_t neededBytes = 0;
    uint32_t sleepMs = 0;
    const sony2fuji_status st = sony2fuji_sony_session_step(
        session, static_cast<uint64_t>(nowMs), &action, &neededBytes, &sleepMs);
    if (st != SONY2FUJI_STATUS_OK) {
        throwSessionError(env, st, session, "session step failed");
        return nullptr;
    }
    jlongArray arr = env->NewLongArray(3);
    if (!arr) return nullptr;
    const jlong values[3] = {
        static_cast<jlong>(action),
        static_cast<jlong>(neededBytes),
        static_cast<jlong>(sleepMs),
    };
    env->SetLongArrayRegion(arr, 0, 3, values);
    return arr;
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeFeedCmd(
    JNIEnv* env, jclass, jlong handle, jbyteArray data, jint offset, jint length) {
    auto* session = toSession(handle);
    if (!session || !data || offset < 0 || length < 0 || offset + length > env->GetArrayLength(data)) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, session, "Invalid feed_cmd arguments");
        return;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(length));
    if (length > 0) {
        env->GetByteArrayRegion(data, offset, length, reinterpret_cast<jbyte*>(buf.data()));
        if (env->ExceptionCheck()) return;
    }
    const sony2fuji_status st = sony2fuji_sony_session_feed_cmd(session, buf.data(), buf.size());
    if (st != SONY2FUJI_STATUS_OK) throwSessionError(env, st, session, "feed_cmd failed");
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeTakeCmdOutgoing(JNIEnv* env, jclass, jlong handle) {
    auto* session = toSession(handle);
    if (!session) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Session is closed");
        return nullptr;
    }
    rawlab::jni_domain::BlobGuard blob;
    const sony2fuji_status st = sony2fuji_sony_session_take_cmd_outgoing(session, &blob.value);
    if (st != SONY2FUJI_STATUS_OK) {
        throwSessionError(env, st, session, "take_cmd_outgoing failed");
        return nullptr;
    }
    return blob.toByteArray(env);
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeNotifyEvtOpened(JNIEnv* env, jclass, jlong handle) {
    auto* session = toSession(handle);
    if (!session) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Session is closed");
        return;
    }
    const sony2fuji_status st = sony2fuji_sony_session_notify_evt_opened(session);
    if (st != SONY2FUJI_STATUS_OK) throwSessionError(env, st, session, "notify_evt_opened failed");
}

extern "C" JNIEXPORT jintArray JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeFeedEvt(
    JNIEnv* env, jclass, jlong handle, jbyteArray data, jint offset, jint length) {
    auto* session = toSession(handle);
    if (!session || !data || offset < 0 || length < 0 || offset + length > env->GetArrayLength(data)) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, session, "Invalid feed_evt arguments");
        return nullptr;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(length));
    if (length > 0) {
        env->GetByteArrayRegion(data, offset, length, reinterpret_cast<jbyte*>(buf.data()));
        if (env->ExceptionCheck()) return nullptr;
    }
    uint16_t eventCode = 0;
    int32_t hasEvent = 0;
    const sony2fuji_status st = sony2fuji_sony_session_feed_evt(session, buf.data(), buf.size(), &eventCode, &hasEvent);
    if (st != SONY2FUJI_STATUS_OK) {
        throwSessionError(env, st, session, "feed_evt failed");
        return nullptr;
    }
    jintArray out = env->NewIntArray(2);
    if (!out) return nullptr;
    const jint vals[2] = {hasEvent ? 1 : 0, static_cast<jint>(eventCode)};
    env->SetIntArrayRegion(out, 0, 2, vals);
    return out;
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeTakeEvtOutgoing(JNIEnv* env, jclass, jlong handle) {
    auto* session = toSession(handle);
    if (!session) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Session is closed");
        return nullptr;
    }
    rawlab::jni_domain::BlobGuard blob;
    const sony2fuji_status st = sony2fuji_sony_session_take_evt_outgoing(session, &blob.value);
    if (st != SONY2FUJI_STATUS_OK) {
        throwSessionError(env, st, session, "take_evt_outgoing failed");
        return nullptr;
    }
    return blob.toByteArray(env);
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeGetResultBlob(JNIEnv* env, jclass, jlong handle) {
    auto* session = toSession(handle);
    if (!session) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Session is closed");
        return nullptr;
    }
    rawlab::jni_domain::BlobGuard blob;
    const sony2fuji_status st = sony2fuji_sony_session_get_result_blob(session, &blob.value);
    if (st != SONY2FUJI_STATUS_OK) {
        throwSessionError(env, st, session, "get_result_blob failed");
        return nullptr;
    }
    return blob.toByteArray(env);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeGetAssetsJson(JNIEnv* env, jclass, jlong handle) {
    auto* session = toSession(handle);
    if (!session) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Session is closed");
        return nullptr;
    }
    rawlab::jni_domain::BlobGuard blob;
    const sony2fuji_status st = sony2fuji_sony_session_get_assets_json(session, &blob.value);
    if (st != SONY2FUJI_STATUS_OK) {
        throwSessionError(env, st, session, "get_assets_json failed");
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, blob);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeLastError(JNIEnv* env, jclass, jlong handle) {
    const char* err = sony2fuji_sony_session_last_error(toSession(handle));
    return rawlab::jni_domain::toJString(env, err ? std::string(err) : std::string());
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeSshParsePublicKeyFingerprint(
    JNIEnv* env, jclass, jstring openSshKey) {
    if (!openSshKey) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "openSshKey must not be null");
        return nullptr;
    }
    const std::string keyUtf8 = rawlab::jni_domain::fromJString(env, openSshKey);
    rawlab::jni_domain::BlobGuard blob;
    const sony2fuji_status st = sony2fuji_sony_ssh_parse_public_key_fingerprint(keyUtf8.c_str(), &blob.value);
    if (st != SONY2FUJI_STATUS_OK) {
        throwSessionError(env, st, nullptr, "Invalid OpenSSH public key");
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, blob);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeSshNormalizeFingerprint(
    JNIEnv* env, jclass, jstring fingerprint) {
    if (!fingerprint) return nullptr;
    const std::string fpUtf8 = rawlab::jni_domain::fromJString(env, fingerprint);
    rawlab::jni_domain::BlobGuard blob;
    const sony2fuji_status st = sony2fuji_sony_ssh_normalize_fingerprint(fpUtf8.c_str(), &blob.value);
    if (st != SONY2FUJI_STATUS_OK) return nullptr;
    return rawlab::jni_domain::blobToJString(env, blob);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeSshConstantTimeEquals(
    JNIEnv* env, jclass, jstring lhs, jstring rhs) {
    if (!lhs || !rhs) return JNI_FALSE;
    const std::string a = rawlab::jni_domain::fromJString(env, lhs);
    const std::string b = rawlab::jni_domain::fromJString(env, rhs);
    return sony2fuji_sony_ssh_constant_time_equals(a.c_str(), b.c_str()) != 0 ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeSshIsPermittedHostIpv4(
    JNIEnv* env, jclass, jstring host, jboolean allowLoopback) {
    if (!host) return JNI_FALSE;
    const std::string h = rawlab::jni_domain::fromJString(env, host);
    return sony2fuji_sony_ssh_is_permitted_host_ipv4(h.c_str(), allowLoopback ? 1 : 0) != 0 ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jlongArray JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeImportParseCaptureDateMs(
    JNIEnv* env, jclass, jint format, jint storage, jstring created) {
    const std::string createdUtf8 = created ? rawlab::jni_domain::fromJString(env, created) : std::string();
    int64_t epochMs = 0;
    int32_t valid = 0;
    const sony2fuji_status st = sony2fuji_sony_import_parse_capture_date_ms(
        static_cast<uint16_t>(format & 0xFFFF),
        static_cast<uint32_t>(storage),
        created ? createdUtf8.c_str() : "",
        &epochMs,
        &valid);
    if (st != SONY2FUJI_STATUS_OK) {
        throwSessionError(env, st, nullptr, "parse_capture_date_ms failed");
        return nullptr;
    }
    jlongArray arr = env->NewLongArray(2);
    if (!arr) return nullptr;
    const jlong vals[2] = {valid ? 1LL : 0LL, static_cast<jlong>(epochMs)};
    env->SetLongArrayRegion(arr, 0, 2, vals);
    return arr;
}

extern "C" JNIEXPORT jlongArray JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeImportSampleOffsets(
    JNIEnv* env, jclass, jlong sizeBytes) {
    if (sizeBytes < 0) return env->NewLongArray(0);
    uint64_t offsets[3]{};
    int32_t eligible = 0;
    const sony2fuji_status st = sony2fuji_sony_import_sample_offsets(
        static_cast<uint64_t>(sizeBytes), offsets, &eligible);
    if (st != SONY2FUJI_STATUS_OK) {
        throwSessionError(env, st, nullptr, "sample_offsets failed");
        return nullptr;
    }
    if (!eligible) return env->NewLongArray(0);
    jlongArray arr = env->NewLongArray(3);
    if (!arr) return nullptr;
    const jlong vals[3] = {
        static_cast<jlong>(offsets[0]),
        static_cast<jlong>(offsets[1]),
        static_cast<jlong>(offsets[2]),
    };
    env->SetLongArrayRegion(arr, 0, 3, vals);
    return arr;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeImportScanJson(
    JNIEnv* env, jclass, jstring requestJson) {
    if (!requestJson) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "requestJson must not be null");
        return nullptr;
    }
    const std::string req = rawlab::jni_domain::fromJString(env, requestJson);
    rawlab::jni_domain::BlobGuard blob;
    const sony2fuji_status st = sony2fuji_sony_import_scan_json(req.c_str(), &blob.value);
    if (st != SONY2FUJI_STATUS_OK) {
        std::string msg = blob.toString();
        throwSessionError(env, st, nullptr, msg.empty() ? "import_scan_json failed" : msg.c_str());
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, blob);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_camera_SonySessionNative_nativeImportBindListingJson(
    JNIEnv* env, jclass, jstring requestJson) {
    if (!requestJson) {
        throwSessionError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "requestJson must not be null");
        return nullptr;
    }
    const std::string req = rawlab::jni_domain::fromJString(env, requestJson);
    rawlab::jni_domain::BlobGuard blob;
    const sony2fuji_status st = sony2fuji_sony_import_bind_listing_json(req.c_str(), &blob.value);
    if (st != SONY2FUJI_STATUS_OK) {
        std::string msg = blob.toString();
        throwSessionError(env, st, nullptr, msg.empty() ? "import_bind_listing_json failed" : msg.c_str());
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, blob);
}
