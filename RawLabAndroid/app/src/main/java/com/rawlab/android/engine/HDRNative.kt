package com.rawlab.android.engine

import android.graphics.Bitmap
import android.hardware.HardwareBuffer
import com.rawlab.android.format.OutputSharpening
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.photo.HDRSourceInfo
import com.rawlab.android.settings.CaptureSharpeningSettings
import com.rawlab.android.settings.HDRCameraDevelopmentSettings
import com.rawlab.android.settings.HDRSettings
import com.rawlab.android.settings.ProcessingIdentity
import java.io.File
import java.lang.ref.PhantomReference
import java.lang.ref.ReferenceQueue
import java.util.concurrent.ConcurrentHashMap

internal fun interface HDRProgressListener {
    fun onProgress(permille: Int)
}

internal fun clampCameraRawProcessingVersion(processingVersion: Int): Int =
    processingVersion.coerceIn(1, ProcessingIdentity.MAX_SUPPORTED_VERSION)

internal object NativeHDRBridge {
    init { System.loadLibrary("rawlab-jni") }

    fun probe(file: File): HDRSourceInfo? = nativeProbe(file.absolutePath)
    fun probeLook(file: File): String = nativeProbeLook(file.absolutePath)
    fun probeCameraProfile(file: File): String = nativeProbeCameraProfile(file.absolutePath)
    fun probeCameraRaw(file: File, processingVersion: Int = 3): HDRSourceInfo? =
        nativeProbeCameraRaw(file.absolutePath, clampCameraRawProcessingVersion(processingVersion))?.copy(
            cameraStamp = HDRSourceInfo.CameraStamp(file.length(), file.lastModified()),
        )

    fun probeSource(file: File, raw: Boolean, processingVersion: Int = 3): HDRSourceInfo? = if (raw) {
        probeCameraRaw(file, processingVersion)
    } else if (HDRSourceInfo.mayContainGainMap(file)) {
        probe(file)
    } else {
        null
    }

    fun cameraFraming(file: File, info: HDRSourceInfo, processingVersion: Int): HDRSourceInfo {
        val effectiveVersion = clampCameraRawProcessingVersion(processingVersion)
        if (!info.isCameraRaw || info.isProRAW || info.cameraProcessingVersion == effectiveVersion) return info
        val result = requireNotNull(probeCameraRaw(file, effectiveVersion)) { "Camera RAW is unavailable" }
        require(!result.isProRAW && (info.cameraStamp == null || result.cameraStamp == info.cameraStamp)) { "HDR source changed" }
        return result
    }

    fun geometrySize(info: HDRSourceInfo, geometry: GeometrySettings): IntArray = geometrySize(
        if (info.orientation >= 5) info.height else info.width,
        if (info.orientation >= 5) info.width else info.height,
        geometry,
    )

    fun geometrySize(width: Int, height: Int, geometry: GeometrySettings): IntArray =
        nativeGeometry(width, height, HDRSettings(geometry = geometry).toHdrSessionStateJson())

    fun decode(file: File, info: HDRSourceInfo, edge: Int, session: Long = 0L, cancellationGeneration: Long = -1L,
        progress: HDRProgressListener? = null): NativeHDRImage {
        MemoryHintBridge.refreshBeforeWork(force = true)
        if (edge == 0) HDRSourceCache.clear()
        val handle = nativeDecode(session, file.absolutePath, edge, cancellationGeneration, progress)
        if (handle == 0L) error("HDR decode returned an empty owner")
        try {
            require(nativeFingerprint(handle).contentEquals(info.fingerprint)) { "HDR source changed" }
            return NativeHDRImage(handle, info, checkNotNull(nativeMetadata(handle)))
        } catch (error: Throwable) {
            nativeRelease(handle)
            throw error
        }
    }

    private fun wrapRoiPair(info: HDRSourceInfo, pair: NativeHDRRoiPair): NativeHDRRoiImage {
        if (pair.handle == 0L) error("HDR ROI render returned an empty owner")
        try {
            val bounds = pair.bounds
            require(bounds.fullWidth > 0 && bounds.fullHeight > 0 && bounds.x1 > bounds.x0 && bounds.y1 > bounds.y0) {
                "Invalid HDR ROI bounds"
            }
            return NativeHDRRoiImage(
                NativeHDRImage(pair.handle, info, checkNotNull(nativeMetadata(pair.handle))),
                bounds,
            )
        } catch (error: Throwable) {
            nativeRelease(pair.handle)
            throw error
        }
    }

