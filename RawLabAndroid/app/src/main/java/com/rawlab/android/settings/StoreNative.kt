package com.rawlab.android.settings

import java.io.IOException

internal class StoreNativeException(
    val status: Int,
    message: String,
) : IOException(message)

internal object StoreNative {
    init {
        System.loadLibrary("rawlab-jni")
    }

    const val PLATFORM_ANDROID = 4

    const val DOMAIN_EDITS = 0
    const val DOMAIN_PRESETS = 1

    const val SNAPSHOT_CANONICAL = 0
    const val SNAPSHOT_IOS = 1
    const val SNAPSHOT_MACOS = 2
    const val SNAPSHOT_WINDOWS = 3

    const val STATUS_OK = 0
    const val STATUS_INVALID_ARGUMENT = 2
    const val STATUS_IO_ERROR = 3
    const val STATUS_UNSUPPORTED = 4
    const val STATUS_OUT_OF_MEMORY = 5
    const val STATUS_OUTPUT_IO_ERROR = 6
    const val STATUS_CANCELLED = 7

    const val ABI_STATUS_INVALID_ARGUMENT = 1
    const val ABI_STATUS_UNSUPPORTED = 2
    const val ABI_STATUS_IO_ERROR = 3

    @JvmStatic external fun nativeOpenStore(dataDir: String, platform: Int): Long
    @JvmStatic external fun nativeCloseStore(handle: Long)
    @JvmStatic external fun nativeLastError(handle: Long): String
    @JvmStatic external fun nativeMigrateLegacy(handle: Long): String
    @JvmStatic external fun nativeNotifySequence(handle: Long, domain: Int): Long

    @JvmStatic external fun nativeEditsUpsert(handle: Long, photoKey: String, recordJson: String)
    @JvmStatic external fun nativeEditsGet(handle: Long, photoKey: String, includeTombstone: Boolean): String?
    @JvmStatic external fun nativeEditsDelete(handle: Long, photoKey: String, writeTombstone: Boolean, clearMigration: Boolean)
    @JvmStatic external fun nativeEditsList(handle: Long): String
    @JvmStatic external fun nativeEditsExportSnapshot(handle: Long): String
    @JvmStatic external fun nativeEditsUpsertMigration(handle: Long, photoKey: String, migrationJson: String)
    @JvmStatic external fun nativeEditsGetMigration(handle: Long, photoKey: String): String?

    @JvmStatic external fun nativePresetsUpsert(handle: Long, presetJson: String): String
    @JvmStatic external fun nativePresetsGet(handle: Long, idOrName: String, byName: Boolean): String?
    @JvmStatic external fun nativePresetsList(handle: Long): String
    @JvmStatic external fun nativePresetsDelete(handle: Long, id: String, retireId: Boolean): Boolean
    @JvmStatic external fun nativePresetsRetire(handle: Long, id: String)

    @JvmStatic external fun nativeEditsSnapshotsList(handle: Long, photoKey: String, rendition: String?): String
    @JvmStatic external fun nativeEditsSnapshotsCreate(handle: Long, requestJson: String): String
    @JvmStatic external fun nativeEditsSnapshotsGet(handle: Long, snapshotId: String): String?
    @JvmStatic external fun nativeEditsSnapshotsRename(handle: Long, snapshotId: String, newName: String): String
    @JvmStatic external fun nativeEditsSnapshotsDelete(handle: Long, snapshotId: String): Boolean
}
