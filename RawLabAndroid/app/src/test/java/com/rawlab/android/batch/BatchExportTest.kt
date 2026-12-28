package com.rawlab.android.batch

import com.rawlab.android.settings.legacyPipeSettings
import com.rawlab.android.batch.journal.BatchJournal
import kotlinx.coroutines.launch
import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.nio.file.Files
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference
import com.rawlab.android.engine.NativeProcessingException
import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.photo.BatchGlobalFailure
import com.rawlab.android.settings.DenoiseSettings
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.EditStore
import com.rawlab.android.settings.HslSettings
import com.rawlab.android.settings.LensSettings
import com.rawlab.android.settings.PhotoEffectsSettings
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.settings.SettingsCodec
import com.rawlab.android.settings.X3fMode

class BatchExportTest {
    @Test fun cancelBeforeRowCommitCancelsRowAndLateCancelAfterRenderingPublishesRenderedRow() {
        val root = java.nio.file.Files.createTempDirectory("batch-cancel").toFile()
        try {
            val input = File(root, "input.raw").apply { writeText("source") }
            val target = BatchTarget(PhotoIdentity("target"), input, input.name)
            val job = BatchJob(BatchSourceSnapshot(PhotoIdentity("source"), input, EditSettings()), listOf(target))
            fun runJob(render: (BatchTarget, EditSettings) -> String, shouldCancel: () -> Boolean): Triple<Boolean, Boolean, BatchRowStatus> {
                val published = AtomicBoolean(false)
                val disposed = AtomicBoolean(false)
                val result = BatchRunner.run(job, render, { _, _, _ -> published.set(true) }, shouldCancel,
                    dispose = { disposed.set(true) })
                return Triple(published.get(), disposed.get(), result.rows.single().status)
            }
            val (earlyPublished, earlyDisposed, earlyStatus) = runJob(
                { _, _ -> throw com.rawlab.android.engine.NativeProcessingException(
                    com.rawlab.android.engine.NativeProcessingException.CANCELLED, "cancelled in native") },
                { false },
            )
            assertFalse(earlyPublished)
            assertFalse(earlyDisposed)
            assertEquals(BatchRowStatus.CANCELLED, earlyStatus)
            val cancelled = AtomicBoolean(false)
            val (published, disposed, status) = runJob({ _, _ -> cancelled.set(true); "output" }, cancelled::get)
            assertTrue(published)
            assertTrue(disposed)
            assertEquals(BatchRowStatus.SUCCESS, status)
        } finally { root.deleteRecursively() }
    }
    @Test fun perTargetJournalKeepsDifferencesThroughCancelResumeAndFailedOnlyRetry() {
        val root = Files.createTempDirectory("rawlab-frozen-targets").toFile()
        try {
            val source = BatchSourceSnapshot(PhotoIdentity("source"), File(root, "source.raw"), EditSettings(exposure = -2f))
            val targets = (0..2).map { index ->
                val input = File(root, "$index.raw").also { it.writeText("input $index") }
                BatchTarget(PhotoIdentity("$index"), input, "same.raw", frozen = BatchFrozenSettings(
                    ordinal = index, settings = EditSettings(exposure = (index + 1) / 2f),
                    inputSHA256 = BatchFrozenSettings.checksum(input), outputFormat = ExportFormat.PNG, longEdge = 1024))
            }
            val job = BatchJob(source, targets, outputFormat = ExportFormat.PNG, outputLongEdge = 1024,
                settingsMode = BatchSettingsMode.PER_TARGET_FROZEN)
            val journal = BatchJournal(root)
            assertThrows(IllegalArgumentException::class.java) { journal.save(job.copy(settingsMode = BatchSettingsMode.UNIFORM_FROZEN)) }
            val exposures = CopyOnWriteArrayList<Float>()
            BatchRunner.run(job, render = { _, settings -> exposures += settings.exposure; Unit }, write = { _, _, _ -> },
                shouldCancel = { exposures.size == 1 }, journal = journal)
            val restored = journal.load(job.id)!!
            assertEquals(BatchSettingsMode.PER_TARGET_FROZEN, restored.settingsMode)
            assertEquals(listOf(.5f), exposures)
            assertEquals(listOf(BatchRowStatus.SUCCESS, BatchRowStatus.CANCELLED, BatchRowStatus.CANCELLED),
                restored.rows.map { it.status })
            assertEquals(3, restored.rows.map { it.outputName }.distinct().size)
            val failed = BatchRunner.run(restored, render = { target, settings ->
                exposures += settings.exposure
                if (target.id == "1") error("Retry me")
            }, write = { _, _, _ -> }, journal = journal)
            assertEquals(listOf(.5f, 1f, 1.5f), exposures)
            val retry = failed.withRows(failed.rows.map { if (it.id == "2") it.copy(status = BatchRowStatus.CANCELLED) else it })
            val pending = failed.withRows(failed.rows.map { if (it.id == "2") it.copy(status = BatchRowStatus.PENDING) else it })
            val cancelledRetry = BatchRunner.retryFailed(pending, render = { _, _ -> Unit }, write = { _, _, _ -> }, shouldCancel = { true })
            assertEquals(BatchRowStatus.PENDING, cancelledRetry.rows[2].status)
            val done = BatchRunner.retryFailed(retry, render = { _, settings -> exposures += settings.exposure },
                write = { _, _, _ -> }, journal = journal)
            assertEquals(listOf(.5f, 1f, 1.5f, 1f), exposures)
            assertEquals(BatchRowStatus.CANCELLED, done.rows[2].status)
            assertThrows(IllegalArgumentException::class.java) { journal.save(job.copy(outputLongEdge = 2048)) }
            assertThrows(IllegalArgumentException::class.java) {
                journal.save(job.withRows(job.rows.mapIndexed { index, row ->
                    if (index == 1) row.copy(target = row.target.copy(frozen = null)) else row
                }))
            }
            targets[0].sourceFile.writeText("changed")
            val changed = BatchRunner.run(job, render = { _, _ -> Unit }, write = { _, _, _ -> })
            assertEquals(BatchRowStatus.FAILED, changed.rows[0].status)
            assertEquals(BatchRowStatus.SUCCESS, changed.rows[1].status)
        } finally { root.deleteRecursively() }
    }

