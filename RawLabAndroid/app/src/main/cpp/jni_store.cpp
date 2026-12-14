#include "jni_utf8_helper.h"

namespace {

constexpr const char* kStoreExceptionClass = "com/rawlab/android/settings/StoreNativeException";

sony2fuji_store* toStore(jlong handle) {
    return reinterpret_cast<sony2fuji_store*>(static_cast<uintptr_t>(handle));
}

void throwStoreError(JNIEnv* env, sony2fuji_status status, sony2fuji_store* store, const char* fallback) {
    const char* rawErr = store ? sony2fuji_store_last_error(store) : nullptr;
    std::string msg = (rawErr && *rawErr) ? std::string(rawErr) : std::string(fallback ? fallback : sony2fuji_status_message(status));
    rawlab::jni_domain::throwNativeException(env, kStoreExceptionClass, status, msg);
}

} // namespace

extern "C" JNIEXPORT jlong JNICALL
Java_com_rawlab_android_settings_StoreNative_nativeOpenStore(
    JNIEnv* env, jclass, jstring dataDir, jint platform) {
    if (!dataDir) {
        rawlab::jni_domain::throwNativeException(env, kStoreExceptionClass, SONY2FUJI_STATUS_INVALID_ARGUMENT, "dataDir must not be null");
        return 0;
    }
    const std::string dirUtf8 = rawlab::jni_domain::fromJString(env, dataDir);
    sony2fuji_store* store = nullptr;
    const sony2fuji_status status = sony2fuji_store_open(
        dirUtf8.c_str(), static_cast<sony2fuji_store_platform>(platform), &store);
    if (status != SONY2FUJI_STATUS_OK || !store) {
        throwStoreError(env, status, store, "Failed to open unified SQLite store");
        if (store) sony2fuji_store_close(store);
        return 0;
    }
    return static_cast<jlong>(reinterpret_cast<uintptr_t>(store));
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_settings_StoreNative_nativeCloseStore(JNIEnv*, jclass, jlong handle) {
    if (handle != 0) {
        sony2fuji_store_close(toStore(handle));
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_settings_StoreNative_nativeLastError(JNIEnv* env, jclass, jlong handle) {
    const char* err = sony2fuji_store_last_error(toStore(handle));
    return rawlab::jni_domain::toJString(env, err ? std::string(err) : std::string());
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_settings_StoreNative_nativeMigrateLegacy(JNIEnv* env, jclass, jlong handle) {
    auto* store = toStore(handle);
    if (!store) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Store is closed");
        return nullptr;
    }
    rawlab::jni_domain::BlobGuard blob;
    const sony2fuji_status status = sony2fuji_store_migrate_legacy(store, &blob.value);
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Legacy store migration failed");
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, blob);
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_rawlab_android_settings_StoreNative_nativeNotifySequence(JNIEnv* env, jclass, jlong handle, jint domain) {
    auto* store = toStore(handle);
    if (!store) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Store is closed");
        return 0;
    }
    uint64_t seq = 0;
    const sony2fuji_status status = sony2fuji_store_notify_sequence(
        store, static_cast<uint32_t>(domain), &seq);
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to read notify sequence");
        return 0;
    }
    return static_cast<jlong>(seq);
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_settings_StoreNative_nativeEditsUpsert(
    JNIEnv* env, jclass, jlong handle, jstring photoKey, jstring recordJson) {
    auto* store = toStore(handle);
    if (!store || !photoKey || !recordJson) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, store, "Invalid upsert edit arguments");
        return;
    }
    const std::string keyUtf8 = rawlab::jni_domain::fromJString(env, photoKey);
    const std::string jsonUtf8 = rawlab::jni_domain::fromJString(env, recordJson);
    const sony2fuji_status status = sony2fuji_edits_upsert(store, keyUtf8.c_str(), jsonUtf8.c_str());
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to upsert edit record");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_settings_StoreNative_nativeEditsGet(
    JNIEnv* env, jclass, jlong handle, jstring photoKey, jboolean includeTombstone) {
    auto* store = toStore(handle);
    if (!store || !photoKey) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, store, "Invalid get edit arguments");
        return nullptr;
    }
    const std::string keyUtf8 = rawlab::jni_domain::fromJString(env, photoKey);
    rawlab::jni_domain::BlobGuard blob;
    int32_t found = 0;
    const sony2fuji_status status = sony2fuji_edits_get(
        store, keyUtf8.c_str(), includeTombstone ? 1 : 0, &found, &blob.value);
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to read edit record");
        return nullptr;
    }
    if (!found) return nullptr;
    return rawlab::jni_domain::blobToJString(env, blob);
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_settings_StoreNative_nativeEditsDelete(
    JNIEnv* env, jclass, jlong handle, jstring photoKey, jboolean writeTombstone, jboolean clearMigration) {
    auto* store = toStore(handle);
    if (!store || !photoKey) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, store, "Invalid delete edit arguments");
        return;
    }
    const std::string keyUtf8 = rawlab::jni_domain::fromJString(env, photoKey);
    const sony2fuji_status status = sony2fuji_edits_delete(
        store, keyUtf8.c_str(), writeTombstone ? 1 : 0, clearMigration ? 1 : 0);
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to delete edit record");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_settings_StoreNative_nativeEditsList(
    JNIEnv* env, jclass, jlong handle) {
    auto* store = toStore(handle);
    if (!store) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Store is closed");
        return nullptr;
    }
    rawlab::jni_domain::BlobGuard blob;
    const sony2fuji_status status = sony2fuji_edits_list(store, &blob.value);
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to list edit records");
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, blob);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_settings_StoreNative_nativeEditsExportSnapshot(
    JNIEnv* env, jclass, jlong handle) {
    auto* store = toStore(handle);
    if (!store) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Store is closed");
        return nullptr;
    }
    rawlab::jni_domain::BlobGuard blob;
    const sony2fuji_status status = sony2fuji_edits_export_snapshot(store, &blob.value);
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to export edits snapshot");
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, blob);
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_settings_StoreNative_nativeEditsUpsertMigration(
    JNIEnv* env, jclass, jlong handle, jstring photoKey, jstring migrationJson) {
    auto* store = toStore(handle);
    if (!store || !photoKey || !migrationJson) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, store, "Invalid migration upsert arguments");
        return;
    }
    const std::string keyUtf8 = rawlab::jni_domain::fromJString(env, photoKey);
    const std::string jsonUtf8 = rawlab::jni_domain::fromJString(env, migrationJson);
    const sony2fuji_status status = sony2fuji_edits_upsert_migration(store, keyUtf8.c_str(), jsonUtf8.c_str());
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to upsert processing migration");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_settings_StoreNative_nativeEditsGetMigration(
    JNIEnv* env, jclass, jlong handle, jstring photoKey) {
    auto* store = toStore(handle);
    if (!store || !photoKey) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, store, "Invalid migration get arguments");
        return nullptr;
    }
    const std::string keyUtf8 = rawlab::jni_domain::fromJString(env, photoKey);
    rawlab::jni_domain::BlobGuard blob;
    int32_t found = 0;
    const sony2fuji_status status = sony2fuji_edits_get_migration(store, keyUtf8.c_str(), &found, &blob.value);
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to read processing migration");
        return nullptr;
    }
    if (!found) return nullptr;
    return rawlab::jni_domain::blobToJString(env, blob);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_settings_StoreNative_nativePresetsUpsert(
    JNIEnv* env, jclass, jlong handle, jstring presetJson) {
    auto* store = toStore(handle);
    if (!store || !presetJson) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, store, "Invalid preset upsert arguments");
        return nullptr;
    }
    const std::string jsonUtf8 = rawlab::jni_domain::fromJString(env, presetJson);
    rawlab::jni_domain::BlobGuard blob;
    const sony2fuji_status status = sony2fuji_presets_upsert(store, jsonUtf8.c_str(), &blob.value);
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to upsert preset");
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, blob);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_settings_StoreNative_nativePresetsGet(
    JNIEnv* env, jclass, jlong handle, jstring idOrName, jboolean byName) {
    auto* store = toStore(handle);
    if (!store || !idOrName) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, store, "Invalid preset get arguments");
        return nullptr;
    }
    const std::string keyUtf8 = rawlab::jni_domain::fromJString(env, idOrName);
    rawlab::jni_domain::BlobGuard blob;
    int32_t found = 0;
    const sony2fuji_status status = sony2fuji_presets_get(
        store, keyUtf8.c_str(), byName ? 1 : 0, &found, &blob.value);
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to read preset");
        return nullptr;
    }
    if (!found) return nullptr;
    return rawlab::jni_domain::blobToJString(env, blob);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_settings_StoreNative_nativePresetsList(JNIEnv* env, jclass, jlong handle) {
    auto* store = toStore(handle);
    if (!store) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, nullptr, "Store is closed");
        return nullptr;
    }
    rawlab::jni_domain::BlobGuard blob;
    const sony2fuji_status status = sony2fuji_presets_list(store, &blob.value);
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to list presets");
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, blob);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_settings_StoreNative_nativePresetsDelete(
    JNIEnv* env, jclass, jlong handle, jstring id, jboolean retireId) {
    auto* store = toStore(handle);
    if (!store || !id) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, store, "Invalid preset delete arguments");
        return JNI_FALSE;
    }
    const std::string idUtf8 = rawlab::jni_domain::fromJString(env, id);
    int32_t deleted = 0;
    const sony2fuji_status status = sony2fuji_presets_delete(
        store, idUtf8.c_str(), retireId ? 1 : 0, &deleted);
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to delete preset");
        return JNI_FALSE;
    }
    return deleted ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_settings_StoreNative_nativePresetsRetire(JNIEnv* env, jclass, jlong handle, jstring id) {
    auto* store = toStore(handle);
    if (!store || !id) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, store, "Invalid preset retire arguments");
        return;
    }
    const std::string idUtf8 = rawlab::jni_domain::fromJString(env, id);
    const sony2fuji_status status = sony2fuji_presets_retire(store, idUtf8.c_str());
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to retire preset id");
    }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_settings_StoreNative_nativeEditsSnapshotsList(
    JNIEnv* env, jclass, jlong handle, jstring photoKey, jstring rendition) {
    auto* store = toStore(handle);
    if (!store || !photoKey) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, store, "Invalid snapshot list arguments");
        return nullptr;
    }
    const std::string keyUtf8 = rawlab::jni_domain::fromJString(env, photoKey);
    const std::string rendUtf8 = rendition ? rawlab::jni_domain::fromJString(env, rendition) : std::string();
    const char* rendPtr = rendUtf8.empty() ? nullptr : rendUtf8.c_str();
    rawlab::jni_domain::BlobGuard blob;
    const sony2fuji_status status = sony2fuji_edits_snapshots_list(store, keyUtf8.c_str(), rendPtr, &blob.value);
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to list edit snapshots");
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, blob);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_settings_StoreNative_nativeEditsSnapshotsCreate(
    JNIEnv* env, jclass, jlong handle, jstring requestJson) {
    auto* store = toStore(handle);
    if (!store || !requestJson) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, store, "Invalid snapshot create arguments");
        return nullptr;
    }
    const std::string reqUtf8 = rawlab::jni_domain::fromJString(env, requestJson);
    rawlab::jni_domain::BlobGuard blob;
    const sony2fuji_status status = sony2fuji_edits_snapshots_create(store, reqUtf8.c_str(), &blob.value);
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to create edit snapshot");
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, blob);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_settings_StoreNative_nativeEditsSnapshotsGet(
    JNIEnv* env, jclass, jlong handle, jstring snapshotId) {
    auto* store = toStore(handle);
    if (!store || !snapshotId) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, store, "Invalid snapshot get arguments");
        return nullptr;
    }
    const std::string idUtf8 = rawlab::jni_domain::fromJString(env, snapshotId);
    rawlab::jni_domain::BlobGuard blob;
    int32_t found = 0;
    const sony2fuji_status status = sony2fuji_edits_snapshots_get(store, idUtf8.c_str(), &found, &blob.value);
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to read edit snapshot");
        return nullptr;
    }
    if (!found) return nullptr;
    return rawlab::jni_domain::blobToJString(env, blob);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_rawlab_android_settings_StoreNative_nativeEditsSnapshotsRename(
    JNIEnv* env, jclass, jlong handle, jstring snapshotId, jstring newName) {
    auto* store = toStore(handle);
    if (!store || !snapshotId || !newName) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, store, "Invalid snapshot rename arguments");
        return nullptr;
    }
    const std::string idUtf8 = rawlab::jni_domain::fromJString(env, snapshotId);
    const std::string nameUtf8 = rawlab::jni_domain::fromJString(env, newName);
    rawlab::jni_domain::BlobGuard blob;
    const sony2fuji_status status = sony2fuji_edits_snapshots_rename(
        store, idUtf8.c_str(), nameUtf8.c_str(), &blob.value);
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to rename edit snapshot");
        return nullptr;
    }
    return rawlab::jni_domain::blobToJString(env, blob);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_settings_StoreNative_nativeEditsSnapshotsDelete(
    JNIEnv* env, jclass, jlong handle, jstring snapshotId) {
    auto* store = toStore(handle);
    if (!store || !snapshotId) {
        throwStoreError(env, SONY2FUJI_STATUS_INVALID_ARGUMENT, store, "Invalid snapshot delete arguments");
        return JNI_FALSE;
    }
    const std::string idUtf8 = rawlab::jni_domain::fromJString(env, snapshotId);
    int32_t deleted = 0;
    const sony2fuji_status status = sony2fuji_edits_snapshots_delete(store, idUtf8.c_str(), &deleted);
    if (status != SONY2FUJI_STATUS_OK) {
        throwStoreError(env, status, store, "Failed to delete edit snapshot");
        return JNI_FALSE;
    }
    return deleted ? JNI_TRUE : JNI_FALSE;
}
