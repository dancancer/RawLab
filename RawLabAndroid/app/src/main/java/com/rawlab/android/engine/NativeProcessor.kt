package com.rawlab.android.engine

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.ColorSpace
import android.graphics.Matrix
import android.hardware.HardwareBuffer
import android.os.Build
import androidx.exifinterface.media.ExifInterface
import java.io.ByteArrayInputStream
import com.rawlab.android.R
import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.ExportJpegQuality
import com.rawlab.android.format.ExportMetadata
import com.rawlab.android.format.ExportSize
import com.rawlab.android.format.JpegSizeEstimate
import com.rawlab.android.format.OutputSharpening
import com.rawlab.android.format.PhotoFiles
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.format.TiffCompression
import com.rawlab.android.i18n.AppStrings
import com.rawlab.android.looks.DcpCompilationException
import com.rawlab.android.looks.DcpFailureReason
import com.rawlab.android.raster.DecodedRaster
import com.rawlab.android.raster.RasterImageDecoder
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.HDRSettings
import com.rawlab.android.settings.HslTargetAvailability
import com.rawlab.android.settings.HslTargetRevision
import com.rawlab.android.settings.HslTargetSample
import com.rawlab.android.settings.LensSettings
import com.rawlab.android.settings.ProcessingMigrationOutcome
import com.rawlab.android.settings.X3fMode
import com.rawlab.android.settings.requireProRAWDecoder
import java.io.File
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.util.Locale
import java.util.UUID
import java.util.concurrent.CancellationException

enum class LookFormat(val extension: String) {
    UNKNOWN(""), CUBE("cube"), RLOOK("rlook"), VLT("vlt");

    companion object {
        fun fromExtension(extension: String): LookFormat = when (extension.lowercase(Locale.ROOT)) {
            "cube" -> CUBE
            "rlook" -> RLOOK
            "vlt" -> VLT
            else -> UNKNOWN
        }
    }
}

data class LookValidation(val format: LookFormat, val version: Int, val colorState: Int = 5)
class LUTColorContractException(val reason: Int) : IllegalArgumentException("LUT color contract requires attention")
class XmpNativeException(val status: Int, val errorJson: String, message: String) : IOException(message)
class XmpNativeConversionResult(val cubeBytes: ByteArray, val reportJson: String)

class NativeProcessingException @JvmOverloads constructor(
    val status: Int,
    message: String,
    val unsupportedReason: Int = UNSUPPORTED_NONE,
) : IOException(
    when {
        status == UNSUPPORTED && unsupportedReason == UNSUPPORTED_FORCE_GPU && AppStrings.isInitialized() ->
            AppStrings.text(R.string.force_gpu_unsupported)
        status == LICENSE_REQUIRED && AppStrings.isInitialized() ->
            AppStrings.text(R.string.analog_export_license_required)
        else -> message
    },
) {
    val isForceGpuUnsupported: Boolean
        get() = status == UNSUPPORTED && unsupportedReason == UNSUPPORTED_FORCE_GPU

    val isAnalogLicenseRequired: Boolean
        get() = status == LICENSE_REQUIRED

    companion object {
        const val INVALID_ARGUMENT = 1
        const val UNSUPPORTED = 2
        const val IO_ERROR = 3
        const val OUTPUT_IO_ERROR = 6
        const val CANCELLED = 7
        const val LICENSE_REQUIRED = 9
        const val UNSUPPORTED_NONE = 0
        const val UNSUPPORTED_FORCE_GPU = 1
    }
}

class NativeFrame(
    val width: Int,
    val height: Int,
    private val backingBitmap: Bitmap,
    val temperature: Float,
    val tint: Float,
    val backend: Int,
    histogram: IntArray? = null,
) {
    val histogram: RgbHistogram? = RgbHistogram.fromNative(width, height, histogram)
    var lens: LensInfo? = null
        internal set
    var geometryWidth: Int = width
        internal set
    var geometryHeight: Int = height
        internal set
    var supportsRawDetail: Boolean = false
        internal set
    var captureSharpeningReport: com.rawlab.android.settings.CaptureSharpeningReport? = null
        internal set
    fun bitmap(): Bitmap = backingBitmap
    val pixels: ByteArray by lazy(LazyThreadSafetyMode.NONE) {
        val readable = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && backingBitmap.config == Bitmap.Config.HARDWARE) {
            backingBitmap.copy(Bitmap.Config.ARGB_8888, false)
        } else {
            backingBitmap
        }
        try {
            ByteArray(width * height * 4).also { out ->
                readable.copyPixelsToBuffer(ByteBuffer.wrap(out))
            }
        } finally {
            if (readable !== backingBitmap) readable.recycle()
        }
    }

    internal companion object {
        @JvmStatic
        fun allocateBitmap(width: Int, height: Int, reusable: Bitmap? = null): Bitmap {
            if (reusable != null && reusable.isMutable && !reusable.isRecycled &&
                reusable.config == Bitmap.Config.ARGB_8888 &&
                reusable.width == width && reusable.height == height) {
                return reusable
            }
            return Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888)
        }
    }
}

