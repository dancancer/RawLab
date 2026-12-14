package com.rawlab.android.settings

import com.rawlab.android.adjustments.AdjustmentHistoryTransaction
import com.rawlab.android.adjustments.AdjustmentStatus
import com.rawlab.android.adjustments.AdjustmentTransferSession
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import java.io.File
import java.nio.file.Files
import java.util.UUID

class EditSnapshotPersistenceTest {
    private fun dormantHdrEdits(): EditSettings = EditSettings(
        film = "classic_chrome",
        exposure = 0.6f,
        contrast = 1.15f,
        highlights = -0.3f,
        shadows = 0.25f,
        saturation = 1.1f,
        temperature = 5800f,
        tint = 4f,
        hdr = HDRSettings(
            mode = HDRMode.SDR,
            exposure = 1.75f,
            highlights = 45f,
            shadows = 20f,
            saturation = 12f,
        ),
        proRAWDecodeVersion = 1,
    )

    private fun activeHdrEdits(): EditSettings = EditSettings(
        film = "neutral",
        exposure = 0.85f,
        contrast = 1.2f,
        highlights = -0.4f,
        shadows = 0.35f,
        saturation = 1.15f,
        temperature = 6200f,
        tint = -6f,
        hdr = HDRSettings(
            mode = HDRMode.HDR,
            exposure = 0.85f,
            temperature = 6200f,
            tint = -6f,
            contrast = 20f,
            highlights = 40f,
            shadows = 35f,
            saturation = 15f,
            tone = HDRToneSettings(),
            color = HDRColorSettings(),
            rendition = HDRRenditionSettings(peakLimitEV = 2.1f),
        ),
        sdrSnapshot = StructuredSettingsCodec.encode(EditSettings(film = "velvia", exposure = -0.2f), "photo_edit"),
        proRAWDecodeVersion = 1,
    )