    fun decodeCameraRaw(processor: Long, file: File, info: HDRSourceInfo, edge: Int,
        cancellationGeneration: Long = -1L, camera: HDRCameraDevelopmentSettings = HDRCameraDevelopmentSettings(),
        profileDirectory: File? = null, progress: HDRProgressListener? = null,
        rawDetail: Boolean = true, captureSharpening: CaptureSharpeningSettings? = null): NativeHDRImage {
        require(info.isCameraRaw) { "Camera RAW HDR decode requires a camera RAW source" }
        require(!info.isProRAW || camera.isDefault) { "Camera development requires an ordinary Bayer RAW" }
        require(edge in 0..65535)
        MemoryHintBridge.refreshBeforeWork(force = true)
        if (edge == 0) HDRSourceCache.clear()
        val editStateJson = if (info.isProRAW) null else camera.toCameraDevelopmentJson(
            processingVersion = info.cameraProcessingVersion,
            profileDirectory = profileDirectory,
            rawDetail = rawDetail,
            captureSharpening = captureSharpening,
        )
        val handle = nativeDecodeCameraRaw(processor, file.absolutePath, edge, cancellationGeneration,
            info.isProRAW, requireNotNull(file.parentFile).absolutePath, editStateJson, progress)
        if (handle == 0L) error("Camera RAW HDR decode returned an empty owner")
        try {
            info.cameraStamp?.let { expected ->
                require(expected == HDRSourceInfo.CameraStamp(file.length(), file.lastModified())) { "HDR source changed" }
            }
            return NativeHDRImage(handle, info, checkNotNull(nativeMetadata(handle)))
        } catch (error: Throwable) {
            nativeRelease(handle)
            throw error
        }
    }

    fun render(session: Long, source: NativeHDRImage, settings: HDRSettings, edge: Int, cancellationGeneration: Long,
        lookDirectory: File?, progress: HDRProgressListener? = null,
        outputSharpening: OutputSharpening = OutputSharpening.OFF): NativeHDRImage {
        require(settings.cameraSettings.isDefault || source.sourceInfo.isCameraRaw && !source.sourceInfo.isProRAW)
        MemoryHintBridge.refreshBeforeWork(force = false)
        val json = settings.toHdrSessionStateJson(lookDirectory = lookDirectory, outputSharpening = outputSharpening)
        val handle = nativeRender(session, source.handle, json, edge, cancellationGeneration, progress)
        if (handle == 0L) error("HDR render returned an empty owner")
        try {
            return NativeHDRImage(handle, source.sourceInfo, checkNotNull(nativeMetadata(handle)))
        } catch (error: Throwable) {
            nativeRelease(handle)
            throw error
        }
    }

    fun renderCommitted(session: Long, source: NativeHDRImage, edge: Int, cancellationGeneration: Long,
        progress: HDRProgressListener? = null): NativeHDRImage {
        MemoryHintBridge.refreshBeforeWork(force = false)
        val handle = nativeRenderCommitted(session, source.handle, edge, cancellationGeneration, progress)
        if (handle == 0L) error("HDR render returned an empty owner")
        try {
            return NativeHDRImage(handle, source.sourceInfo, checkNotNull(nativeMetadata(handle)))
        } catch (error: Throwable) {
            nativeRelease(handle)
            throw error
        }
    }

    fun renderRoi(session: Long, source: NativeHDRImage, settings: HDRSettings,
        x0: Float, y0: Float, x1: Float, y1: Float, maxOutputLongEdge: Int, baseContentHeadroom: Float,
        cancellationGeneration: Long, lookDirectory: File?): NativeHDRRoiImage {
        require(settings.cameraSettings.isDefault || source.sourceInfo.isCameraRaw && !source.sourceInfo.isProRAW)
        MemoryHintBridge.refreshBeforeWork(force = false)
        val clampedEdge = maxOutputLongEdge.coerceIn(1, 1280)
        val json = settings.toHdrSessionStateJson(lookDirectory = lookDirectory)
        val pair = checkNotNull(nativeRenderRoi(session, source.handle, json, clampedEdge,
            x0, y0, x1, y1, clampedEdge, baseContentHeadroom, cancellationGeneration))
        return wrapRoiPair(source.sourceInfo, pair)
    }