class NativeProcessor(
    mode: Int = AUTO,
    lensDatabase: File? = null,
    private val inputProfileDirectory: File? = null,
) : AutoCloseable {
    @Volatile private var handle = nativeCreate(mode).also { check(it != 0L) }
    private var currentGpuMode = mode
    private val paramShadow: ParamsSessionShadow get() = ParamsBinarySessions.shadowFor(handle)
    private var catalogKey: Triple<String, Long, Long>? = null
    private var candidates: List<LensCandidate> = emptyList()
    private var rasterKey: Triple<String, Long, Long>? = null
    private var raster: DecodedRaster? = null
    private var rasterEdge = -1
    private var thumbnailRaster: DecodedRaster? = null
    private var thumbnailRasterEdge = -1
    private var rasterHDRSource: com.rawlab.android.photo.HDRSourceInfo? = null
    private var displayLensMetadata: DisplayLensMetadata? = null
    private data class SurfaceSizeKey(
        val path: String,
        val length: Long,
        val modified: Long,
        val edge: Int,
        val geometry: com.rawlab.android.geometry.GeometrySettings,
        val lens: LensSettings,
        val processing: com.rawlab.android.settings.ProcessingIdentity,
        val x3fMode: X3fMode,
    )
    private val surfaceSizeCache = HashMap<SurfaceSizeKey, Pair<Int, Int>>()

    init {
        try { if (lensDatabase != null) nativeSetLensDatabase(handle, lensDatabase.path) }
        catch (error: Throwable) { close(); throw error }
    }

    @Synchronized
    fun setGpuMode(mode: Int) {
        check(handle != 0L)
        require(mode in CPU..FORCE)
        nativeSetGpuMode(handle, mode)
        currentGpuMode = mode
    }

    internal fun awaitAnalogReadyIfNeeded() {
        AnalogBridge.awaitReady()
    }

    private fun resolveInputProfile(
        settings: EditSettings,
        isRaster: Boolean,
        isExport: Boolean,
    ): Pair<String?, Boolean> {
        if (isRaster || settings.isHDREditing || settings.processing.version != 4) return null to false
        val profile = settings.inputProfile ?: return null to false
        if (!profile.isValid) return null to false
        return when (profile.source) {
            com.rawlab.android.settings.CameraInputProfileSource.DNG_EMBEDDED -> null to true
            com.rawlab.android.settings.CameraInputProfileSource.DCP_FILE -> {
                val dir = inputProfileDirectory
                if (dir == null) {
                    if (isExport) {
                        throw NativeProcessingException(
                            NativeProcessingException.IO_ERROR,
                            CameraInputProfileStoreError.MissingProfile().fallbackMessage,
                        )
                    }
                    return null to false
                }
                try {
                    val file = CameraInputProfileStore.verifiedFile(profile, dir)
                    file.absolutePath to true
                } catch (e: CameraInputProfileStoreError) {
                    if (isExport) {
                        throw NativeProcessingException(
                            NativeProcessingException.IO_ERROR,
                            e.fallbackMessage,
                        )
                    }
                    null to false
                }
            }
        }
    }

    @Synchronized
    internal fun supportsFastFullResGpu(
        input: File,
        settings: EditSettings,
        lut: File? = null,
        nativeWidth: Int = 0,
        nativeHeight: Int = 0,
        maxPixels: Int = 0,
        inputKind: PhotoInputKind = PhotoFiles.classifyFile(input, input.name, null) ?: PhotoFiles.kind(input.name, null) ?: PhotoInputKind.RAW,
    ): Boolean {
        check(handle != 0L) { "Processor is closed" }
        MemoryHintBridge.refreshBeforeWork(force = false)
        awaitAnalogReadyIfNeeded()
        if (settings.isHDREditing || inputKind != PhotoInputKind.RAW) return false
        val effective = settings.effectiveFor(inputKind)
        val (ipPath, ipInclude) = resolveInputProfile(effective, isRaster = false, isExport = false)
        val json = effective.toSdrSessionStateJson(
            isRaster = false,
            lutPath = lut?.path,
            includeDenoise = true,
            inputProfilePath = ipPath,
            includeInputProfile = ipInclude,
        )
        paramShadow.reset()
        return nativeSupportsFastFullResGpu(
            handle,
            0,
            nativeWidth.coerceAtLeast(0),
            nativeHeight.coerceAtLeast(0),
            maxPixels.coerceAtLeast(0),
            input.path,
            json,
        )
    }

    internal fun applySdrParams(
        settings: EditSettings,
        isRaster: Boolean,
        lutPath: String?,
        includeDenoise: Boolean,
        outputSharpening: OutputSharpening = OutputSharpening.OFF,
        outputFormat: ExportFormat? = null,
        tiffCompression: TiffCompression = TiffCompression.DEFLATE,
        exportColorSpace: ExportColorSpace = ExportColorSpace.SRGB,
        interactive: Boolean,
        isExport: Boolean = false,
    ): String? {
        MemoryHintBridge.refreshBeforeWork(force = isExport)
        val (ipPath, ipInclude) = resolveInputProfile(settings, isRaster = isRaster, isExport = isExport)
        val canonical = ParamsCanonicalState.fromSdr(
            settings = settings,
            isRaster = isRaster,
            lutPath = lutPath,
            includeDenoise = includeDenoise,
            outputSharpening = outputSharpening,
            outputFormat = outputFormat,
            tiffCompression = tiffCompression,
            exportColorSpace = exportColorSpace,
            inputProfilePath = ipPath,
            includeInputProfile = ipInclude,
        )
        val hasAnalog = settings.opticalDiffusionJson != null || settings.filmEmulsionJson != null
        if (hasAnalog) {
            val json = settings.toSdrSessionStateJson(
                isRaster = isRaster,
                lutPath = lutPath,
                includeDenoise = includeDenoise,
                outputSharpening = outputSharpening,
                outputFormat = outputFormat,
                tiffCompression = tiffCompression,
                exportColorSpace = exportColorSpace,
                inputProfilePath = ipPath,
                includeInputProfile = ipInclude,
            )
            nativeApplyParamsJson(handle, json)
            paramShadow.reset()
            return ipPath
        }
        paramShadow.apply(
            next = canonical,
            interactive = interactive,
            applyJson = {
                val json = settings.toSdrSessionStateJson(
                    isRaster = isRaster,
                    lutPath = lutPath,
                    includeDenoise = includeDenoise,
                    outputSharpening = outputSharpening,
                    outputFormat = outputFormat,
                    tiffCompression = tiffCompression,
                    exportColorSpace = exportColorSpace,
                    inputProfilePath = ipPath,
                    includeInputProfile = ipInclude,
                )
                // 笔画很多时 JSON 会超过引擎的上限，照片就打不开；改传同一份参数的二进制形式。
                if (json.length <= MAX_PARAMS_JSON_CHARS) nativeApplyParamsJson(handle, json)
                else nativeApplyParamsBinary(handle, ParamsBinaryTlv.encodeFullSnapshot(canonical))
            },
            applyBinary = { frameBytes ->
                nativeApplyParamsBinary(handle, frameBytes)
            },
        )
        return ipPath
    }

    internal fun applyHdrParams(
        settings: HDRSettings,
        isCameraRaw: Boolean = false,
        isProRaw: Boolean = false,
        lookDirectory: File? = null,
        outputSharpening: OutputSharpening = OutputSharpening.OFF,
        camera: com.rawlab.android.settings.HDRCameraDevelopmentSettings? = null,
        profileDirectory: File? = null,
        cameraProcessingVersion: Int? = null,
        useCameraAi: Boolean = false,
        cameraRawDetail: Boolean = true,
        interactive: Boolean = false,
        cameraCaptureSharpening: com.rawlab.android.settings.CaptureSharpeningSettings? = null,
    ) {
        val canonical = ParamsCanonicalState.fromHdr(
            settings = settings, isCameraRaw = isCameraRaw, isProRaw = isProRaw,
            lookDirectory = lookDirectory, outputSharpening = outputSharpening,
            camera = camera, profileDirectory = profileDirectory,
            cameraProcessingVersion = cameraProcessingVersion, useCameraAi = useCameraAi,
            cameraRawDetail = cameraRawDetail, cameraCaptureSharpening = cameraCaptureSharpening,
        )
        paramShadow.apply(
            next = canonical,
            interactive = interactive,
            applyJson = {
                val json = settings.toHdrSessionStateJson(
                    lookDirectory = lookDirectory, outputSharpening = outputSharpening,
                    camera = camera, profileDirectory = profileDirectory,
                    cameraProcessingVersion = cameraProcessingVersion, useCameraAi = useCameraAi,
                    cameraRawDetail = cameraRawDetail, cameraCaptureSharpening = cameraCaptureSharpening,
                )
                nativeApplyParamsJson(handle, json)
            },
            applyBinary = { frameBytes ->
                nativeApplyParamsBinary(handle, frameBytes)
            },
        )
    }

    @Synchronized
    fun preview(input: File, lut: File?, settings: EditSettings, edge: Int, interactive: Boolean,
        inputKind: PhotoInputKind = PhotoFiles.classifyFile(input, input.name, null) ?: PhotoFiles.kind(input.name, null) ?: PhotoInputKind.RAW,
        cancellationGeneration: Long = -1L, reusableBitmap: Bitmap? = null,
        preferHardwareBuffer: Boolean = false): NativeFrame {
        check(handle != 0L) { "Processor is closed" }
        awaitAnalogReadyIfNeeded()
        val effective = settings.effectiveFor(inputKind)
        val pixels = rasterInput(input, inputKind, edge)
        configureDisplayLens(effective.lens)
        applySdrParams(
            settings = effective,
            isRaster = pixels != null || inputKind != PhotoInputKind.RAW,
            lutPath = lut?.path,
            includeDenoise = true,
            interactive = interactive,
        )
        val sizeKey = runCatching {
            SurfaceSizeKey(
                input.canonicalPath, input.length(), input.lastModified(), edge,
                effective.geometry, effective.lens, effective.processing, effective.x3fMode,
            )
        }.getOrNull()
        val cachedSize = if (sizeKey != null) surfaceSizeCache[sizeKey] else null
        var frame: NativeFrame? = null
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q &&
            shouldAttemptSdrHardwareBuffer(
                sdkInt = Build.VERSION.SDK_INT,
                preferHardwareBuffer = preferHardwareBuffer,
                gpuMode = currentGpuMode,
                supportsSurfaceDisplay = supportsHardwareBufferDisplay(),
                hasCachedSize = cachedSize != null,
            ) && cachedSize != null
        ) {
            val wantHist = !interactive
            val histOut = if (wantHist) IntArray(768) else null
            val wbOut = if (pixels == null) floatArrayOf(Float.NaN, Float.NaN) else null
            val backendOut = intArrayOf(-1)
            val statusOut = intArrayOf(0)
            val hwBuffer: HardwareBuffer? = nativeRenderSdrHardwareBuffer(
                handle, null, input.path, pixels?.pixels, pixels?.width ?: 0, pixels?.height ?: 0,
                pixels?.pixelFormat ?: 0, edge, 0, interactive, edge > 0,
                cachedSize.first, cachedSize.second, wantHist, histOut, wbOut, backendOut, statusOut,
                cancellationGeneration,
            )
            if (hwBuffer != null) {
                val wrapped = try {
                    runCatching {
                        Bitmap.wrapHardwareBuffer(hwBuffer, ColorSpace.get(ColorSpace.Named.SRGB))
                    }.getOrNull()
                } finally {
                    hwBuffer.close()
                }
                if (wrapped != null) {
                    frame = NativeFrame(
                        cachedSize.first, cachedSize.second, wrapped,
                        wbOut?.get(0) ?: Float.NaN, wbOut?.get(1) ?: Float.NaN,
                        backendOut[0], histOut,
                    )
                }
            }
        }
        val resolvedFrame = frame ?: checkNotNull(nativeProcessCommitted(
            handle, input.path, pixels?.pixels, pixels?.width ?: 0, pixels?.height ?: 0,
            pixels?.pixelFormat ?: 0, null, ExportFormat.JPEG.nativeValue, edge, 0,
            interactive, edge > 0, reusableBitmap, cancellationGeneration, null, 0, ExportJpegQuality.DEFAULT,
        )).also { produced ->
            if (sizeKey != null && produced.width > 0 && produced.height > 0) {
                surfaceSizeCache[sizeKey] = produced.width to produced.height
            }
        }
        val dimensions = nativeGeometrySize(handle)
        require(dimensions.size == 2 && dimensions.all { it > 0 }) { "Invalid native geometry size" }
        resolvedFrame.geometryWidth = dimensions[0]
        resolvedFrame.geometryHeight = dimensions[1]
        rasterHDRSource?.let { info ->
            val nativeSize = NativeHDRBridge.geometrySize(info, settings.geometry)
            resolvedFrame.geometryWidth = nativeSize[0]; resolvedFrame.geometryHeight = nativeSize[1]
        }
        resolvedFrame.lens = if (!interactive && (inputKind == PhotoInputKind.RAW || rasterHDRSource == null)) readLens(input) else null
        resolvedFrame.supportsRawDetail = inputKind == PhotoInputKind.RAW && nativeRawSupportsDetail(handle)
        resolvedFrame.captureSharpeningReport = if (inputKind == PhotoInputKind.RAW) nativeGetCaptureSharpeningReport(handle)?.toDomain() else null
        return resolvedFrame
    }

    @Synchronized
    internal fun previewRoi(
        input: File,
        lut: File?,
        settings: EditSettings,
        x0: Float,
        y0: Float,
        x1: Float,
        y1: Float,
        maxOutputLongEdge: Int,
        inputKind: PhotoInputKind = PhotoFiles.classifyFile(input, input.name, null) ?: PhotoFiles.kind(input.name, null) ?: PhotoInputKind.RAW,
        cancellationGeneration: Long = -1L,
    ): NativeRoiFrame {
        check(handle != 0L) { "Processor is closed" }
        awaitAnalogReadyIfNeeded()
        val clampedEdge = maxOutputLongEdge.coerceIn(1, 2048)
        val effective = settings.effectiveFor(inputKind)
        val pixels = rasterInput(input, inputKind, 0)
        configureDisplayLens(effective.lens)
        applySdrParams(
            settings = effective,
            isRaster = pixels != null || inputKind != PhotoInputKind.RAW,
            lutPath = lut?.path,
            includeDenoise = true,
            interactive = false,
        )
        val result = checkNotNull(nativeProcessRoiCommitted(
            handle, input.path, pixels?.pixels, pixels?.width ?: 0, pixels?.height ?: 0,
            pixels?.pixelFormat ?: 0, x0, y0, x1, y1, clampedEdge, cancellationGeneration,
        ))
        val b = result.bounds
        require(b.fullWidth > 0 && b.fullHeight > 0 && b.x1 > b.x0 && b.y1 > b.y0) { "Invalid native ROI bounds" }
        result.frame.geometryWidth = b.fullWidth
        result.frame.geometryHeight = b.fullHeight
        return result
    }

    @Synchronized
    fun previewCompatibility(input: File, inputKind: PhotoInputKind, lut: File?, configuration: String?): NativeFrame {
        check(handle != 0L)
        val pixels = rasterInput(input, inputKind, 512)
        val isRaster = pixels != null || inputKind != PhotoInputKind.RAW
        val exposureMode = if (isRaster) "sensor" else "scene"
        val json = if (configuration != null || lut != null) {
            CanonicalEditRecipe.compatibilityPreviewStateJson(2, exposureMode, lut?.path, if (lut != null) 1.0 else 0.0)
        } else {
            CanonicalEditRecipe.processingSessionStateJson(2, exposureMode)
        }
        return checkNotNull(nativeCompatibilityPreview(
            handle, json, input.path, pixels?.pixels, pixels?.width ?: 0, pixels?.height ?: 0,
            pixels?.pixelFormat ?: 0, configuration,
        ))
    }

    @Synchronized
    internal fun migrateProcessing(input: File, lut: File?, settings: EditSettings, inputKind: PhotoInputKind,
        cancellationGeneration: Long): ProcessingMigrationOutcome {
        require(settings.processing.version in 1..2 && !settings.isHDREditing && settings.recipeID == null)
        check(handle != 0L) { "Processor is closed" }
        awaitAnalogReadyIfNeeded()
        val effective = settings.effectiveFor(inputKind)
        val pixels = rasterInput(input, inputKind, 0)
        configureDisplayLens(effective.lens)
        val json = effective.toSdrSessionStateJson(
            isRaster = pixels != null || inputKind != PhotoInputKind.RAW,
            lutPath = lut?.path,
            includeDenoise = true,
        )
        paramShadow.reset()
        val result = checkNotNull(nativeMigrateProcessing(
            handle, json, input.path, pixels?.pixels, pixels?.width ?: 0, pixels?.height ?: 0,
            pixels?.pixelFormat ?: 0, cancellationGeneration,
        ))
        return ProcessingMigrationOutcome.fromNative(settings, result)
    }

    internal enum class WbProbeAvailability { AVAILABLE, OVEREXPOSED, OUTSIDE, UNAVAILABLE }

    internal data class WbProbeSample(
        val availability: WbProbeAvailability,
        val temperature: Float,
        val tint: Float,
        val validPixelCount: Int,
        val rejectedOverexposedCount: Int,
    )

    @Synchronized
    internal fun sampleWhiteBalance(
        input: File,
        lut: File?,
        settings: EditSettings,
        edge: Int,
        inputKind: PhotoInputKind,
        x: Float,
        y: Float,
        windowSize: Int = 3,
        cancellationGeneration: Long = -1L,
        probeEdge: Int = 0,
    ): WbProbeSample {
        check(handle != 0L) { "Processor is closed" }
        awaitAnalogReadyIfNeeded()
        if (!x.isFinite() || !y.isFinite() || x !in 0f..1f || y !in 0f..1f) {
            return WbProbeSample(WbProbeAvailability.OUTSIDE, 6500f, 0f, 0, 0)
        }
        val effective = settings.effectiveFor(inputKind)
        val pixels = rasterInput(input, inputKind, edge)
        configureDisplayLens(effective.lens)
        val isRaster = pixels != null || inputKind != PhotoInputKind.RAW
        val (ipPath, ipInclude) = resolveInputProfile(effective, isRaster = isRaster, isExport = false)
        val json = effective.toSdrSessionStateJson(
            isRaster = isRaster,
            lutPath = lut?.path,
            includeDenoise = true,
            inputProfilePath = ipPath,
            includeInputProfile = ipInclude,
        )
        paramShadow.reset()
        val result = checkNotNull(nativeSampleWbProbe(
            handle, json, input.path, pixels?.pixels, pixels?.width ?: 0, pixels?.height ?: 0,
            pixels?.pixelFormat ?: 0, edge, probeEdge.coerceIn(0, 65535), x, y, windowSize, cancellationGeneration,
        ))
        val availability = WbProbeAvailability.entries.getOrNull(result.availability) ?: WbProbeAvailability.UNAVAILABLE
        return WbProbeSample(availability, result.temperature, result.tint,
            result.validPixelCount, result.rejectedOverexposedCount)
    }

    @Synchronized
    fun sampleHsl(input: File, lut: File?, settings: EditSettings, edge: Int, interactive: Boolean,
        inputKind: PhotoInputKind, revision: HslTargetRevision, x: Float, y: Float,
        cancellationGeneration: Long = -1L): HslTargetSample {
        check(handle != 0L) { "Processor is closed" }
        awaitAnalogReadyIfNeeded()
        if (!x.isFinite() || !y.isFinite()) return HslTargetSample.unavailable(revision, HslTargetAvailability.NONFINITE)
        if (x !in 0f..1f || y !in 0f..1f) return HslTargetSample.unavailable(revision, HslTargetAvailability.OUTSIDE)
        val effective = settings.effectiveFor(inputKind)
        val pixels = rasterInput(input, inputKind, edge)
        configureDisplayLens(effective.lens)
        applySdrParams(
            settings = effective,
            isRaster = pixels != null || inputKind != PhotoInputKind.RAW,
            lutPath = lut?.path,
            includeDenoise = true,
            interactive = interactive,
        )
        return checkNotNull(nativeSampleHslCommitted(
            handle, input.path, pixels?.pixels, pixels?.width ?: 0, pixels?.height ?: 0,
            pixels?.pixelFormat ?: 0, edge, interactive, revision.source, revision.request, x, y, cancellationGeneration,
        )).toSample(revision)
    }

    @Synchronized
    fun sampleStage4Hsl(
        input: File,
        settings: EditSettings,
        edge: Int,
        inputKind: PhotoInputKind,
        revision: HslTargetRevision,
        x: Float,
        y: Float,
        cancellationGeneration: Long = -1L,
    ): HslTargetSample {
        check(handle != 0L) { "Processor is closed" }
        if (!x.isFinite() || !y.isFinite()) return HslTargetSample.unavailable(revision, HslTargetAvailability.NONFINITE)
        if (x !in 0f..1f || y !in 0f..1f) return HslTargetSample.unavailable(revision, HslTargetAvailability.OUTSIDE)
        val stage4 = stage4ProbeSettings(settings, inputKind)
        val pixels = rasterInput(input, inputKind, edge)
        configureDisplayLens(stage4.lens)
        val isRaster = pixels != null || inputKind != PhotoInputKind.RAW
        val (ipPath, ipInclude) = resolveInputProfile(stage4, isRaster = isRaster, isExport = false)
        val json = stage4.toSdrSessionStateJson(
            isRaster = isRaster,
            lutPath = null,
            includeDenoise = true,
            inputProfilePath = ipPath,
            includeInputProfile = ipInclude,
        )
        return checkNotNull(nativeSampleHsl(
            handle, json, input.path, pixels?.pixels, pixels?.width ?: 0, pixels?.height ?: 0,
            pixels?.pixelFormat ?: 0, edge, false, revision.source, revision.request, x, y, cancellationGeneration,
        )).toSample(revision)
    }

    @Synchronized
    fun renderMaskOverlay(
        input: File,
        lut: File?,
        settings: EditSettings,
        edge: Int,
        interactive: Boolean = false,
        inputKind: PhotoInputKind = PhotoFiles.classifyFile(input, input.name, null) ?: PhotoFiles.kind(input.name, null) ?: PhotoInputKind.RAW,
        layerIndex: Int = -1,
        layerId: String? = null,
        opacity: Float = 0.55f,
        tintR: Float = 1.0f,
        tintG: Float = 0.15f,
        tintB: Float = 0.75f,
        applyGeometry: Boolean = true,
        reusableBitmap: Bitmap? = null,
        cancellationGeneration: Long = -1L,
    ): Bitmap? {
        check(handle != 0L) { "Processor is closed" }
        require(!settings.isHDREditing) { "Mask overlay is SDR-only" }
        val effective = settings.effectiveFor(inputKind)
        val pixels = rasterInput(input, inputKind, edge)
        configureDisplayLens(effective.lens)
        applySdrParams(
            settings = effective,
            isRaster = pixels != null || inputKind != PhotoInputKind.RAW,
            lutPath = lut?.path,
            includeDenoise = true,
            interactive = interactive,
        )
        return nativeRenderMaskOverlayCommitted(
            handle, input.path, pixels?.pixels, pixels?.width ?: 0, pixels?.height ?: 0,
            pixels?.pixelFormat ?: 0, edge, interactive, layerIndex, layerId,
            opacity.coerceIn(0f, 1f), tintR.coerceIn(0f, 1f), tintG.coerceIn(0f, 1f), tintB.coerceIn(0f, 1f),
            applyGeometry, reusableBitmap, cancellationGeneration,
        )
    }

    @Synchronized
    internal fun sampleHDRHsl(source: NativeHDRImage, settings: HDRSettings, edge: Int,
        revision: HslTargetRevision, x: Float, y: Float, cancellationGeneration: Long, lookDirectory: File? = null): HslTargetSample {
        check(handle != 0L)
        if (!x.isFinite() || !y.isFinite()) return HslTargetSample.unavailable(revision, HslTargetAvailability.NONFINITE)
        if (x !in 0f..1f || y !in 0f..1f) return HslTargetSample.unavailable(revision, HslTargetAvailability.OUTSIDE)
        applyHdrParams(settings = settings, lookDirectory = lookDirectory, interactive = false)
        return NativeHDRBridge.sampleHslCommitted(handle, source, edge, revision.source, revision.request,
            x, y, cancellationGeneration).toSample(revision)
    }

    private fun NativeHslProbeResult.toSample(revision: HslTargetRevision): HslTargetSample = HslTargetSample(
        revision = revision,
        availability = HslTargetAvailability.entries.getOrNull(availability) ?: HslTargetAvailability.FAILED,
        rgb = rgb.toList(),
        weights = weights.toList(),
        preview = previewQuality,
    )

    @Synchronized
    fun export(input: File, lut: File?, settings: EditSettings, output: File, format: ExportFormat, longEdge: Int? = null,
        inputKind: PhotoInputKind = PhotoFiles.classifyFile(input, input.name, null) ?: PhotoFiles.kind(input.name, null) ?: PhotoInputKind.RAW,
        cancellationGeneration: Long = -1L,
        outputSharpening: OutputSharpening = OutputSharpening.OFF,
        tiffCompression: TiffCompression = TiffCompression.DEFLATE,
        exportColorSpace: ExportColorSpace = ExportColorSpace.SRGB,
        jpegQuality: Int = ExportJpegQuality.DEFAULT,
        includeLocation: Boolean = false,
        includeSerialNumbers: Boolean = false): Int {
        check(handle != 0L) { "Processor is closed" }
        awaitAnalogReadyIfNeeded()
        require(format != ExportFormat.HDR_JPEG) { "HDR JPEG requires HDR editing" }
        require(!settings.isHDREditing || format != ExportFormat.TIFF) { "16-bit TIFF export is not supported in HDR mode" }
        require(input.canonicalPath != output.canonicalPath)
        require(ExportSize.isValid(longEdge)) { "Invalid output long edge" }
        val effectiveSharpening = if (format == ExportFormat.DNG) OutputSharpening.OFF else outputSharpening
        val effectiveCompression = if (format == ExportFormat.TIFF) tiffCompression else TiffCompression.DEFLATE
        val effectiveColorSpace = if (format.supportsExportColorSpace) exportColorSpace else ExportColorSpace.SRGB
        val effectiveJpegQuality = if (format.supportsJpegQuality) ExportJpegQuality.clamped(jpegQuality) else ExportJpegQuality.DEFAULT
        val effectiveIncludeLocation = format != ExportFormat.DNG && includeLocation
        val effectiveIncludeSerialNumbers = format != ExportFormat.DNG && includeSerialNumbers
        val privacyFlags = (if (effectiveIncludeLocation) 1 else 0) or (if (effectiveIncludeSerialNumbers) 2 else 0)
        val generation = if (cancellationGeneration >= 0L) cancellationGeneration else -1L
        val cancelled = { generation >= 0L && cancellationGeneration() != generation }
        return executeExport(
            output = output,
            suffix = format.suffix,
            isCancelled = cancelled,
            renderToStaging = { staging ->
                val effective = settings.effectiveFor(inputKind)
                val pixels = rasterInput(input, inputKind)
                if (cancelled()) {
                    throw NativeProcessingException(NativeProcessingException.CANCELLED, "Processing cancelled")
                }
                configureDisplayLens(effective.lens)
                val resolvedDcpPath = applySdrParams(
                    settings = effective,
                    isRaster = pixels != null || inputKind != PhotoInputKind.RAW,
                    lutPath = lut?.path,
                    includeDenoise = true,
                    outputSharpening = effectiveSharpening,
                    outputFormat = format,
                    tiffCompression = effectiveCompression,
                    exportColorSpace = effectiveColorSpace,
                    interactive = false,
                    isExport = true,
                )
                if (resolvedDcpPath != null && File(resolvedDcpPath).canonicalFile == output.canonicalFile) {
                    throw NativeProcessingException(
                        NativeProcessingException.INVALID_ARGUMENT,
                        "Cannot overwrite active camera input profile",
                    )
                }
                val backend = intArrayOf(-1)
                nativeProcessCommitted(
                    handle, input.path, pixels?.pixels, pixels?.width ?: 0, pixels?.height ?: 0,
                    pixels?.pixelFormat ?: 0, staging.path, format.nativeValue, 0, longEdge ?: 0,
                    false, false, null, generation, backend, privacyFlags, effectiveJpegQuality,
                )
                check(backend[0] >= 0) { "Native export did not report a backend" }
                backend[0]
            },
            preserveMetadata = { staging ->
                if (format != ExportFormat.DNG && format != ExportFormat.TIFF) {
                    ExportMetadata.preserve(
                        input,
                        staging,
                        exportColorSpace = effectiveColorSpace,
                        includeLocation = effectiveIncludeLocation,
                        includeSerialNumbers = effectiveIncludeSerialNumbers,
                    )
                }
            },
        )
    }

    @Synchronized
    fun autoExposure(input: File, settings: EditSettings,
        inputKind: PhotoInputKind = PhotoFiles.classifyFile(input, input.name, null) ?: PhotoFiles.kind(input.name, null) ?: PhotoInputKind.RAW): Float {
        check(handle != 0L) { "Processor is closed" }
        awaitAnalogReadyIfNeeded()
        val effective = settings.effectiveFor(inputKind)
        val pixels = rasterInput(input, inputKind, 1280)
        configureDisplayLens(effective.lens)
        val isRaster = pixels != null || inputKind != PhotoInputKind.RAW
        val (ipPath, ipInclude) = resolveInputProfile(effective, isRaster = isRaster, isExport = false)
        val json = effective.toSdrSessionStateJson(
            isRaster = isRaster,
            lutPath = null,
            includeDenoise = false,
            inputProfilePath = ipPath,
            includeInputProfile = ipInclude,
        )
        paramShadow.reset()
        return nativeAutoExposure(handle, json, input.path, pixels?.pixels, pixels?.width ?: 0,
            pixels?.height ?: 0, pixels?.pixelFormat ?: 0)
    }

    @Synchronized
    override fun close() {
        if (handle != 0L) {
            ParamsBinarySessions.release(handle)
            nativeDestroy(handle)
            handle = 0L
        }
        releaseRasterCache()
    }

    @Synchronized
    internal fun estimateHDRExposure(source: NativeHDRImage, settings: HDRSettings, cancellationGeneration: Long): Float {
        check(handle != 0L) { "Processor is closed" }
        return NativeHDRBridge.estimateAutoExposure(handle, source, settings, cancellationGeneration)
    }

    @Synchronized
    internal fun renderHDR(source: NativeHDRImage, settings: HDRSettings, edge: Int,
        cancellationGeneration: Long = -1L, lookDirectory: File? = null,
        progress: HDRProgressListener? = null,
        outputSharpening: OutputSharpening = OutputSharpening.OFF,
        interactive: Boolean = false): NativeHDRImage {
        check(handle != 0L) { "Processor is closed" }
        require(edge in 0..65535)
        require(settings.cameraSettings.isDefault || source.sourceInfo.isCameraRaw && !source.sourceInfo.isProRAW)
        applyHdrParams(
            settings = settings,
            lookDirectory = lookDirectory,
            outputSharpening = outputSharpening,
            interactive = interactive,
        )
        return NativeHDRBridge.renderCommitted(handle, source, edge, cancellationGeneration, progress)
    }

    @Synchronized
    internal fun renderHDRRoi(source: NativeHDRImage, settings: HDRSettings,
        x0: Float, y0: Float, x1: Float, y1: Float, maxOutputLongEdge: Int, baseContentHeadroom: Float,
        cancellationGeneration: Long = -1L, lookDirectory: File? = null): NativeHDRRoiImage {
        check(handle != 0L) { "Processor is closed" }
        require(settings.cameraSettings.isDefault || source.sourceInfo.isCameraRaw && !source.sourceInfo.isProRAW)
        applyHdrParams(settings = settings, lookDirectory = lookDirectory, interactive = false)
        return NativeHDRBridge.renderRoiCommitted(handle, source, x0, y0, x1, y1,
            maxOutputLongEdge, baseContentHeadroom, cancellationGeneration)
    }

    @Synchronized
    internal fun renderHDRCameraRawRoi(file: File, info: com.rawlab.android.photo.HDRSourceInfo,
        settings: HDRSettings, x0: Float, y0: Float, x1: Float, y1: Float,
        maxOutputLongEdge: Int, baseContentHeadroom: Float, cancellationGeneration: Long = -1L,
        lookDirectory: File? = null, profileDirectory: File? = null,
        rawDetail: Boolean = true,
        captureSharpening: com.rawlab.android.settings.CaptureSharpeningSettings? = null): NativeHDRRoiImage {
        check(handle != 0L) { "Processor is closed" }
        require(info.isCameraRaw && !info.isProRAW) { "Camera RAW HDR ROI requires a Bayer RAW source" }
        applyHdrParams(
            settings = settings, isCameraRaw = true, lookDirectory = lookDirectory,
            camera = settings.cameraSettings, profileDirectory = profileDirectory,
            cameraProcessingVersion = info.cameraProcessingVersion, cameraRawDetail = rawDetail,
            interactive = false, cameraCaptureSharpening = captureSharpening,
        )
        return NativeHDRBridge.renderCameraRawRoiCommitted(handle, file, info, x0, y0, x1, y1,
            maxOutputLongEdge, baseContentHeadroom, cancellationGeneration)
    }

    @Synchronized
    internal fun renderHDRFileRoi(file: File, info: com.rawlab.android.photo.HDRSourceInfo,
        settings: HDRSettings, x0: Float, y0: Float, x1: Float, y1: Float,
        maxOutputLongEdge: Int, baseContentHeadroom: Float, cancellationGeneration: Long = -1L,
        lookDirectory: File? = null): NativeHDRRoiImage {
        check(handle != 0L) { "Processor is closed" }
        require(!info.isCameraRaw) { "File HDR ROI requires a gain-map file source" }
        applyHdrParams(settings = settings, lookDirectory = lookDirectory, interactive = false)
        return NativeHDRBridge.renderFileRoiCommitted(handle, file, info, x0, y0, x1, y1,
            maxOutputLongEdge, baseContentHeadroom, cancellationGeneration)
    }

    @Synchronized
    internal fun clearHDRSessionCache() {
        if (handle != 0L) NativeHDRBridge.clearSessionCache(handle)
    }

    internal fun decodeHDRCamera(file: File, info: com.rawlab.android.photo.HDRSourceInfo, edge: Int,
        cancellationGeneration: Long = -1L,
        camera: com.rawlab.android.settings.HDRCameraDevelopmentSettings = com.rawlab.android.settings.HDRCameraDevelopmentSettings(),
        profileDirectory: File? = null,
        progress: HDRProgressListener? = null,
        rawDetail: Boolean = true,
        captureSharpening: com.rawlab.android.settings.CaptureSharpeningSettings? = null): NativeHDRImage {
        check(handle != 0L) { "Processor is closed" }
        return NativeHDRBridge.decodeCameraRaw(handle, file, info, edge, cancellationGeneration, camera, profileDirectory, progress, rawDetail, captureSharpening)
    }

    internal fun exportProRAW(file: File, info: com.rawlab.android.photo.HDRSourceInfo,
        edits: EditSettings, output: File, keepHDR: Boolean, edge: Int, cancellationGeneration: Long = -1L,
        lookDirectory: File? = null, progress: HDRProgressListener? = null,
        outputSharpening: OutputSharpening = OutputSharpening.OFF,
        jpegQuality: Int = ExportJpegQuality.DEFAULT,
        includeLocation: Boolean = false,
        includeSerialNumbers: Boolean = false) {
        check(handle != 0L) { "Processor is closed" }
        edits.requireProRAWDecoder()
        NativeHDRBridge.exportProRAW(handle, file, info, requireNotNull(edits.hdr).copy(geometry = edits.geometry),
            output, keepHDR, edge, cancellationGeneration, lookDirectory, progress, outputSharpening,
            jpegQuality, includeLocation, includeSerialNumbers)
    }

    internal fun exportRasterStream(file: File, info: com.rawlab.android.photo.HDRSourceInfo,
        edits: EditSettings, output: File, keepHDR: Boolean, edge: Int, cancellationGeneration: Long = -1L,
        lookDirectory: File? = null, progress: HDRProgressListener? = null,
        outputSharpening: OutputSharpening = OutputSharpening.OFF,
        jpegQuality: Int = ExportJpegQuality.DEFAULT,
        includeLocation: Boolean = false,
        includeSerialNumbers: Boolean = false) {
        check(handle != 0L) { "Processor is closed" }
        NativeHDRBridge.exportRasterStream(handle, file, info, requireNotNull(edits.hdr).copy(geometry = edits.geometry),
            output, keepHDR, edge, cancellationGeneration, lookDirectory, progress, outputSharpening,
            jpegQuality, includeLocation, includeSerialNumbers)
    }

    internal fun sessionHandle(): Long = handle

    internal fun cancellationGeneration(): Long = nativeCancellationGeneration(handle)
    internal fun cancelPreview() { nativeCancelPreview(handle) }

    private external fun nativeCancellationGeneration(handle: Long): Long
    private external fun nativeCancelPreview(handle: Long)

    @Synchronized
    internal fun releaseRasterCache() {
        raster?.close(); raster = null; rasterKey = null; rasterHDRSource = null; rasterEdge = -1
        thumbnailRaster?.close(); thumbnailRaster = null; thumbnailRasterEdge = -1
        displayLensMetadata = null
        surfaceSizeCache.clear()
        if (handle != 0L) {
            nativeSetDisplayLensMetadata(handle, null, floatArrayOf(0f, 0f, 0f), 1)
            NativeHDRBridge.clearSessionCache(handle)
        }
    }

    private fun rasterInput(input: File, kind: PhotoInputKind, edge: Int = 0): DecodedRaster? {
        if (kind != PhotoInputKind.RASTER) {
            releaseRasterCache()
            return null
        }
        val key = Triple(input.canonicalPath, input.length(), input.lastModified())
        if (key != rasterKey) {
            releaseRasterCache()
            rasterHDRSource = if (com.rawlab.android.photo.HDRSourceInfo.mayContainGainMap(input))
                NativeHDRBridge.probe(input) else null
            displayLensMetadata = DisplayLensMetadata.read(input)
            rasterKey = key
        }
        displayLensMetadata?.let { nativeSetDisplayLensMetadata(handle, it.names, it.numbers, it.sourceOrientation) }
        val hdr = rasterHDRSource
        if (shouldUseThumbnailRasterSlot(hdr != null, edge)) {
            if (thumbnailRaster == null || thumbnailRasterEdge != edge) {
                val decoded = NativeHDRBridge.decode(input, checkNotNull(hdr), edge).use { DecodedRaster(it.sdrBitmap()) }
                thumbnailRaster?.close()
                thumbnailRaster = decoded
                thumbnailRasterEdge = edge
            }
            return checkNotNull(thumbnailRaster)
        }
        if (raster == null || (hdr != null && rasterEdge != 0 && rasterEdge != edge)) {
            val decoded = if (hdr == null) RasterImageDecoder.decode(input) else {
                NativeHDRBridge.decode(input, hdr, edge).use { DecodedRaster(it.sdrBitmap()) }
            }
            raster?.close(); raster = decoded; rasterEdge = edge
        }
        return checkNotNull(raster)
    }

    private fun configureDisplayLens(settings: LensSettings) {
        displayLensMetadata?.let { source ->
            val metadata = source.copy(focalLength = settings.focalLength ?: source.focalLength,
                cropFactor = settings.cropFactor ?: source.cropFactor)
            nativeSetDisplayLensMetadata(handle, metadata.names, metadata.numbers, metadata.sourceOrientation)
        }
    }

    private fun readLens(input: File): LensInfo {
        val key = Triple(input.canonicalPath, input.length(), input.lastModified())
        if (key != catalogKey) {
            candidates = nativeLensProfiles(handle, if (displayLensMetadata == null) input.path else null).toList()
            catalogKey = key
        }
        val report = checkNotNull(nativeLensReport(handle))
        return LensInfo(report.state, report.detectedLens, report.selectedLens, report.appliedDistortion,
            report.appliedTca, report.cropScale, candidates,
            displayLensMetadata?.let { listOf(it.cameraMake, it.cameraModel).filter(String::isNotBlank).distinct().joinToString(" ") },
            displayLensMetadata?.focalLength?.takeIf { it > 0 },
            displayLensMetadata?.aperture?.takeIf { it > 0 },
            report.appliedVignetting)
    }

    @Synchronized
    internal fun inspectLens(input: File, settings: EditSettings, inputKind: PhotoInputKind): LensInfo {
        check(handle != 0L) { "Processor is closed" }
        val effective = settings.effectiveFor(inputKind)
        val metadata = if (inputKind == PhotoInputKind.RASTER) {
            DisplayLensMetadata.read(input).also {
                val configured = it.copy(
                    focalLength = effective.lens.focalLength ?: it.focalLength,
                    cropFactor = effective.lens.cropFactor ?: it.cropFactor,
                )
                nativeSetDisplayLensMetadata(handle, configured.names, configured.numbers, configured.sourceOrientation)
            }
        } else {
            nativeSetDisplayLensMetadata(handle, null, floatArrayOf(0f, 0f, 0f), 1)
            null
        }
        val isRaster = inputKind != PhotoInputKind.RAW
        val (ipPath, ipInclude) = resolveInputProfile(effective, isRaster = isRaster, isExport = false)
        val json = effective.toSdrSessionStateJson(
            isRaster = isRaster,
            includeDenoise = false,
            inputProfilePath = ipPath,
            includeInputProfile = ipInclude,
        )
        paramShadow.reset()
        val inspection = checkNotNull(nativeInspectLens(handle, json, if (metadata == null) input.path else null))
        return LensInfo(0, "", "", inspection.appliedDistortion, inspection.appliedTca, 1f, emptyList(),
            appliedVignetting = inspection.appliedVignetting)
    }

    @Synchronized
    internal fun resolveCameraWhiteBalance(
        input: File,
        settings: EditSettings,
        inputKind: PhotoInputKind = PhotoInputKind.RAW,
    ): Pair<Float, Float>? {
        check(handle != 0L) { "Processor is closed" }
        if (inputKind != PhotoInputKind.RAW) return null
        val effective = settings.effectiveFor(inputKind)
        val result = nativeResolveCameraWhiteBalance(
            handle,
            input.path,
            effective.processing.version,
            effective.x3fMode.nativeValue,
            effective.exposureMode,
        ) ?: return null
        if (!result.temperature.isFinite() || !result.tint.isFinite()) return null
        return result.temperature to result.tint
    }

    private external fun nativeCreate(mode: Int): Long
    private external fun nativeCompatibilityPreview(handle: Long, editStateJson: String, inputPath: String,
        pixels: Any?, width: Int, height: Int, pixelFormat: Int, configuration: String?): NativeFrame?
    private external fun nativeSetGpuMode(handle: Long, mode: Int)
    private external fun nativeSetLensDatabase(handle: Long, path: String)
    private external fun nativeSetDisplayLensMetadata(handle: Long, names: Array<String>?, numbers: FloatArray, orientation: Int)
    private external fun nativeGeometrySize(handle: Long): IntArray
    private external fun nativeRawSupportsDetail(handle: Long): Boolean
    private external fun nativeLensProfiles(handle: Long, input: String?): Array<LensCandidate>
    private external fun nativeLensReport(handle: Long): NativeLensReport?
    private external fun nativeInspectLens(handle: Long, editStateJson: String?, input: String?): NativeLensInspection?
    private external fun nativeResolveCameraWhiteBalance(handle: Long, input: String, processingVersion: Int,
        x3fMode: Int, exposureMode: Int): NativeCameraWhiteBalance?
    private external fun nativeDestroy(handle: Long)
    private external fun nativeApplyParamsJson(handle: Long, editStateJson: String)
    private external fun nativeApplyParamsBinary(handle: Long, frameBytes: ByteArray)
    private external fun nativeAutoExposure(handle: Long, editStateJson: String, inputPath: String,
        pixels: Any?, width: Int, height: Int, pixelFormat: Int): Float
    private external fun nativeProcess(handle: Long, editStateJson: String, inputPath: String,
        pixels: Any?, width: Int, height: Int, pixelFormat: Int, outputPath: String?, format: Int,
        edge: Int, longEdge: Int, interactive: Boolean, viewportPreview: Boolean,
        reusableBitmap: Bitmap?, cancellationGeneration: Long, backendOut: IntArray?): NativeFrame?
    private external fun nativeProcessCommitted(handle: Long, inputPath: String?,
        pixels: Any?, width: Int, height: Int, pixelFormat: Int, outputPath: String?, format: Int,
        edge: Int, longEdge: Int, interactive: Boolean, viewportPreview: Boolean,
        reusableBitmap: Bitmap?, cancellationGeneration: Long, backendOut: IntArray?,
        metadataPrivacyFlags: Int, jpegQuality: Int): NativeFrame?
    private external fun nativeProcessRoi(handle: Long, editStateJson: String, inputPath: String,
        pixels: Any?, width: Int, height: Int, pixelFormat: Int, x0: Float, y0: Float, x1: Float, y1: Float,
        maxOutputLongEdge: Int, cancellationGeneration: Long): NativeRoiFrame?
    private external fun nativeProcessRoiCommitted(handle: Long, inputPath: String?,
        pixels: Any?, width: Int, height: Int, pixelFormat: Int, x0: Float, y0: Float, x1: Float, y1: Float,
        maxOutputLongEdge: Int, cancellationGeneration: Long): NativeRoiFrame?
    private external fun nativeSampleWbProbe(handle: Long, editStateJson: String, inputPath: String,
        pixels: Any?, width: Int, height: Int, pixelFormat: Int, edge: Int, probeEdge: Int, x: Float, y: Float,
        windowSize: Int, cancellationGeneration: Long): NativeWbProbeResult?
    private external fun nativeSampleHsl(handle: Long, editStateJson: String, inputPath: String,
        pixels: Any?, width: Int, height: Int, pixelFormat: Int, edge: Int, interactive: Boolean,
        sourceRevision: Long, requestRevision: Long, x: Float, y: Float,
        cancellationGeneration: Long): NativeHslProbeResult?
    private external fun nativeSampleHslCommitted(handle: Long, inputPath: String?,
        pixels: Any?, width: Int, height: Int, pixelFormat: Int, edge: Int, interactive: Boolean,
        sourceRevision: Long, requestRevision: Long, x: Float, y: Float,
        cancellationGeneration: Long): NativeHslProbeResult?
    private external fun nativeRenderMaskOverlayCommitted(handle: Long, inputPath: String,
        pixels: Any?, width: Int, height: Int, pixelFormat: Int, edge: Int, interactive: Boolean,
        layerIndex: Int, layerId: String?, opacity: Float, tintR: Float, tintG: Float, tintB: Float,
        applyGeometry: Boolean, reusableBitmap: Bitmap?, cancellationGeneration: Long): Bitmap?
    private external fun nativeMigrateProcessing(handle: Long, editStateJson: String, inputPath: String,
        pixels: Any?, width: Int, height: Int, pixelFormat: Int,
        cancellationGeneration: Long): NativeMigrationResult?
    private external fun nativeSupportsFastFullResGpu(handle: Long, inputType: Int, inputWidth: Int,
        inputHeight: Int, maxPixels: Int, inputPath: String?, editStateJson: String?): Boolean
    private external fun nativeRenderSdrHardwareBuffer(handle: Long, editStateJson: String?, inputPath: String?,
        pixels: Any?, inputWidth: Int, inputHeight: Int, inputPixelFormat: Int, edge: Int, longEdge: Int,
        interactive: Boolean, viewportPreview: Boolean, targetWidth: Int, targetHeight: Int,
        computeHistogram: Boolean, histogramOut: IntArray?, wbOut: FloatArray?, backendOut: IntArray?,
        statusOut: IntArray?, cancellationGeneration: Long): HardwareBuffer?

    companion object {
        @JvmStatic external fun nativeX3fAvailable(): Boolean
        @JvmStatic external fun nativeGetCaptureSharpeningReport(handle: Long): NativeCaptureSharpeningReport?
        @JvmStatic external fun nativeRenderCaptureSharpeningMaskPreview(handle: Long, inputPath: String,
            normX0: Float, normY0: Float, normX1: Float, normY1: Float, maxOutputLongEdge: Int, reusableBitmap: Bitmap?): Bitmap?
        @JvmStatic external fun nativeX3fDefaultMode(input: String): Int
        @JvmStatic external fun nativeSupportsHardwareBufferDisplay(): Boolean
        @JvmStatic external fun nativeRecommendedBatchConcurrency(stageKind: Int): Int
        @JvmStatic private external fun nativeExtractEmbeddedThumbnail(
            inputPath: String,
            metaOut: IntArray,
        ): ByteArray?
        @JvmStatic private external fun nativeExtractCaptureMetadataJson(
            inputPath: String,
        ): String?
        @JvmStatic private external fun nativeRenderSharpenMaskPreview(
            sourceBitmap: Bitmap,
            radius: Float,
            masking: Float,
            reusableBitmap: Bitmap?,
        ): Bitmap?
        @JvmStatic private external fun nativeEstimateJpegFileSize(
            previewBitmap: Bitmap?,
            nativeWidth: Int,
            nativeHeight: Int,
            longEdge: Int,
            jpegQuality: Int,
            colorSpace: Int,
            codec: Int,
        ): LongArray?
        const val CPU = 0
        const val AUTO = 1
        const val FORCE = 2
        internal const val THUMBNAIL_RASTER_MAX_EDGE = 256
        init { System.loadLibrary("rawlab-jni") }

        internal fun shouldUseThumbnailRasterSlot(hasHdrGainMap: Boolean, edge: Int): Boolean =
            hasHdrGainMap && edge in 1..THUMBNAIL_RASTER_MAX_EDGE

        fun supportsHardwareBufferDisplay(): Boolean =
            Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q && runCatching {
                nativeSupportsHardwareBufferDisplay()
            }.getOrDefault(false)

        internal fun shouldAttemptSdrHardwareBuffer(
            sdkInt: Int,
            preferHardwareBuffer: Boolean,
            gpuMode: Int,
            supportsSurfaceDisplay: Boolean,
            hasCachedSize: Boolean,
        ): Boolean =
            preferHardwareBuffer &&
                sdkInt >= Build.VERSION_CODES.Q &&
                gpuMode != CPU &&
                supportsSurfaceDisplay &&
                hasCachedSize

        fun recommendedBatchConcurrency(stageKind: Int): Int = runCatching {
            nativeRecommendedBatchConcurrency(stageKind).coerceIn(1, 8)
        }.getOrDefault(if (stageKind == 2) 1 else 2)

        fun extractEmbeddedThumbnail(
            input: File,
            targetSize: Int,
            fallbackOrientationDegrees: Int = 0,
        ): Bitmap? {
            if (targetSize <= 0 || !input.isFile) return null
            val meta = IntArray(4)
            val payload = runCatching { nativeExtractEmbeddedThumbnail(input.path, meta) }.getOrNull() ?: return null
            return decodeEmbeddedThumbnailPayload(
                payload = payload,
                kind = meta[0],
                flip = meta[1],
                width = meta[2],
                height = meta[3],
                targetSize = targetSize,
                fallbackOrientationDegrees = fallbackOrientationDegrees,
            )
        }

        internal fun extractCaptureMetadata(input: File): Map<String, String>? {
            if (!input.isFile) return null
            val json = try {
                nativeExtractCaptureMetadataJson(input.path)
            } catch (_: Throwable) {
                return null
            } ?: return null
            return parseCaptureMetadataJson(json)
        }

        internal fun parseCaptureMetadataJson(json: String): Map<String, String> {
            val obj = try {
                org.json.JSONObject(json)
            } catch (_: Throwable) {
                return emptyMap()
            }
            val result = LinkedHashMap<String, String>(obj.length())
            val keys = obj.keys()
            while (keys.hasNext()) {
                val key = keys.next()
                if (!obj.isNull(key)) {
                    val value = obj.opt(key)
                    if (value is String) {
                        result[key] = value
                    }
                }
            }
            return result
        }

        fun renderSharpenMaskPreview(
            sourceBitmap: Bitmap,
            radius: Float,
            masking: Float,
            reusableBitmap: Bitmap? = null,
        ): Bitmap? {
            val readable = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && sourceBitmap.config == Bitmap.Config.HARDWARE) {
                sourceBitmap.copy(Bitmap.Config.ARGB_8888, false)
            } else {
                sourceBitmap
            }
            return try {
                nativeRenderSharpenMaskPreview(readable, radius, masking, reusableBitmap)
            } finally {
                if (readable !== sourceBitmap) readable.recycle()
            }
        }

        private val sizeEstimateCache = java.util.Collections.synchronizedMap(
            object : java.util.LinkedHashMap<String, JpegSizeEstimate>(32, 0.75f, true) {
                override fun removeEldestEntry(eldest: MutableMap.MutableEntry<String, JpegSizeEstimate>?): Boolean = size > 32
            }
        )

        internal fun clearJpegSizeEstimateCache() {
            sizeEstimateCache.clear()
        }

        internal fun cachedJpegSizeEstimate(key: String): JpegSizeEstimate? = sizeEstimateCache[key]

        internal fun cacheJpegSizeEstimate(key: String, estimate: JpegSizeEstimate) {
            sizeEstimateCache[key] = estimate
        }

        internal fun estimateJpegFileSize(
            previewBitmap: Bitmap?,
            nativeWidth: Int,
            nativeHeight: Int,
            longEdge: Int?,
            jpegQuality: Int,
            colorSpace: ExportColorSpace,
            isHdr: Boolean,
        ): JpegSizeEstimate? {
            if (nativeWidth <= 0 || nativeHeight <= 0) return null
            val readable = if (previewBitmap != null && Build.VERSION.SDK_INT >= Build.VERSION_CODES.O &&
                previewBitmap.config == Bitmap.Config.HARDWARE) {
                runCatching { previewBitmap.copy(Bitmap.Config.ARGB_8888, false) }.getOrNull()
            } else {
                previewBitmap
            }
            return try {
                val result = nativeEstimateJpegFileSize(
                    readable,
                    nativeWidth,
                    nativeHeight,
                    (longEdge ?: 0).coerceAtLeast(0),
                    ExportJpegQuality.clamped(jpegQuality),
                    colorSpace.nativeValue,
                    if (isHdr) 1 else 0,
                ) ?: return null
                if (result.size < 6) return null
                JpegSizeEstimate(
                    outputWidth = result[3].toInt(),
                    outputHeight = result[4].toInt(),
                    estimatedBytes = result[0],
                    minBytes = result[1],
                    maxBytes = result[2],
                    usedImageSample = result[5] != 0L,
                )
            } finally {
                if (readable != null && readable !== previewBitmap) readable.recycle()
            }
        }

        fun probeNativeDimensions(
            file: File,
            inputKind: PhotoInputKind,
            settings: EditSettings,
        ): Pair<Int, Int>? {
            if (inputKind == PhotoInputKind.RASTER) {
                val opts = BitmapFactory.Options().apply { inJustDecodeBounds = true }
                BitmapFactory.decodeFile(file.path, opts)
                if (opts.outWidth > 0 && opts.outHeight > 0) {
                    val rotation = runCatching { ExifInterface(file).rotationDegrees }.getOrDefault(0)
                    val orientedW = if (rotation == 90 || rotation == 270) opts.outHeight else opts.outWidth
                    val orientedH = if (rotation == 90 || rotation == 270) opts.outWidth else opts.outHeight
                    val sized = runCatching {
                        NativeHDRBridge.geometrySize(orientedW, orientedH, settings.geometry)
                    }.getOrNull()
                    if (sized != null && sized.size == 2 && sized[0] > 0 && sized[1] > 0) {
                        return sized[0] to sized[1]
                    }
                    return orientedW to orientedH
                }
            }
            val info = runCatching {
                NativeHDRBridge.probeSource(file, inputKind == PhotoInputKind.RAW, settings.processing.version)
            }.getOrNull()
            if (info != null && info.width > 0 && info.height > 0) {
                val sized = runCatching { NativeHDRBridge.geometrySize(info, settings.geometry) }.getOrNull()
                if (sized != null && sized.size == 2 && sized[0] > 0 && sized[1] > 0) {
                    return sized[0] to sized[1]
                }
                val swap = info.orientation >= 5
                return (if (swap) info.height else info.width) to (if (swap) info.width else info.height)
            }
            return null
        }

        fun x3fDefaultMode(input: File): X3fMode = when (nativeX3fDefaultMode(input.path)) {
            X3fMode.LEGACY.nativeValue -> X3fMode.LEGACY
            X3fMode.NORMAL.nativeValue -> X3fMode.NORMAL
            else -> error("Invalid native X3F default mode")
        }

        fun validateLook(file: File): LookValidation {
            val result = checkNotNull(NativeLookBridge.validate(file.path))
            val format = when (result.format) {
                1 -> LookFormat.CUBE
                2 -> LookFormat.RLOOK
                3 -> LookFormat.VLT
                else -> LookFormat.UNKNOWN
            }
            if (format == LookFormat.UNKNOWN) throw IOException("Unsupported look format")
            return LookValidation(format, result.version, result.colorState)
        }

        fun inspectLutCompatibility(file: File): String = NativeLookBridge.compatibility(file.path, null).toString(Charsets.UTF_8)
        fun prepareLutCompatibility(file: File, request: String): ByteArray =
            try { NativeLookBridge.compatibility(file.path, request) }
            catch (error: Exception) { throw LUTColorContractException(9) }
        fun compareLutPreviews(candidate: NativeFrame, reference: NativeFrame, conditions: String): String =
            NativeLookBridge.compare(candidate.pixels, candidate.width, candidate.height,
                reference.pixels, reference.width, reference.height, conditions).toString(Charsets.UTF_8)

        fun compileDcp(source: ByteArray, sourceName: String, toneCurve: ByteArray? = null, omitAutomaticBlack: Boolean = false): ByteArray {
            if (source.size.toLong() > MAX_DCP_SOURCE_BYTES)
                throw DcpCompilationException(DcpFailureReason.TOO_LARGE)
            require(sourceName.isNotBlank()) { "Missing DCP source filename" }
            return NativeDcpBridge.compile(source, sourceName.toByteArray(Charsets.UTF_8), toneCurve, omitAutomaticBlack).also {
                if (it.size.toLong() > MAX_DCP_OUTPUT_BYTES)
                    throw DcpCompilationException(DcpFailureReason.TOO_LARGE)
            }
        }

        fun inspectXmpFile(path: String): String = NativeXmpBridge.inspectFile(path)
        fun inspectXmpBytes(data: ByteArray, sourceName: String = ""): String =
            NativeXmpBridge.inspectBytes(data, sourceName)
        fun convertEnhancedProfileXmpFile(path: String): XmpNativeConversionResult =
            NativeXmpBridge.convertEnhancedProfileFile(path)
        fun convertEnhancedProfileXmpBytes(data: ByteArray, sourceName: String = ""): XmpNativeConversionResult =
            NativeXmpBridge.convertEnhancedProfileBytes(data, sourceName)

        // 引擎只收 1 MiB 以内的 JSON，留出非 ASCII 名称多占的字节。
        private const val MAX_PARAMS_JSON_CHARS = 1_000_000
        private const val MAX_DCP_SOURCE_BYTES = 128 * 1024 * 1024L
        private const val MAX_DCP_OUTPUT_BYTES = 64 * 1024 * 1024L
    }
}

