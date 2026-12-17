package com.rawlab.android.editor

import com.rawlab.android.adjustments.AdjustmentFailure
import com.rawlab.android.adjustments.AdjustmentScope
import com.rawlab.android.adjustments.AdjustmentTransferException
import com.rawlab.android.editor.render.ViewportRenderEngine
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.engine.NativeProcessingException
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.EditStore
import com.rawlab.android.settings.PhotoIdentity
import kotlinx.coroutines.async
import kotlinx.coroutines.flow.take
import kotlinx.coroutines.flow.toList
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

class EditorDocumentSessionTest {
    @Test
    fun monotonicRevisionsEmitTypedSessionEventsSynchronously() = runBlocking {
        EditorViewModelTestHarness().use { harness ->
            val session = EditorDocumentSession(harness.createDependencies(), harness.scope)
            try {
                val collected = async { session.events.take(3).toList() }
                // Give collector coroutine a moment to subscribe to SharedFlow.
                kotlinx.coroutines.yield()

                var syncedSource = -1L
                val sessionWithSync = EditorDocumentSession(
                    harness.createDependencies(),
                    harness.scope,
                    onSourceRevisionSynced = { syncedSource = it },
                )
                assertEquals(1L, sessionWithSync.incrementSourceRevision())
                assertEquals(1L, syncedSource)
                assertEquals(1L, sessionWithSync.incrementEditRevision())
                sessionWithSync.adjustmentQueue.close()

                assertEquals(1L, session.incrementSourceRevision())
                assertEquals(1L, session.incrementEditRevision())
                session.emit(EditorSessionEvent.FadeSaveNoticeRequested)

                val events = collected.await()
                assertEquals(
                    listOf(
                        EditorSessionEvent.SourceChanged(1L),
                        EditorSessionEvent.EditRevisionChanged(1L),
                        EditorSessionEvent.FadeSaveNoticeRequested,
                    ),
                    events,
                )
            } finally {
                session.disposed = true
                session.adjustmentQueue.close()
            }
        }
    }

    @Test
    fun commitAdjustmentsEnforcesSingleSlotAndReleasesStorageManifest() {
        EditorViewModelTestHarness().use { harness ->
            val session = EditorDocumentSession(harness.createDependencies(), harness.scope)
            val entered = CountDownLatch(1)
            val release = CountDownLatch(1)
            val firstDone = CountDownLatch(1)
            var secondFailure: Throwable? = null
            var afterUnlockCalls = 0
            session.actions.finishAdjustmentClose = { afterUnlockCalls += 1 }
            try {
                session.commitAdjustments(
                    work = {
                        entered.countDown()
                        assertTrue(release.await(5, TimeUnit.SECONDS))
                        "committed"
                    },
                    completed = { firstDone.countDown() },
                )
                assertTrue(entered.await(5, TimeUnit.SECONDS))
                assertTrue(session.mutable.value.committingAdjustments)

                // Overlapping second commit must fail immediately with AdjustmentFailure.DRAFT.
                session.commitAdjustments(
                    work = { "should-not-run" },
                    completed = { secondFailure = it.exceptionOrNull() },
                )
                assertTrue(secondFailure is AdjustmentTransferException)
                assertEquals(AdjustmentFailure.DRAFT, (secondFailure as AdjustmentTransferException).reason)

                release.countDown()
                assertTrue(firstDone.await(5, TimeUnit.SECONDS))
                harness.drainMain()
                assertFalse(session.mutable.value.committingAdjustments)
                assertTrue(afterUnlockCalls >= 1)

                // Closing adjustmentQueue releases its StorageReleaseManifest participant.
                assertFalse(session.storageRelease.isReleased())
                session.adjustmentQueue.close()
                for (participant in setOf(
                    "renderQueue",
                    "lookQueue",
                    "adjustmentPreparationQueue",
                    "processingMigrationQueue",
                    "collections",
                )) {
                    session.storageRelease.release(participant)
                }
                val deadline = System.currentTimeMillis() + 5_000L
                while (!session.storageRelease.isReleased() && System.currentTimeMillis() < deadline) {
                    Thread.sleep(10)
                }
                assertTrue(session.storageRelease.isReleased())
            } finally {
                release.countDown()
                session.disposed = true
                session.adjustmentQueue.close()
            }
        }
    }