    fun renderRoiCommitted(session: Long, source: NativeHDRImage,
        x0: Float, y0: Float, x1: Float, y1: Float, maxOutputLongEdge: Int, baseContentHeadroom: Float,
        cancellationGeneration: Long): NativeHDRRoiImage {
        MemoryHintBridge.refreshBeforeWork(force = false)
        val clampedEdge = maxOutputLongEdge.coerceIn(1, 1280)
        val pair = checkNotNull(nativeRenderRoiCommitted(session, source.handle, clampedEdge,
            x0, y0, x1, y1, clampedEdge, baseContentHeadroom, cancellationGeneration))
        return wrapRoiPair(source.sourceInfo, pair)
    }

    fun renderCameraRawRoi(session: Long, file: File, info: HDRSourceInfo, settings: HDRSettings,
        x0: Float, y0: Float, x1: Float, y1: Float, maxOutputLongEdge: Int, baseContentHeadroom: Float,
        cancellationGeneration: Long, lookDirectory: File?, profileDirectory: File?,
        rawDetail: Boolean = true, captureSharpening: CaptureSharpeningSettings? = null): NativeHDRRoiImage {
        require(info.isCameraRaw && !info.isProRAW) { "Camera RAW HDR ROI requires a Bayer RAW source" }
        MemoryHintBridge.refreshBeforeWork(force = false)
        val clampedEdge = maxOutputLongEdge.coerceIn(1, 1280)
        val json = settings.toHdrSessionStateJson(
            lookDirectory = lookDirectory,
            camera = settings.cameraSettings,
            profileDirectory = profileDirectory,
            cameraProcessingVersion = info.cameraProcessingVersion,
            cameraRawDetail = rawDetail,
            cameraCaptureSharpening = captureSharpening,
        )
        val pair = checkNotNull(nativeRenderCameraRawRoi(session, file.absolutePath, json, clampedEdge,
            x0, y0, x1, y1, clampedEdge, baseContentHeadroom, cancellationGeneration))
        try {
            info.cameraStamp?.let { expected ->
                require(expected == HDRSourceInfo.CameraStamp(file.length(), file.lastModified())) { "HDR source changed" }
            }
            return wrapRoiPair(info, pair)
        } catch (error: Throwable) {
            if (pair.handle != 0L) nativeRelease(pair.handle)
            throw error
        }
    }

    fun renderCameraRawRoiCommitted(session: Long, file: File, info: HDRSourceInfo,
        x0: Float, y0: Float, x1: Float, y1: Float, maxOutputLongEdge: Int, baseContentHeadroom: Float,
        cancellationGeneration: Long): NativeHDRRoiImage {
        require(info.isCameraRaw && !info.isProRAW) { "Camera RAW HDR ROI requires a Bayer RAW source" }
        MemoryHintBridge.refreshBeforeWork(force = false)
        val clampedEdge = maxOutputLongEdge.coerceIn(1, 1280)
        val pair = checkNotNull(nativeRenderCameraRawRoiCommitted(session, file.absolutePath, clampedEdge,
            x0, y0, x1, y1, clampedEdge, baseContentHeadroom, cancellationGeneration))
        try {
            info.cameraStamp?.let { expected ->
                require(expected == HDRSourceInfo.CameraStamp(file.length(), file.lastModified())) { "HDR source changed" }
            }
            return wrapRoiPair(info, pair)
        } catch (error: Throwable) {
            if (pair.handle != 0L) nativeRelease(pair.handle)
            throw error
        }
    }

    fun renderFileRoi(session: Long, file: File, info: HDRSourceInfo, settings: HDRSettings,
        x0: Float, y0: Float, x1: Float, y1: Float, maxOutputLongEdge: Int, baseContentHeadroom: Float,
        cancellationGeneration: Long, lookDirectory: File?): NativeHDRRoiImage {
        require(!info.isCameraRaw) { "File HDR ROI requires a gain-map file source" }
        MemoryHintBridge.refreshBeforeWork(force = false)
        val clampedEdge = maxOutputLongEdge.coerceIn(1, 1280)
        val json = settings.toHdrSessionStateJson(lookDirectory = lookDirectory)
        val pair = checkNotNull(nativeRenderFileRoi(session, file.absolutePath, info.fingerprint, json,
            clampedEdge, x0, y0, x1, y1, clampedEdge, baseContentHeadroom, cancellationGeneration))
        return wrapRoiPair(info, pair)
    }