    @Test fun legacyJournalCannotSilentlyIgnorePerTargetMode() {
        val root = Files.createTempDirectory("rawlab-target-mode").toFile()
        try {
            val source = BatchSourceSnapshot(PhotoIdentity("source"), File(root, "source.raw"), EditSettings())
            val job = BatchJob(source, listOf(BatchTarget(PhotoIdentity("target"), File(root, "target.raw"), "target.raw")))
            val journal = BatchJournal(root)
            journal.save(job)
            val file = File(root, "${job.id}.properties")
            val properties = java.util.Properties().also { file.inputStream().use(it::load) }
            properties.setProperty("journal.version", "3")
            properties.setProperty("settings_mode", "per_target_frozen")
            file.outputStream().use { properties.store(it, null) }
            assertThrows(Exception::class.java) { journal.load(job.id) }
        } finally { root.deleteRecursively() }
    }

    @Test fun lensCodecPreservesAllDevelopmentFieldsAndLegacySnapshots() {
        val lens = LensSettings(true, true, false, true, "Maker\n镜头 Model,|\nMount\n1.000000")
        val settings = EditSettings(exposureMode = 2, hsl = HslSettings().withValue(1, 0, -60f),
            recipeID = "recipe", displayChromaDenoise = 2,
            effects = PhotoEffectsSettings(vignetteAmount = -40f, grainAmount = 65f), lens = lens,
            geometry = GeometrySettings(.2f, .1f, .8f, .75f, 3, true, true, -8.5f, -.7f, .25f))
        val fields = legacyPipeSettings(settings).split('|')
        assertEquals(54, fields.size)
        assertEquals(settings.copy(x3fMode = com.rawlab.android.settings.X3fMode.LEGACY), SettingsCodec.decode(fields.joinToString("|")))
        for (count in listOf(12, 16, 25, 50, 51, 52)) {
            val legacy = SettingsCodec.decode(fields.take(count).joinToString("|"))
            assertEquals(if (count == 52) lens else LensSettings(), legacy.lens)
            assertEquals(GeometrySettings(), legacy.geometry)
            if (count >= 25) assertEquals(settings.effects, legacy.effects)
            if (count >= 50) assertEquals(settings.hsl, legacy.hsl)
            if (count >= 51) assertEquals(settings.recipeID, legacy.recipeID)
        }
        assertEquals("", lens.copy(manual = false).coreProfileId)
        assertEquals("__rawlab_manual_selection_required__", LensSettings(manual = true).coreProfileId)
        assertEquals(LensSettings(), settings.reset().lens)
    }

    @Test fun exportFormatsKeepNativeValuesAndStorageContracts() {
        assertEquals(0, ExportFormat.JPEG.nativeValue)
        assertEquals(1, ExportFormat.PNG.nativeValue)
        assertEquals(4, ExportFormat.DNG.nativeValue)
        assertEquals(5, ExportFormat.TIFF.nativeValue)
        assertEquals(".jpg", ExportFormat.JPEG.suffix)
        assertEquals(".png", ExportFormat.PNG.suffix)
        assertEquals(".dng", ExportFormat.DNG.suffix)
        assertEquals(".tif", ExportFormat.TIFF.suffix)
        assertFalse(ExportFormat.DNG.allowsGallery)
        assertTrue(ExportFormat.TIFF.allowsGallery)
        assertEquals(ExportFormat.DNG, ExportFormat.fromNativeValue(4))
        assertEquals(ExportFormat.TIFF, ExportFormat.fromNativeValue(5))
        assertThrows(IllegalArgumentException::class.java) { ExportFormat.fromNativeValue(6) }
    }

    @Test fun hdrEditedPhotoTargetingSdrJpegUsesSdrEstimateCodec() {
        val sdrFromHdr = ExportFormat.JPEG.resolveJpegSizeEstimateInput(
            hdrEditing = true,
            selectedColorSpace = ExportColorSpace.DISPLAY_P3,
        )
        assertFalse(sdrFromHdr.isHdr)
        assertEquals(ExportColorSpace.SRGB, sdrFromHdr.colorSpace)
        assertFalse(ExportFormat.JPEG.usesHdrJpegSizeEstimation)

        val hdrFromHdr = ExportFormat.HDR_JPEG.resolveJpegSizeEstimateInput(
            hdrEditing = true,
            selectedColorSpace = ExportColorSpace.DISPLAY_P3,
        )
        assertTrue(hdrFromHdr.isHdr)
        assertEquals(ExportColorSpace.SRGB, hdrFromHdr.colorSpace)
        assertTrue(ExportFormat.HDR_JPEG.usesHdrJpegSizeEstimation)

        val sdrP3 = ExportFormat.JPEG.resolveJpegSizeEstimateInput(
            hdrEditing = false,
            selectedColorSpace = ExportColorSpace.DISPLAY_P3,
        )
        assertFalse(sdrP3.isHdr)
        assertEquals(ExportColorSpace.DISPLAY_P3, sdrP3.colorSpace)
    }

