package com.rawlab.android.editor.render

import android.graphics.Bitmap
import android.system.Os
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.engine.renderCaptureSharpeningMaskPreview
import com.rawlab.android.engine.HDRProgressListener
import com.rawlab.android.engine.NativeHDRBridge
import com.rawlab.android.engine.NativeHDRPairRef
import com.rawlab.android.photo.HDRSourceInfo
import com.rawlab.android.engine.NativeHDRImage
import com.rawlab.android.engine.requireAsset
import com.rawlab.android.settings.HDRSettings
import com.rawlab.android.settings.HDRCameraDevelopmentSettings
import com.rawlab.android.settings.withHDRMode
import com.rawlab.android.settings.requireProRAWDecoder
import com.rawlab.android.settings.requireHDRDecodeVersion
import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.OutputSharpening
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.format.TiffCompression
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.engine.NativeFrame
import com.rawlab.android.engine.NativeRoiBounds
import com.rawlab.android.engine.NativeRoiFrame
import com.rawlab.android.engine.RgbHistogram
import com.rawlab.android.editor.canvas.NormalizedRect
import com.rawlab.android.photo.PhotoStorage
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.HslTargetAvailability
import com.rawlab.android.settings.HslTargetRevision
import com.rawlab.android.settings.HslTargetSample
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.settings.PhotoEditState
import java.io.Closeable
import java.io.File
import java.util.IdentityHashMap