    fun renderFileRoiCommitted(session: Long, file: File, info: HDRSourceInfo,
        x0: Float, y0: Float, x1: Float, y1: Float, maxOutputLongEdge: Int, baseContentHeadroom: Float,
        cancellationGeneration: Long): NativeHDRRoiImage {
        require(!info.isCameraRaw) { "File HDR ROI requires a gain-map file source" }
        MemoryHintBridge.refreshBeforeWork(force = false)
        val clampedEdge = maxOutputLongEdge.coerceIn(1, 1280)
        val pair = checkNotNull(nativeRenderFileRoiCommitted(session, file.absolutePath, info.fingerprint,
            clampedEdge, x0, y0, x1, y1, clampedEdge, baseContentHeadroom, cancellationGeneration))
        return wrapRoiPair(info, pair)
    }

    fun clearSessionCache(session: Long) = nativeClearHdrSessionCache(session)

    fun plane(pair: NativeHDRImage, hdr: Boolean): FloatArray = nativePlane(pair.handle, hdr)
    fun retain(pair: NativeHDRImage): NativeHDRPairRef {
        val retainedHandle = nativeRetain(pair.handle)
        try {
            return NativeHDRPairRef.create(retainedHandle, pair.width, pair.height)
        } catch (error: Throwable) {
            nativeRelease(retainedHandle)
            throw error
        }
    }
    fun analyzeLuminance(values: FloatArray, width: Int, height: Int, stride: Int, bins: IntArray, peak: FloatArray): Int =
        nativeAnalyzeLuminance(values, width, height, stride, bins, peak)
    fun analyzeLuminance(pair: NativeHDRImage, bins: IntArray, peak: FloatArray): Int =
        nativeAnalyzePairLuminance(pair.handle, bins, peak)

    fun displayPairBitmap(
        pairHandle: Long,
        displayHeadroom: Float,
        contentHeadroom: Float,
        flags: Int,
        bitmap: Bitmap,
        checkCancellation: Runnable? = null,
    ): Boolean = nativeDisplayPairBitmap(pairHandle, displayHeadroom, contentHeadroom, flags, bitmap, checkCancellation)

    fun displayPairHardwareBuffer(
        pairHandle: Long,
        displayHeadroom: Float,
        contentHeadroom: Float,
        flags: Int,
        checkCancellation: Runnable? = null,
    ): HardwareBuffer? {
        MemoryHintBridge.refreshBeforeWork(force = false)
        return nativeRenderHdrHardwareBuffer(pairHandle, displayHeadroom, contentHeadroom, flags, checkCancellation)
    }

    fun displayFloatBitmap(
        hdr: FloatArray,
        sdr: FloatArray,
        width: Int,
        height: Int,
        displayHeadroom: Float,
        contentHeadroom: Float,
        flags: Int,
        bitmap: Bitmap,
        checkCancellation: Runnable? = null,
    ): Boolean = nativeDisplayFloatBitmap(hdr, sdr, width, height, displayHeadroom, contentHeadroom, flags, bitmap, checkCancellation)
    fun estimateAutoExposure(session: Long, source: NativeHDRImage, settings: HDRSettings, cancellationGeneration: Long): Float =
        nativeEstimateAutoExposure(session, source.handle, settings.temperature, settings.tint, cancellationGeneration)

    fun sampleHsl(session: Long, source: NativeHDRImage, settings: HDRSettings, edge: Int,
        sourceRevision: Long, requestRevision: Long, x: Float, y: Float, cancellationGeneration: Long,
        lookDirectory: File?): NativeHslProbeResult = checkNotNull(
        nativeSampleHsl(session, source.handle, settings.toHdrSessionStateJson(lookDirectory = lookDirectory),
            edge, sourceRevision, requestRevision, x, y, cancellationGeneration),
    )

    fun sampleHslCommitted(session: Long, source: NativeHDRImage, edge: Int,
        sourceRevision: Long, requestRevision: Long, x: Float, y: Float, cancellationGeneration: Long): NativeHslProbeResult =
        checkNotNull(
            nativeSampleHslCommitted(session, source.handle, edge, sourceRevision, requestRevision, x, y, cancellationGeneration),
        )