    @Test fun dngJournalUsesExplicitFormatAndLegacyPngStillDecodes() {
        val root = Files.createTempDirectory("rawlab-format-journal").toFile()
        try {
            val source = BatchSourceSnapshot(PhotoIdentity("source"), File(root, "source.raw"), EditSettings())
            val journal = BatchJournal(root)
            val legacy = BatchJob(source, listOf(BatchTarget(PhotoIdentity("target"), File(root, "target.raw"), "target.raw")), outputFormat = ExportFormat.PNG)
            journal.save(legacy)
            val legacyFile = File(root, "${legacy.id}.properties")
            val legacyText = legacyFile.readText()
                .lineSequence().filterNot { it.startsWith("journal.version=") || it.startsWith("output.format=") }.joinToString("\n")
            legacyFile.writeText(legacyText)
            assertEquals(ExportFormat.PNG, journal.load(legacy.id)!!.outputFormat)

            val dng = BatchJob(source, legacy.targets, id = legacy.id, outputFormat = ExportFormat.DNG)
            assertTrue(dng.rows.single().outputName.endsWith(".dng"))
            journal.save(dng)
            val dngJournal = File(root, "${dng.id}.properties").readText()
            assertTrue(dngJournal.contains("journal.version=4"))
            assertTrue(dngJournal.contains("output.format=dng"))
            assertEquals(ExportFormat.DNG, journal.load(dng.id)!!.outputFormat)
        } finally { root.deleteRecursively() }
    }

    @Test fun batchRunnerDisposesOwnedPayloadsAfterSuccessFailureAndCancellation() {
        val root = Files.createTempDirectory("rawlab-payloads").toFile()
        try {
            val source = BatchSourceSnapshot(PhotoIdentity("source"), File(root, "source.raw"), EditSettings())
            fun job() = BatchJob(source, listOf(
                BatchTarget(PhotoIdentity("one"), File(root, "one.raw"), "one.raw"),
                BatchTarget(PhotoIdentity("two"), File(root, "two.raw"), "two.raw"),
            ))
            val disposed = CopyOnWriteArrayList<File>()
            val success = BatchRunner.run(job(), render = { target, _ ->
                File(root, "${target.id}.payload").also { it.writeText("payload") }
            }, write = { payload, _, _ -> assertTrue(payload.isFile) }, dispose = { payload ->
                disposed += payload
                assertTrue(payload.delete())
            })
            assertTrue(success.rows.all { it.status == BatchRowStatus.SUCCESS })
            assertEquals(2, disposed.size)
            assertTrue(disposed.none(File::exists))

            disposed.clear()
            val failed = BatchRunner.run(BatchJob(source, listOf(
                BatchTarget(PhotoIdentity("failed"), File(root, "failed.raw"), "failed.raw"),
            )), render = { target, _ ->
                File(root, "${target.id}.failed").also { it.writeText("payload") }
            }, write = { _, _, _ -> }, dispose = { payload ->
                disposed += payload
                assertTrue(payload.delete())
            }, publish = { _, _, _, _ -> throw IllegalStateException("publish failed") })
            assertEquals(BatchRowStatus.NEEDS_CONFIRMATION, failed.rows.first().status)
            assertEquals(1, disposed.size)
            assertTrue(disposed.none(File::exists))

            disposed.clear()
            val renders = AtomicInteger(0)
            val cancelled = BatchRunner.run(job(), render = { target, _ ->
                renders.incrementAndGet()
                File(root, "${target.id}.cancelled").also { it.writeText("payload") }
            }, write = { _, _, _ -> }, shouldCancel = { renders.get() > 0 }, dispose = { payload ->
                disposed += payload
                assertTrue(payload.delete())
            })
            assertEquals(1, cancelled.rows.count { it.status == BatchRowStatus.SUCCESS })
            assertEquals(1, disposed.size)
            assertTrue(disposed.none(File::exists))
        } finally { root.deleteRecursively() }
    }

    @Test fun sourceIoFailureStaysPerTargetButOutputIoStopsBatch() {
        val sourceFailure = asBatchOutputFailure(NativeProcessingException(NativeProcessingException.IO_ERROR, "source missing"))
        assertTrue(sourceFailure is NativeProcessingException)
        val describe = { detail: String -> "output: $detail" }
        val outputFailure = asBatchOutputFailure(NativeProcessingException(NativeProcessingException.OUTPUT_IO_ERROR, "disk full"), describe)
        assertTrue(outputFailure is BatchGlobalFailure)
        assertTrue(outputFailure.message!!.contains("disk full"))
        assertEquals(IllegalStateException::class.java, asBatchOutputFailure(IllegalStateException())::class.java)

        val root = Files.createTempDirectory("rawlab-status-routing").toFile()
        try {
            val source = BatchSourceSnapshot(PhotoIdentity("source"), File(root, "source.raw"), EditSettings())
            val targets = listOf(
                BatchTarget(PhotoIdentity("bad"), File(root, "bad.raw"), "bad.raw"),
                BatchTarget(PhotoIdentity("good"), File(root, "good.raw"), "good.raw"),
            )
            val perTarget = BatchRunner.run(BatchJob(source, targets), render = { target, _ ->
                if (target.id == "bad") throw NativeProcessingException(NativeProcessingException.IO_ERROR, "source missing")
                byteArrayOf(1)
            }, write = { _, _, _ -> })
            assertEquals(BatchRowStatus.FAILED, perTarget.rows[0].status)
            assertEquals(BatchRowStatus.SUCCESS, perTarget.rows[1].status)

            val global = BatchRunner.run(BatchJob(source, targets), render = { target, _ ->
                if (target.id == "bad") throw asBatchOutputFailure(
                    NativeProcessingException(NativeProcessingException.OUTPUT_IO_ERROR, "disk full"), describe)
                byteArrayOf(1)
            }, write = { _, _, _ -> })
            assertEquals(BatchRowStatus.FAILED, global.rows[0].status)
            assertEquals(BatchRowStatus.PENDING, global.rows[1].status)
        } finally { root.deleteRecursively() }
    }