    @Test
    fun editorViewModelPreservesReflectionFieldsUsedByInstrumentedTests() {
        EditorViewModelTestHarness().use { harness ->
            val model = harness.createViewModel()
            try {
                fun readField(name: String): Any? =
                    EditorViewModel::class.java.getDeclaredField(name).apply { isAccessible = true }.get(model)

                val requiredFields = listOf(
                    "renderer",
                    "editStore",
                    "adjustmentHistory",
                    "currentRevision",
                    "sourceRevision",
                    "queue",
                    "adjustmentQueue",
                )
                for (name in requiredFields) {
                    assertNotNull("Expected EditorViewModel field '$name' to be declared", EditorViewModel::class.java.getDeclaredField(name))
                }
                assertSame(model.session.editStore, readField("editStore"))
                assertSame(model.session.adjustmentHistory, readField("adjustmentHistory"))
                assertSame(model.session.adjustmentQueue, readField("adjustmentQueue"))
                assertSame(model.viewport.queue, readField("queue"))
                assertEquals(0L, readField("currentRevision"))
                assertEquals(0L, readField("sourceRevision"))
            } finally {
                harness.onMain {
                    EditorViewModel::class.java.getDeclaredMethod("onCleared").apply { isAccessible = true }.invoke(model)
                }
            }
        }
    }

    @Test
    fun exportAnalogLicenseRequiredOpensLicenseDialogWithoutBeingOverwrittenByRenderFinished() {
        EditorViewModelTestHarness().use { harness ->
            val session = EditorDocumentSession(harness.createDependencies(), harness.scope).apply {
                isAnalogAvailable = { true }
            }
            val viewport = ViewportRenderEngine(session)
            val coordinator = EditorPreviewCoordinator(session, viewport)
            try {
                session.mutable.value = session.mutable.value.copy(
                    operation = Operation.EXPORT,
                    rendering = true,
                    showAnalogLicenseDialog = false,
                )
                val licenseError = NativeProcessingException(
                    NativeProcessingException.LICENSE_REQUIRED,
                    "Analog Pro license required",
                )
                coordinator.accept(Result.failure(licenseError))

                val after = session.mutable.value
                assertEquals(Operation.NONE, after.operation)
                assertFalse(after.rendering)
                assertNotNull(after.error)
                assertTrue(
                    "Export LICENSE_REQUIRED must set showAnalogLicenseDialog=true instead of being overwritten by renderFinished.copy(...)",
                    after.showAnalogLicenseDialog,
                )

                // Non-license failure or OSS build (analog unavailable) must not open the license dialog.
                session.mutable.value = after.copy(showAnalogLicenseDialog = false, error = null)
                coordinator.accept(Result.failure(NativeProcessingException(NativeProcessingException.IO_ERROR, "io error")))
                assertFalse(session.mutable.value.showAnalogLicenseDialog)

                session.isAnalogAvailable = { false }
                session.mutable.value = session.mutable.value.copy(showAnalogLicenseDialog = false, error = null)
                coordinator.accept(Result.failure(licenseError))
                assertFalse(session.mutable.value.showAnalogLicenseDialog)
            } finally {
                session.disposed = true
                viewport.close()
                session.adjustmentQueue.close()
            }
        }
    }

