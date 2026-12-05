package com.rawlab.android.editor.render

import android.net.TestUri
import android.os.Build
import com.rawlab.android.editor.TestBitmaps
import com.rawlab.android.editor.TestEditorApplication
import com.rawlab.android.engine.LookFormat
import com.rawlab.android.engine.LookValidation
import com.rawlab.android.engine.NativeFrame
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.looks.LookValidator
import com.rawlab.android.photo.HDRSourceInfo
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.photo.PhotoStorage
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.HDRCameraDevelopmentSettings
import com.rawlab.android.settings.HDRSettings
import com.rawlab.android.settings.HslTargetRevision
import com.rawlab.android.settings.HslTargetSample
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.nio.file.Files

class SdrHardwareBufferLifecycleTest {
    @Test
    fun shouldAttemptSdrHardwareBuffer_enforcesApiGpuModePreferenceAndCachedSize() {
        assertFalse(
            NativeProcessor.shouldAttemptSdrHardwareBuffer(
                sdkInt = Build.VERSION_CODES.P,
                preferHardwareBuffer = true,
                gpuMode = NativeProcessor.AUTO,
                supportsSurfaceDisplay = true,
                hasCachedSize = true,
            ),
        )
        assertFalse(
            NativeProcessor.shouldAttemptSdrHardwareBuffer(
                sdkInt = Build.VERSION_CODES.Q,
                preferHardwareBuffer = false,
                gpuMode = NativeProcessor.AUTO,
                supportsSurfaceDisplay = true,
                hasCachedSize = true,
            ),
        )
        assertFalse(
            NativeProcessor.shouldAttemptSdrHardwareBuffer(
                sdkInt = Build.VERSION_CODES.Q,
                preferHardwareBuffer = true,
                gpuMode = NativeProcessor.CPU,
                supportsSurfaceDisplay = true,
                hasCachedSize = true,
            ),
        )
        assertFalse(
            NativeProcessor.shouldAttemptSdrHardwareBuffer(
                sdkInt = Build.VERSION_CODES.Q,
                preferHardwareBuffer = true,
                gpuMode = NativeProcessor.AUTO,
                supportsSurfaceDisplay = false,
                hasCachedSize = true,
            ),
        )
        assertFalse(
            NativeProcessor.shouldAttemptSdrHardwareBuffer(
                sdkInt = Build.VERSION_CODES.Q,
                preferHardwareBuffer = true,
                gpuMode = NativeProcessor.AUTO,
                supportsSurfaceDisplay = true,
                hasCachedSize = false,
            ),
        )
        assertTrue(
            NativeProcessor.shouldAttemptSdrHardwareBuffer(
                sdkInt = Build.VERSION_CODES.Q,
                preferHardwareBuffer = true,
                gpuMode = NativeProcessor.AUTO,
                supportsSurfaceDisplay = true,
                hasCachedSize = true,
            ),
        )
        assertTrue(
            NativeProcessor.shouldAttemptSdrHardwareBuffer(
                sdkInt = 35,
                preferHardwareBuffer = true,
                gpuMode = NativeProcessor.FORCE,
                supportsSurfaceDisplay = true,
                hasCachedSize = true,
            ),
        )
    }