    @Test fun olderSnapshotsDefaultToDisabledDenoise() {
        val settings = SettingsCodec.decode("neutral|1.0|0.0|0.0|0.0|0.0|0.0|0.0|false|6500.0|0.0|0.0")
        assertEquals(DenoiseSettings(), settings.denoise)
        assertEquals(PhotoEffectsSettings(), settings.effects)
        assertEquals(0, settings.displayChromaDenoise)
        val withDenoise = SettingsCodec.decode("neutral|1.0|0.0|0.0|0.0|0.0|0.0|0.0|false|6500.0|0.0|0.0|true|10.0|72.0|100.0")
        assertEquals(DenoiseSettings(true, 10f, 72f, 100f), withDenoise.denoise)
        assertEquals(PhotoEffectsSettings(), withDenoise.effects)
    }

    @Test fun settingsCodecRoundTripsEffectsAndDisplayChromaAlongsideWaveletDenoise() {
        val settings = EditSettings(
            denoise = DenoiseSettings(true, 10f, 72f, 100f),
            blackPoint = -37.25f, whitePoint = 42.5f, vibrance = 18.125f,
            displayChromaDenoise = 1,
            effects = PhotoEffectsSettings(vignetteAmount = -40f, vignetteMidpoint = 20f,
                vignetteRoundness = -30f, vignetteFeather = 70f, vignetteHighlights = 60f,
                grainAmount = 65f, grainSize = 70f, grainRoughness = 80f),
        )
        assertEquals(settings, SettingsCodec.decode(SettingsCodec.encode(settings)))
    }

    @Test fun pngResumeAndPublishingCheckpointAreDurable() {
        val root = Files.createTempDirectory("rawlab-recovery").toFile()
        try {
            val source = BatchSourceSnapshot(PhotoIdentity("source"), File(root, "s.raw"),
                EditSettings(denoise = DenoiseSettings(true, 10f, 72f, 100f)))
            val job = BatchJob(source, (1..2).map { BatchTarget(PhotoIdentity("$it"), File(root, "$it.raw"), "$it.raw") }, outputFormat = ExportFormat.PNG)
            assertTrue(job.rows.all { it.outputName.endsWith(".png") })
            val journal = BatchJournal(root)
            val renders = AtomicInteger(0)
            val writes = AtomicInteger(0)
            val updates = CopyOnWriteArrayList<BatchJob>()
            val stopped = BatchRunner.run(job, { _, _ -> renders.incrementAndGet(); byteArrayOf(1) }, { _, _, _ -> },
                shouldCancel = { renders.get() == 1 }, journal = journal, didUpdate = { updates += it },
                publish = { _, _, _, checkpoint -> checkpoint("content://output/${writes.incrementAndGet()}") })
            assertEquals(1, stopped.rows.count { it.status == BatchRowStatus.SUCCESS })
            assertTrue(updates.any { it.rows[0].status == BatchRowStatus.PUBLISHING && it.rows[0].outputUri != null })
            assertEquals(listOf(job.id), journal.pending())
            assertEquals(source.settings, journal.load(job.id)!!.source.settings)
            val resumed = BatchRunner.run(journal.load(job.id)!!, { _, _ -> byteArrayOf(1) }, { _, _, _ -> writes.incrementAndGet() })
            assertEquals(2, writes.get())
            assertTrue(resumed.rows.all { it.status == BatchRowStatus.SUCCESS })
            val uncertain = job.withRows(job.rows.map { it.copy(status = BatchRowStatus.PUBLISHING) })
            journal.save(uncertain)
            val recovered = journal.load(job.id)!!
            assertTrue(recovered.rows.all { it.status == BatchRowStatus.NEEDS_CONFIRMATION })
            BatchRunner.run(recovered, { _, _ -> error("must not rerender unknown publication") }, { _, _, _ -> error("must not publish") })
        } finally { root.deleteRecursively() }
    }
    @Test fun sourceSnapshotIsImmutableAndTargetsHaveIndependentRows() {
        val root = Files.createTempDirectory("rawlab-batch").toFile()
        try {
            val source = BatchSourceSnapshot(PhotoIdentity("source"), File(root, "source.raw"),
                EditSettings(exposure = .75f, denoise = DenoiseSettings(true, 10f, 72f, 100f),
                    geometry = GeometrySettings(.1f, .2f, .6f, .8f, 1, true, false, 4.5f)))
            val targets = (1..6).map { BatchTarget(PhotoIdentity("target-$it"), File(root, "same.raw"), "same.raw") }
            var job = BatchJob(source, targets)
            val settingsSeen = AtomicReference(EditSettings())
            job = BatchRunner.run(job, render = { _, settings -> settingsSeen.set(settings); ByteArray(1) }, write = { _, _, _ -> })
            assertEquals(.75f, settingsSeen.get().exposure)
            assertEquals(source.settings.denoise, settingsSeen.get().denoise)
            assertEquals(source.settings.geometry, settingsSeen.get().geometry)
            assertEquals(6, job.rows.count { it.status == BatchRowStatus.SUCCESS })
            assertEquals(6, job.rows.map { it.outputName }.toSet().size)
        } finally { root.deleteRecursively() }
    }