    @Test
    fun missingSdrLookDeliversNeutralFallbackPreviewLocksExportAndCopyAndRecoversOnOneClickSwitch() {
        EditorViewModelTestHarness().use { harness ->
            val storage = harness.createStorage()
            val editsDir = File(harness.app.filesDirectory, "edits")
            val (_, uri) = harness.createTempPhoto("degraded-look.arw")
            val identity = PhotoIdentity(uri.toString())
            val missingFilmId = "missing-external-look-uuid"
            val initialSettings = EditSettings(
                film = missingFilmId,
                customWb = true,
                temperature = 5600f,
                exposure = 0.75f,
            )
            EditStore(editsDir).save(identity, initialSettings)

            val model = harness.createViewModel(
                storage = storage,
                renderHandler = { work, _ ->
                    when (val base = harness.defaultRender(work, editsDir)) {
                        is WorkResult.Preview -> {
                            val degraded = !base.request.edits.isHDREditing &&
                                base.request.edits.film != "neutral" &&
                                runCatching { storage.lookPath(base.request.edits) }.isFailure
                            base.copy(lookDegraded = degraded)
                        }
                        else -> base
                    }
                },
            )
            try {
                harness.onMain { model.importPhoto(uri) }
                harness.awaitState(model) {
                    it.operation == Operation.NONE && !it.rendering && it.photo?.identity == identity
                }

                val degradedState = harness.onMain { model.state.value }
                assertNotNull("Neutral fallback preview must be delivered", degradedState.preview)
                assertTrue(degradedState.exact)
                assertTrue(degradedState.lookDegraded)
                assertEquals(
                    "Look unavailable; previewing remaining adjustments with Neutral look (export locked).",
                    degradedState.error,
                )
                assertEquals(missingFilmId, degradedState.edits.film)
                assertEquals(0.75f, degradedState.edits.exposure, 0f)
                assertFalse("Export must remain locked while look is degraded", degradedState.canExport)
                assertTrue("Draft editing must remain interactive while look is degraded", degradedState.canBeginDraft)
                assertNull("Copy adjustments must be blocked while look is degraded", harness.onMain { model.copyAdjustments(AdjustmentScope.All) })
                val cacheDir = File(harness.app.cacheDirectory, "edited-photo-previews")
                assertTrue(
                    "Degraded Neutral preview must never pollute durable edited-thumbnail cache",
                    !cacheDir.exists() || cacheDir.walkTopDown().none { it.isFile },
                )

                // Live exposure draft edit succeeds while preserving missing look identity & export lock
                harness.onMain {
                    model.beginDraft(AdjustmentGroup.EXPOSURE)
                    model.changeDraft(model.state.value.visibleEdits.copy(exposure = 1.25f), interactive = false)
                }
                harness.awaitState(model) { it.draft != null && it.exact && !it.rendering }
                assertTrue(harness.onMain { model.state.value.canApplyDraft })

                val appliedLatch = CountDownLatch(1)
                harness.onMain { model.applyDraft { appliedLatch.countDown() } }
                assertTrue(appliedLatch.await(5, TimeUnit.SECONDS))
                harness.awaitState(model) { it.draft == null && it.exact && !it.rendering }

                val editedDegraded = harness.onMain { model.state.value }
                assertEquals(1.25f, editedDegraded.edits.exposure, 0f)
                assertEquals(missingFilmId, editedDegraded.edits.film)
                assertTrue(editedDegraded.lookDegraded)
                assertFalse(editedDegraded.canExport)

                // 1-click recovery to Neutral look unlocks export & copy while keeping exposure edit
                assertTrue(harness.onMain { model.switchToNeutralLook() })
                harness.awaitState(model) {
                    !it.rendering && !it.committingAdjustments && it.exact && it.edits.film == "neutral" && !it.lookDegraded
                }
                val recovered = harness.onMain { model.state.value }
                assertEquals("neutral", recovered.edits.film)
                assertEquals(1.25f, recovered.edits.exposure, 0f)
                assertFalse(recovered.lookDegraded)
                assertNull(recovered.error)
                assertTrue(recovered.canExport)
                assertNotNull(harness.onMain { model.copyAdjustments(AdjustmentScope.All) })
            } finally {
                harness.onMain {
                    EditorViewModel::class.java.getDeclaredMethod("onCleared").apply { isAccessible = true }.invoke(model)
                }
            }
        }
    }

    @Test
    fun switchToNeutralLookNeverAutoCommitsDirtyNonLookDrafts() {
        EditorViewModelTestHarness().use { harness ->
            val storage = harness.createStorage()
            val editsDir = File(harness.app.filesDirectory, "edits")
            val (_, uri) = harness.createTempPhoto("degraded-draft-guard.arw")
            val identity = PhotoIdentity(uri.toString())
            val missingFilmId = "missing-external-look-uuid"
            val initialSettings = EditSettings(
                film = missingFilmId,
                customWb = true,
                temperature = 5600f,
                exposure = 0.75f,
            )
            EditStore(editsDir).save(identity, initialSettings)

            val model = harness.createViewModel(
                storage = storage,
                renderHandler = { work, _ ->
                    when (val base = harness.defaultRender(work, editsDir)) {
                        is WorkResult.Preview -> {
                            val degraded = !base.request.edits.isHDREditing &&
                                base.request.edits.film != "neutral" &&
                                runCatching { storage.lookPath(base.request.edits) }.isFailure
                            base.copy(lookDegraded = degraded)
                        }
                        else -> base
                    }
                },
            )
            try {
                harness.onMain { model.importPhoto(uri) }
                harness.awaitState(model) {
                    it.operation == Operation.NONE && !it.rendering && it.photo?.identity == identity
                }

                // 1. Dirty Geometry draft must NOT be auto-committed or wiped by switchToNeutralLook()
                harness.onMain {
                    model.beginDraft(AdjustmentGroup.GEOMETRY)
                    val dirtyGeometry = model.state.value.visibleEdits.geometry.copy(straightenDegrees = 12f)
                    model.changeDraft(model.state.value.visibleEdits.copy(geometry = dirtyGeometry), interactive = false)
                }
                harness.awaitState(model) { it.draft != null && it.draft.changed && !it.rendering }
                assertFalse(harness.onMain { model.switchToNeutralLook() })
                val afterGeometryRefusal = harness.onMain { model.state.value }
                assertNotNull("Dirty Geometry draft must remain open", afterGeometryRefusal.draft)
                assertTrue(afterGeometryRefusal.draft!!.changed)
                assertEquals(0f, afterGeometryRefusal.edits.geometry.straightenDegrees, 0f)
                assertEquals(missingFilmId, afterGeometryRefusal.edits.film)
                assertEquals(0f, EditStore(editsDir).load(identity)!!.geometry.straightenDegrees, 0f)

                harness.onMain { model.discardDraft() }
                harness.awaitState(model) { it.draft == null && !it.rendering }

                // 2. Dirty Exposure draft must NOT be auto-committed or wiped by switchToNeutralLook()
                harness.onMain {
                    model.beginDraft(AdjustmentGroup.EXPOSURE)
                    model.changeDraft(model.state.value.visibleEdits.copy(exposure = 2.25f), interactive = false)
                }
                harness.awaitState(model) { it.draft != null && it.draft.changed && !it.rendering }
                assertFalse(harness.onMain { model.switchToNeutralLook() })
                val afterExposureRefusal = harness.onMain { model.state.value }
                assertNotNull("Dirty Exposure draft must remain open", afterExposureRefusal.draft)
                assertTrue(afterExposureRefusal.draft!!.changed)
                assertEquals(0.75f, afterExposureRefusal.edits.exposure, 0f)
                assertEquals(missingFilmId, afterExposureRefusal.edits.film)
                assertEquals(0.75f, EditStore(editsDir).load(identity)!!.exposure, 0f)

                harness.onMain { model.discardDraft() }
                harness.awaitState(model) { it.draft == null && !it.rendering }

                // 3. Unchanged non-look draft can be cleanly cleared without projecting, committing Neutral look
                harness.onMain { model.beginDraft(AdjustmentGroup.EXPOSURE) }
                assertFalse(harness.onMain { model.state.value.draft!!.changed })
                assertTrue(harness.onMain { model.switchToNeutralLook() })
                harness.awaitState(model) {
                    it.draft == null && !it.rendering && !it.committingAdjustments && it.edits.film == "neutral"
                }
                val afterCleanSwitch = harness.onMain { model.state.value }
                assertEquals("neutral", afterCleanSwitch.edits.film)
                assertEquals(0.75f, afterCleanSwitch.edits.exposure, 0f)
            } finally {
                harness.onMain {
                    EditorViewModel::class.java.getDeclaredMethod("onCleared").apply { isAccessible = true }.invoke(model)
                }
            }
        }
    }

