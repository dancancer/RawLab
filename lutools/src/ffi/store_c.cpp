#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_photo_identity.h"
#include "sony2fuji/ffi/sony2fuji_store_backup.h"

#include "domain/store/edit_store_sqlite.h"
#include "platform/file_lock.h"
#include "platform/photo_fingerprint.h"

#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string>

struct sony2fuji_store {
    std::unique_ptr<sony2fuji::store::EditStoreSqlite> impl;
};

namespace {

using sony2fuji::platform::StoreError;
using sony2fuji::store::EditRecordEntry;
using sony2fuji::store::EditStoreSqlite;
using sony2fuji::store::Json;
using sony2fuji::store::StoreDomain;
using sony2fuji::store::StorePlatform;
using sony2fuji::store::dumpCompactJson;

// 同一个句柄可以给多个线程同时用：错误信息按线程各存各的，sony2fuji_store_last_error 返回当前线程最近一次调用的错误。
std::string& threadLastError() {
    thread_local std::string lastError;
    return lastError;
}

sony2fuji_status mapStoreStatus(int code) {
    switch (code) {
        case 0: return SONY2FUJI_STATUS_OK;
        case 2: return SONY2FUJI_STATUS_INVALID_ARGUMENT;
        case 3: return SONY2FUJI_STATUS_IO_ERROR;
        case 4: return SONY2FUJI_STATUS_UNSUPPORTED;
        case 5: return SONY2FUJI_STATUS_OUT_OF_MEMORY;
        case 6: return SONY2FUJI_STATUS_OUTPUT_IO_ERROR;
        case 7: return SONY2FUJI_STATUS_CANCELLED;
        case 8: return SONY2FUJI_STATUS_AI_NOT_READY;
        default: return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

sony2fuji_status assignBlob(const std::string& bytes, sony2fuji_blob* outBlob) {
    if (!outBlob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    sony2fuji_release_blob(outBlob);
    if (bytes.empty()) return SONY2FUJI_STATUS_OK;
    void* buf = std::malloc(bytes.size());
    if (!buf) return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    std::memcpy(buf, bytes.data(), bytes.size());
    outBlob->data = buf;
    outBlob->size_bytes = bytes.size();
    return SONY2FUJI_STATUS_OK;
}

bool validStorePlatform(sony2fuji_store_platform p, StorePlatform& out) {
    switch (p) {
        case SONY2FUJI_STORE_PLATFORM_CANONICAL: out = StorePlatform::Canonical; return true;
        case SONY2FUJI_STORE_PLATFORM_MACOS: out = StorePlatform::MacOS; return true;
        case SONY2FUJI_STORE_PLATFORM_IOS: out = StorePlatform::IOS; return true;
        case SONY2FUJI_STORE_PLATFORM_WINDOWS: out = StorePlatform::Windows; return true;
        case SONY2FUJI_STORE_PLATFORM_ANDROID: out = StorePlatform::Android; return true;
        default: return false;
    }
}

template <typename Fn>
sony2fuji_status runStoreOp(sony2fuji_store* store, Fn&& fn) {
    if (!store || !store->impl) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    threadLastError().clear();
    try {
        return fn(*store->impl);
    } catch (const StoreError& err) {
        threadLastError() = err.what();
        return mapStoreStatus(err.status);
    } catch (const std::bad_alloc&) {
        threadLastError() = "Out of memory";
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (const std::exception& err) {
        threadLastError() = err.what();
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    } catch (...) {
        threadLastError() = "Unknown persistence error";
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

}

extern "C" sony2fuji_status sony2fuji_store_open(
    const char* data_dir,
    sony2fuji_store_platform platform,
    sony2fuji_store** out_store
) {
    if (!out_store) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    *out_store = nullptr;
    StorePlatform corePlat = StorePlatform::Canonical;
    if (!data_dir || !*data_dir || !validStorePlatform(platform, corePlat)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        auto impl = EditStoreSqlite::open(sony2fuji::platform::pathFromUtf8(data_dir), corePlat);
        auto* handle = new sony2fuji_store{std::move(impl)};
        *out_store = handle;
        return SONY2FUJI_STATUS_OK;
    } catch (const StoreError& err) {
        return mapStoreStatus(err.status);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_OUTPUT_IO_ERROR;
    }
}

extern "C" void sony2fuji_store_close(sony2fuji_store* store) {
    delete store;
}

extern "C" const char* sony2fuji_store_last_error(const sony2fuji_store* store) {
    if (!store) return "";
    return threadLastError().c_str();
}

extern "C" sony2fuji_status sony2fuji_store_migrate_legacy(
    sony2fuji_store* store,
    sony2fuji_blob* out_blob
) {
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!out_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        const auto s = impl.migrateLegacy();
        const Json j = {
            {"edits_migrated", s.editsMigrated},
            {"presets_migrated", s.presetsMigrated},
            {"edits_source", s.editsSourceKind},
            {"quarantined_edits", s.quarantinedEditsPath},
            {"quarantined_presets", s.quarantinedPresetsPath},
            {"migrated_edit_count", s.migratedEditCount},
            {"migrated_tombstone_count", s.migratedTombstoneCount},
            {"migrated_migration_count", s.migratedMigrationCount},
            {"migrated_preset_count", s.migratedPresetCount},
            {"migrated_retired_preset_count", s.migratedRetiredPresetCount},
        };
        return assignBlob(dumpCompactJson(j), out_blob);
    });
}

extern "C" sony2fuji_status sony2fuji_store_notify_sequence(
    sony2fuji_store* store,
    uint32_t domain,
    uint64_t* out_seq
) {
    if (out_seq) *out_seq = 0;
    if (!out_seq || domain > 1u) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        *out_seq = impl.notifySequence(domain == 0u ? StoreDomain::Edits : StoreDomain::Presets);
        return SONY2FUJI_STATUS_OK;
    });
}

extern "C" sony2fuji_status sony2fuji_store_backup_if_due(
    sony2fuji_store* store,
    sony2fuji_blob* out_blob
) {
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!store || !store->impl) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    // 设计为可从后台线程并发调用：不改动 sony2fuji_store_last_error，不抢占读写锁。
    const auto res = store->impl->backupIfDue();
    if (!out_blob) return SONY2FUJI_STATUS_OK;
    try {
        auto domainToJson = [](const sony2fuji::store::DomainBackupResult& d) {
            return Json{
                {"status", sony2fuji::store::backupStatusToString(d.status)},
                {"date", d.date},
                {"path", d.backupPath},
                {"error", d.diagnostic},
            };
        };
        const Json j = {
            {"edits", domainToJson(res.edits)},
            {"presets", domainToJson(res.presets)},
        };
        return assignBlob(dumpCompactJson(j), out_blob);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

extern "C" sony2fuji_status sony2fuji_store_take_recovery_notice(
    sony2fuji_store* store,
    sony2fuji_blob* out_blob
) {
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!out_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        const auto notice = impl.takeRecoveryNotice();
        if (!notice.hasNotice) {
            return SONY2FUJI_STATUS_OK;
        }
        const Json j = {
            {"recovered_from_backup", notice.recoveredFromBackup},
            {"backup_date", notice.backupDate},
            {"quarantined_file", notice.quarantinedFile},
        };
        return assignBlob(dumpCompactJson(j), out_blob);
    });
}

extern "C" sony2fuji_status sony2fuji_edits_upsert(
    sony2fuji_store* store,
    const char* photo_key,
    const char* record_json
) {
    if (!photo_key || !*photo_key || !record_json) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        impl.upsertEdit(photo_key, record_json);
        return SONY2FUJI_STATUS_OK;
    });
}