    @Test fun sourceSnapshotResolvesCameraStateForBothBatchDirections() {
        val root = Files.createTempDirectory("rawlab-raster-settings").toFile()
        try {
            val hsl = HslSettings().withValue(0, 2, 32f)
            val defringe = LensSettings(
                defringePurpleAmount = 6f,
                defringePurpleHue = 40f,
                defringeGreenAmount = 4f,
                defringeGreenHue = 60f,
            )
            val stored = EditSettings(film = "velvia", strength = .6f, exposure = .35f,
                customWb = true, temperature = 4300f, tint = 18f, exposureMode = 0,
                hsl = hsl, recipeID = "recipe",
                lens = defringe.copy(distortion = true, tca = true, vignetting = true),
                denoise = DenoiseSettings(true, 10f, 72f, 100f))
            val rasterSource = BatchSourceSnapshot(PhotoIdentity("raster-source"), File(root, "source.jpg"),
                stored, inputKind = PhotoInputKind.RASTER)
            val rawTarget = rasterSource.settingsFor(PhotoInputKind.RAW)
            assertFalse(rawTarget.customWb)
            assertEquals(6500f, rawTarget.temperature)
            assertEquals(stored.tint, rawTarget.tint)
            assertEquals(EditSettings().exposureMode, rawTarget.exposureMode)
            assertEquals(defringe, rawTarget.lens)
            assertEquals(stored.recipeID, rawTarget.recipeID)
            assertEquals(stored.strength, rawTarget.strength)
            assertEquals(stored.hsl, rawTarget.hsl)
            assertEquals(stored.denoise, rawTarget.denoise)
            assertEquals(stored.exposure, rawTarget.exposure)
            assertEquals(stored, rasterSource.settingsFor(PhotoInputKind.RASTER))
            val rendered = AtomicReference<EditSettings?>()
            BatchRunner.run(
                BatchJob(rasterSource, listOf(BatchTarget(PhotoIdentity("raw-target"), File(root, "target.arw"),
                    "target.arw", inputKind = PhotoInputKind.RAW))),
                render = { _, effective -> rendered.set(effective); ByteArray(1) },
                write = { _, _, _ -> },
            )
            assertEquals(rawTarget, rendered.get())

            val rawSource = BatchSourceSnapshot(PhotoIdentity("raw-source"), File(root, "source.arw"),
                stored, inputKind = PhotoInputKind.RAW)
            assertEquals(stored, rawSource.settingsFor(PhotoInputKind.RAW))
            val rasterTarget = rawSource.settingsFor(PhotoInputKind.RASTER).effectiveFor(PhotoInputKind.RASTER)
            assertFalse(rasterTarget.customWb)
            assertEquals(6500f, rasterTarget.temperature)
            assertEquals(0f, rasterTarget.tint)
            assertEquals(2, rasterTarget.exposureMode)
            assertEquals(defringe, rasterTarget.lens)
            assertEquals(stored.recipeID, rasterTarget.recipeID)
            assertEquals(stored.hsl, rasterTarget.hsl)
            assertEquals(stored.denoise, rasterTarget.denoise)

            // 拍摄时白平衡已填入相机色温/色调的 RAW 批量套用到普通照片时，必须回到 6500/0；普通照片之间保留相对白平衡。
            val rawAsShotSettings = EditSettings(customWb = false, temperature = 5300f, tint = 8f, exposure = 0.4f)
            val rawAsShotSource = BatchSourceSnapshot(PhotoIdentity("raw-as-shot"), File(root, "as-shot.arw"),
                rawAsShotSettings, inputKind = PhotoInputKind.RAW)
            val rasterFromAsShotRaw = rawAsShotSource.settingsFor(PhotoInputKind.RASTER)
            val rasterFromAsShotEffective = rasterFromAsShotRaw.effectiveFor(PhotoInputKind.RASTER)
            assertFalse(rasterFromAsShotRaw.customWb)
            assertEquals(6500f, rasterFromAsShotRaw.temperature)
            assertEquals(0f, rasterFromAsShotRaw.tint)
            assertEquals(6500f, rasterFromAsShotEffective.temperature)
            assertEquals(0f, rasterFromAsShotEffective.tint)
            assertEquals(0.4f, rasterFromAsShotEffective.exposure)

            val rasterRelative = EditSettings(customWb = false, temperature = 4000f, tint = 18f)
            val rasterRelativeSource = BatchSourceSnapshot(PhotoIdentity("raster-rel"), File(root, "rel.jpg"),
                rasterRelative, inputKind = PhotoInputKind.RASTER)
            assertEquals(rasterRelative, rasterRelativeSource.settingsFor(PhotoInputKind.RASTER))
            val rawFromRasterRelative = rasterRelativeSource.settingsFor(PhotoInputKind.RAW)
            assertFalse(rawFromRasterRelative.customWb)
            assertEquals(6500f, rawFromRasterRelative.temperature)
            assertEquals(0f, rawFromRasterRelative.tint)
        } finally { root.deleteRecursively() }
    }

