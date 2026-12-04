package com.rawlab.android.camera

import java.io.IOException

internal class SonySessionNativeException(
    val status: Int,
    message: String,
) : IOException(message)

internal object SonySessionNative {
    init {
        System.loadLibrary("rawlab-jni")
    }

    const val PURPOSE_IMPORTING = 0
    const val PURPOSE_TETHERING = 1

    const val ACTION_DONE = 0
    const val ACTION_SEND_CMD = 1
    const val ACTION_RECV_CMD = 2
    const val ACTION_OPEN_EVT = 3
    const val ACTION_SEND_EVT = 4
    const val ACTION_RECV_EVT = 5
    const val ACTION_SLEEP_MS = 6
    const val ACTION_ERROR = 7

    @JvmStatic external fun nativeCreate(purpose: Int, clientGuid16: ByteArray, clientName: String): Long
    @JvmStatic external fun nativeDestroy(handle: Long)
    @JvmStatic external fun nativeBeginHandshake(handle: Long, nowMs: Long)
    @JvmStatic external fun nativeBeginListAssets(handle: Long)
    @JvmStatic external fun nativeBeginKeepAlive(handle: Long)
    @JvmStatic external fun nativeBeginFinish(handle: Long)
    @JvmStatic external fun nativeBeginPreview(handle: Long, content: Int, file: Int, slot: Int, large: Boolean)
    @JvmStatic external fun nativeBeginDownload(handle: Long, content: Int, file: Int, slot: Int, sizeBytes: Long)
    @JvmStatic external fun nativeStep(handle: Long, nowMs: Long): LongArray
    @JvmStatic external fun nativeFeedCmd(handle: Long, data: ByteArray, offset: Int, length: Int)
    @JvmStatic external fun nativeTakeCmdOutgoing(handle: Long): ByteArray
    @JvmStatic external fun nativeNotifyEvtOpened(handle: Long)
    @JvmStatic external fun nativeFeedEvt(handle: Long, data: ByteArray, offset: Int, length: Int): IntArray
    @JvmStatic external fun nativeTakeEvtOutgoing(handle: Long): ByteArray
    @JvmStatic external fun nativeGetResultBlob(handle: Long): ByteArray
    @JvmStatic external fun nativeGetAssetsJson(handle: Long): String
    @JvmStatic external fun nativeLastError(handle: Long): String

    @JvmStatic external fun nativeSshParsePublicKeyFingerprint(openSshKey: String): String
    @JvmStatic external fun nativeSshNormalizeFingerprint(fingerprint: String): String?
    @JvmStatic external fun nativeSshConstantTimeEquals(lhs: String, rhs: String): Boolean
    @JvmStatic external fun nativeSshIsPermittedHostIpv4(host: String, allowLoopback: Boolean): Boolean

    @JvmStatic external fun nativeImportParseCaptureDateMs(format: Int, storage: Int, created: String?): LongArray
    @JvmStatic external fun nativeImportSampleOffsets(sizeBytes: Long): LongArray
    @JvmStatic external fun nativeImportScanJson(requestJson: String): String
    @JvmStatic external fun nativeImportBindListingJson(requestJson: String): String
}