extern "C" sony2fuji_status sony2fuji_edits_get(
    sony2fuji_store* store,
    const char* photo_key,
    int32_t include_tombstone,
    int32_t* out_found,
    sony2fuji_blob* out_blob
) {
    if (out_found) *out_found = 0;
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!photo_key || !*photo_key || !out_found || !out_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        EditRecordEntry entry;
        if (!impl.getEdit(photo_key, include_tombstone != 0, entry)) {
            *out_found = 0;
            return SONY2FUJI_STATUS_OK;
        }
        *out_found = 1;
        const Json j = {
            {"photo_key", entry.photoKey},
            {"platform_kind", entry.platformKind},
            {"identity", entry.identityJson.empty() ? Json::object() : Json::parse(entry.identityJson)},
            {"state", entry.canonicalStateJson.empty() ? Json::object() : Json::parse(entry.canonicalStateJson)},
            {"unknown_slices", entry.unknownSlicesJson.empty() ? Json::object() : Json::parse(entry.unknownSlicesJson)},
            {"raw_unusable_blob", entry.rawUnusableBlob},
            {"is_unusable", entry.isUnusable},
            {"deleted_tombstone", entry.deletedTombstone},
            {"updated_at_ms", entry.updatedAtMs},
            {"source_kind", entry.sourceKind},
            {"source_note", entry.sourceNote},
            {"source_timestamp_ms", entry.sourceTimestampMs},
        };
        return assignBlob(dumpCompactJson(j), out_blob);
    });
}