    @Test fun failuresContinueCancellationPreservesSuccessAndRetrySkipsSuccesses() {
        val root = Files.createTempDirectory("rawlab-batch").toFile()
        try {
            val source = BatchSourceSnapshot(PhotoIdentity("source"), File(root, "source.raw"), EditSettings())
            val targets = (1..6).map { BatchTarget(PhotoIdentity("target-$it"), File(root, "$it.raw"), "$it.raw") }
            var job = BatchJob(source, targets)
            val failed = AtomicBoolean(true)
            job = BatchRunner.run(job, render = { target, _ ->
                if (target.id == "target-3" && failed.get()) throw IllegalStateException("fixture")
                ByteArray(1)
            }, write = { _, _, _ -> })
            assertEquals(5, job.rows.count { it.status == BatchRowStatus.SUCCESS })
            assertEquals(1, job.rows.count { it.status == BatchRowStatus.FAILED })
            val successCount = job.rows.count { it.status == BatchRowStatus.SUCCESS }
            failed.set(false)
            job = BatchRunner.retryFailed(job, render = { _, _ -> ByteArray(1) }, write = { _, _, _ -> })
            assertEquals(6, job.rows.count { it.status == BatchRowStatus.SUCCESS })
            assertEquals(successCount, 5)

            var cancelled = BatchJob(source, targets)
            val renderedCount = AtomicInteger(0)
            cancelled = BatchRunner.run(cancelled, render = { _, _ -> renderedCount.incrementAndGet(); ByteArray(1) }, write = { _, _, _ -> }, shouldCancel = { renderedCount.get() >= 2 })
            assertEquals(2, cancelled.rows.count { it.status == BatchRowStatus.SUCCESS })
            assertTrue(cancelled.rows.drop(2).all { it.status == BatchRowStatus.CANCELLED })
        } finally { root.deleteRecursively() }
    }

    @Test fun journalRoundTripsPendingRowsAndDropsCompletedJobs() {
        val root = Files.createTempDirectory("rawlab-journal").toFile()
        try {
            val source = BatchSourceSnapshot(PhotoIdentity("source"), File(root, "source.raw"), EditSettings())
            val job = BatchJob(source, listOf(BatchTarget(PhotoIdentity("target"), File(root, "target.raw"), "target.raw")))
            val journal = BatchJournal(root)
            journal.save(job)
            assertEquals(job.id, journal.load(job.id)?.id)
            assertEquals(listOf(job.id), journal.pending())
            val done = BatchRunner.run(job, render = { _, _ -> byteArrayOf(1) }, write = { _, _, _ -> }, journal = journal)
            assertEquals(BatchRowStatus.SUCCESS, done.rows.single().status)
            assertTrue(journal.pending().isEmpty())
        } finally { root.deleteRecursively() }
    }

    @Test fun journalRoundTripsRequestedOutputLongEdge() {
        val root = Files.createTempDirectory("rawlab-size").toFile()
        try {
            val source = BatchSourceSnapshot(PhotoIdentity("source"), File(root, "source.raw"), EditSettings())
            val job = BatchJob(source, listOf(BatchTarget(PhotoIdentity("target"), File(root, "target.raw"), "target.raw")),
                outputLongEdge = 3000)
            val journal = BatchJournal(root)
            journal.save(job)
            assertEquals(3000, journal.load(job.id)?.outputLongEdge)
        } finally { root.deleteRecursively() }
    }

