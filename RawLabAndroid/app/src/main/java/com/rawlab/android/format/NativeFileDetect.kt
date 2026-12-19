package com.rawlab.android.format

import java.io.File

internal data class NativeFileDetection(
    val kind: Int,
    val container: Int,
) {
    fun toPhotoInputKind(): PhotoInputKind? = when (kind) {
        NativeFileDetect.KIND_RAW -> PhotoInputKind.RAW
        NativeFileDetect.KIND_RASTER -> PhotoInputKind.RASTER
        else -> null
    }
}

internal object NativeFileDetect {
    const val KIND_UNKNOWN = 0
    const val KIND_RAW = 1
    const val KIND_RASTER = 2

    const val CONTAINER_UNKNOWN = 0
    const val CONTAINER_JPEG = 1
    const val CONTAINER_PNG = 2
    const val CONTAINER_HEIF = 3
    const val CONTAINER_TIFF = 4
    const val CONTAINER_DNG = 5
    const val CONTAINER_X3F = 6
    const val CONTAINER_RAF = 7
    const val CONTAINER_CRW = 8
    const val CONTAINER_CR3 = 9
    const val CONTAINER_RAW_TIFF = 10
    const val CONTAINER_SPECIAL_RAW = 11

    private val libraryLoaded: Boolean = try {
        System.loadLibrary("rawlab-jni")
        true
    } catch (_: UnsatisfiedLinkError) {
        false
    }

    @Volatile
    internal var fileDetectorOverride: ((File, String?, String?) -> NativeFileDetection?)? = null

    @Volatile
    internal var bytesDetectorOverride: ((ByteArray, String?, String?) -> NativeFileDetection?)? = null

    @Volatile
    internal var fdDetectorOverride: ((Int, String?, String?) -> NativeFileDetection?)? = null

    val isAvailable: Boolean
        get() = fileDetectorOverride != null || bytesDetectorOverride != null || fdDetectorOverride != null || libraryLoaded

    fun detectFile(file: File, hintName: String? = null, hintMime: String? = null): NativeFileDetection? {
        fileDetectorOverride?.let { return it(file, hintName, hintMime) }
        if (!libraryLoaded) return null
        val out = IntArray(2)
        val ok = try {
            nativeDetectFile(file.path, hintName, hintMime, out)
        } catch (_: UnsatisfiedLinkError) {
            return null
        }
        return if (ok) NativeFileDetection(out[0], out[1]) else null
    }

    fun detectBytes(data: ByteArray, hintName: String? = null, hintMime: String? = null): NativeFileDetection? {
        bytesDetectorOverride?.let { return it(data, hintName, hintMime) }
        if (!libraryLoaded) return null
        val out = IntArray(2)
        val ok = try {
            nativeDetectBytes(data, data.size, hintName, hintMime, out)
        } catch (_: UnsatisfiedLinkError) {
            return null
        }
        return if (ok) NativeFileDetection(out[0], out[1]) else null
    }

    fun detectFd(fd: Int, hintName: String? = null, hintMime: String? = null): NativeFileDetection? {
        fdDetectorOverride?.let { return it(fd, hintName, hintMime) }
        if (!libraryLoaded || fd < 0) return null
        val out = IntArray(2)
        val ok = try {
            nativeDetectFd(fd, hintName, hintMime, out)
        } catch (_: UnsatisfiedLinkError) {
            return null
        }
        return if (ok) NativeFileDetection(out[0], out[1]) else null
    }

    private external fun nativeDetectFile(
        path: String,
        hintName: String?,
        hintMime: String?,
        outResult: IntArray,
    ): Boolean

    private external fun nativeDetectBytes(
        data: ByteArray,
        length: Int,
        hintName: String?,
        hintMime: String?,
        outResult: IntArray,
    ): Boolean

    private external fun nativeDetectFd(
        fd: Int,
        hintName: String?,
        hintMime: String?,
        outResult: IntArray,
    ): Boolean
}