extern "C" sony2fuji_status sony2fuji_edits_delete(
    sony2fuji_store* store,
    const char* photo_key,
    int32_t write_tombstone,
    int32_t clear_migration
) {
    if (!photo_key || !*photo_key) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        (void)impl.deleteEdit(photo_key, write_tombstone != 0, clear_migration != 0);
        return SONY2FUJI_STATUS_OK;
    });
}

extern "C" sony2fuji_status sony2fuji_edits_list(
    sony2fuji_store* store,
    sony2fuji_blob* out_blob
) {
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!out_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        return assignBlob(impl.listEditsJson(), out_blob);
    });
}

extern "C" sony2fuji_status sony2fuji_edits_export_snapshot(
    sony2fuji_store* store,
    sony2fuji_blob* out_blob
) {
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!out_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        return assignBlob(impl.exportEditsSnapshotJson(), out_blob);
    });
}

extern "C" sony2fuji_status sony2fuji_edits_upsert_migration(
    sony2fuji_store* store,
    const char* photo_key,
    const char* migration_json
) {
    if (!photo_key || !*photo_key || !migration_json) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        impl.upsertProcessingMigration(photo_key, migration_json);
        return SONY2FUJI_STATUS_OK;
    });
}

extern "C" sony2fuji_status sony2fuji_edits_get_migration(
    sony2fuji_store* store,
    const char* photo_key,
    int32_t* out_found,
    sony2fuji_blob* out_blob
) {
    if (out_found) *out_found = 0;
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!photo_key || !*photo_key || !out_found || !out_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        std::string mig;
        if (!impl.getProcessingMigration(photo_key, mig)) {
            *out_found = 0;
            return SONY2FUJI_STATUS_OK;
        }
        *out_found = 1;
        return assignBlob(mig, out_blob);
    });
}

extern "C" sony2fuji_status sony2fuji_presets_upsert(
    sony2fuji_store* store,
    const char* preset_json,
    sony2fuji_blob* out_blob
) {
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!preset_json || !out_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        const std::string res = impl.upsertPresetJson(preset_json);
        return assignBlob(res, out_blob);
    });
}

extern "C" sony2fuji_status sony2fuji_presets_get(
    sony2fuji_store* store,
    const char* id_or_name,
    int32_t by_name,
    int32_t* out_found,
    sony2fuji_blob* out_blob
) {
    if (out_found) *out_found = 0;
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!id_or_name || !*id_or_name || !out_found || !out_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        std::string preset;
        if (!impl.getPresetJson(id_or_name, by_name != 0, preset)) {
            *out_found = 0;
            return SONY2FUJI_STATUS_OK;
        }
        *out_found = 1;
        return assignBlob(preset, out_blob);
    });
}