    @Test fun uniformBatchResolvesX3fTargetSavedModeBeforeFileDefaultAndClearsNormalLensFlags() {
        val root = Files.createTempDirectory("rawlab-x3f-batch").toFile()
        try {
            val store = EditStore(File(root, "edits"))
            val sourceLens = LensSettings(
                distortion = true,
                tca = true,
                autoCrop = false,
                manual = true,
                profileId = "saved-lens-profile",
                focalLength = 35f,
                cropFactor = 1.5f,
                vignetting = true,
            )
            val sourceSettings = EditSettings(
                exposure = 0.75f,
                x3fMode = X3fMode.LEGACY,
                lens = sourceLens,
            )
            val source = BatchSourceSnapshot(
                PhotoIdentity("source-x3f"),
                File(root, "source.x3f"),
                sourceSettings,
                displayName = "source.x3f",
                inputKind = PhotoInputKind.RAW,
            )

            val savedLegacyTarget = BatchTarget(PhotoIdentity("content://photo/saved-legacy"), File(root, "saved-legacy.X3F"), "saved-legacy.X3F")
            val savedNormalTarget = BatchTarget(PhotoIdentity("content://photo/saved-normal"), File(root, "saved-normal.x3f"), "saved-normal.x3f")
            val unsavedNormalTarget = BatchTarget(PhotoIdentity("content://photo/unsaved-normal"), File(root, "unsaved-normal.x3f"), "unsaved-normal.x3f")
            val unsavedLegacyTarget = BatchTarget(PhotoIdentity("content://photo/unsaved-legacy"), File(root, "unsaved-legacy.x3f"), "unsaved-legacy.x3f")
            val nonX3fTarget = BatchTarget(PhotoIdentity("content://photo/non-x3f"), File(root, "target.arw"), "target.arw")

            store.save(savedLegacyTarget.identity, EditSettings(x3fMode = X3fMode.LEGACY))
            store.save(savedNormalTarget.identity, EditSettings(x3fMode = X3fMode.NORMAL))

            val defaultCalls = CopyOnWriteArrayList<String>()
            val resolver = BatchJob.x3fModeResolver(store::readState) { file ->
                defaultCalls += file.name
                when (file.name) {
                    savedLegacyTarget.sourceFile.name -> X3fMode.NORMAL
                    savedNormalTarget.sourceFile.name -> X3fMode.LEGACY
                    unsavedNormalTarget.sourceFile.name -> X3fMode.NORMAL
                    unsavedLegacyTarget.sourceFile.name -> X3fMode.LEGACY
                    else -> error("Unexpected default X3F probe: ${file.name}")
                }
            }

            val targets = listOf(savedLegacyTarget, savedNormalTarget, unsavedNormalTarget, unsavedLegacyTarget, nonX3fTarget)
            val job = BatchJob(source, targets)
            val rendered = ConcurrentHashMap<String, EditSettings>()
            val finished = BatchRunner.run(
                job,
                render = { target, effective -> rendered[target.id] = effective; ByteArray(1) },
                write = { _, _, _ -> },
                resolveX3fMode = resolver,
            )
            assertTrue(finished.rows.all { it.status == BatchRowStatus.SUCCESS })

            val resolvedSavedLegacy = rendered.getValue(savedLegacyTarget.id)
            assertEquals(X3fMode.LEGACY, resolvedSavedLegacy.x3fMode)
            assertEquals(sourceLens, resolvedSavedLegacy.lens)
            assertEquals(0.75f, resolvedSavedLegacy.exposure)

            val resolvedSavedNormal = rendered.getValue(savedNormalTarget.id)
            assertEquals(X3fMode.NORMAL, resolvedSavedNormal.x3fMode)
            assertFalse(resolvedSavedNormal.lens.distortion)
            assertFalse(resolvedSavedNormal.lens.tca)
            assertFalse(resolvedSavedNormal.lens.vignetting)
            assertFalse(resolvedSavedNormal.lens.enabled)
            assertFalse(resolvedSavedNormal.lens.autoCrop)
            assertTrue(resolvedSavedNormal.lens.manual)
            assertEquals("saved-lens-profile", resolvedSavedNormal.lens.profileId)
            assertEquals(35f, resolvedSavedNormal.lens.focalLength)
            assertEquals(1.5f, resolvedSavedNormal.lens.cropFactor)
            assertEquals(0.75f, resolvedSavedNormal.exposure)

            val resolvedUnsavedNormal = rendered.getValue(unsavedNormalTarget.id)
            assertEquals(X3fMode.NORMAL, resolvedUnsavedNormal.x3fMode)
            assertFalse(resolvedUnsavedNormal.lens.distortion)
            assertFalse(resolvedUnsavedNormal.lens.tca)
            assertFalse(resolvedUnsavedNormal.lens.vignetting)
            assertFalse(resolvedUnsavedNormal.lens.enabled)

            val normalSource = source.copy(settings = sourceSettings.copy(x3fMode = X3fMode.NORMAL))
            val resolvedUnsavedLegacy = normalSource.settingsFor(unsavedLegacyTarget, resolver)
            assertEquals(X3fMode.LEGACY, resolvedUnsavedLegacy.x3fMode)
            assertEquals(sourceLens, resolvedUnsavedLegacy.lens)

            assertEquals(sourceSettings, rendered.getValue(nonX3fTarget.id))
            assertEquals(listOf("unsaved-normal.x3f", "unsaved-legacy.x3f", "unsaved-legacy.x3f"), defaultCalls)
            assertEquals(sourceSettings, source.settings)
        } finally { root.deleteRecursively() }
    }

    @Test fun p3_30_confirmAndDiscardJournalOperationsRunOnIoDispatcher() {
        val root = Files.createTempDirectory("rawlab-batch-io").toFile()
        try {
            val sourceFile = File(root, "source.raw").apply { writeText("src") }
            val targetFile = File(root, "target.raw").apply { writeText("dst") }
            val job = BatchJob(
                BatchSourceSnapshot(PhotoIdentity("source"), sourceFile, EditSettings()),
                listOf(BatchTarget(PhotoIdentity("row-1"), targetFile, "out.jpg")),
            )
            val journalRoot = File(root, "jobs").apply { mkdirs() }
            val journal = BatchJournal(journalRoot)
            val needsConfirm = job.withRows(job.rows.map {
                it.copy(status = BatchRowStatus.NEEDS_CONFIRMATION, outputUri = "content://test/out.jpg", outputReady = true)
            })
            journal.save(needsConfirm)

            val callerThread = Thread.currentThread()
            val updateThreads = mutableListOf<Thread>()
            val ioSubmissions = java.util.concurrent.atomic.AtomicInteger(0)
            val rawExecutor = java.util.concurrent.Executors.newSingleThreadExecutor { Thread(it, "test-batch-io") }
            val ioDispatcher = object : kotlinx.coroutines.CoroutineDispatcher() {
                override fun dispatch(context: kotlin.coroutines.CoroutineContext, block: Runnable) {
                    ioSubmissions.incrementAndGet()
                    rawExecutor.execute(block)
                }
            }
            try {
                val ioScope = kotlinx.coroutines.CoroutineScope(kotlinx.coroutines.SupervisorJob() + ioDispatcher)
                val lock = kotlinx.coroutines.sync.Mutex()
                var current = needsConfirm
                var updatedCount = 0
                kotlinx.coroutines.runBlocking {
                    confirmBatchOutput(
                        lock = lock,
                        journalRoot = journalRoot,
                        id = "row-1",
                        saved = true,
                        currentJob = { current },
                        updateJob = {
                            updateThreads += Thread.currentThread()
                            updatedCount++
                        },
                        onError = { throw it },
                        ioDispatcher = ioDispatcher,
                    )
                }
                assertEquals(1, updatedCount)
                assertEquals(BatchRowStatus.SUCCESS, journal.load(job.id)!!.rows.single().status)

                val rootJob = kotlinx.coroutines.Job()
                var closed = false
                val completedDeferred = discardBatchDraftOrCompleted(
                    currentJob = { journal.load(job.id)!! },
                    initialJobId = job.id,
                    journalRoot = journalRoot,
                    rootJob = rootJob,
                    ioScope = ioScope,
                    closeModel = { closed = true; rootJob.cancel() },
                )
                kotlinx.coroutines.runBlocking { completedDeferred.await() }
                assertTrue(closed)
                assertFalse(journal.contains(job.id))

                val draftDir = File(journalRoot, "draft-job").apply { mkdirs() }
                val draftRootJob = kotlinx.coroutines.Job()
                val draftJob = BatchJob(
                    BatchSourceSnapshot(PhotoIdentity("source"), sourceFile, EditSettings()),
                    listOf(BatchTarget(PhotoIdentity("row-1"), targetFile, "out.jpg")),
                    id = "draft-job",
                )
                val draftDeferred = discardBatchDraftOrCompleted(
                    currentJob = { draftJob },
                    initialJobId = draftJob.id,
                    journalRoot = journalRoot,
                    rootJob = draftRootJob,
                    ioScope = ioScope,
                    closeModel = { draftRootJob.cancel() },
                )
                kotlinx.coroutines.runBlocking { draftDeferred.await() }
                assertFalse(draftDir.exists())
                assertTrue(ioSubmissions.get() >= 3)
                assertTrue(updateThreads.all { it === callerThread })
            } finally {
                rawExecutor.shutdownNow()
            }
        } finally { root.deleteRecursively() }
    }

