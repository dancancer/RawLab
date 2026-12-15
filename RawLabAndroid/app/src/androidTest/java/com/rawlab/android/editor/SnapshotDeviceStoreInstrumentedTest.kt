package com.rawlab.android.editor

import com.rawlab.android.adjustments.AdjustmentHistoryTransaction
import com.rawlab.android.adjustments.AdjustmentStatus
import com.rawlab.android.adjustments.AdjustmentTransferSession
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.EditSnapshotRendition
import com.rawlab.android.settings.EditStore
import com.rawlab.android.settings.HDRMode
import com.rawlab.android.settings.HDRSettings
import com.rawlab.android.settings.PhotoIdentity
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.nio.file.Files

class SnapshotDeviceStoreInstrumentedTest {
    @Test
    fun nativeSnapshotStoreAndSingleStepUndoRoundTripOnArm64Device() {
        val dir = Files.createTempDirectory("rawlab-arm64-snapshots").toFile()
        try {
            val store = EditStore(dir)
            val id = PhotoIdentity("content://rawlab.test/device-snap")
            val initial = EditSettings(
                film = "provia",
                exposure = 0.2f,
                hdr = HDRSettings(mode = HDRMode.SDR, exposure = 1.4f, highlights = 25f),
            )
            val beforeState = store.save(id, initial)
            val created = store.createSnapshot(
                identity = id,
                rendition = EditSnapshotRendition.SDR,
                name = "Tablet Warm",
                edits = EditSettings(film = "velvia", exposure = 0.7f),
            )
            val fetched = store.getSnapshot(created.snapshotId)
            assertNotNull(fetched)
            assertEquals("Tablet Warm", fetched!!.name)
            assertEquals(0.7f, fetched.decodeSettings().exposure, 1e-4f)

            val session = AdjustmentTransferSession(store)
            session.refreshSource(id, {}, beforeState) { true }
            val outcome = session.applySnapshotOperation(beforeState, fetched, displayName = "device.raw")
            assertEquals(AdjustmentStatus.APPLIED, outcome.status)
            assertEquals(HDRMode.SDR, outcome.saved?.settings?.hdr?.mode)
            assertEquals(1.4f, outcome.saved?.settings?.hdr?.exposure ?: 0f, 1e-4f)
            assertEquals(AdjustmentHistoryTransaction.Action.SNAPSHOT, session.transactions.single().action)

            val undone = session.undoPhoto(id).single()
            assertEquals(initial, undone.saved?.settings)

            val renamed = store.renameSnapshot(created.snapshotId, "Tablet Crisp")
            assertEquals("Tablet Crisp", renamed.name)
            assertTrue(store.deleteSnapshot(created.snapshotId))
            assertTrue(store.listSnapshots(id, EditSnapshotRendition.SDR).snapshots.isEmpty())
        } finally {
            dir.deleteRecursively()
        }
    }
}