    @Test
    fun failureRecordsNonPiiDiagnosticContextForNativeUnsupportedErrors() {
        EditorViewModelTestHarness().use { harness ->
            val session = EditorDocumentSession(harness.createDependencies(), harness.scope)
            val diagDir = java.nio.file.Files.createTempDirectory("rawlab-diag-ctx").toFile()
            val store = com.rawlab.android.diagnostics.DiagnosticSessionStore(
                directory = diagDir,
                environment = com.rawlab.android.diagnostics.DiagnosticEnvironmentInfo(
                    platform = "android",
                    appVersion = "0.17.1",
                    build = "33",
                    osVersion = "15",
                    deviceModel = "TestDevice",
                ),
            )
            val field = com.rawlab.android.diagnostics.DiagnosticRegistry::class.java.getDeclaredField("instance").apply {
                isAccessible = true
            }
            val previous = field.get(com.rawlab.android.diagnostics.DiagnosticRegistry)
            field.set(com.rawlab.android.diagnostics.DiagnosticRegistry, store)
            try {
                val (file, uri) = harness.createTempPhoto("secret-client-name.DNG")
                session.mutable.value = session.mutable.value.copy(
                    photo = com.rawlab.android.photo.ImportedPhoto(
                        uri = uri,
                        name = "secret-client-name.DNG",
                        file = file,
                        inputKind = com.rawlab.android.format.PhotoInputKind.RAW,
                    ),
                    gpuEnabled = true,
                    operation = Operation.IMPORT,
                )
                session.failure(
                    NativeProcessingException(
                        NativeProcessingException.UNSUPPORTED,
                        "unsupported",
                        NativeProcessingException.UNSUPPORTED_NONE,
                    ),
                )
                store.flushPendingWrites()
                val json = File(diagDir, "errors.json").readText()
                assertTrue("Expected gpuMode=auto in $json", json.contains("\"gpuMode\":\"auto\"") || json.contains("\"gpuMode\": \"auto\""))
                assertTrue("Expected nativeStatus=2 in $json", json.contains("\"nativeStatus\":\"2\"") || json.contains("\"nativeStatus\": \"2\""))
                assertTrue("Expected extension=dng in $json", json.contains("\"extension\":\"dng\"") || json.contains("\"extension\": \"dng\""))
                assertFalse("Must not leak original filename in diagnostics: $json", json.contains("secret-client-name"))
            } finally {
                field.set(com.rawlab.android.diagnostics.DiagnosticRegistry, previous)
                session.disposed = true
                session.adjustmentQueue.close()
                diagDir.deleteRecursively()
            }
        }
    }
}