    @Test fun r1_a3_discardDraftOrCompletedDoesNotPoisonSubsequentDiscard() {
        val root = Files.createTempDirectory("rawlab-a3-poison").toFile()
        try {
            val sourceFile = File(root, "source.raw").apply { writeText("src") }
            val targetFile = File(root, "target.raw").apply { writeText("dst") }
            val job = BatchJob(
                BatchSourceSnapshot(PhotoIdentity("source"), sourceFile, EditSettings()),
                listOf(BatchTarget(PhotoIdentity("row-1"), targetFile, "out.jpg")),
            ).let { base ->
                base.withRows(base.rows.map { it.copy(status = BatchRowStatus.FAILED, error = "io") })
            }
            val journalRoot = File(root, "jobs").apply { mkdirs() }
            val journal = BatchJournal(journalRoot).also { it.save(job) }
            val ioExecutor = java.util.concurrent.Executors.newSingleThreadExecutor { Thread(it, "test-a3-io") }
            val ioDispatcher = object : kotlinx.coroutines.CoroutineDispatcher() {
                override fun dispatch(context: kotlin.coroutines.CoroutineContext, block: Runnable) {
                    ioExecutor.execute(block)
                }
            }
            try {
                val ioScope = kotlinx.coroutines.CoroutineScope(kotlinx.coroutines.SupervisorJob() + ioDispatcher)
                val rootJob = kotlinx.coroutines.Job()
                var cachedCompletion: kotlinx.coroutines.CompletableDeferred<Unit>? = null
                var closed = false
                val noop = discardBatchDraftOrCompleted(
                    currentJob = { job },
                    initialJobId = job.id,
                    journalRoot = journalRoot,
                    rootJob = rootJob,
                    ioScope = ioScope,
                    onDiscarding = { cachedCompletion = it },
                    closeModel = { closed = true; rootJob.cancel() },
                )
                kotlinx.coroutines.runBlocking { noop.await() }
                assertNull("No-op must not poison discardCompletion", cachedCompletion)
                assertFalse(closed)
                assertTrue(journal.contains(job.id))

                val explicit = discardBatchAfterWork(
                    initialJobId = job.id,
                    journalRoot = journalRoot,
                    rootJob = rootJob,
                    ioScope = ioScope,
                    closeModel = { closed = true; rootJob.cancel() },
                )
                kotlinx.coroutines.runBlocking { explicit.await() }
                assertTrue(closed)
                assertFalse(journal.contains(job.id))
            } finally {
                ioExecutor.shutdownNow()
            }
        } finally { root.deleteRecursively() }
    }

    @Test fun tiffAndWideGamutBatchJobSerializesNativeJsonAndJournalProperties() {
        val root = Files.createTempDirectory("rawlab-tiff-batch").toFile()
        try {
            val source = BatchSourceSnapshot(PhotoIdentity("source"), File(root, "source.raw"), EditSettings())
            val targets = listOf(BatchTarget(PhotoIdentity("target"), File(root, "target.raw"), "target.raw"))
            val job = BatchJob(
                source = source,
                targets = targets,
                outputFormat = ExportFormat.TIFF,
                tiffCompression = com.rawlab.android.format.TiffCompression.LZW,
                exportColorSpace = com.rawlab.android.format.ExportColorSpace.DISPLAY_P3,
            )
            assertEquals("target.tif", job.rows.single().outputName)
            val nativeJson = org.json.JSONObject(job.toNativeJson())
            assertEquals("tiff", nativeJson.getString("output_format"))
            assertEquals("lzw", nativeJson.getString("tiff_compression"))
            assertEquals("display_p3", nativeJson.getString("color_space"))

            val journal = BatchJournal(root)
            journal.save(job)
            val reloaded = journal.load(job.id)!!
            assertEquals(ExportFormat.TIFF, reloaded.outputFormat)
            assertEquals(com.rawlab.android.format.TiffCompression.LZW, reloaded.tiffCompression)
            assertEquals(com.rawlab.android.format.ExportColorSpace.DISPLAY_P3, reloaded.exportColorSpace)
        } finally { root.deleteRecursively() }
    }

}