private object NativeLookBridge {
    @JvmStatic external fun validate(path: String): NativeLookValidation?
    @JvmStatic external fun compatibility(path: String, request: String?): ByteArray
    @JvmStatic external fun compare(candidate: ByteArray, width: Int, height: Int,
        reference: ByteArray, referenceWidth: Int, referenceHeight: Int, conditions: String): ByteArray
}

private object NativeDcpBridge {
    @JvmStatic external fun compile(source: ByteArray, sourceNameUtf8: ByteArray, toneCurve: ByteArray?, omitAutomaticBlack: Boolean): ByteArray
}

private object NativeXmpBridge {
    @JvmStatic external fun inspectFile(path: String): String
    @JvmStatic external fun inspectBytes(xmlBytes: ByteArray, sourceName: String): String
    @JvmStatic external fun convertEnhancedProfileFile(path: String): XmpNativeConversionResult
    @JvmStatic external fun convertEnhancedProfileBytes(xmlBytes: ByteArray, sourceName: String): XmpNativeConversionResult
}

internal fun exportStagingFile(
    parent: File,
    outputName: String,
    suffix: String,
    id: UUID = UUID.randomUUID(),
): File = File(parent, ".$outputName.$id.part$suffix")

internal fun executeExport(
    output: File,
    suffix: String = output.extension.takeIf { it.isNotEmpty() }?.let { ".$it" }.orEmpty(),
    isCancelled: () -> Boolean,
    renderToStaging: (File) -> Int,
    preserveMetadata: (File) -> Unit = {},
): Int {
    val emptyPlaceholder = output.exists() && output.length() == 0L
    val parent = output.absoluteFile.parentFile ?: File(".")
    val staging = exportStagingFile(parent, output.name, suffix)
        .also(com.rawlab.android.photo.WorkingCopyCleanup::protect)
    fun throwIfCancelled() {
        if (isCancelled()) throw NativeProcessingException(NativeProcessingException.CANCELLED, "Processing cancelled")
    }
    var committed = false
    var completed = false
    try {
        throwIfCancelled()
        val backend = renderToStaging(staging)
        committed = true
        preserveMetadata(staging)
        try {
            Files.move(staging.toPath(), output.toPath(), StandardCopyOption.REPLACE_EXISTING)
        } catch (error: IOException) {
            throw NativeProcessingException(
                NativeProcessingException.OUTPUT_IO_ERROR,
                error.message ?: "Cannot write exported image",
            )
        }
        completed = true
        return backend
    } catch (error: Throwable) {
        val cancelled = (error is NativeProcessingException && error.status == NativeProcessingException.CANCELLED) ||
            error is CancellationException || (!committed && isCancelled())
        if (cancelled && emptyPlaceholder && output.exists() && output.length() == 0L) {
            output.delete()
        }
        if (cancelled && (error !is NativeProcessingException || error.status != NativeProcessingException.CANCELLED)) {
            throw NativeProcessingException(NativeProcessingException.CANCELLED, error.message ?: "Processing cancelled")
        }
        throw error
    } finally {
        if (!completed) staging.delete()
    }
}