extern "C" sony2fuji_status sony2fuji_presets_list(
    sony2fuji_store* store,
    sony2fuji_blob* out_blob
) {
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!out_blob) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        return assignBlob(impl.listPresetsJson(), out_blob);
    });
}

extern "C" sony2fuji_status sony2fuji_presets_delete(
    sony2fuji_store* store,
    const char* id,
    int32_t retire_id,
    int32_t* out_deleted
) {
    if (out_deleted) *out_deleted = 0;
    if (!id || !*id || !out_deleted) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        *out_deleted = impl.deletePreset(id, retire_id != 0) ? 1 : 0;
        return SONY2FUJI_STATUS_OK;
    });
}

extern "C" sony2fuji_status sony2fuji_presets_retire(
    sony2fuji_store* store,
    const char* id
) {
    if (!id || !*id) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        impl.retirePresetId(id);
        return SONY2FUJI_STATUS_OK;
    });
}

extern "C" sony2fuji_status sony2fuji_edits_snapshots_list(
    sony2fuji_store* store,
    const char* photo_key,
    const char* rendition,
    sony2fuji_blob* out_blob
) {
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!store || !store->impl) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (!photo_key || !*photo_key || !out_blob) {
        threadLastError() = "Invalid argument to sony2fuji_edits_snapshots_list";
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        const std::string rendStr = rendition ? std::string(rendition) : std::string();
        return assignBlob(impl.listEditSnapshotsJson(photo_key, rendStr), out_blob);
    });
}

extern "C" sony2fuji_status sony2fuji_edits_snapshots_create(
    sony2fuji_store* store,
    const char* request_json,
    sony2fuji_blob* out_blob
) {
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!store || !store->impl) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (!request_json || !*request_json || !out_blob) {
        threadLastError() = "Invalid argument to sony2fuji_edits_snapshots_create";
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        return assignBlob(impl.createEditSnapshotJson(request_json), out_blob);
    });
}

extern "C" sony2fuji_status sony2fuji_edits_snapshots_get(
    sony2fuji_store* store,
    const char* snapshot_id,
    int32_t* out_found,
    sony2fuji_blob* out_blob
) {
    if (out_found) *out_found = 0;
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!store || !store->impl) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (!snapshot_id || !*snapshot_id || !out_found || !out_blob) {
        threadLastError() = "Invalid argument to sony2fuji_edits_snapshots_get";
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        std::string snapshotJson;
        if (!impl.getEditSnapshotJson(snapshot_id, snapshotJson)) {
            *out_found = 0;
            return SONY2FUJI_STATUS_OK;
        }
        *out_found = 1;
        return assignBlob(snapshotJson, out_blob);
    });
}

extern "C" sony2fuji_status sony2fuji_edits_snapshots_rename(
    sony2fuji_store* store,
    const char* snapshot_id,
    const char* new_name,
    sony2fuji_blob* out_blob
) {
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!store || !store->impl) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (!snapshot_id || !*snapshot_id || !new_name || !out_blob) {
        threadLastError() = "Invalid argument to sony2fuji_edits_snapshots_rename";
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        return assignBlob(impl.renameEditSnapshotJson(snapshot_id, new_name), out_blob);
    });
}

extern "C" sony2fuji_status sony2fuji_edits_snapshots_delete(
    sony2fuji_store* store,
    const char* snapshot_id,
    int32_t* out_deleted
) {
    if (out_deleted) *out_deleted = 0;
    if (!store || !store->impl) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (!snapshot_id || !*snapshot_id || !out_deleted) {
        threadLastError() = "Invalid argument to sony2fuji_edits_snapshots_delete";
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        *out_deleted = impl.deleteEditSnapshot(snapshot_id) ? 1 : 0;
        return SONY2FUJI_STATUS_OK;
    });
}