    fun sdrBitmap(pair: NativeHDRImage, bitmap: Bitmap) = nativeSdrBitmap(pair.handle, bitmap)
    fun release(pair: Long) = nativeRelease(pair)
    private fun privacyFlags(includeLocation: Boolean, includeSerialNumbers: Boolean): Int =
        (if (includeLocation) 1 else 0) or (if (includeSerialNumbers) 2 else 0)

    fun exportJpeg(pair: NativeHDRImage, source: File?, output: File, baseColor: Int = 2,
        session: Long = 0L, cancellationGeneration: Long = -1L, progress: HDRProgressListener? = null,
        includeLocation: Boolean = false, includeSerialNumbers: Boolean = false,
        jpegQuality: Int = com.rawlab.android.format.ExportJpegQuality.DEFAULT) {
        MemoryHintBridge.refreshBeforeWork(force = true)
        nativeExportJpeg(pair.handle, session, source?.absolutePath, output.absolutePath, baseColor,
            cancellationGeneration, progress, privacyFlags(includeLocation, includeSerialNumbers),
            com.rawlab.android.format.ExportJpegQuality.clamped(jpegQuality))
    }

    fun exportSdr(pair: NativeHDRImage, source: File?, output: File, format: Int,
        session: Long = 0L, cancellationGeneration: Long = -1L, progress: HDRProgressListener? = null,
        includeLocation: Boolean = false, includeSerialNumbers: Boolean = false,
        jpegQuality: Int = com.rawlab.android.format.ExportJpegQuality.DEFAULT) {
        MemoryHintBridge.refreshBeforeWork(force = true)
        nativeExportSdr(pair.handle, session, source?.absolutePath, output.absolutePath, format,
            cancellationGeneration, progress, privacyFlags(includeLocation, includeSerialNumbers),
            com.rawlab.android.format.ExportJpegQuality.clamped(jpegQuality))
    }

    private const val SHA256_DIGEST_BYTES = 32
    private fun emptyDigestPlaceholder(): ByteArray = ByteArray(SHA256_DIGEST_BYTES)

    fun exportProRAW(processor: Long, file: File, info: HDRSourceInfo, settings: HDRSettings,
        output: File, keepHDR: Boolean, edge: Int, cancellationGeneration: Long, lookDirectory: File?,
        progress: HDRProgressListener? = null, outputSharpening: OutputSharpening = OutputSharpening.OFF,
        jpegQuality: Int = com.rawlab.android.format.ExportJpegQuality.DEFAULT,
        includeLocation: Boolean = false, includeSerialNumbers: Boolean = false) {
        require(info.isProRAW && edge in 0..65535 && settings.cameraSettings.isDefault)
        info.cameraStamp?.let { require(it == HDRSourceInfo.CameraStamp(file.length(), file.lastModified())) { "HDR source changed" } }
        MemoryHintBridge.refreshBeforeWork(force = true)
        HDRSourceCache.clear()
        val json = settings.toHdrSessionStateJson(lookDirectory = lookDirectory, outputSharpening = outputSharpening)
        nativeExportProRAW(processor, file.absolutePath, json, edge, keepHDR, emptyDigestPlaceholder(),
            requireNotNull(output.parentFile).absolutePath, output.absolutePath, cancellationGeneration, progress,
            privacyFlags(includeLocation, includeSerialNumbers),
            com.rawlab.android.format.ExportJpegQuality.clamped(jpegQuality))
    }

    fun exportRasterStream(processor: Long, file: File, info: HDRSourceInfo, settings: HDRSettings,
        output: File, keepHDR: Boolean, edge: Int, cancellationGeneration: Long, lookDirectory: File?,
        progress: HDRProgressListener? = null, outputSharpening: OutputSharpening = OutputSharpening.OFF,
        jpegQuality: Int = com.rawlab.android.format.ExportJpegQuality.DEFAULT,
        includeLocation: Boolean = false, includeSerialNumbers: Boolean = false) {
        require(!info.isCameraRaw && !info.isProRAW && edge in 0..65535)
        MemoryHintBridge.refreshBeforeWork(force = true)
        HDRSourceCache.clear()
        val json = settings.toHdrSessionStateJson(lookDirectory = lookDirectory, outputSharpening = outputSharpening)
        val fingerprint = info.fingerprint.takeIf { it.size == SHA256_DIGEST_BYTES } ?: emptyDigestPlaceholder()
        nativeExportRasterStream(processor, file.absolutePath, json, edge, keepHDR, fingerprint,
            requireNotNull(output.parentFile).absolutePath, output.absolutePath, cancellationGeneration, progress,
            privacyFlags(includeLocation, includeSerialNumbers),
            com.rawlab.android.format.ExportJpegQuality.clamped(jpegQuality))
    }