internal fun computeEmbeddedThumbnailSampleSize(width: Int, height: Int, targetSize: Int): Int {
    val clamped = targetSize.coerceAtLeast(1)
    val maxDim = maxOf(width, height)
    var sample = 1
    while (maxDim / (sample * 2) >= clamped) {
        sample *= 2
    }
    return sample
}

internal fun applyLibRawFlipToMatrix(matrix: Matrix, flip: Int): Boolean {
    val sx = if ((flip and 1) != 0) -1f else 1f
    val sy = if ((flip and 2) != 0) -1f else 1f
    if (sx != 1f || sy != 1f) {
        matrix.postScale(sx, sy)
    }
    val transpose = (flip and 4) != 0
    if (transpose) {
        matrix.postConcat(Matrix().apply {
            setValues(floatArrayOf(0f, 1f, 0f, 1f, 0f, 0f, 0f, 0f, 1f))
        })
    }
    return transpose
}

internal fun decodeEmbeddedThumbnailPayload(
    payload: ByteArray,
    kind: Int,
    flip: Int,
    width: Int,
    height: Int,
    targetSize: Int,
    fallbackOrientationDegrees: Int = 0,
): Bitmap? {
    val clampedSize = targetSize.coerceAtLeast(1)
    val matrix = Matrix()
    val decoded: Bitmap
    val swapsAxes: Boolean
    when (kind) {
        1 -> {
            val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeByteArray(payload, 0, payload.size, bounds)
            if (bounds.outWidth <= 0 || bounds.outHeight <= 0) return null
            val opts = BitmapFactory.Options().apply {
                inSampleSize = computeEmbeddedThumbnailSampleSize(bounds.outWidth, bounds.outHeight, clampedSize)
                inPreferredConfig = Bitmap.Config.ARGB_8888
            }
            decoded = BitmapFactory.decodeByteArray(payload, 0, payload.size, opts) ?: return null
            swapsAxes = if (flip != 0) {
                applyLibRawFlipToMatrix(matrix, flip)
            } else {
                val exif = runCatching { ExifInterface(ByteArrayInputStream(payload)) }.getOrNull()
                val exifFlipped = exif?.isFlipped == true
                val exifRotation = exif?.rotationDegrees ?: 0
                val rotation = if (exifFlipped || exifRotation != 0) {
                    exifRotation
                } else {
                    ((fallbackOrientationDegrees % 360) + 360) % 360
                }
                if (exifFlipped) matrix.postScale(-1f, 1f)
                if (rotation != 0) matrix.postRotate(rotation.toFloat())
                rotation == 90 || rotation == 270
            }
        }
        2 -> {
            if (width <= 0 || height <= 0) return null
            val requiredBytes = width.toLong() * height.toLong() * 4L
            if (requiredBytes <= 0L || requiredBytes > payload.size.toLong()) return null
            decoded = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888) ?: return null
            decoded.copyPixelsFromBuffer(ByteBuffer.wrap(payload, 0, requiredBytes.toInt()))
            swapsAxes = if (flip != 0) {
                applyLibRawFlipToMatrix(matrix, flip)
            } else {
                val rotation = ((fallbackOrientationDegrees % 360) + 360) % 360
                if (rotation != 0) matrix.postRotate(rotation.toFloat())
                rotation == 90 || rotation == 270
            }
        }
        else -> return null
    }

    val orientedW = if (swapsAxes) decoded.height else decoded.width
    val orientedH = if (swapsAxes) decoded.width else decoded.height
    val scale = minOf(1f, clampedSize.toFloat() / maxOf(orientedW, orientedH).coerceAtLeast(1))
    if (matrix.isIdentity && scale >= 1f) return decoded
    if (scale < 1f) matrix.postScale(scale, scale)
    return try {
        val transformed = Bitmap.createBitmap(decoded, 0, 0, decoded.width, decoded.height, matrix, true)
        if (transformed !== decoded) {
            decoded.recycle()
        }
        transformed
    } catch (_: Throwable) {
        decoded.recycle()
        null
    }
}