    @Test
    fun snapshotCrudAndSdrHdrIsolationViaNativeStore() {
        val dir = Files.createTempDirectory("rawlab-snapshot-crud").toFile()
        try {
            val store = EditStore(dir)
            val photoA = PhotoIdentity("content://media/external/images/media/101")
            val photoB = PhotoIdentity("content://media/external/images/media/102")

            // Empty directory read must return empty without creating storage.
            val initial = store.listSnapshots(photoA, EditSnapshotRendition.SDR)
            assertTrue(initial.snapshots.isEmpty())
            assertTrue(initial.quarantined.isEmpty())
            assertFalse(File(dir, "Edits/edits.db").exists())

            val sdrCreated = store.createSnapshot(
                identity = photoA,
                rendition = EditSnapshotRendition.SDR,
                name = "  Warm  Look  ",
                edits = dormantHdrEdits(),
                clockMillis = 1_700_000_000_000L,
            )
            assertEquals("Warm  Look", sdrCreated.name)
            assertEquals(EditSnapshotRendition.SDR, sdrCreated.rendition)
            // Canonical V2 SDR payload strips dormant HDR block.
            val payloadSettings = JSONObject(sdrCreated.payloadJson).getJSONObject("settings")
            assertFalse(payloadSettings.has("hdr"))

            val hdrCreated = store.createSnapshot(
                identity = photoA,
                rendition = EditSnapshotRendition.HDR,
                name = "Warm  Look", // Same name allowed in different rendition!
                edits = activeHdrEdits(),
                clockMillis = 1_700_000_001_000L,
            )
            assertEquals(EditSnapshotRendition.HDR, hdrCreated.rendition)
            assertTrue(JSONObject(hdrCreated.payloadJson).getJSONObject("settings").has("hdr"))

            // Other photo remains isolated.
            assertTrue(store.listSnapshots(photoB, null).snapshots.isEmpty())

            // Duplicate name inside same (photo, rendition) fails cleanly.
            try {
                store.createSnapshot(photoA, EditSnapshotRendition.SDR, "Warm  Look", EditSettings())
                fail("Expected DUPLICATE_NAME")
            } catch (err: EditSnapshotException) {
                assertEquals(EditSnapshotFailure.DUPLICATE_NAME, err.reason)
            }

            // Empty name fails cleanly.
            try {
                store.createSnapshot(photoA, EditSnapshotRendition.SDR, "   \t  ", EditSettings())
                fail("Expected EMPTY_NAME")
            } catch (err: EditSnapshotException) {
                assertEquals(EditSnapshotFailure.EMPTY_NAME, err.reason)
            }

            // Filtered vs unfiltered listing.
            val sdrList = store.listSnapshots(photoA, EditSnapshotRendition.SDR)
            assertEquals(listOf(sdrCreated.snapshotId), sdrList.snapshots.map { it.snapshotId })
            val hdrList = store.listSnapshots(photoA, EditSnapshotRendition.HDR)
            assertEquals(listOf(hdrCreated.snapshotId), hdrList.snapshots.map { it.snapshotId })
            val allList = store.listSnapshots(photoA, null)
            assertEquals(2, allList.snapshots.size)

            // Get & Rename & Delete
            val fetched = store.getSnapshot(sdrCreated.snapshotId)
            assertNotNull(fetched)
            assertEquals(0.6f, fetched!!.decodeSettings().exposure, 1e-4f)

            val renamed = store.renameSnapshot(sdrCreated.snapshotId, "Renamed Look")
            assertEquals("Renamed Look", renamed.name)
            assertEquals("Renamed Look", store.getSnapshot(sdrCreated.snapshotId)?.name)

            assertTrue(store.deleteSnapshot(sdrCreated.snapshotId))
            assertFalse(store.deleteSnapshot(sdrCreated.snapshotId))
            assertNull(store.getSnapshot(sdrCreated.snapshotId))
            assertTrue(store.listSnapshots(photoA, EditSnapshotRendition.SDR).snapshots.isEmpty())
            assertEquals(1, store.listSnapshots(photoA, EditSnapshotRendition.HDR).snapshots.size)
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test
    fun corruptSnapshotQuarantineIsolationAndNotifySequencePropagation() {
        val sqliteCheck = runCatching {
            ProcessBuilder("sqlite3", "--version").start().waitFor()
        }.getOrDefault(-1)
        if (sqliteCheck != 0) return

        val dir = Files.createTempDirectory("rawlab-snapshot-quarantine").toFile()
        try {
            val store = EditStore(dir)
            val photo = PhotoIdentity("content://media/external/images/media/202")
            store.save(photo, EditSettings(exposure = 0.25f))
            // Populate read cache & notify_seq baseline.
            assertEquals(0.25f, store.load(photo)!!.exposure, 1e-4f)
            val seqBefore = store.currentNotifySequence()

            val healthy = store.createSnapshot(
                photo,
                EditSnapshotRendition.SDR,
                "Healthy",
                EditSettings(exposure = 0.4f),
            )
            val corruptId = UUID.randomUUID().toString().lowercase()
            val dbFile = File(dir, "Edits/edits.db")
            assertTrue(dbFile.isFile)
            val sql = """
                INSERT INTO edit_snapshots(
                    snapshot_id, photo_key, lookup_key, rendition, name, schema_version,
                    payload_json, created_at, updated_at, is_unusable, raw_unusable_blob
                ) VALUES(
                    '$corruptId', '${photo.value}', '${photo.value}', 'sdr', 'CorruptRow', 23,
                    '{not-valid-json', 1700000000000, 1700000000000, 0, NULL
                );
            """.trimIndent()
            val exit = ProcessBuilder("sqlite3", dbFile.absolutePath, sql).inheritIO().start().waitFor()
            assertEquals(0, exit)

            val seqBeforeQuarantineList = store.currentNotifySequence()
            val listed = store.listSnapshots(photo, EditSnapshotRendition.SDR)
            assertEquals(listOf(healthy.snapshotId), listed.snapshots.map { it.snapshotId })
            assertEquals(1, listed.quarantined.size)
            assertEquals(corruptId, listed.quarantined.single().snapshotId)
            assertTrue("Lazy quarantine must advance notifySequence", listed.notifySequence > seqBeforeQuarantineList)
            assertTrue(listed.notifySequence > seqBefore)

            // Direct get on quarantined snapshot fails with CORRUPT_OR_QUARANTINED without harming healthy snapshots or edit records.
            try {
                store.getSnapshot(corruptId)
                fail("Expected CORRUPT_OR_QUARANTINED")
            } catch (err: EditSnapshotException) {
                assertEquals(EditSnapshotFailure.CORRUPT_OR_QUARANTINED, err.reason)
            }
            assertEquals(0.4f, store.getSnapshot(healthy.snapshotId)!!.decodeSettings().exposure, 1e-4f)
            assertEquals(0.25f, store.load(photo)!!.exposure, 1e-4f)

            // Deleting quarantined row removes it cleanly.
            assertTrue(store.deleteSnapshot(corruptId))
            assertTrue(store.listSnapshots(photo, EditSnapshotRendition.SDR).quarantined.isEmpty())
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test
    fun applySnapshotPreservesDormantHdrAndSupportsSingleStepUndoRedo() {
        val dir = Files.createTempDirectory("rawlab-snapshot-undo").toFile()
        try {
            val store = EditStore(dir)
            val session = AdjustmentTransferSession(store)
            val photo = PhotoIdentity("content://media/external/images/media/303")
            val initialWithDormantHdr = dormantHdrEdits().copy(exposure = 0.2f, film = "velvia")
            val beforeState = store.save(photo, initialWithDormantHdr)
            session.refreshSource(photo, {}, beforeState) { true }

            val targetSdr = EditSettings(
                film = "provia",
                exposure = 1.1f,
                contrast = 1.3f,
                highlights = -0.5f,
            )
            val snapshot = store.createSnapshot(photo, EditSnapshotRendition.SDR, "High Contrast", targetSdr)

            val applyOutcome = session.applySnapshotOperation(beforeState, snapshot, displayName = "photo.raw")
            assertEquals(AdjustmentStatus.APPLIED, applyOutcome.status)
            val afterApply = applyOutcome.saved!!.settings!!
            assertEquals("provia", afterApply.film)
            assertEquals(1.1f, afterApply.exposure, 1e-4f)
            // Dormant HDR preserved across SDR snapshot apply!
            assertEquals(HDRMode.SDR, afterApply.hdr?.mode)
            assertEquals(1.75f, afterApply.hdr?.exposure ?: 0f, 1e-4f)
            assertEquals(1, afterApply.proRAWDecodeVersion)
            assertEquals(AdjustmentHistoryTransaction.Action.SNAPSHOT, session.transactions.single().action)
            assertTrue(session.canUndoPhoto(photo))

            // Single-step Undo restores exact pre-snapshot edits + dormant HDR.
            val undoOutcome = session.undoPhoto(photo).single()
            assertEquals(AdjustmentStatus.APPLIED, undoOutcome.status)
            assertEquals(initialWithDormantHdr, undoOutcome.saved?.settings)
            assertFalse(session.canUndoPhoto(photo))
            assertTrue(session.canRedoPhoto(photo))

            // Single-step Redo reapplies snapshot edits + preserves dormant HDR.
            val redoOutcome = session.redoPhoto(photo).single()
            assertEquals(AdjustmentStatus.APPLIED, redoOutcome.status)
            assertEquals(afterApply, redoOutcome.saved?.settings)

            // Rendition mismatch throws RENDITION_MISMATCH.
            try {
                snapshot.applyOnto(activeHdrEdits())
                fail("Expected RENDITION_MISMATCH")
            } catch (err: EditSnapshotException) {
                assertEquals(EditSnapshotFailure.RENDITION_MISMATCH, err.reason)
            }
        } finally {
            dir.deleteRecursively()
        }
    }
}