    @JvmStatic
    private external fun nativeProbe(path: String): HDRSourceInfo?
    @JvmStatic
    private external fun nativeProbeLook(path: String): String
    @JvmStatic
    private external fun nativeProbeCameraProfile(path: String): String
    @JvmStatic
    private external fun nativeProbeCameraRaw(path: String, processingVersion: Int): HDRSourceInfo?
    @JvmStatic
    private external fun nativeGeometry(width: Int, height: Int, editStateJson: String): IntArray
    @JvmStatic
    private external fun nativeDecode(session: Long, path: String, longEdge: Int, cancellationGeneration: Long,
        progress: HDRProgressListener?): Long
    @JvmStatic
    private external fun nativeDecodeCameraRaw(session: Long, path: String, longEdge: Int, cancellationGeneration: Long,
        proRAW: Boolean, temporaryRoot: String, editStateJson: String?, progress: HDRProgressListener?): Long
    @JvmStatic
    private external fun nativeExportProRAW(session: Long, path: String, editStateJson: String, edge: Int,
        keepHDR: Boolean, fingerprint: ByteArray, temporaryRoot: String, output: String,
        cancellationGeneration: Long, progress: HDRProgressListener?, metadataPrivacyFlags: Int, jpegQuality: Int)
    @JvmStatic
    private external fun nativeExportRasterStream(session: Long, path: String, editStateJson: String, edge: Int,
        keepHDR: Boolean, fingerprint: ByteArray, temporaryRoot: String, output: String,
        cancellationGeneration: Long, progress: HDRProgressListener?, metadataPrivacyFlags: Int, jpegQuality: Int)
    @JvmStatic
    private external fun nativeRender(session: Long, source: Long, editStateJson: String, edge: Int,
        cancellationGeneration: Long, progress: HDRProgressListener?): Long
    @JvmStatic
    private external fun nativeRenderRoi(session: Long, source: Long, editStateJson: String, edge: Int,
        x0: Float, y0: Float, x1: Float, y1: Float, maxOutputLongEdge: Int, baseContentHeadroom: Float,
        cancellationGeneration: Long): NativeHDRRoiPair?
    @JvmStatic
    private external fun nativeRenderCameraRawRoi(session: Long, path: String, editStateJson: String, edge: Int,
        x0: Float, y0: Float, x1: Float, y1: Float, maxOutputLongEdge: Int, baseContentHeadroom: Float,
        cancellationGeneration: Long): NativeHDRRoiPair?
    @JvmStatic
    private external fun nativeRenderFileRoi(session: Long, path: String, expectedFingerprint: ByteArray,
        editStateJson: String, edge: Int, x0: Float, y0: Float, x1: Float, y1: Float,
        maxOutputLongEdge: Int, baseContentHeadroom: Float, cancellationGeneration: Long): NativeHDRRoiPair?
    @JvmStatic
    private external fun nativeClearHdrSessionCache(session: Long)
    @JvmStatic
    private external fun nativeEstimateAutoExposure(session: Long, source: Long, temperature: Float, tint: Float,
        cancellationGeneration: Long): Float
    @JvmStatic
    private external fun nativeSampleHsl(session: Long, source: Long, editStateJson: String, edge: Int,
        sourceRevision: Long, requestRevision: Long, x: Float, y: Float, cancellationGeneration: Long): NativeHslProbeResult?
    @JvmStatic
    private external fun nativeGeometryCommitted(sessionId: Long, width: Int, height: Int): IntArray
    @JvmStatic
    private external fun nativeDecodeCameraRawCommitted(sessionId: Long, path: String, longEdge: Int,
        cancellationGeneration: Long, progress: HDRProgressListener?): Long
    @JvmStatic
    private external fun nativeRenderCommitted(sessionId: Long, sourceId: Long, edge: Int,
        cancellationGeneration: Long, progress: HDRProgressListener?): Long
    @JvmStatic
    private external fun nativeRenderRoiCommitted(sessionId: Long, sourceId: Long, edge: Int,
        x0: Float, y0: Float, x1: Float, y1: Float, maxOutputLongEdge: Int, baseContentHeadroom: Float,
        cancellationGeneration: Long): NativeHDRRoiPair?
    @JvmStatic
    private external fun nativeRenderCameraRawRoiCommitted(sessionId: Long, path: String, edge: Int,
        x0: Float, y0: Float, x1: Float, y1: Float, maxOutputLongEdge: Int, baseContentHeadroom: Float,
        cancellationGeneration: Long): NativeHDRRoiPair?
    @JvmStatic
    private external fun nativeRenderFileRoiCommitted(sessionId: Long, path: String, expectedFingerprint: ByteArray,
        edge: Int, x0: Float, y0: Float, x1: Float, y1: Float, maxOutputLongEdge: Int, baseContentHeadroom: Float,
        cancellationGeneration: Long): NativeHDRRoiPair?
    @JvmStatic
    private external fun nativeRoiSourceBoundsCommitted(sessionId: Long, fullSourceWidth: Int, fullSourceHeight: Int,
        edge: Int, x0: Float, y0: Float, x1: Float, y1: Float, maxOutputLongEdge: Int,
        baseContentHeadroom: Float): NativeRoiBounds?
    @JvmStatic
    private external fun nativeSampleHslCommitted(sessionId: Long, sourceId: Long, edge: Int,
        sourceRevision: Long, requestRevision: Long, x: Float, y: Float,
        cancellationGeneration: Long): NativeHslProbeResult?
    @JvmStatic
    private external fun nativeMetadata(pair: Long): NativeHDRPairInfo?
    @JvmStatic
    private external fun nativeFingerprint(pair: Long): ByteArray
    @JvmStatic
    private external fun nativePlane(pair: Long, hdr: Boolean): FloatArray
    @JvmStatic
    private external fun nativeRetain(pair: Long): Long
    @JvmStatic
    private external fun nativeAnalyzeLuminance(values: FloatArray, width: Int, height: Int, stride: Int,
        bins: IntArray, peak: FloatArray): Int
    @JvmStatic
    private external fun nativeAnalyzePairLuminance(pair: Long, bins: IntArray, peak: FloatArray): Int
    @JvmStatic
    private external fun nativeDisplayPairBitmap(pair: Long, displayHeadroom: Float, contentHeadroom: Float,
        flags: Int, bitmap: Bitmap, cancelCallback: Runnable?): Boolean
    @JvmStatic
    private external fun nativeDisplayPairHardwareBuffer(pair: Long, displayHeadroom: Float, contentHeadroom: Float,
        flags: Int, cancelCallback: Runnable?): HardwareBuffer?
    @JvmStatic
    private external fun nativeRenderHdrHardwareBuffer(pair: Long, displayHeadroom: Float, contentHeadroom: Float,
        flags: Int, cancelCallback: Runnable?): HardwareBuffer?
    @JvmStatic
    private external fun nativeDisplayFloatBitmap(hdr: FloatArray, sdr: FloatArray, width: Int, height: Int,
        displayHeadroom: Float, contentHeadroom: Float, flags: Int, bitmap: Bitmap, cancelCallback: Runnable?): Boolean
    @JvmStatic
    private external fun nativeSdrBitmap(pair: Long, bitmap: Bitmap)
    @JvmStatic
    private external fun nativeRelease(pair: Long)
    @JvmStatic
    private external fun nativeExportJpeg(pair: Long, session: Long, source: String?, output: String, baseColor: Int,
        cancellationGeneration: Long, progress: HDRProgressListener?, metadataPrivacyFlags: Int, jpegQuality: Int)
    @JvmStatic
    private external fun nativeExportSdr(pair: Long, session: Long, source: String?, output: String, format: Int,
        cancellationGeneration: Long, progress: HDRProgressListener?, metadataPrivacyFlags: Int, jpegQuality: Int)
}