internal fun stage4ProbeSettings(
    settings: EditSettings,
    inputKind: PhotoInputKind,
): EditSettings {
    val effective = settings.effectiveFor(inputKind)
    return effective.copy(
        film = "neutral",
        recipeID = null,
        masterRecipeSettingsVersion = 3,
        strength = 1f,
        contrast = 1f,
        toneCurve = 0f,
        saturation = 1f,
        calibration = effective.renderCalibration,
        effects = com.rawlab.android.settings.PhotoEffectsSettings(),
        sharpening = 0f,
        hsl = com.rawlab.android.settings.HslSettings(),
        blackPoint = 0f,
        whitePoint = 0f,
        vibrance = 0f,
        clarity = 0f,
        dehaze = 0f,
        texture = 0f,
        pointColor = com.rawlab.android.settings.PointColorSettings(),
        selectiveColor = com.rawlab.android.settings.SelectiveColorSettings(),
        bwMixer = com.rawlab.android.settings.BwMixerSettings(),
        sharpenV2 = com.rawlab.android.settings.SharpenV2Settings(),
        filmOptics = com.rawlab.android.settings.FilmOpticsSettings(),
        colorGrading = com.rawlab.android.settings.ColorGradingSettings(),
        curve = com.rawlab.android.settings.ToneCurveSettings(),
        localMasks = com.rawlab.android.settings.LocalMaskStackSettings(),
        spotHeal = settings.spotHeal,
        filmEmulsionJson = null,
    )
}