    @Test
    fun releaseDecodedRasterClearsNeutralAndPreviewCachesAndPropagatesHardwareBufferPreference() {
        val root = Files.createTempDirectory("rawlab-f18-lifecycle").toFile()
        try {
            val app = TestEditorApplication(root)
            val storage = PhotoStorage(
                app,
                File(root, "looks"),
                lookValidator = LookValidator { LookValidation(LookFormat.CUBE, 0) },
                bundledFilms = emptyList(),
            )
            val raw = File(root, "photo.arw").apply { writeText("raw") }
            val photo = ImportedPhoto(
                uri = TestUri.of("/1", authority = "photos"),
                name = "photo.arw",
                file = raw,
                inputKind = PhotoInputKind.RAW,
            )
            var previewCalls = 0
            val preferHwObserved = mutableListOf<Boolean>()
            var releaseCacheCalls = 0
            var closeCalls = 0
            val fakeEngine = object : EditorRenderer.RenderEngine {
                override fun setGpuMode(mode: Int) = Unit
                override fun cancellationGeneration(): Long = 0L
                override fun cancelPreview() = Unit
                override fun releaseRasterCache() { releaseCacheCalls++ }
                override fun preview(
                    input: File, lut: File?, settings: EditSettings, edge: Int,
                    interactive: Boolean, inputKind: PhotoInputKind, cancellationGeneration: Long,
                ): NativeFrame = error("8-arg preview expected")

                override fun preview(
                    input: File, lut: File?, settings: EditSettings, edge: Int,
                    interactive: Boolean, inputKind: PhotoInputKind, cancellationGeneration: Long,
                    preferHardwareBuffer: Boolean,
                ): NativeFrame {
                    previewCalls++
                    preferHwObserved += preferHardwareBuffer
                    return NativeFrame(16, 16, TestBitmaps.stub(), 6500f, 0f, 1, IntArray(768))
                }

                override fun sampleHsl(
                    input: File, lut: File?, settings: EditSettings, edge: Int, interactive: Boolean,
                    inputKind: PhotoInputKind, revision: HslTargetRevision,
                    x: Float, y: Float, cancellationGeneration: Long,
                ): HslTargetSample = error("unused")

                override fun export(
                    input: File, lut: File?, settings: EditSettings, output: File, format: ExportFormat,
                    longEdge: Int?, inputKind: PhotoInputKind, cancellationGeneration: Long,
                ): Int = 0

                override fun autoExposure(input: File, settings: EditSettings, inputKind: PhotoInputKind): Float = 0f
                override fun decodeHDRCamera(
                    file: File, info: HDRSourceInfo, edge: Int, cancellationGeneration: Long,
                    camera: HDRCameraDevelopmentSettings, profileDirectory: File?,
                ): EditorRenderer.HdrImageHandle = error("unused")

                override fun renderHDR(
                    source: EditorRenderer.HdrImageHandle, settings: HDRSettings, edge: Int,
                    cancellationGeneration: Long, lookDirectory: File?,
                ): EditorRenderer.HdrImageHandle = error("unused")

                override fun sampleHDRHsl(
                    source: EditorRenderer.HdrImageHandle, settings: HDRSettings, edge: Int,
                    revision: HslTargetRevision, x: Float, y: Float, cancellationGeneration: Long,
                    lookDirectory: File?,
                ): HslTargetSample = error("unused")

                override fun estimateHDRExposure(
                    source: EditorRenderer.HdrImageHandle, settings: HDRSettings, cancellationGeneration: Long,
                ): Float = error("unused")

                override fun exportProRAW(
                    file: File, info: HDRSourceInfo, edits: EditSettings, output: File, keepHDR: Boolean,
                    edge: Int, cancellationGeneration: Long, lookDirectory: File?,
                ) = error("unused")

                override fun close() { closeCalls++ }
            }
            val renderer = EditorRenderer(
                storage = storage,
                restore = { _, _ -> null },
                debuggable = false,
                engineFactory = { fakeEngine },
            )
            val edits = EditSettings(exposure = 0.5f)
            val work = Work.Preview(photo, edits, interactive = false, gpuMode = NativeProcessor.AUTO, preferHardwareBuffer = true)
            renderer.perform(work, RenderCancellation())
            // Second work hits cached neutral reference (original) so only film renders again on JVM host
            renderer.perform(work, RenderCancellation())
            assertEquals(3, previewCalls)
            assertEquals(listOf(true, true, true), preferHwObserved)

            // Memory trim / photo switch clears both previews AND neutral ReferenceFrame
            renderer.releaseDecodedRaster()
            assertEquals(1, releaseCacheCalls)

            // Next preview must re-render BOTH neutral and film, while CPU mode forces preferHw = false
            renderer.perform(work.copy(gpuMode = NativeProcessor.CPU), RenderCancellation())
            assertEquals(5, previewCalls)
            assertEquals(listOf(true, true, true, false, false), preferHwObserved)

            renderer.close()
            assertEquals(2, releaseCacheCalls)
            assertEquals(1, closeCalls)
            storage.close()
        } finally {
            root.deleteRecursively()
        }
    }
}
