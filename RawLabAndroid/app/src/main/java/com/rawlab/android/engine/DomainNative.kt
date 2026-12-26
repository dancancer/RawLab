package com.rawlab.android.engine

import java.io.IOException

internal class DomainNativeException(
    val status: Int,
    message: String,
) : IOException(message)

internal object DomainNative {
    init {
        System.loadLibrary("rawlab-jni")
    }

    const val STATUS_OK = 0
    const val STATUS_INVALID_ARGUMENT = 1
    const val STATUS_UNSUPPORTED = 2
    const val STATUS_IO_ERROR = 3
    const val STATUS_PROCESSING_ERROR = 4
    const val STATUS_OUT_OF_MEMORY = 5
    const val STATUS_OUTPUT_IO_ERROR = 6

    @JvmStatic external fun nativeTransferValidateJson(payloadJson: String): String
    @JvmStatic external fun nativeTransferCaptureJson(requestJson: String): String
    @JvmStatic external fun nativeTransferPrepareJson(payloadJson: String, targetJson: String): String
    @JvmStatic external fun nativeTransferHdrPrepareJson(payloadJson: String, targetJson: String, cameraRaw: Boolean): String
    @JvmStatic external fun nativeTransferHdrCaptureJson(requestJson: String): String
    @JvmStatic external fun nativeTransferHdrLegacyPayloadJson(payloadJson: String): String
    @JvmStatic external fun nativeTransferSummarizeJson(payloadJson: String): String
    @JvmStatic external fun nativeTransferRefinementScaleJson(fieldId: String, valueJson: String, strength: Double): String

    @JvmStatic external fun nativeEditRecipeValidateJson(recipeJson: String)
    @JvmStatic external fun nativeEditRecipeCanonicalizeJson(recipeJson: String): String
    @JvmStatic external fun nativeEditRecipeToTransferPayloadJson(recipeJson: String): String

    @JvmStatic external fun nativeBatchJournalOpen(directory: String): Long
    @JvmStatic external fun nativeBatchJournalClose(handle: Long)
    @JvmStatic external fun nativeBatchJournalValidateJobJson(jobJson: String): String
    @JvmStatic external fun nativeBatchJournalIsFutureBytes(rawBytes: ByteArray, maxJobVersion: Int): Boolean
    @JvmStatic external fun nativeBatchJournalCrc32(bytes: ByteArray): Long
    @JvmStatic external fun nativeBatchJournalSaveJson(handle: Long, jobJson: String): String
    @JvmStatic external fun nativeBatchJournalRecordRowJson(handle: Long, jobJson: String, rowIndex: Int)
    @JvmStatic external fun nativeBatchJournalLoadJson(handle: Long, jobId: String): String?
    @JvmStatic external fun nativeBatchJournalPendingJson(handle: Long): String
    @JvmStatic external fun nativeBatchJournalQuarantine(handle: Long, jobId: String): String
    @JvmStatic external fun nativeBatchJournalDiscard(handle: Long, jobId: String)
    @JvmStatic external fun nativeBatchJournalLastError(handle: Long): String

    @JvmStatic external fun nativeDiagGenerateReportId(epochSeconds: Long): String
    @JvmStatic external fun nativeDiagIsValidReportId(reportId: String): Boolean
    @JvmStatic external fun nativeDiagRedactText(input: String, maxLength: Int, extraPathsJson: String?): String
    @JvmStatic external fun nativeDiagValidateSlsEndpoint(url: String, allowLoopback: Boolean): String
    @JvmStatic external fun nativeDiagStoreCreate(envJson: String, maxBreadcrumbs: Int, maxBreadcrumbBytes: Int, errorCapacity: Int): Long
    @JvmStatic external fun nativeDiagStoreDestroy(handle: Long)
    @JvmStatic external fun nativeDiagStoreSetSessionMeta(handle: Long, sessionId: String, startedAtIso: String, recordingActive: Boolean)
    @JvmStatic external fun nativeDiagStoreSetExtraPathsJson(handle: Long, extraPathsJson: String?)
    @JvmStatic external fun nativeDiagStoreAddBreadcrumb(
        handle: Long,
        level: String,
        category: String,
        stage: String,
        message: String,
        contextJson: String?,
        timestampIso: String?,
    )
    @JvmStatic external fun nativeDiagStoreRecordError(handle: Long, errorJson: String)
    @JvmStatic external fun nativeDiagStoreClear(handle: Long)
    @JvmStatic external fun nativeDiagStoreBuildBundleJson(
        handle: Long,
        userNote: String?,
        reportIdOverride: String?,
        createdAtIso: String?,
    ): String
    @JvmStatic external fun nativeDiagStoreBuildSlsPayloadJson(
        handle: Long,
        userNote: String?,
        reportIdOverride: String?,
        createdAtIso: String?,
    ): String

    @JvmStatic external fun nativeAiModelDescriptorJson(catalogJson: String, platform: String, allowLoopbackHttp: Boolean): String
    @JvmStatic external fun nativeAiModelVerifyArchive(archivePath: String, descriptorJson: String)
    @JvmStatic external fun nativeAiModelVerifyPackage(packageDirectory: String, descriptorJson: String, verifyHashes: Boolean)
    @JvmStatic external fun nativeAiModelMissingDiskSpace(storageRoot: String, descriptorJson: String, marginBytes: Long): Long
    @JvmStatic external fun nativeAiModelCleanupStaleTemp(storageRoot: String)
}