internal class EditorRenderer(
    private val storage: PhotoStorage,
    private val restore: (PhotoIdentity, Boolean) -> PhotoEditState?,
    private val debuggable: Boolean,
    private val destinationDeleter: ExportDestinationDeleter = ExportDestinationDeleter { destination, original ->
        storage.deleteIncompleteDocument(destination, original)
    },
    private val engineFactory: () -> RenderEngine = {
        NativeRenderEngine(
            NativeProcessor(
                lensDatabase = storage.lensDatabase(),
                inputProfileDirectory = storage.cameraInputProfileDirectory,
            )
        )
    },
    private val hdrBridge: HdrRenderBridge = NativeHdrRenderBridge,
    private val repairOnOpen: (PhotoIdentity, Boolean) -> com.rawlab.android.settings.OpenX3fRepairResult? = { identity, isX3f ->
        restore(identity, isX3f)?.let { com.rawlab.android.settings.OpenX3fRepairResult(it) }
    },
) {
    internal interface HdrImageHandle : Closeable {
        val sourceInfo: HDRSourceInfo
        val outputNativeWidth: Int
        val outputNativeHeight: Int
        fun snapshot(): HDRPreviewFrame
        fun snapshot(headroomOverride: Float): HDRPreviewFrame = snapshot()
        fun sdrBitmap(): Bitmap
    }

    internal class HdrRoiHandle(val image: HdrImageHandle, val bounds: NativeRoiBounds)

    internal interface RenderEngine : Closeable {
        fun setGpuMode(mode: Int)
        fun cancellationGeneration(): Long
        fun cancelPreview()
        fun releaseRasterCache()
        fun preview(
            input: File,
            lut: File?,
            settings: EditSettings,
            edge: Int,
            interactive: Boolean,
            inputKind: PhotoInputKind,
            cancellationGeneration: Long = -1L,
        ): NativeFrame
        fun preview(
            input: File,
            lut: File?,
            settings: EditSettings,
            edge: Int,
            interactive: Boolean,
            inputKind: PhotoInputKind,
            cancellationGeneration: Long = -1L,
            preferHardwareBuffer: Boolean,
        ): NativeFrame = preview(input, lut, settings, edge, interactive, inputKind, cancellationGeneration)
        fun previewRoi(
            input: File,
            lut: File?,
            settings: EditSettings,
            x0: Float,
            y0: Float,
            x1: Float,
            y1: Float,
            maxOutputLongEdge: Int,
            inputKind: PhotoInputKind,
            cancellationGeneration: Long = -1L,
        ): NativeRoiFrame = throw UnsupportedOperationException("previewRoi")
        fun sampleHsl(
            input: File,
            lut: File?,
            settings: EditSettings,
            edge: Int,
            interactive: Boolean,
            inputKind: PhotoInputKind,
            revision: HslTargetRevision,
            x: Float,
            y: Float,
            cancellationGeneration: Long = -1L,
        ): HslTargetSample
        fun sampleWhiteBalance(
            input: File,
            lut: File?,
            settings: EditSettings,
            edge: Int,
            inputKind: PhotoInputKind,
            x: Float,
            y: Float,
            cancellationGeneration: Long = -1L,
            probeEdge: Int = 0,
        ): NativeProcessor.WbProbeSample = error("unused")
        fun export(
            input: File,
            lut: File?,
            settings: EditSettings,
            output: File,
            format: ExportFormat,
            longEdge: Int?,
            inputKind: PhotoInputKind,
            cancellationGeneration: Long = -1L,
        ): Int
        fun export(
            input: File,
            lut: File?,
            settings: EditSettings,
            output: File,
            format: ExportFormat,
            longEdge: Int?,
            inputKind: PhotoInputKind,
            cancellationGeneration: Long,
            outputSharpening: OutputSharpening,
        ): Int = export(input, lut, settings, output, format, longEdge, inputKind, cancellationGeneration)
        fun export(
            input: File,
            lut: File?,
            settings: EditSettings,
            output: File,
            format: ExportFormat,
            longEdge: Int?,
            inputKind: PhotoInputKind,
            cancellationGeneration: Long,
            outputSharpening: OutputSharpening,
            tiffCompression: TiffCompression,
            exportColorSpace: ExportColorSpace,
        ): Int = export(input, lut, settings, output, format, longEdge, inputKind, cancellationGeneration, outputSharpening)
        fun export(
            input: File,
            lut: File?,
            settings: EditSettings,
            output: File,
            format: ExportFormat,
            longEdge: Int?,
            inputKind: PhotoInputKind,
            cancellationGeneration: Long,
            outputSharpening: OutputSharpening,
            tiffCompression: TiffCompression,
            exportColorSpace: ExportColorSpace,
            includeLocation: Boolean,
            includeSerialNumbers: Boolean,
        ): Int = export(input, lut, settings, output, format, longEdge, inputKind, cancellationGeneration,
            outputSharpening, tiffCompression, exportColorSpace)
        fun export(
            input: File,
            lut: File?,
            settings: EditSettings,
            output: File,
            format: ExportFormat,
            longEdge: Int?,
            inputKind: PhotoInputKind,
            cancellationGeneration: Long,
            outputSharpening: OutputSharpening,
            tiffCompression: TiffCompression,
            exportColorSpace: ExportColorSpace,
            jpegQuality: Int,
            includeLocation: Boolean,
            includeSerialNumbers: Boolean,
        ): Int = export(input, lut, settings, output, format, longEdge, inputKind, cancellationGeneration,
            outputSharpening, tiffCompression, exportColorSpace, includeLocation, includeSerialNumbers)
        fun autoExposure(input: File, settings: EditSettings, inputKind: PhotoInputKind): Float
        fun decodeHDRCamera(
            file: File,
            info: HDRSourceInfo,
            edge: Int,
            cancellationGeneration: Long = -1L,
            camera: HDRCameraDevelopmentSettings = HDRCameraDevelopmentSettings(),
            profileDirectory: File? = null,
        ): HdrImageHandle
        fun decodeHDRCamera(
            file: File,
            info: HDRSourceInfo,
            edge: Int,
            cancellationGeneration: Long,
            camera: HDRCameraDevelopmentSettings,
            profileDirectory: File?,
            progress: HDRProgressListener?,
        ): HdrImageHandle = decodeHDRCamera(file, info, edge, cancellationGeneration, camera, profileDirectory)
        fun decodeHDRCamera(
            file: File, info: HDRSourceInfo, edge: Int, cancellationGeneration: Long,
            camera: HDRCameraDevelopmentSettings, profileDirectory: File?,
            progress: HDRProgressListener?, rawDetail: Boolean,
            captureSharpening: com.rawlab.android.settings.CaptureSharpeningSettings? = null,
        ): HdrImageHandle = decodeHDRCamera(file, info, edge, cancellationGeneration, camera, profileDirectory, progress)
        fun renderHDR(
            source: HdrImageHandle,
            settings: HDRSettings,
            edge: Int,
            cancellationGeneration: Long = -1L,
            lookDirectory: File? = null,
        ): HdrImageHandle
        fun renderHDR(
            source: HdrImageHandle,
            settings: HDRSettings,
            edge: Int,
            cancellationGeneration: Long,
            lookDirectory: File?,
            progress: HDRProgressListener?,
        ): HdrImageHandle = renderHDR(source, settings, edge, cancellationGeneration, lookDirectory)
        fun renderHDR(
            source: HdrImageHandle,
            settings: HDRSettings,
            edge: Int,
            cancellationGeneration: Long,
            lookDirectory: File?,
            progress: HDRProgressListener?,
            outputSharpening: OutputSharpening,
        ): HdrImageHandle = renderHDR(source, settings, edge, cancellationGeneration, lookDirectory, progress)
        fun renderHDR(
            source: HdrImageHandle,
            settings: HDRSettings,
            edge: Int,
            cancellationGeneration: Long,
            lookDirectory: File?,
            progress: HDRProgressListener?,
            outputSharpening: OutputSharpening,
            interactive: Boolean,
        ): HdrImageHandle = renderHDR(source, settings, edge, cancellationGeneration, lookDirectory, progress, outputSharpening)
        fun renderHDRRoi(
            source: HdrImageHandle,
            settings: HDRSettings,
            x0: Float,
            y0: Float,
            x1: Float,
            y1: Float,
            maxOutputLongEdge: Int,
            baseContentHeadroom: Float,
            cancellationGeneration: Long = -1L,
            lookDirectory: File? = null,
        ): HdrRoiHandle = throw UnsupportedOperationException("renderHDRRoi")
        fun renderHDRCameraRawRoi(
            file: File, info: HDRSourceInfo, settings: HDRSettings,
            x0: Float, y0: Float, x1: Float, y1: Float, maxOutputLongEdge: Int, baseContentHeadroom: Float,
            cancellationGeneration: Long = -1L, lookDirectory: File? = null, profileDirectory: File? = null,
            rawDetail: Boolean = true, captureSharpening: com.rawlab.android.settings.CaptureSharpeningSettings? = null,
        ): HdrRoiHandle = throw UnsupportedOperationException("renderHDRCameraRawRoi")
        fun renderHDRFileRoi(
            file: File,
            info: HDRSourceInfo,
            settings: HDRSettings,
            x0: Float,
            y0: Float,
            x1: Float,
            y1: Float,
            maxOutputLongEdge: Int,
            baseContentHeadroom: Float,
            cancellationGeneration: Long = -1L,
            lookDirectory: File? = null,
        ): HdrRoiHandle = throw UnsupportedOperationException("renderHDRFileRoi")
        fun clearHDRSessionCache() = Unit
        fun sampleHDRHsl(
            source: HdrImageHandle,
            settings: HDRSettings,
            edge: Int,
            revision: HslTargetRevision,
            x: Float,
            y: Float,
            cancellationGeneration: Long,
            lookDirectory: File? = null,
        ): HslTargetSample
        fun estimateHDRExposure(source: HdrImageHandle, settings: HDRSettings, cancellationGeneration: Long): Float
        fun exportProRAW(
            file: File,
            info: HDRSourceInfo,
            edits: EditSettings,
            output: File,
            keepHDR: Boolean,
            edge: Int,
            cancellationGeneration: Long = -1L,
            lookDirectory: File? = null,
        )
        fun exportProRAW(
            file: File,
            info: HDRSourceInfo,
            edits: EditSettings,
            output: File,
            keepHDR: Boolean,
            edge: Int,
            cancellationGeneration: Long,
            lookDirectory: File?,
            progress: HDRProgressListener?,
        ) = exportProRAW(file, info, edits, output, keepHDR, edge, cancellationGeneration, lookDirectory)
        fun exportProRAW(
            file: File,
            info: HDRSourceInfo,
            edits: EditSettings,
            output: File,
            keepHDR: Boolean,
            edge: Int,
            cancellationGeneration: Long,
            lookDirectory: File?,
            progress: HDRProgressListener?,
            outputSharpening: OutputSharpening,
        ) = exportProRAW(file, info, edits, output, keepHDR, edge, cancellationGeneration, lookDirectory, progress)
        fun exportProRAW(
            file: File,
            info: HDRSourceInfo,
            edits: EditSettings,
            output: File,
            keepHDR: Boolean,
            edge: Int,
            cancellationGeneration: Long,
            lookDirectory: File?,
            progress: HDRProgressListener?,
            outputSharpening: OutputSharpening,
            includeLocation: Boolean,
            includeSerialNumbers: Boolean,
        ) = exportProRAW(file, info, edits, output, keepHDR, edge, cancellationGeneration, lookDirectory, progress, outputSharpening)
        fun exportProRAW(
            file: File,
            info: HDRSourceInfo,
            edits: EditSettings,
            output: File,
            keepHDR: Boolean,
            edge: Int,
            cancellationGeneration: Long,
            lookDirectory: File?,
            progress: HDRProgressListener?,
            outputSharpening: OutputSharpening,
            jpegQuality: Int,
            includeLocation: Boolean,
            includeSerialNumbers: Boolean,
        ) = exportProRAW(file, info, edits, output, keepHDR, edge, cancellationGeneration, lookDirectory,
            progress, outputSharpening, includeLocation, includeSerialNumbers)
        fun exportRasterStream(
            file: File,
            info: HDRSourceInfo,
            edits: EditSettings,
            output: File,
            keepHDR: Boolean,
            edge: Int,
            cancellationGeneration: Long = -1L,
            lookDirectory: File? = null,
            progress: HDRProgressListener? = null,
            outputSharpening: OutputSharpening = OutputSharpening.OFF,
            jpegQuality: Int = com.rawlab.android.format.ExportJpegQuality.DEFAULT,
            includeLocation: Boolean = false,
            includeSerialNumbers: Boolean = false,
        ) {
            error("exportRasterStream unsupported")
        }
        fun sessionHandle(): Long = 0L
        fun renderCaptureSharpeningMaskPreview(
            input: File, lut: File?, settings: EditSettings, maxOutputLongEdge: Int,
            hdrLookDirectory: File? = null, hdrCameraProfileDirectory: File? = null,
        ): Bitmap? = null
    }

    internal interface HdrSourceHandle : Closeable {
        val image: HdrImageHandle
    }

    internal interface HdrRenderBridge {
        fun cameraFraming(file: File, info: HDRSourceInfo, processingVersion: Int): HDRSourceInfo
        fun geometrySize(info: HDRSourceInfo, geometry: GeometrySettings): IntArray
        fun acquireCamera(
            file: File,
            info: HDRSourceInfo,
            edge: Int,
            camera: HDRCameraDevelopmentSettings?,
            lensDatabase: File?,
            decode: () -> HdrImageHandle,
        ): HdrSourceHandle
        fun acquireCamera(
            file: File, info: HDRSourceInfo, edge: Int, camera: HDRCameraDevelopmentSettings?,
            lensDatabase: File?, rawDetail: Boolean,
            captureSharpening: com.rawlab.android.settings.CaptureSharpeningSettings? = null,
            decode: () -> HdrImageHandle,
        ): HdrSourceHandle = acquireCamera(file, info, edge, camera, lensDatabase, decode)
        fun acquireGainMap(file: File, info: HDRSourceInfo, edge: Int): HdrSourceHandle
        fun decodeGainMap(file: File, info: HDRSourceInfo, edge: Int): HdrImageHandle
        fun decodeGainMap(
            file: File,
            info: HDRSourceInfo,
            edge: Int,
            sessionHandle: Long,
            cancellationGeneration: Long,
            progress: HDRProgressListener?,
        ): HdrImageHandle = decodeGainMap(file, info, edge)
        fun exportJpeg(rendered: HdrImageHandle, metadataSource: File?, output: File)
        fun exportJpeg(
            rendered: HdrImageHandle,
            metadataSource: File?,
            output: File,
            sessionHandle: Long,
            cancellationGeneration: Long,
            progress: HDRProgressListener?,
        ) = exportJpeg(rendered, metadataSource, output)
        fun exportJpeg(
            rendered: HdrImageHandle,
            metadataSource: File?,
            output: File,
            sessionHandle: Long,
            cancellationGeneration: Long,
            progress: HDRProgressListener?,
            includeLocation: Boolean,
            includeSerialNumbers: Boolean,
        ) = exportJpeg(rendered, metadataSource, output, sessionHandle, cancellationGeneration, progress)
        fun exportJpeg(
            rendered: HdrImageHandle,
            metadataSource: File?,
            output: File,
            sessionHandle: Long,
            cancellationGeneration: Long,
            progress: HDRProgressListener?,
            includeLocation: Boolean,
            includeSerialNumbers: Boolean,
            jpegQuality: Int,
        ) = exportJpeg(rendered, metadataSource, output, sessionHandle, cancellationGeneration, progress, includeLocation, includeSerialNumbers)
        fun exportSdr(rendered: HdrImageHandle, metadataSource: File?, output: File, format: Int)
        fun exportSdr(
            rendered: HdrImageHandle,
            metadataSource: File?,
            output: File,
            format: Int,
            sessionHandle: Long,
            cancellationGeneration: Long,
            progress: HDRProgressListener?,
        ) = exportSdr(rendered, metadataSource, output, format)
        fun exportSdr(
            rendered: HdrImageHandle,
            metadataSource: File?,
            output: File,
            format: Int,
            sessionHandle: Long,
            cancellationGeneration: Long,
            progress: HDRProgressListener?,
            includeLocation: Boolean,
            includeSerialNumbers: Boolean,
        ) = exportSdr(rendered, metadataSource, output, format, sessionHandle, cancellationGeneration, progress)
        fun exportSdr(
            rendered: HdrImageHandle,
            metadataSource: File?,
            output: File,
            format: Int,
            sessionHandle: Long,
            cancellationGeneration: Long,
            progress: HDRProgressListener?,
            includeLocation: Boolean,
            includeSerialNumbers: Boolean,
            jpegQuality: Int,
        ) = exportSdr(rendered, metadataSource, output, format, sessionHandle, cancellationGeneration, progress, includeLocation, includeSerialNumbers)
        fun clearCache()
    }

    private class NativeHdrImageHandle(val underlying: NativeHDRImage) : HdrImageHandle {
        override val sourceInfo: HDRSourceInfo get() = underlying.sourceInfo
        override val outputNativeWidth: Int get() = underlying.outputNativeWidth
        override val outputNativeHeight: Int get() = underlying.outputNativeHeight
        override fun snapshot(): HDRPreviewFrame = underlying.snapshot(0f)
        override fun snapshot(headroomOverride: Float): HDRPreviewFrame = underlying.snapshot(headroomOverride)
        override fun sdrBitmap(): Bitmap = underlying.sdrBitmap()
        override fun close() = underlying.close()
    }

    private class NativeRenderEngine(private val native: NativeProcessor) : RenderEngine {
        override fun setGpuMode(mode: Int) = native.setGpuMode(mode)
        override fun cancellationGeneration(): Long = native.cancellationGeneration()
        override fun cancelPreview() = native.cancelPreview()
        override fun releaseRasterCache() = native.releaseRasterCache()
        override fun preview(
            input: File,
            lut: File?,
            settings: EditSettings,
            edge: Int,
            interactive: Boolean,
            inputKind: PhotoInputKind,
            cancellationGeneration: Long,
        ): NativeFrame = native.preview(input, lut, settings, edge, interactive, inputKind, cancellationGeneration)
        override fun preview(
            input: File,
            lut: File?,
            settings: EditSettings,
            edge: Int,
            interactive: Boolean,
            inputKind: PhotoInputKind,
            cancellationGeneration: Long,
            preferHardwareBuffer: Boolean,
        ): NativeFrame = native.preview(
            input, lut, settings, edge, interactive, inputKind, cancellationGeneration,
            preferHardwareBuffer = preferHardwareBuffer,
        )
        override fun previewRoi(
            input: File,
            lut: File?,
            settings: EditSettings,
            x0: Float,
            y0: Float,
            x1: Float,
            y1: Float,
            maxOutputLongEdge: Int,
            inputKind: PhotoInputKind,
            cancellationGeneration: Long,
        ): NativeRoiFrame = native.previewRoi(input, lut, settings, x0, y0, x1, y1, maxOutputLongEdge, inputKind, cancellationGeneration)
        override fun sampleHsl(
            input: File,
            lut: File?,
            settings: EditSettings,
            edge: Int,
            interactive: Boolean,
            inputKind: PhotoInputKind,
            revision: HslTargetRevision,
            x: Float,
            y: Float,
            cancellationGeneration: Long,
        ): HslTargetSample = native.sampleHsl(input, lut, settings, edge, interactive, inputKind, revision, x, y, cancellationGeneration)
        override fun sampleWhiteBalance(
            input: File,
            lut: File?,
            settings: EditSettings,
            edge: Int,
            inputKind: PhotoInputKind,
            x: Float,
            y: Float,
            cancellationGeneration: Long,
            probeEdge: Int,
        ): NativeProcessor.WbProbeSample = native.sampleWhiteBalance(input, lut, settings, edge, inputKind, x, y,
            cancellationGeneration = cancellationGeneration, probeEdge = probeEdge)
        override fun export(
            input: File, lut: File?, settings: EditSettings, output: File, format: ExportFormat,
            longEdge: Int?, inputKind: PhotoInputKind, cancellationGeneration: Long,
        ): Int = export(input, lut, settings, output, format, longEdge, inputKind, cancellationGeneration, OutputSharpening.OFF)
        override fun export(
            input: File, lut: File?, settings: EditSettings, output: File, format: ExportFormat,
            longEdge: Int?, inputKind: PhotoInputKind, cancellationGeneration: Long, outputSharpening: OutputSharpening,
        ): Int = export(input, lut, settings, output, format, longEdge, inputKind, cancellationGeneration,
            outputSharpening, TiffCompression.DEFLATE, ExportColorSpace.SRGB)
        override fun export(
            input: File, lut: File?, settings: EditSettings, output: File, format: ExportFormat,
            longEdge: Int?, inputKind: PhotoInputKind, cancellationGeneration: Long, outputSharpening: OutputSharpening,
            tiffCompression: TiffCompression, exportColorSpace: ExportColorSpace,
        ): Int = export(input, lut, settings, output, format, longEdge, inputKind, cancellationGeneration,
            outputSharpening, tiffCompression, exportColorSpace, includeLocation = false, includeSerialNumbers = false)
        override fun export(
            input: File, lut: File?, settings: EditSettings, output: File, format: ExportFormat,
            longEdge: Int?, inputKind: PhotoInputKind, cancellationGeneration: Long, outputSharpening: OutputSharpening,
            tiffCompression: TiffCompression, exportColorSpace: ExportColorSpace,
            includeLocation: Boolean, includeSerialNumbers: Boolean,
        ): Int = export(
            input, lut, settings, output, format, longEdge, inputKind, cancellationGeneration,
            outputSharpening, tiffCompression, exportColorSpace,
            com.rawlab.android.format.ExportJpegQuality.DEFAULT, includeLocation, includeSerialNumbers,
        )
        override fun export(
            input: File,
            lut: File?,
            settings: EditSettings,
            output: File,
            format: ExportFormat,
            longEdge: Int?,
            inputKind: PhotoInputKind,
            cancellationGeneration: Long,
            outputSharpening: OutputSharpening,
            tiffCompression: TiffCompression,
            exportColorSpace: ExportColorSpace,
            jpegQuality: Int,
            includeLocation: Boolean,
            includeSerialNumbers: Boolean,
        ): Int {
            return native.export(input, lut, settings, output, format, longEdge, inputKind,
                cancellationGeneration, outputSharpening, tiffCompression, exportColorSpace,
                jpegQuality, includeLocation, includeSerialNumbers)
        }
        override fun autoExposure(input: File, settings: EditSettings, inputKind: PhotoInputKind): Float =
            native.autoExposure(input, settings, inputKind)
        override fun decodeHDRCamera(
            file: File,
            info: HDRSourceInfo,
            edge: Int,
            cancellationGeneration: Long,
            camera: HDRCameraDevelopmentSettings,
            profileDirectory: File?,
        ): HdrImageHandle = decodeHDRCamera(file, info, edge, cancellationGeneration, camera, profileDirectory, null, true)
        override fun decodeHDRCamera(
            file: File,
            info: HDRSourceInfo,
            edge: Int,
            cancellationGeneration: Long,
            camera: HDRCameraDevelopmentSettings,
            profileDirectory: File?,
            progress: HDRProgressListener?,
        ): HdrImageHandle = decodeHDRCamera(file, info, edge, cancellationGeneration, camera, profileDirectory, progress, true)
        override fun decodeHDRCamera(
            file: File, info: HDRSourceInfo, edge: Int, cancellationGeneration: Long,
            camera: HDRCameraDevelopmentSettings, profileDirectory: File?,
            progress: HDRProgressListener?, rawDetail: Boolean,
            captureSharpening: com.rawlab.android.settings.CaptureSharpeningSettings?,
        ): HdrImageHandle = NativeHdrImageHandle(
            native.decodeHDRCamera(file, info, edge, cancellationGeneration, camera, profileDirectory, progress, rawDetail, captureSharpening)
        )
        override fun renderHDR(
            source: HdrImageHandle,
            settings: HDRSettings,
            edge: Int,
            cancellationGeneration: Long,
            lookDirectory: File?,
        ): HdrImageHandle = renderHDR(source, settings, edge, cancellationGeneration, lookDirectory, null)
        override fun renderHDR(
            source: HdrImageHandle,
            settings: HDRSettings,
            edge: Int,
            cancellationGeneration: Long,
            lookDirectory: File?,
            progress: HDRProgressListener?,
        ): HdrImageHandle = renderHDR(source, settings, edge, cancellationGeneration, lookDirectory, progress, OutputSharpening.OFF)
        override fun renderHDR(
            source: HdrImageHandle,
            settings: HDRSettings,
            edge: Int,
            cancellationGeneration: Long,
            lookDirectory: File?,
            progress: HDRProgressListener?,
            outputSharpening: OutputSharpening,
        ): HdrImageHandle = renderHDR(source, settings, edge, cancellationGeneration, lookDirectory, progress, outputSharpening, false)
        override fun renderHDR(
            source: HdrImageHandle,
            settings: HDRSettings,
            edge: Int,
            cancellationGeneration: Long,
            lookDirectory: File?,
            progress: HDRProgressListener?,
            outputSharpening: OutputSharpening,
            interactive: Boolean,
        ): HdrImageHandle = NativeHdrImageHandle(
            native.renderHDR((source as NativeHdrImageHandle).underlying, settings, edge, cancellationGeneration, lookDirectory, progress, outputSharpening, interactive),
        )
        override fun renderHDRRoi(
            source: HdrImageHandle,
            settings: HDRSettings,
            x0: Float,
            y0: Float,
            x1: Float,
            y1: Float,
            maxOutputLongEdge: Int,
            baseContentHeadroom: Float,
            cancellationGeneration: Long,
            lookDirectory: File?,
        ): HdrRoiHandle = native.renderHDRRoi(
            (source as NativeHdrImageHandle).underlying, settings, x0, y0, x1, y1,
            maxOutputLongEdge, baseContentHeadroom, cancellationGeneration, lookDirectory,
        ).let { HdrRoiHandle(NativeHdrImageHandle(it.image), it.bounds) }
        override fun renderHDRCameraRawRoi(
            file: File, info: HDRSourceInfo, settings: HDRSettings,
            x0: Float, y0: Float, x1: Float, y1: Float, maxOutputLongEdge: Int, baseContentHeadroom: Float,
            cancellationGeneration: Long, lookDirectory: File?, profileDirectory: File?,
            rawDetail: Boolean, captureSharpening: com.rawlab.android.settings.CaptureSharpeningSettings?,
        ): HdrRoiHandle = native.renderHDRCameraRawRoi(
            file, info, settings, x0, y0, x1, y1, maxOutputLongEdge, baseContentHeadroom,
            cancellationGeneration, lookDirectory, profileDirectory, rawDetail, captureSharpening,
        ).let { HdrRoiHandle(NativeHdrImageHandle(it.image), it.bounds) }
        override fun renderHDRFileRoi(
            file: File,
            info: HDRSourceInfo,
            settings: HDRSettings,
            x0: Float,
            y0: Float,
            x1: Float,
            y1: Float,
            maxOutputLongEdge: Int,
            baseContentHeadroom: Float,
            cancellationGeneration: Long,
            lookDirectory: File?,
        ): HdrRoiHandle = native.renderHDRFileRoi(
            file, info, settings, x0, y0, x1, y1, maxOutputLongEdge, baseContentHeadroom,
            cancellationGeneration, lookDirectory,
        ).let { HdrRoiHandle(NativeHdrImageHandle(it.image), it.bounds) }
        override fun clearHDRSessionCache() = native.clearHDRSessionCache()
        override fun sampleHDRHsl(
            source: HdrImageHandle,
            settings: HDRSettings,
            edge: Int,
            revision: HslTargetRevision,
            x: Float,
            y: Float,
            cancellationGeneration: Long,
            lookDirectory: File?,
        ): HslTargetSample = native.sampleHDRHsl(
            (source as NativeHdrImageHandle).underlying, settings, edge, revision, x, y, cancellationGeneration, lookDirectory
        )
        override fun estimateHDRExposure(source: HdrImageHandle, settings: HDRSettings, cancellationGeneration: Long): Float =
            native.estimateHDRExposure((source as NativeHdrImageHandle).underlying, settings, cancellationGeneration)
        override fun exportProRAW(
            file: File,
            info: HDRSourceInfo,
            edits: EditSettings,
            output: File,
            keepHDR: Boolean,
            edge: Int,
            cancellationGeneration: Long,
            lookDirectory: File?,
        ) = exportProRAW(file, info, edits, output, keepHDR, edge, cancellationGeneration, lookDirectory, null)
        override fun exportProRAW(
            file: File,
            info: HDRSourceInfo,
            edits: EditSettings,
            output: File,
            keepHDR: Boolean,
            edge: Int,
            cancellationGeneration: Long,
            lookDirectory: File?,
            progress: HDRProgressListener?,
        ) = exportProRAW(file, info, edits, output, keepHDR, edge, cancellationGeneration, lookDirectory, progress, OutputSharpening.OFF)
        override fun exportProRAW(
            file: File,
            info: HDRSourceInfo,
            edits: EditSettings,
            output: File,
            keepHDR: Boolean,
            edge: Int,
            cancellationGeneration: Long,
            lookDirectory: File?,
            progress: HDRProgressListener?,
            outputSharpening: OutputSharpening,
        ) = exportProRAW(file, info, edits, output, keepHDR, edge, cancellationGeneration, lookDirectory,
            progress, outputSharpening, includeLocation = false, includeSerialNumbers = false)
        override fun exportProRAW(
            file: File,
            info: HDRSourceInfo,
            edits: EditSettings,
            output: File,
            keepHDR: Boolean,
            edge: Int,
            cancellationGeneration: Long,
            lookDirectory: File?,
            progress: HDRProgressListener?,
            outputSharpening: OutputSharpening,
            includeLocation: Boolean,
            includeSerialNumbers: Boolean,
        ) = exportProRAW(
            file, info, edits, output, keepHDR, edge, cancellationGeneration, lookDirectory,
            progress, outputSharpening, com.rawlab.android.format.ExportJpegQuality.DEFAULT,
            includeLocation, includeSerialNumbers,
        )
        override fun exportProRAW(
            file: File,
            info: HDRSourceInfo,
            edits: EditSettings,
            output: File,
            keepHDR: Boolean,
            edge: Int,
            cancellationGeneration: Long,
            lookDirectory: File?,
            progress: HDRProgressListener?,
            outputSharpening: OutputSharpening,
            jpegQuality: Int,
            includeLocation: Boolean,
            includeSerialNumbers: Boolean,
        ) = native.exportProRAW(file, info, edits, output, keepHDR, edge, cancellationGeneration, lookDirectory,
            progress, outputSharpening, jpegQuality, includeLocation, includeSerialNumbers)
        override fun exportRasterStream(
            file: File,
            info: HDRSourceInfo,
            edits: EditSettings,
            output: File,
            keepHDR: Boolean,
            edge: Int,
            cancellationGeneration: Long,
            lookDirectory: File?,
            progress: HDRProgressListener?,
            outputSharpening: OutputSharpening,
            jpegQuality: Int,
            includeLocation: Boolean,
            includeSerialNumbers: Boolean,
        ) = native.exportRasterStream(file, info, edits, output, keepHDR, edge, cancellationGeneration, lookDirectory,
            progress, outputSharpening, jpegQuality, includeLocation, includeSerialNumbers)
        override fun sessionHandle(): Long = native.sessionHandle()
        override fun renderCaptureSharpeningMaskPreview(
            input: File, lut: File?, settings: EditSettings, maxOutputLongEdge: Int,
            hdrLookDirectory: File?, hdrCameraProfileDirectory: File?,
        ): Bitmap? = native.renderCaptureSharpeningMaskPreview(
            input, lut, settings, maxOutputLongEdge, hdrLookDirectory, hdrCameraProfileDirectory,
        )
        override fun close() = native.close()
    }

    private object NativeHdrRenderBridge : HdrRenderBridge {
        override fun cameraFraming(file: File, info: HDRSourceInfo, processingVersion: Int): HDRSourceInfo =
            NativeHDRBridge.cameraFraming(file, info, processingVersion)
        override fun geometrySize(info: HDRSourceInfo, geometry: GeometrySettings): IntArray =
            NativeHDRBridge.geometrySize(info, geometry)
        override fun acquireCamera(
            file: File,
            info: HDRSourceInfo,
            edge: Int,
            camera: HDRCameraDevelopmentSettings?,
            lensDatabase: File?,
            decode: () -> HdrImageHandle,
        ): HdrSourceHandle = acquireCamera(file, info, edge, camera, lensDatabase, true, null, decode)
        override fun acquireCamera(
            file: File,
            info: HDRSourceInfo,
            edge: Int,
            camera: HDRCameraDevelopmentSettings?,
            lensDatabase: File?,
            rawDetail: Boolean, captureSharpening: com.rawlab.android.settings.CaptureSharpeningSettings?,
            decode: () -> HdrImageHandle,
        ): HdrSourceHandle {
            val lease = com.rawlab.android.engine.HDRSourceCache.acquire(file, info, edge, camera, lensDatabase, rawDetail, captureSharpening) {
                (decode() as NativeHdrImageHandle).underlying
            }
            return object : HdrSourceHandle {
                override val image: HdrImageHandle = NativeHdrImageHandle(lease.image)
                override fun close() = lease.close()
            }
        }
        override fun acquireGainMap(file: File, info: HDRSourceInfo, edge: Int): HdrSourceHandle {
            val lease = com.rawlab.android.engine.HDRSourceCache.acquire(file, info, edge)
            return object : HdrSourceHandle {
                override val image: HdrImageHandle = NativeHdrImageHandle(lease.image)
                override fun close() = lease.close()
            }
        }
        override fun decodeGainMap(file: File, info: HDRSourceInfo, edge: Int): HdrImageHandle =
            decodeGainMap(file, info, edge, 0L, -1L, null)
        override fun decodeGainMap(
            file: File,
            info: HDRSourceInfo,
            edge: Int,
            sessionHandle: Long,
            cancellationGeneration: Long,
            progress: HDRProgressListener?,
        ): HdrImageHandle = NativeHdrImageHandle(
            NativeHDRBridge.decode(file, info, edge, sessionHandle, cancellationGeneration, progress)
        )
        override fun exportJpeg(rendered: HdrImageHandle, metadataSource: File?, output: File) =
            exportJpeg(rendered, metadataSource, output, 0L, -1L, null)
        override fun exportJpeg(
            rendered: HdrImageHandle,
            metadataSource: File?,
            output: File,
            sessionHandle: Long,
            cancellationGeneration: Long,
            progress: HDRProgressListener?,
        ) = exportJpeg(rendered, metadataSource, output, sessionHandle, cancellationGeneration, progress,
            includeLocation = false, includeSerialNumbers = false)
        override fun exportJpeg(
            rendered: HdrImageHandle,
            metadataSource: File?,
            output: File,
            sessionHandle: Long,
            cancellationGeneration: Long,
            progress: HDRProgressListener?,
            includeLocation: Boolean,
            includeSerialNumbers: Boolean,
        ) = exportJpeg(
            rendered, metadataSource, output, sessionHandle, cancellationGeneration, progress,
            includeLocation, includeSerialNumbers, com.rawlab.android.format.ExportJpegQuality.DEFAULT,
        )
        override fun exportJpeg(
            rendered: HdrImageHandle,
            metadataSource: File?,
            output: File,
            sessionHandle: Long,
            cancellationGeneration: Long,
            progress: HDRProgressListener?,
            includeLocation: Boolean,
            includeSerialNumbers: Boolean,
            jpegQuality: Int,
        ) = NativeHDRBridge.exportJpeg(
            (rendered as NativeHdrImageHandle).underlying,
            metadataSource,
            output,
            session = sessionHandle,
            cancellationGeneration = cancellationGeneration,
            progress = progress,
            includeLocation = includeLocation,
            includeSerialNumbers = includeSerialNumbers,
            jpegQuality = jpegQuality,
        )
        override fun exportSdr(rendered: HdrImageHandle, metadataSource: File?, output: File, format: Int) =
            exportSdr(rendered, metadataSource, output, format, 0L, -1L, null)
        override fun exportSdr(
            rendered: HdrImageHandle,
            metadataSource: File?,
            output: File,
            format: Int,
            sessionHandle: Long,
            cancellationGeneration: Long,
            progress: HDRProgressListener?,
        ) = exportSdr(rendered, metadataSource, output, format, sessionHandle, cancellationGeneration, progress,
            includeLocation = false, includeSerialNumbers = false)
        override fun exportSdr(
            rendered: HdrImageHandle,
            metadataSource: File?,
            output: File,
            format: Int,
            sessionHandle: Long,
            cancellationGeneration: Long,
            progress: HDRProgressListener?,
            includeLocation: Boolean,
            includeSerialNumbers: Boolean,
        ) = exportSdr(
            rendered, metadataSource, output, format, sessionHandle, cancellationGeneration, progress,
            includeLocation, includeSerialNumbers, com.rawlab.android.format.ExportJpegQuality.DEFAULT,
        )
        override fun exportSdr(
            rendered: HdrImageHandle,
            metadataSource: File?,
            output: File,
            format: Int,
            sessionHandle: Long,
            cancellationGeneration: Long,
            progress: HDRProgressListener?,
            includeLocation: Boolean,
            includeSerialNumbers: Boolean,
            jpegQuality: Int,
        ) = NativeHDRBridge.exportSdr(
            (rendered as NativeHdrImageHandle).underlying,
            metadataSource,
            output,
            format,
            session = sessionHandle,
            cancellationGeneration = cancellationGeneration,
            progress = progress,
            includeLocation = includeLocation,
            includeSerialNumbers = includeSerialNumbers,
            jpegQuality = jpegQuality,
        )
        override fun clearCache() = com.rawlab.android.engine.HDRSourceCache.clear()
    }

    internal var onExportProgress: (Work.Export, Float) -> Unit = { _, _ -> }

    private fun hdrProgressAdapter(
        work: Work.Export,
        startFraction: Float,
        endFraction: Float,
    ): HDRProgressListener {
        val span = endFraction - startFraction
        var lastPermille = -1
        return HDRProgressListener { permille ->
            if (permille == lastPermille) return@HDRProgressListener
            if (lastPermille >= 0 && permille < 1000 && permille - lastPermille < 5) return@HDRProgressListener
            lastPermille = permille
            val local = permille.coerceIn(0, 1000) / 1000f
            onExportProgress(work, (startFraction + local * span).coerceIn(0f, 1f))
        }
    }

    private var processor: RenderEngine? = null
    @Volatile private var activeSessionHandle: Long = 0L
    private data class ReferenceFrame(val bitmap: Bitmap, val histogram: RgbHistogram?)
    private var original: Pair<NeutralSourceKey, ReferenceFrame>? = null
    private var originalAspect = 1f
    private var transformedNeutral: Pair<ComparisonPreviewKey, ReferenceFrame>? = null
    private var lastLensInfo: Pair<PhotoIdentity, com.rawlab.android.engine.LensInfo>? = null
    private data class FileStamp(val path: String, val device: Long, val inode: Long, val size: Long, val modified: Long) {
        companion object {
            fun read(file: File): FileStamp? = runCatching {
                val path = file.canonicalPath
                val stat = Os.stat(path)
                FileStamp(path, stat.st_dev, stat.st_ino, stat.st_size, file.lastModified())
            }.getOrNull()
        }
    }
    private data class PreviewScope(val photo: ImportedPhoto, val source: FileStamp, val lut: FileStamp?,
        val inputProfile: FileStamp?, val edits: EditSettings, val gpuMode: Int,
        val baselineCaptureSharpening: com.rawlab.android.settings.CaptureSharpeningSettings = com.rawlab.android.settings.CaptureSharpeningSettings(), val baselineWaveletDenoise: com.rawlab.android.settings.DenoiseSettings = com.rawlab.android.settings.DenoiseSettings())
    private var previewScope: PreviewScope? = null
    private val previews = LinkedHashMap<Int, PreviewPair>(3, .75f, true)
    private val heapLimit = Runtime.getRuntime().maxMemory()

    private data class HDRReference(val frame: HDRPreviewFrame, val bitmap: Bitmap)
    private val hdrReference = HDRReferenceCoordinator<FileStamp, HDRReference>()
    private var hdrSource: HdrImageHandle? = null
    private var hdrSourceLease: HdrSourceHandle? = null
    private var hdrSourceKey: Triple<String, Long, Long>? = null
    private var hdrSourceCamera: HDRCameraDevelopmentSettings? = null
    private var hdrSourceCaptureSharpening = com.rawlab.android.settings.CaptureSharpeningSettings()
    @Volatile private var closed = false

    fun sessionHandle(): Long = if (closed) 0L else activeSessionHandle

    fun renderCaptureSharpeningMaskPreview(photo: ImportedPhoto, edits: EditSettings, maxOutputLongEdge: Int): Bitmap? = synchronized(storage) {
        if (closed || photo.inputKind != PhotoInputKind.RAW || photo.isX3f || photo.hdrSource?.isProRAW == true) return null
        if (!edits.processing.supportsRawFrontEndV4 || !edits.effectiveCaptureSharpening.enabled) return null
        if (edits.isHDREditing && photo.hdrSource?.let { it.isCameraRaw && !it.isProRAW } != true) return null
        val lut = if (edits.isHDREditing) null else runCatching { storage.lookPath(edits) }.getOrNull()
        val effectiveEdits = if (!edits.isHDREditing && lut == null && (edits.film != "neutral" || edits.recipeID != null)) {
            edits.copy(film = "neutral", recipeID = null)
        } else edits
        runCatching {
            engine().renderCaptureSharpeningMaskPreview(
                photo.file, lut, effectiveEdits, maxOutputLongEdge, storage.hdrLookDirectory, storage.hdrCameraProfileDirectory,
            )
        }.getOrNull()
    }

    fun close() = synchronized(storage) {
        if (closed) return
        closed = true
        activeSessionHandle = 0L
        releaseDecodedRaster()
        hdrBridge.clearCache()
        processor?.close()
        processor = null
    }
    private fun releaseHDRSource(clearReference: Boolean = true) {
        hdrSourceLease?.close(); hdrSourceLease=null; hdrSource=null; hdrSourceKey=null; hdrSourceCamera=null
        hdrSourceCaptureSharpening = com.rawlab.android.settings.CaptureSharpeningSettings()
        if (clearReference) hdrReference.clear()
    }
    fun releaseDecodedRaster() = synchronized(storage) {
        previews.clear(); previewScope = null
        original = null; transformedNeutral = null; lastLensInfo = null
        processor?.clearHDRSessionCache()
        processor?.releaseRasterCache(); releaseHDRSource()
    }

    private fun resolveLens(
        photo: ImportedPhoto,
        interactive: Boolean,
        lens: com.rawlab.android.engine.LensInfo?,
    ): com.rawlab.android.engine.LensInfo? = when {
        lens != null -> { lastLensInfo = photo.identity to lens; lens }
        interactive && lastLensInfo?.first == photo.identity -> lastLensInfo?.second
        else -> { if (!interactive && lastLensInfo?.first == photo.identity) lastLensInfo = null; null }
    }

    private fun engine(): RenderEngine = processor ?: engineFactory().also {
        processor = it
        activeSessionHandle = it.sessionHandle()
    }

    fun renderRecipeThumbnail(
        photo: ImportedPhoto,
        settings: EditSettings,
        gpuMode: Int,
        edge: Int = com.rawlab.android.editor.MasterRecipePreviewPlanner.THUMBNAIL_LONG_EDGE,
        shouldContinue: () -> Boolean = { true },
    ): Bitmap? = synchronized(storage) {
        if (closed || !shouldContinue()) return null
        val lut = storage.lookPath(settings)
        if (closed || !shouldContinue()) return null
        val native = engine()
        native.setGpuMode(gpuMode)
        native.preview(
            input = photo.file,
            lut = lut,
            settings = settings,
            edge = edge,
            interactive = true,
            inputKind = photo.inputKind,
            cancellationGeneration = -1L,
            preferHardwareBuffer = false,
        ).bitmap()
    }

    fun perform(work: Work, cancellation: RenderCancellation): WorkResult = synchronized(storage) {
        if (closed) throw java.util.concurrent.CancellationException("Renderer is closed")
        runGuardedExportWork(work, destinationDeleter) {
            if (work !is Work.Preview && work !is Work.DetailPreview && work !is Work.HslProbe && work !is Work.WbProbe && work !is Work.Import &&
                work !is Work.CameraHDRPreflight && work !is Work.Export && work !is Work.AutoExposure)
                return@runGuardedExportWork perform(work)
            cancellation.check()
            val native = engine()
            val generation = native.cancellationGeneration()
            cancellation.onCancel(native::cancelPreview)
            try {
                cancellation.check()
                perform(work, generation)
            } finally { cancellation.onCancel(null) }
        }
    }

    private fun perform(work: Work, generation: Long = -1L): WorkResult = synchronized(storage) { when (work) {
        is Work.Import -> {
            val photo = work.retained ?: storage.import(work.uri)
            val owned = work.retained == null || work.ownsRetained
            var canRetryLegacy = false
            var hadSavedRecord = false
            try {
                photo.validateOriginal?.invoke()
                val openRepair = if (work.x3fModeOverride == null) {
                    repairOnOpen(photo.identity, photo.isX3f)
                } else {
                    restore(photo.identity, photo.isX3f)?.let { com.rawlab.android.settings.OpenX3fRepairResult(it) }
                }
                openRepair?.writeError?.let { writeError ->
                    com.rawlab.android.diagnostics.DiagnosticRegistry.peek()?.recordError(
                        operation = "editPersistence",
                        stage = "repairLegacyNormalX3fOnOpen",
                        error = writeError,
                    )
                }
                val record = openRepair?.state
                hadSavedRecord = record?.settings != null
                var defaultCs = com.rawlab.android.settings.CaptureSharpeningSettings()
                var restored = record?.settings ?: photo.defaultEditSettings(work.x3fModeOverride).let { base ->
                    if (photo.inputKind == PhotoInputKind.RAW && !photo.isX3f && photo.hdrSource?.isProRAW != true) {
                        defaultCs = runCatching { com.rawlab.android.settings.CaptureSharpeningDefaults.load(storage.appContext).toInitialSettings() }.getOrElse { defaultCs }
                        base.withCaptureSharpening(defaultCs)
                    } else base
                }
                if (work.x3fModeOverride != null) restored = restored.copy(x3fMode = work.x3fModeOverride)
                if (hadSavedRecord && restored.isHDREditing && photo.hdrSource != null) {
                    restored.requireHDRDecodeVersion(photo.hdrSource.isProRAW)
                }
                canRetryLegacy = photo.isX3f && restored.x3fMode == com.rawlab.android.settings.X3fMode.NORMAL
                if (!restored.isHDREditing && runCatching { storage.lookPath(restored) }.isFailure) {
                    val native = engine()
                    native.setGpuMode(work.gpuMode)
                    val validation = native.preview(photo.file, null, restored.copy(film = "neutral", recipeID = null), 256, false, photo.inputKind, generation)
                    if (debuggable)
                        android.util.Log.i("RawLabImport", "missingLookValidationBackend=${validation.backend}")
                }
                val baselineCs = resolveOpenBaselineCaptureSharpening(photo, record?.settings, defaultCs)
                val baselineWavelet = com.rawlab.android.settings.DenoiseSettings.resolveOpenBaseline(photo.inputKind, photo.isX3f, restored.isHDREditing, record?.settings?.denoise)
                val progressive = RawOpenPolicy.shouldUseProgressiveRawOpen(photo, restored)
                perform(Work.Preview(photo, restored, progressive, work.gpuMode,
                    importing = true, restored = record?.settings != null, importedRecord = record,
                    persistOnImport = work.x3fModeOverride != null, ownsImportedInput = owned,
                    includeNeutral = !progressive, refineOnAccept = progressive,
                    defaultCaptureSharpening = defaultCs, baselineCaptureSharpening = baselineCs, defaultWaveletDenoise = baselineWavelet), generation)
            }
            catch (error: Throwable) {
                if (error is com.rawlab.android.settings.UnusableEditRecordException ||
                    (hadSavedRecord && error is com.rawlab.android.settings.HDRModeError.InvalidSettings)) {
                    WorkResult.UnusableEditImportFailure(work.copy(retained = photo, ownsRetained = owned), photo.identity, error)
                } else if (canRetryLegacy && error !is java.util.concurrent.CancellationException && error !is OutOfMemoryError)
                    WorkResult.X3fImportFailure(work.copy(retained = photo, ownsRetained = owned,
                        x3fModeOverride = com.rawlab.android.settings.X3fMode.LEGACY), error)
                else { if (owned) photo.file.delete(); throw error }
            }
        }
        is Work.Preview -> {
            val (pair, lookDegraded, inputProfileDegraded) = preview(work, generation)
            WorkResult.Preview(work, pair, lookDegraded, inputProfileDegraded)
        }
        is Work.DetailPreview -> performDetail(work, generation)
        is Work.HslProbe -> {
            val preview = work.preview
            val sample = runCatching {
                if (preview.edits.isHDREditing) {
                    require(preview.gpuMode != NativeProcessor.FORCE)
                    if (preview.photo.hdrSource?.isProRAW == true) preview.edits.requireProRAWDecoder()
                    val native = engine()
                    native.setGpuMode(NativeProcessor.CPU)
                    val settings = requireNotNull(preview.edits.hdr).copy(geometry = preview.edits.geometry)
                    val info = hdrSourceInfo(preview.photo, preview.edits)
                    val source = cachedHDRSource(preview.photo, info, generation, settings.cameraSettings, effectiveHdrCaptureSharpening(info, preview.edits))
                    native.sampleHDRHsl(source, settings, hdrPreviewEdge(preview, info), work.revision, work.x, work.y, generation, storage.hdrLookDirectory)
                } else {
                    val resolvedLut = runCatching { storage.lookPath(preview.edits) }
                    val lut = resolvedLut.getOrNull()
                    val probeEdits = if (resolvedLut.isFailure) preview.edits.copy(film = "neutral", recipeID = null) else preview.edits
                    engine().sampleHsl(preview.photo.file, lut, probeEdits,
                        preview.edge, preview.interactive, preview.photo.inputKind, work.revision, work.x, work.y, generation)
                }
            }.getOrElse { HslTargetSample.unavailable(work.revision, HslTargetAvailability.FAILED) }
            WorkResult.HslProbe(work, sample)
        }
        is Work.WbProbe -> {
            val preview = work.preview
            val sample = runCatching {
                val resolvedLut = runCatching { storage.lookPath(preview.edits) }
                val lut = resolvedLut.getOrNull()
                val probeEdits = if (resolvedLut.isFailure) preview.edits.copy(film = "neutral", recipeID = null) else preview.edits
                engine().sampleWhiteBalance(preview.photo.file, lut, probeEdits,
                    preview.edge, preview.photo.inputKind, work.x, work.y, generation, work.displayEdge)
            }.getOrElse {
                NativeProcessor.WbProbeSample(NativeProcessor.WbProbeAvailability.UNAVAILABLE, 6500f, 0f, 0, 0)
            }
            WorkResult.WbProbe(work, sample)
        }
        is Work.CameraHDRPreflight -> performCameraHDRPreflight(work, generation)
        is Work.Export -> {
            if (work.photo.hdrSource != null && work.edits.isHDREditing) return performHDRExport(work, generation)
            val output = storage.temporaryOutput(work.format)
            val native = engine()
            try {
                native.setGpuMode(work.gpuMode)
                native.export(work.photo.file, storage.lookPath(work.edits), work.edits, output,
                    work.format, work.longEdge, work.photo.inputKind, generation, work.outputSharpening,
                    work.tiffCompression, work.exportColorSpace, work.jpegQuality,
                    work.includeLocation, work.includeSerialNumbers)
                if (work.destination == null) storage.saveAlbum(output, work.format)
                else storage.saveDocument(output, work.destination, work.photo.uri)
            } finally { output.delete() }
            WorkResult.Export
        }
        is Work.AutoExposure -> {
            val native = engine()
            val exposure = if (work.edits.isHDREditing) {
                if (work.gpuMode == NativeProcessor.FORCE)
                    throw com.rawlab.android.engine.HDRProcessingException(2,13,6)
                val info = hdrSourceInfo(work.photo, work.edits)
                if (info.isProRAW) work.edits.requireProRAWDecoder()
                native.setGpuMode(NativeProcessor.CPU)
                val hdr = checkNotNull(work.edits.hdr)
                native.estimateHDRExposure(cachedHDRSource(work.photo, info, generation, hdr.cameraSettings, effectiveHdrCaptureSharpening(info, work.edits)), hdr, generation)
            } else native.autoExposure(work.photo.file, work.edits, work.photo.inputKind)
            WorkResult.AutoExposure(work, exposure)
        }
    } }

    private fun preview(work: Work.Preview, generation: Long): Triple<PreviewPair, Boolean, Boolean> {
        val hdr = work.photo.hdrSource != null && work.edits.isHDREditing
        val resolvedLut = if (hdr) Result.success(null) else runCatching { storage.lookPath(work.edits) }
        val lookDegraded = !hdr && resolvedLut.isFailure
        val lut = resolvedLut.getOrNull()
        val activeDcpProfile = if (
            !hdr &&
            work.photo.inputKind == PhotoInputKind.RAW &&
            !work.photo.isX3f &&
            work.edits.processing.supportsRawFrontEndV4 &&
            work.edits.inputProfile?.source == com.rawlab.android.settings.CameraInputProfileSource.DCP_FILE
        ) work.edits.inputProfile else null
        val resolvedInputProfileFile = activeDcpProfile?.let {
            com.rawlab.android.engine.CameraInputProfileStore.resolveFileIfValid(it, storage.cameraInputProfileDirectory)
        }
        val inputProfileDegraded = activeDcpProfile != null && resolvedInputProfileFile == null
        val source = FileStamp.read(work.photo.file)
        val lutStamp = lut?.let { FileStamp.read(it) }
        val inputProfileStamp = resolvedInputProfileFile?.let { FileStamp.read(it) }
        val edits = when {
            work.edits.customWb -> work.edits
            work.photo.inputKind == PhotoInputKind.RASTER && work.edits.recipeID == null -> work.edits
            else -> work.edits.copy(temperature = 6500f, tint = if (work.edits.recipeID == null) 0f else work.edits.tint)
        }
        val scope = if (lookDegraded || inputProfileDegraded || work.interactive || work.draft || !work.includeNeutral ||
            source == null || (lut != null && lutStamp == null) || (resolvedInputProfileFile != null && inputProfileStamp == null)) null
            else PreviewScope(work.photo, source, lutStamp, inputProfileStamp, edits, work.gpuMode, work.baselineCaptureSharpening.canonicalZeros(), work.defaultWaveletDenoise)
        if (previewScope != scope) {
            previews.clear()
            previewScope = scope
        }
        if (scope != null) previews[work.edge]?.let { return Triple(it, false, false) }

        val pair = if (hdr) performHDR(work, source, generation) else performSDR(work, lut, generation, lookDegraded, inputProfileDegraded)
        if (scope != null && (pair.hdr != null || pair.resultHistogram != null && pair.neutralHistogram != null)) {
            val previewBudget = if (pair.hdr != null) minOf(128L * 1024 * 1024, heapLimit / 3)
                else minOf(64L * 1024 * 1024, heapLimit / 8)
            if (previewBytes(listOf(pair)) <= previewBudget) {
                while (previews.size >= 3 || previewBytes(previews.values + pair) > previewBudget) {
                    previews.remove(previews.keys.first())
                }
                previews[work.edge] = pair
            }
        }
        return Triple(pair, lookDegraded, inputProfileDegraded)
    }

    private fun previewBytes(pairs: List<PreviewPair>): Long {
        val bitmaps = IdentityHashMap<Bitmap, Unit>()
        val planes = IdentityHashMap<FloatArray, Unit>()
        val nativePairs = IdentityHashMap<NativeHDRPairRef, Unit>()
        for (pair in pairs) {
            bitmaps[pair.neutral] = Unit
            bitmaps[pair.result] = Unit
            pair.hdr?.let {
                for (frame in listOf(it.neutral, it.result)) {
                    frame.nativePair?.let { ref -> nativePairs[ref] = Unit }
                    frame.hdr?.let { hdr -> planes[hdr] = Unit }
                    frame.sdr?.let { sdr -> planes[sdr] = Unit }
                }
            }
        }
        original?.second?.bitmap?.let(bitmaps::remove)
        return bitmaps.keys.sumOf { it.allocationByteCount.toLong() } +
            planes.keys.sumOf { it.size.toLong() * Float.SIZE_BYTES } +
            nativePairs.keys.sumOf { it.byteCount }
    }

    private fun performSDR(work: Work.Preview, lut: File?, generation: Long, lookDegraded: Boolean = false, inputProfileDegraded: Boolean = false): PreviewPair {
        if (hdrSource != null) releaseHDRSource()
        val edge = work.edge
        val native = engine()
        native.setGpuMode(work.gpuMode)
        val preferHw = work.preferHardwareBuffer && work.gpuMode != NativeProcessor.CPU
        val renderEdits = if (lookDegraded) work.edits.copy(film = "neutral", recipeID = null) else work.edits
        val effectiveInputProfile = if (inputProfileDegraded) null else work.edits.inputProfile
        val effectiveLut = if (lookDegraded) null else lut
        if (!work.includeNeutral) {
            val film = native.preview(work.photo.file, effectiveLut, renderEdits, edge, work.interactive, work.photo.inputKind, generation, preferHw)
            val resultBitmap = film.bitmap()
            val dimensions = comparisonDimensions(film.geometryWidth, film.geometryHeight)
            return PreviewPair(resultBitmap, resultBitmap, film.temperature, film.tint, resolveLens(work.photo, work.interactive, film.lens),
                dimensions.first, dimensions.second, film.geometryWidth.toFloat() / film.geometryHeight,
                null, film.histogram,
                renderedGeometry = work.edits.geometry, nativeWidth = film.geometryWidth, nativeHeight = film.geometryHeight,
                supportsRawDetail = film.supportsRawDetail,
                captureSharpeningReport = if (work.refineOnAccept) null else film.captureSharpeningReport)
        }
        val neutralCs = effectiveNeutralCaptureSharpening(work.photo, work.edits, work.baselineCaptureSharpening)
        val neutralWavelet = effectiveNeutralWaveletDenoise(work.photo, work.edits, work.defaultWaveletDenoise)
        val neutralExposureMode = RawOpenPolicy.neutralExposureModeFor(work.photo.inputKind, work.edits)
        val sourceKey = NeutralSourceKey(work.photo.identity, work.photo.file.absolutePath, work.photo.inputKind, work.edits.processing, work.edits.x3fMode, neutralCs.enabled, effectiveInputProfile, neutralCs, neutralExposureMode, neutralWavelet)
        if (original?.first != sourceKey) {
            original = null
            transformedNeutral = null
            val neutralSource = native.preview(work.photo.file, null, EditSettings(exposureMode = neutralExposureMode, denoise = neutralWavelet, processing = work.edits.processing, rawDetail = neutralCs.enabled, inputProfile = effectiveInputProfile, x3fMode = work.edits.x3fMode, captureSharpening = neutralCs), 1600, false, work.photo.inputKind, generation, preferHw)
            originalAspect = neutralSource.geometryWidth.toFloat() / neutralSource.geometryHeight
            val neutralBitmap = neutralSource.bitmap()
            original = sourceKey to ReferenceFrame(neutralBitmap, neutralSource.histogram)
            if (!work.interactive && edge == 1600 && RawOpenPolicy.matchesNeutralIdentitySdr(work.photo.inputKind, renderEdits, effectiveLut, effectiveInputProfile, neutralCs, work.photo.isX3f, neutralWavelet)) {
                val dimensions = comparisonDimensions(neutralSource.geometryWidth, neutralSource.geometryHeight)
                return PreviewPair(neutralBitmap, neutralBitmap, neutralSource.temperature, neutralSource.tint, resolveLens(work.photo, false, neutralSource.lens),
                    dimensions.first, dimensions.second, originalAspect, neutralSource.histogram, neutralSource.histogram,
                    renderedGeometry = work.edits.geometry, nativeWidth = neutralSource.geometryWidth, nativeHeight = neutralSource.geometryHeight,
                    supportsRawDetail = neutralSource.supportsRawDetail, captureSharpeningReport = neutralSource.captureSharpeningReport)
            }
        }
        val neutral = if (work.edits.geometry.isIdentity && !work.edits.lens.enabled) original!!.second else {
            val key = ComparisonPreviewKey(work.photo.file.absolutePath, work.edits.geometry, work.edits.lens,
                work.edits.processing, work.photo.identity, work.photo.inputKind, work.edits.x3fMode, neutralCs.enabled, effectiveInputProfile, neutralCs, neutralExposureMode, neutralWavelet)
            if (transformedNeutral?.first != key) {
                transformedNeutral = null
                val comparison = EditSettings(exposureMode = neutralExposureMode, denoise = neutralWavelet, geometry = work.edits.geometry, lens = work.edits.lens, processing = work.edits.processing, rawDetail = neutralCs.enabled, inputProfile = effectiveInputProfile, x3fMode = work.edits.x3fMode, captureSharpening = neutralCs)
                val frame = native.preview(work.photo.file, null, comparison, 1600, false, work.photo.inputKind, generation, preferHw)
                transformedNeutral = key to ReferenceFrame(frame.bitmap(), frame.histogram)
            }
            transformedNeutral!!.second
        }
        val film = native.preview(work.photo.file, effectiveLut, renderEdits, edge, work.interactive, work.photo.inputKind, generation, preferHw)
        val dimensions = comparisonDimensions(film.geometryWidth, film.geometryHeight)
        return PreviewPair(neutral.bitmap, film.bitmap(), film.temperature, film.tint, resolveLens(work.photo, work.interactive, film.lens),
            dimensions.first, dimensions.second, originalAspect, neutral.histogram, film.histogram,
            renderedGeometry = work.edits.geometry, nativeWidth = film.geometryWidth, nativeHeight = film.geometryHeight,
            supportsRawDetail = film.supportsRawDetail, captureSharpeningReport = film.captureSharpeningReport)
    }

    private fun effectiveNeutralCaptureSharpening(photo: ImportedPhoto, edits: EditSettings, baseline: com.rawlab.android.settings.CaptureSharpeningSettings) =
        if (photo.inputKind == PhotoInputKind.RAW && !photo.isX3f && photo.hdrSource?.isProRAW != true && edits.processing.supportsRawFrontEndV4) baseline.canonicalZeros()
        else com.rawlab.android.settings.CaptureSharpeningSettings()
    private fun effectiveNeutralWaveletDenoise(photo: ImportedPhoto, edits: EditSettings, baseline: com.rawlab.android.settings.DenoiseSettings) =
        if (photo.inputKind == PhotoInputKind.RAW && !photo.isX3f && !edits.isHDREditing) baseline else com.rawlab.android.settings.DenoiseSettings()

    private fun effectiveHdrCaptureSharpening(info: HDRSourceInfo, captureSharpening: com.rawlab.android.settings.CaptureSharpeningSettings) =
        if (info.isCameraRaw && !info.isProRAW && com.rawlab.android.settings.ProcessingIdentity.supportsRawFrontEndV4(info.cameraProcessingVersion)) captureSharpening.canonicalZeros()
        else com.rawlab.android.settings.CaptureSharpeningSettings()

    private fun effectiveHdrCaptureSharpening(info: HDRSourceInfo, edits: EditSettings) =
        effectiveHdrCaptureSharpening(info, edits.effectiveCaptureSharpening)

    private fun hdrSourceInfo(photo: ImportedPhoto, edits: EditSettings): HDRSourceInfo {
        val info = checkNotNull(photo.hdrSource)
        val version = edits.processing.version.coerceIn(1, com.rawlab.android.settings.ProcessingIdentity.MAX_SUPPORTED_VERSION)
        val cached = hdrSource?.sourceInfo?.takeIf {
            info.isCameraRaw && hdrSourceKey?.first == photo.file.canonicalPath &&
                it.cameraStamp == info.cameraStamp && it.cameraProcessingVersion == version
        }
        return cached ?: hdrBridge.cameraFraming(photo.file, info, version)
    }

    private fun cachedHDRSource(photo: ImportedPhoto, info: HDRSourceInfo, generation: Long,
        camera: HDRCameraDevelopmentSettings = HDRCameraDevelopmentSettings(),
        captureSharpening: com.rawlab.android.settings.CaptureSharpeningSettings = com.rawlab.android.settings.CaptureSharpeningSettings()): HdrImageHandle {
        require(camera.isDefault || info.isCameraRaw && !info.isProRAW)
        camera.cameraProfile?.requireAsset(storage.hdrCameraProfileDirectory)
        val file = photo.file
        val key = Triple(file.canonicalPath, file.length(), file.lastModified())
        if (info.isCameraRaw) {
            val development = camera.takeUnless { it.isDefault }
            val effectiveCs = if (!info.isProRAW && com.rawlab.android.settings.ProcessingIdentity.supportsRawFrontEndV4(info.cameraProcessingVersion)) captureSharpening.canonicalZeros() else com.rawlab.android.settings.CaptureSharpeningSettings()
            val sameSource = hdrSourceKey == key && hdrSource?.sourceInfo?.cameraStamp == info.cameraStamp &&
                hdrSource?.sourceInfo?.cameraProcessingVersion == info.cameraProcessingVersion
            if (!sameSource || hdrSourceCamera != development || hdrSourceCaptureSharpening != effectiveCs) {
                releaseHDRSource(clearReference = !sameSource)
                val database = if (camera.lensActive) storage.lensDatabase() else null
                hdrSourceLease = hdrBridge.acquireCamera(file, info, 1600, development, database, effectiveCs.enabled, effectiveCs) {
                    engine().decodeHDRCamera(file, info, 1600, generation, camera, storage.hdrCameraProfileDirectory, null, effectiveCs.enabled, effectiveCs)
                }
                hdrSource = hdrSourceLease!!.image
                hdrSourceKey = key
                hdrSourceCamera = development
                hdrSourceCaptureSharpening = effectiveCs
            }
        } else {
            if (hdrSourceKey != key || hdrSource?.sourceInfo?.fingerprint?.contentEquals(info.fingerprint) != true) {
                releaseHDRSource()
                hdrSourceLease = hdrBridge.acquireGainMap(file, info, 1600)
                hdrSource = hdrSourceLease!!.image; hdrSourceKey = key
            }
        }
        return checkNotNull(hdrSource)
    }

    private fun hdrPreviewEdge(work: Work.Preview, info: HDRSourceInfo): Int {
        val canvas = hdrBridge.geometrySize(info, work.edits.geometry)
        return com.rawlab.android.engine.HDRPreviewBudget.edge(canvas[0], canvas[1], work.edge.coerceIn(1, 1600))
    }

    private fun performHDR(work: Work.Preview, stamp: FileStamp?, generation: Long): PreviewPair {
        original = null
        transformedNeutral = null
        if (work.gpuMode == NativeProcessor.FORCE)
            throw com.rawlab.android.engine.HDRProcessingException(2,13,6)
        val info = hdrSourceInfo(work.photo, work.edits)
        if (info.isProRAW) work.edits.requireProRAWDecoder()
        val native = engine()
        native.setGpuMode(NativeProcessor.CPU)
        val geometry = work.edits.geometry
        val edge = hdrPreviewEdge(work, info)
        val cs = effectiveHdrCaptureSharpening(info, work.edits)
        val neutralCs = effectiveHdrCaptureSharpening(info, work.baselineCaptureSharpening)
        val supportsRawDetail = info.isCameraRaw && !info.isProRAW && info.supportsRawDetail
        val plan = buildHDRRenderPlan(stamp, work.photo, work.edits, geometry, edge, info.cameraProcessingVersion, neutralCs.enabled, neutralCs)
        val originalAspect = if (info.orientation >= 5) info.height.toFloat() / info.width else info.width.toFloat() / info.height
        if (!work.includeNeutral) {
            val source = cachedHDRSource(work.photo, info, generation, plan.resultCameraSettings, cs)
            val report = if (supportsRawDetail && com.rawlab.android.settings.ProcessingIdentity.supportsRawFrontEndV4(info.cameraProcessingVersion)) com.rawlab.android.engine.CaptureSharpeningNative.getReport(native.sessionHandle()) else null
            native.renderHDR(source, plan.resultSettings, edge, generation, storage.hdrLookDirectory, null, OutputSharpening.OFF, work.interactive).use { result ->
                val resultBitmap = result.sdrBitmap()
                val dimensions = comparisonDimensions(result.outputNativeWidth, result.outputNativeHeight)
                return PreviewPair(resultBitmap, resultBitmap, Float.NaN, Float.NaN, null, dimensions.first, dimensions.second,
                    originalAspect, null, null, null, renderedGeometry = geometry,
                    nativeWidth = result.outputNativeWidth, nativeHeight = result.outputNativeHeight,
                    supportsRawDetail = supportsRawDetail, captureSharpeningReport = report)
            }
        }
        val reference = hdrReference.resolveReference(plan) { neutralCamera, neutralSettings ->
            val source = cachedHDRSource(work.photo, info, generation, neutralCamera, neutralCs)
            native.renderHDR(source, neutralSettings, edge, generation).use { neutral ->
                HDRReference(neutral.snapshot(), neutral.sdrBitmap())
            }
        }
        val source = cachedHDRSource(work.photo, info, generation, plan.resultCameraSettings, cs)
        val report = if (supportsRawDetail && com.rawlab.android.settings.ProcessingIdentity.supportsRawFrontEndV4(info.cameraProcessingVersion)) com.rawlab.android.engine.CaptureSharpeningNative.getReport(native.sessionHandle()) else null
        native.renderHDR(source, plan.resultSettings, edge, generation, storage.hdrLookDirectory, null, OutputSharpening.OFF, work.interactive).use { result ->
            val resultFrame = result.snapshot()
            val resultBitmap = result.sdrBitmap()
            val dimensions = comparisonDimensions(resultFrame.nativeWidth, resultFrame.nativeHeight)
            return PreviewPair(reference.bitmap, resultBitmap, Float.NaN, Float.NaN, null, dimensions.first, dimensions.second,
                originalAspect, null, null, HDRPreview(reference.frame, resultFrame), renderedGeometry = geometry,
                nativeWidth = resultFrame.nativeWidth, nativeHeight = resultFrame.nativeHeight,
                supportsRawDetail = supportsRawDetail, captureSharpeningReport = report)
        }
    }

    private fun performCameraHDRPreflight(work: Work.CameraHDRPreflight, generation: Long): WorkResult {
        if (work.gpuMode == NativeProcessor.FORCE)
            throw com.rawlab.android.engine.HDRProcessingException(2,13,6)
        val info = hdrSourceInfo(work.photo, work.edits)
        require(info.isCameraRaw)
        if (info.isProRAW) work.edits.requireProRAWDecoder()
        val native = engine()
        native.setGpuMode(NativeProcessor.CPU)
        val canvas = hdrBridge.geometrySize(info, work.edits.geometry)
        val edge = com.rawlab.android.engine.HDRPreviewBudget.edge(canvas[0], canvas[1], work.edge.coerceIn(1, 1600))
        val settings = (work.edits.hdr ?: HDRSettings()).copy(geometry = work.edits.geometry)
        val cs = effectiveHdrCaptureSharpening(info, work.edits)
        val source = native.decodeHDRCamera(work.photo.file, info, edge, generation, settings.cameraSettings, storage.hdrCameraProfileDirectory, null, cs.enabled, cs)
        try {
            native.renderHDR(source, settings, edge, generation, storage.hdrLookDirectory).close()
        } finally { source.close() }
        return WorkResult.CameraHDRPreflight(work)
    }

    private fun performHDRExport(work: Work.Export, generation: Long): WorkResult = synchronized(storage) {
        releaseDecodedRaster()
        if (work.gpuMode == NativeProcessor.FORCE)
            throw com.rawlab.android.engine.HDRProcessingException(2,13,6)
        val info = hdrSourceInfo(work.photo, work.edits)
        if (info.isProRAW) work.edits.requireProRAWDecoder()
        val native = engine()
        native.setGpuMode(NativeProcessor.CPU)
        val sessionHandle = native.sessionHandle()
        onExportProgress(work, 0f)
        if (info.isProRAW && work.format in setOf(ExportFormat.HDR_JPEG, ExportFormat.JPEG)) {
            hdrBridge.clearCache()
            val output = storage.temporaryOutput(work.format)
            try {
                native.exportProRAW(
                    work.photo.file,
                    info,
                    work.edits,
                    output,
                    work.format == ExportFormat.HDR_JPEG,
                    work.longEdge ?: 0,
                    generation,
                    storage.hdrLookDirectory,
                    hdrProgressAdapter(work, 0f, 0.96f),
                    work.outputSharpening,
                    work.jpegQuality,
                    work.includeLocation,
                    work.includeSerialNumbers,
                )
                onExportProgress(work, 0.96f)
                if (work.destination == null) storage.saveAlbum(output, work.format)
                else storage.saveDocument(output, work.destination, work.photo.uri)
                onExportProgress(work, 1f)
            } finally { output.delete() }
            return WorkResult.Export
        }
        val settings = (work.edits.hdr ?: HDRSettings(mode = com.rawlab.android.settings.HDRMode.SDR))
            .copy(geometry = work.edits.geometry)
        val output = storage.temporaryOutput(work.format)
        try {
            val canStreamRaster = work.format == ExportFormat.HDR_JPEG && !info.isCameraRaw && !info.isProRAW
            try {
                val decodeProgress = hdrProgressAdapter(work, 0f, 0.45f)
                val cs = effectiveHdrCaptureSharpening(info, work.edits)
                val source = if (info.isCameraRaw) native.decodeHDRCamera(work.photo.file, info, 0, generation,
                    settings.cameraSettings, storage.hdrCameraProfileDirectory, decodeProgress, cs.enabled, cs)
                    else hdrBridge.decodeGainMap(work.photo.file, info, 0, sessionHandle, generation, decodeProgress)
                onExportProgress(work, 0.45f)
                val rendered = try {
                    native.renderHDR(source, settings, work.longEdge ?: 0, generation, storage.hdrLookDirectory,
                        hdrProgressAdapter(work, 0.45f, 0.72f), work.outputSharpening)
                } finally { source.close() }
                onExportProgress(work, 0.72f)
                try {
                    val metadataSource = work.photo.hdrSource?.takeUnless { it.isCameraRaw && !it.isProRAW }?.let { work.photo.file }
                    val encodeProgress = hdrProgressAdapter(work, 0.72f, 0.96f)
                    if (work.format == ExportFormat.HDR_JPEG)
                        hdrBridge.exportJpeg(rendered, metadataSource, output, sessionHandle, generation, encodeProgress,
                            work.includeLocation, work.includeSerialNumbers, work.jpegQuality)
                    else hdrBridge.exportSdr(rendered, metadataSource, output, work.format.nativeValue, sessionHandle, generation, encodeProgress,
                        work.format != ExportFormat.DNG && work.includeLocation,
                        work.format != ExportFormat.DNG && work.includeSerialNumbers,
                        work.jpegQuality)
                } finally {
                    rendered.close()
                }
            } catch (error: Throwable) {
                if (!canStreamRaster || !com.rawlab.android.engine.HDRProcessingException.isOutOfMemory(error)) throw error
                hdrBridge.clearCache()
                native.exportRasterStream(
                    work.photo.file,
                    info,
                    work.edits,
                    output,
                    true,
                    work.longEdge ?: 0,
                    generation,
                    storage.hdrLookDirectory,
                    hdrProgressAdapter(work, 0f, 0.96f),
                    work.outputSharpening,
                    work.jpegQuality,
                    work.includeLocation,
                    work.includeSerialNumbers,
                )
            }
            onExportProgress(work, 0.96f)
            if (work.destination == null) storage.saveAlbum(output, work.format)
            else storage.saveDocument(output, work.destination, work.photo.uri)
            onExportProgress(work, 1f)
        } finally {
            output.delete()
        }
        WorkResult.Export
    }

    private fun performDetail(work: Work.DetailPreview, generation: Long): WorkResult.DetailPreview {
        val overlay = try {
            val roi = work.roi.overscanRect
            val hdr = work.photo.hdrSource != null && work.edits.isHDREditing
            if (hdr) {
                if (work.gpuMode == NativeProcessor.FORCE) return WorkResult.DetailPreview(work, null)
                val info = hdrSourceInfo(work.photo, work.edits)
                if (info.isProRAW) {
                    work.edits.requireProRAWDecoder()
                    if (info.width.toLong() * info.height.toLong() > 16_000_000L) {
                        return WorkResult.DetailPreview(work, null)
                    }
                }
                val native = engine()
                native.setGpuMode(NativeProcessor.CPU)
                val edge = work.roi.maxOutputLongEdge.coerceIn(1, 1280)
                val cs = effectiveHdrCaptureSharpening(info, work.edits)
                val neutralCs = effectiveHdrCaptureSharpening(info, work.baselineCaptureSharpening)
                val plan = buildHDRRenderPlan(null, work.photo, work.edits, work.edits.geometry, edge, info.cameraProcessingVersion, neutralCs.enabled, neutralCs)
                fun renderHdrTile(settings: HDRSettings, headroom: Float, tileCs: com.rawlab.android.settings.CaptureSharpeningSettings): Pair<HDRPreviewFrame, NativeRoiBounds> {
                    val handle = when {
                        info.isProRAW -> native.decodeHDRCamera(
                            work.photo.file, info, 0, generation, settings.cameraSettings, storage.hdrCameraProfileDirectory,
                        ).use { source ->
                            native.renderHDRRoi(
                                source, settings, roi.x0, roi.y0, roi.x1, roi.y1, edge, headroom,
                                generation, storage.hdrLookDirectory,
                            )
                        }
                        info.isCameraRaw -> native.renderHDRCameraRawRoi(
                            work.photo.file, info, settings, roi.x0, roi.y0, roi.x1, roi.y1, edge, headroom,
                            generation, storage.hdrLookDirectory, storage.hdrCameraProfileDirectory, tileCs.enabled, tileCs,
                        )
                        else -> native.renderHDRFileRoi(
                            work.photo.file, info, settings, roi.x0, roi.y0, roi.x1, roi.y1, edge, headroom,
                            generation, storage.hdrLookDirectory,
                        )
                    }
                    handle.image.use { img ->
                        return img.snapshot(headroomOverride = headroom) to handle.bounds
                    }
                }
                val (afterFrame, bounds) = renderHdrTile(plan.resultSettings, work.baseResultHeadroom, cs)
                val neutralFrame = if (plan.resultSettings == plan.neutralSettings && cs == neutralCs) {
                    afterFrame
                } else if (work.includeNeutral) {
                    runCatching { renderHdrTile(plan.neutralSettings, work.baseNeutralHeadroom, neutralCs).first }.getOrNull()
                } else null
                PreviewDetailOverlay(
                    neutral = null,
                    result = null,
                    hdrNeutral = neutralFrame,
                    hdrResult = afterFrame,
                    normalizedRect = NormalizedRect(
                        bounds.x0.toFloat() / bounds.fullWidth,
                        bounds.y0.toFloat() / bounds.fullHeight,
                        bounds.x1.toFloat() / bounds.fullWidth,
                        bounds.y1.toFloat() / bounds.fullHeight,
                    ),
                    pixelWidth = afterFrame.width,
                    pixelHeight = afterFrame.height,
                    fullNativeWidth = bounds.fullWidth,
                    fullNativeHeight = bounds.fullHeight,
                    sourceRevision = work.sourceRevision,
                    editRevision = work.editRevision,
                    tileKey = work.tileKey,
                )
            } else {
                val native = engine()
                native.setGpuMode(work.gpuMode)
                val edge = work.roi.maxOutputLongEdge.coerceIn(1, 2048)
                val resolvedLut = runCatching { storage.lookPath(work.edits) }
                val lut = resolvedLut.getOrNull()
                val renderEdits = if (resolvedLut.isFailure) work.edits.copy(film = "neutral", recipeID = null) else work.edits
                val afterRoi = native.previewRoi(
                    work.photo.file, lut, renderEdits, roi.x0, roi.y0, roi.x1, roi.y1,
                    edge, work.photo.inputKind, generation,
                )
                val afterBitmap = afterRoi.frame.bitmap()
                val neutralCs = effectiveNeutralCaptureSharpening(work.photo, work.edits, work.baselineCaptureSharpening); val neutralWavelet = effectiveNeutralWaveletDenoise(work.photo, work.edits, work.baselineWaveletDenoise)
                val neutralSettings = EditSettings(
                    exposureMode = RawOpenPolicy.neutralExposureModeFor(work.photo.inputKind, work.edits), denoise = neutralWavelet,
                    geometry = work.edits.geometry, lens = work.edits.lens, processing = work.edits.processing,
                    rawDetail = neutralCs.enabled, inputProfile = work.edits.inputProfile,
                    x3fMode = work.edits.x3fMode, captureSharpening = neutralCs,
                )
                val neutralBitmap = if (renderEdits == neutralSettings && lut == null) {
                    afterBitmap
                } else if (work.includeNeutral) {
                    runCatching {
                        native.previewRoi(
                            work.photo.file, null, neutralSettings, roi.x0, roi.y0, roi.x1, roi.y1,
                            edge, work.photo.inputKind, generation,
                        ).frame.bitmap()
                    }.getOrNull()
                } else null
                val bounds = afterRoi.bounds
                PreviewDetailOverlay(
                    neutral = neutralBitmap,
                    result = afterBitmap,
                    hdrNeutral = null,
                    hdrResult = null,
                    normalizedRect = NormalizedRect(
                        bounds.x0.toFloat() / bounds.fullWidth,
                        bounds.y0.toFloat() / bounds.fullHeight,
                        bounds.x1.toFloat() / bounds.fullWidth,
                        bounds.y1.toFloat() / bounds.fullHeight,
                    ),
                    pixelWidth = afterRoi.frame.width,
                    pixelHeight = afterRoi.frame.height,
                    fullNativeWidth = bounds.fullWidth,
                    fullNativeHeight = bounds.fullHeight,
                    sourceRevision = work.sourceRevision,
                    editRevision = work.editRevision,
                    tileKey = work.tileKey,
                )
            }
        } catch (_: Throwable) {
            null
        }
        return WorkResult.DetailPreview(work, overlay)
    }
}

internal inline fun runGuardedExportWork(
    work: Work,
    destinationDeleter: ExportDestinationDeleter,
    block: () -> WorkResult,
): WorkResult {
    try {
        return block()
    } catch (error: Throwable) {
        if (work is Work.Export && work.destination != null && work.destination != work.photo.uri) {
            destinationDeleter.deleteIncomplete(work.destination, work.photo.uri)
        }
        throw error
    }
}

internal fun isExportCancellation(error: Throwable): Boolean =
    error is java.util.concurrent.CancellationException ||
        (error is com.rawlab.android.engine.NativeProcessingException &&
            error.status == com.rawlab.android.engine.NativeProcessingException.CANCELLED)