extern "C" sony2fuji_status sony2fuji_photo_fingerprint_file(
    const char* photo_path_utf8,
    int32_t allow_cloud_download,
    uint64_t* out_file_size,
    sony2fuji_blob* out_fp_hex
) {
    if (out_file_size) *out_file_size = 0;
    if (out_fp_hex) sony2fuji_release_blob(out_fp_hex);
    if (!photo_path_utf8 || !*photo_path_utf8 || !out_fp_hex) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    try {
        const auto fsPath = sony2fuji::platform::pathFromUtf8(photo_path_utf8);
        const auto outcome = sony2fuji::platform::getOrComputePhotoFileFingerprint(
            fsPath, allow_cloud_download != 0);
        if (outcome.status == sony2fuji::platform::PhotoFingerprintStatus::SkippedCloudOnly) {
            if (out_file_size) *out_file_size = outcome.stamp.fileSize;
            return SONY2FUJI_STATUS_OK;
        }
        if (outcome.status != sony2fuji::platform::PhotoFingerprintStatus::Ok) {
            return SONY2FUJI_STATUS_IO_ERROR;
        }
        if (out_file_size) *out_file_size = outcome.stamp.fileSize;
        return assignBlob(outcome.fingerprintHex, out_fp_hex);
    } catch (const StoreError& err) {
        return mapStoreStatus(err.status);
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_IO_ERROR;
    }
}

extern "C" sony2fuji_status sony2fuji_edits_resolve(
    sony2fuji_store* store,
    const char* photo_key,
    const char* current_identity_json,
    int32_t allow_cloud_download,
    sony2fuji_blob* out_blob
) {
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!store || !store->impl) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (!photo_key || !*photo_key || !out_blob) {
        threadLastError() = "Invalid argument to sony2fuji_edits_resolve";
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        const std::string curId = current_identity_json ? std::string(current_identity_json) : std::string();
        return assignBlob(impl.resolveEditJson(photo_key, curId, allow_cloud_download != 0), out_blob);
    });
}

extern "C" sony2fuji_status sony2fuji_edits_resolve_decision(
    sony2fuji_store* store,
    const char* photo_key,
    const char* current_identity_json,
    const char* current_fingerprint,
    int32_t adopt_previous,
    sony2fuji_blob* out_blob
) {
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!store || !store->impl) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (!photo_key || !*photo_key || !out_blob) {
        threadLastError() = "Invalid argument to sony2fuji_edits_resolve_decision";
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        const std::string curId = current_identity_json ? std::string(current_identity_json) : std::string();
        const std::string curFp = current_fingerprint ? std::string(current_fingerprint) : std::string();
        return assignBlob(impl.resolveEditDecisionJson(photo_key, curId, curFp, adopt_previous != 0), out_blob);
    });
}

extern "C" sony2fuji_status sony2fuji_edits_list_index(
    sony2fuji_store* store,
    sony2fuji_blob* out_blob
) {
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!store || !store->impl) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (!out_blob) {
        threadLastError() = "Invalid argument to sony2fuji_edits_list_index";
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        return assignBlob(impl.listEditsIndexJson(), out_blob);
    });
}

extern "C" sony2fuji_status sony2fuji_edits_backfill_step(
    sony2fuji_store* store,
    uint32_t max_items,
    sony2fuji_cancel_callback cancel_cb,
    void* cancel_ctx,
    sony2fuji_blob* out_blob
) {
    if (out_blob) sony2fuji_release_blob(out_blob);
    if (!store || !store->impl) return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    if (!out_blob) {
        threadLastError() = "Invalid argument to sony2fuji_edits_backfill_step";
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    return runStoreOp(store, [&](EditStoreSqlite& impl) -> sony2fuji_status {
        std::function<bool()> cancelFn;
        if (cancel_cb) {
            cancelFn = [cancel_cb, cancel_ctx]() -> bool {
                return cancel_cb(cancel_ctx) != 0;
            };
        }
        return assignBlob(impl.backfillFingerprintsStepJson(max_items, cancelFn), out_blob);
    });
}