internal class NativeHDRImage internal constructor(
    internal val handle: Long,
    val sourceInfo: HDRSourceInfo,
    metadata: NativeHDRPairInfo,
) : AutoCloseable {
    val width = metadata.width
    val height = metadata.height
    val nativeWidth = metadata.nativeWidth
    val nativeHeight = metadata.nativeHeight
    val outputNativeWidth = metadata.outputNativeWidth
    val outputNativeHeight = metadata.outputNativeHeight
    val contentHeadroom = metadata.contentHeadroom
    val sourceHeadroom = metadata.sourceHeadroom
    @Volatile private var closed = false

    fun hdrPlane(): FloatArray { check(!closed); return NativeHDRBridge.plane(this, true) }
    fun sdrPlane(): FloatArray { check(!closed); return NativeHDRBridge.plane(this, false) }

    fun snapshot(headroomOverride: Float = 0f): com.rawlab.android.editor.render.HDRPreviewFrame {
        check(!closed)
        val resolvedHeadroom = if (headroomOverride.isFinite() && headroomOverride > 1f) headroomOverride else contentHeadroom
        val measured = HDRStatistics.analyze(this)
        val statistics = if (headroomOverride.isFinite() && headroomOverride > 1f) {
            measured.copy(headroom = headroomOverride)
        } else {
            measured
        }
        val pairRef = NativeHDRBridge.retain(this)
        return com.rawlab.android.editor.render.HDRPreviewFrame(
            width = width,
            height = height,
            hdr = null,
            sdr = null,
            contentHeadroom = resolvedHeadroom,
            sourceHeadroom = sourceHeadroom,
            nativeWidth = outputNativeWidth,
            nativeHeight = outputNativeHeight,
            statistics = statistics,
            nativePair = pairRef,
        )
    }

    fun sdrBitmap(): Bitmap {
        check(!closed)
        val bitmap = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888)
        try {
            NativeHDRBridge.sdrBitmap(this, bitmap)
            return bitmap
        } catch (error: Throwable) {
            bitmap.recycle()
            throw error
        }
    }

    override fun close() {
        if (!closed) {
            closed = true
            NativeHDRBridge.release(handle)
        }
    }
}

internal class NativeHDRRoiImage(
    val image: NativeHDRImage,
    val bounds: NativeRoiBounds,
) : AutoCloseable {
    override fun close() = image.close()
}

internal class NativeHDRPairRef private constructor(
    private val state: State,
    val width: Int,
    val height: Int,
) {
    val byteCount: Long = width.toLong() * height.toLong() * 3L * Float.SIZE_BYTES * 2L

    private class State(val handle: Long) {
        val lock = Any()
        var activeUsers = 0
        var closed = false
        var released = false

        fun releaseWhenIdle() {
            val shouldRelease = synchronized(lock) {
                closed = true
                if (activeUsers == 0 && !released) {
                    released = true
                    true
                } else {
                    false
                }
            }
            if (shouldRelease) {
                NativeHDRBridge.release(handle)
            }
        }
    }

    private class PairPhantomRef(
        referent: NativeHDRPairRef,
        val state: State,
    ) : PhantomReference<NativeHDRPairRef>(referent, queue)

    inline fun <T> withHandle(block: (Long) -> T): T {
        val handle = acquireHandle()
        try {
            return block(handle)
        } finally {
            releaseHandle()
        }
    }

    @PublishedApi
    internal fun acquireHandle(): Long {
        synchronized(state.lock) {
            check(!state.closed && !state.released) { "HDR pair reference is closed" }
            state.activeUsers++
            return state.handle
        }
    }

    @PublishedApi
    internal fun releaseHandle() {
        val shouldRelease = synchronized(state.lock) {
            state.activeUsers--
            if (state.closed && state.activeUsers == 0 && !state.released) {
                state.released = true
                true
            } else {
                false
            }
        }
        if (shouldRelease) {
            NativeHDRBridge.release(state.handle)
        }
    }

    companion object {
        private val queue = ReferenceQueue<NativeHDRPairRef>()
        private val activeRefs = ConcurrentHashMap.newKeySet<PairPhantomRef>()

        init {
            Thread({
                while (true) {
                    try {
                        val ref = queue.remove() as PairPhantomRef
                        activeRefs.remove(ref)
                        ref.clear()
                        ref.state.releaseWhenIdle()
                    } catch (_: InterruptedException) {
                    }
                }
            }, "RawLab-HDRPairReaper").apply {
                isDaemon = true
                start()
            }
        }

        fun create(handle: Long, width: Int, height: Int): NativeHDRPairRef {
            val state = State(handle)
            val owner = NativeHDRPairRef(state, width, height)
            activeRefs.add(PairPhantomRef(owner, state))
            return owner
        }
    }
}
