package com.rawlab.android.presets

import com.rawlab.android.adjustments.AdjustmentField
import com.rawlab.android.adjustments.AdjustmentPayload
import com.rawlab.android.adjustments.AdjustmentSource
import com.rawlab.android.adjustments.AdjustmentValue
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.io.IOException
import java.util.UUID
import java.util.concurrent.Callable
import java.util.concurrent.Executors

class AdjustmentPresetStoreTest {
    @get:Rule val temporary = TemporaryFolder()
    private fun payload(exposure: Double = 1.25) = AdjustmentPayload(
        AdjustmentSource("/removed/original.ARW", true, 2),
        mapOf(AdjustmentField.EXPOSURE to AdjustmentValue.Number(exposure)))

    @Test fun absentLibraryIsReadOnlyAndNamesAreNormalized() {
        val directory = File(temporary.root, "not-created")
        val store = AdjustmentPresetStore(directory, clock = { 1000 })
        assertTrue(store.list().isEmpty()); assertFalse(directory.exists())
        val first = store.create("\u200B\u0085Cafe\u0301\u00A0", payload())
        assertEquals("Café", first.name)
        assertEquals(1000, first.createdAt); assertEquals(1000, first.updatedAt)
        assertEquals(UUID.fromString(first.id).toString(), first.id)
        assertEquals("preset:${first.id}", first.payload.source.identifier)
        assertEquals(payload().values, first.payload.values)
        assertEquals(listOf(first), AdjustmentPresetStore(directory).list())
        val duplicate = assertThrows(AdjustmentPresetException::class.java) { store.create("Café", payload(2.0)) }
        assertEquals(PresetFailure.DUPLICATE_NAME, duplicate.reason); assertEquals(first, duplicate.existing)
        assertEquals(PresetFailure.EMPTY_NAME,
            assertThrows(AdjustmentPresetException::class.java) { store.create(" \u200B\u00A0", payload()) }.reason)
    }

    @Test fun renameOverwriteAndStaleConfirmationsPreserveIdentity() {
        val directory = temporary.newFolder("identity")
        val store = AdjustmentPresetStore(directory, clock = { 1000 })
        val first = store.create("A", payload())
        val renamed = store.rename(first, "B")
        assertEquals(first.id, renamed.id); assertEquals(first.createdAt, renamed.createdAt)
        assertEquals(first.payload, renamed.payload); assertEquals(1001, renamed.updatedAt)
        val replaced = store.overwrite(renamed, payload(2.0))
        assertEquals(renamed.id, replaced.id); assertEquals("B", replaced.name)
        assertEquals(2.0, replaced.payload[AdjustmentField.EXPOSURE]?.number)
        assertEquals(1002, replaced.updatedAt)
        for (action in listOf<() -> Unit>(
            { store.overwrite(first, payload(3.0)) }, { store.rename(first, "C") }, { store.delete(first) },
        )) assertEquals(PresetFailure.CHANGED, assertThrows(AdjustmentPresetException::class.java, action).reason)
        assertEquals(listOf(replaced), store.list())
        val external = AdjustmentPresetStore(directory, clock = { 0 })
        val back = external.rename(replaced, "A")
        assertEquals(1003, back.updatedAt)
        assertEquals(PresetFailure.CHANGED,
            assertThrows(AdjustmentPresetException::class.java) { store.overwrite(first, payload(5.0)) }.reason)
        assertEquals(listOf(back), store.list())
    }

    @Test fun sameValueUpdatesLeaveTheReceiptAndFileUntouched() {
        val directory = temporary.newFolder("no-op")
        val store = AdjustmentPresetStore(directory)
        val first = store.create("A", payload())
        val seqBefore = com.rawlab.android.settings.StoreNativeLayout.withStore(directory) {
            com.rawlab.android.settings.StoreNative.nativeNotifySequence(it, com.rawlab.android.settings.StoreNative.DOMAIN_PRESETS)
        }
        assertEquals(first, store.rename(first, " A "))
        assertEquals(first, store.overwrite(first, payload()))
        val seqAfter = com.rawlab.android.settings.StoreNativeLayout.withStore(directory) {
            com.rawlab.android.settings.StoreNative.nativeNotifySequence(it, com.rawlab.android.settings.StoreNative.DOMAIN_PRESETS)
        }
        assertEquals(seqBefore, seqAfter)
    }

    @Test fun deletingOtherPresetsCannotReuseAnIdentity() {
        val directory = temporary.newFolder("retired")
        val store = AdjustmentPresetStore(directory)
        val first = store.create("A", payload()); val second = store.create("B", payload(2.0))
        store.delete(first)
        val colliding = AdjustmentPresetStore(directory, makeID = { first.id })
        assertEquals(PresetFailure.IDENTITY_COLLISION,
            assertThrows(AdjustmentPresetException::class.java) { colliding.create("C", payload()) }.reason)
        val created = store.create("C", payload(3.0))
        assertEquals(3, setOf(first.id, second.id, created.id).size)
        assertEquals(listOf(second, created), store.list())
        val liveCollision = AdjustmentPresetStore(directory, makeID = { second.id })
        assertEquals(PresetFailure.IDENTITY_COLLISION,
            assertThrows(AdjustmentPresetException::class.java) { liveCollision.create("D", payload()) }.reason)
        var calls = 0
        val retry = AdjustmentPresetStore(directory, makeID = { if (calls++ == 0) second.id else UUID.randomUUID().toString() })
        assertNotEquals(second.id, retry.create("D", payload()).id); assertEquals(2, calls)
    }

    @Test fun atomicReplacementFailureKeepsThePreviousFileAndRemovesTemporaryFiles() {
        val directory = temporary.newFolder("write-failure")
        val store = AdjustmentPresetStore(directory); val original = store.create("A", payload())
        val failingDir = File(directory, "blocked").apply { writeText("occupied") }
        val failing = AdjustmentPresetStore(File(failingDir, "child"))
        assertThrows(IOException::class.java) { failing.create("B", payload()) }
        assertThrows(AdjustmentPresetException::class.java) { store.create("A", payload()) }
        assertEquals(listOf(original), store.list())
        assertTrue(File(directory, "Presets").listFiles()!!.none { it.extension == "tmp" })
    }

    @Test fun independentConcurrentInstancesUseFreshLockedReads() {
        val directory = temporary.newFolder("concurrent")
        val executor = Executors.newFixedThreadPool(4)
        try {
            val created = executor.invokeAll((0 until 8).map { index -> Callable {
                AdjustmentPresetStore(directory).create("Item $index", payload(index.toDouble()))
            } }).map { it.get() }
            assertEquals(8, created.map { it.id }.toSet().size)
            assertEquals(created.toSet(), AdjustmentPresetStore(directory).list().toSet())
        } finally { executor.shutdownNow() }
    }

    @Test fun sharedPresetVectorsHaveTheSameAcceptanceAndFailurePreservation() {
        val root = temporary.newFolder("vectors")
        val fixtures = JSONArray(File("../../Shared/fixtures/adjustment-presets-v1.json").readText())
        val registryFailures = setOf("future-registry", "unknown-registry-field", "duplicate-id", "duplicate-name",
            "invalid-retired-id", "overlapping-retired-id", "duplicate-retired-id", "registry-decimal", "registry-exponent",
            "registry-rounded-fraction", "registry-boolean", "registry-string", "registry-null", "json-unquoted-metadata-key",
            "json-single-quoted-key", "json-trailing-document", "json-trailing-comma", "json-comment",
            "duplicate-root-key", "duplicate-escaped-root-key")
        assertEquals(55, fixtures.length())
        for (index in 0 until fixtures.length()) {
            val fixture = fixtures.getJSONObject(index); val id = fixture.getString("id")
            val json = if (fixture.has("registry_json")) fixture.getString("registry_json") else fixture.getJSONObject("registry").toString()
            val dir = File(root, "vec-$index").apply { mkdirs() }
            val file = File(dir, "presets.json")
            file.writeText(json); val bytes = file.readBytes()
            val store = AdjustmentPresetStore(dir)
            if (fixture.getBoolean("valid")) {
                val loaded = store.list()
                // Upstream lutools/src/platform/file_lock.cpp uses CFStringNormalize on __APPLE__,
                // which strips leading U+FEFF while Android/Linux portable NFC preserves it.
                val isMacHost = System.getProperty("os.name").orEmpty().contains("Mac", ignoreCase = true)
                if (id == "byte-order-mark-name" && isMacHost && loaded.isEmpty()) {
                    assertEquals("\uFEFFName\uFEFF", AdjustmentPreset.normalizedName("\uFEFFName\uFEFF"))
                    val unreadable = store.listUnreadable()
                    assertEquals(id, 1, unreadable.size)
                    assertEquals(id, "24374231-bddb-4f5e-9f13-d196a6723365", unreadable[0].id)
                } else {
                    assertEquals(id, 1, loaded.size); assertEquals(1.25, loaded[0].payload[AdjustmentField.EXPOSURE]?.number)
                }
            } else if (id in registryFailures) {
                assertThrows(id, AdjustmentPresetException::class.java) { store.list() }
                assertThrows(id, AdjustmentPresetException::class.java) { store.create("Blocked", payload()) }
                assertArrayEquals(id, bytes, file.readBytes())
            } else {
                // P2-16：单条目损坏只降级这一条，坏条目原文保留并可透传写回。
                try {
                    assertTrue(id, store.list().isEmpty())
                    val unreadable = store.listUnreadable()
                    assertEquals(id, 1, unreadable.size)
                    if (!fixture.has("registry_json")) assertEquals(id,
                        fixture.getJSONObject("registry").getJSONArray("presets").getJSONObject(0).toString(), unreadable[0].raw)
                    store.create("Pass Through", payload())
                    val rawListed = com.rawlab.android.settings.StoreNativeLayout.withStore(dir) {
                        com.rawlab.android.settings.StoreNative.nativePresetsList(it)
                    }
                    assertTrue(id, JSONObject(rawListed).getJSONArray("unusable_raw").getString(0) == unreadable[0].raw)
                } catch (error: Exception) { throw AssertionError("$id: $error") }
            }
        }
    }

    @Test fun oneBadEntryDegradesOnlyItselfAndKeepsIdentityReserved() {
        val seedDir = temporary.newFolder("mixed-seed")
        val seedStore = AdjustmentPresetStore(seedDir, clock = { 1000 })
        val alpha = seedStore.create("Alpha", payload())
        val beta = seedStore.create("Beta", payload(2.0))
        val badID = "7c9e1b12-45a5-4e2f-9c3d-1b2a3c4d5e6f"
        val bad = "{\"id\":\"$badID\",\"name\":\"Broken\",\"created_at\":1000,\"updated_at\":1000,\"payload_version\":9}"

        val directory = temporary.newFolder("mixed")
        val alphaJson = JSONObject().put("id", alpha.id).put("name", alpha.name).put("created_at", alpha.createdAt)
            .put("updated_at", alpha.updatedAt).put("payload", JSONObject(alpha.payload.encode())).toString()
        val betaJson = JSONObject().put("id", beta.id).put("name", beta.name).put("created_at", beta.createdAt)
            .put("updated_at", beta.updatedAt).put("payload", JSONObject(beta.payload.encode())).toString()
        File(directory, "presets.json").writeText("{\"registry_version\":1,\"presets\":[$bad,$alphaJson,$betaJson]}")

        val reloaded = AdjustmentPresetStore(directory, clock = { 2000 })
        assertEquals(listOf(alpha, beta), reloaded.list())
        val unreadable = reloaded.listUnreadable()
        assertEquals(1, unreadable.size)
        assertEquals(badID, unreadable[0].id); assertEquals("Broken", unreadable[0].name); assertEquals(bad, unreadable[0].raw)
        assertEquals(PresetFailure.DUPLICATE_NAME,
            assertThrows(AdjustmentPresetException::class.java) { reloaded.create("Broken", payload(3.0)) }.reason)
        val colliding = AdjustmentPresetStore(directory, makeID = { badID })
        assertEquals(PresetFailure.IDENTITY_COLLISION,
            assertThrows(AdjustmentPresetException::class.java) { colliding.create("Gamma", payload()) }.reason)
        reloaded.rename(alpha, "Alpha Two")
        assertEquals(listOf(bad), reloaded.listUnreadable().map { it.raw })
        reloaded.delete(unreadable[0])
        assertTrue(reloaded.listUnreadable().isEmpty())
        assertEquals(setOf("Alpha Two", "Beta"), reloaded.list().map { it.name }.toSet())
        assertEquals(PresetFailure.CHANGED,
            assertThrows(AdjustmentPresetException::class.java) { reloaded.delete(unreadable[0]) }.reason)
    }

    @Test fun unreadableTwinKeepsTheSharedIDRetiredOnlyWhenBothGone() {
        val seedDir = temporary.newFolder("twin-seed")
        val twin = AdjustmentPresetStore(seedDir, clock = { 1000 }).create("Twin", payload())
        val ghost = "{\"id\":\"${twin.id}\",\"name\":\"Ghost\",\"created_at\":1,\"updated_at\":1,\"payload_version\":9}"

        val directory = temporary.newFolder("twin")
        val twinJson = JSONObject().put("id", twin.id).put("name", twin.name).put("created_at", twin.createdAt)
            .put("updated_at", twin.updatedAt).put("payload", JSONObject(twin.payload.encode())).toString()
        File(directory, "presets.json").writeText("{\"registry_version\":1,\"presets\":[$ghost,$twinJson]}")

        // EditStoreSqlite treats duplicate UUID entries in presets.json as a corrupt identity collision.
        val collided = AdjustmentPresetStore(directory, clock = { 2000 })
        assertEquals(
            PresetFailure.CORRUPT_LIBRARY,
            assertThrows(AdjustmentPresetException::class.java) { collided.list() }.reason,
        )

        // Distinct unreadable preset preserves identity reservation and retires UUID once deleted.
        val isolatedDir = temporary.newFolder("twin-distinct")
        val ghostId = UUID.randomUUID().toString()
        val distinctGhost = "{\"id\":\"$ghostId\",\"name\":\"Ghost\",\"created_at\":1,\"updated_at\":1,\"payload_version\":9}"
        File(isolatedDir, "presets.json").writeText("{\"registry_version\":1,\"presets\":[$distinctGhost,$twinJson]}")
        val reloaded = AdjustmentPresetStore(isolatedDir, clock = { 2000 })
        assertEquals(listOf(twin), reloaded.list()); assertEquals(1, reloaded.listUnreadable().size)
        reloaded.delete(twin)
        assertEquals(1, reloaded.listUnreadable().size)
        val listedMid = JSONObject(com.rawlab.android.settings.StoreNativeLayout.withStore(isolatedDir) {
            com.rawlab.android.settings.StoreNative.nativePresetsList(it)
        })
        assertFalse(listedMid.getJSONArray("retired_ids").toString().contains(ghostId))
        reloaded.delete(reloaded.listUnreadable()[0])
        val listedAfter = JSONObject(com.rawlab.android.settings.StoreNativeLayout.withStore(isolatedDir) {
            com.rawlab.android.settings.StoreNative.nativePresetsList(it)
        })
        assertTrue(listedAfter.getJSONArray("retired_ids").toString().contains(twin.id))
        assertTrue(listedAfter.getJSONArray("retired_ids").toString().contains(ghostId))
        assertTrue(reloaded.list().isEmpty()); assertTrue(reloaded.listUnreadable().isEmpty())
    }

    // 红锚点 B2：删除 ID 已退休的坏条目不得在 retired_ids 里写出重复 UUID（与 Windows !Contains 同守）。
    @Test fun deletingRetiredUnreadableNeverDuplicatesRetiredIDs() {
        val directory = temporary.newFolder("retired-ghost")
        val file = File(directory, "presets.json")
        val ghostID = "7c9e1b12-45a5-4e2f-9c3d-1b2a3c4d5e6f"
        val ghost = "{\"id\":\"$ghostID\",\"name\":\"Ghost\",\"created_at\":1,\"updated_at\":1,\"payload_version\":9}"
        file.writeText("{\"registry_version\":1,\"presets\":[$ghost],\"retired_ids\":[\"$ghostID\"]}")
        val store = AdjustmentPresetStore(directory)
        assertTrue(store.list().isEmpty())
        val unreadable = store.listUnreadable()
        assertEquals(1, unreadable.size)
        store.delete(unreadable[0])
        assertTrue(store.listUnreadable().isEmpty())
        val listed = JSONObject(com.rawlab.android.settings.StoreNativeLayout.withStore(directory) {
            com.rawlab.android.settings.StoreNative.nativePresetsList(it)
        })
        val retiredArr = listed.getJSONArray("retired_ids")
        assertEquals(1, retiredArr.length())
        assertEquals(ghostID, retiredArr.getString(0))
        val reloaded = AdjustmentPresetStore(directory)
        assertTrue(reloaded.list().isEmpty()); assertTrue(reloaded.listUnreadable().isEmpty())
    }

    // 红锚点 B4：非数组 retired_ids 属文件级损坏，整库拒绝（Windows/Swift 同语义），不得静默吞成空列表。
    @Test fun nonArrayRetiredIDsRejectTheWholeLibrary() {
        val root = temporary.newFolder("retired-shape")
        for ((idx, value) in listOf("null", "123", "{}", "\"bad\"").withIndex()) {
            val directory = File(root, "case-$idx").apply { mkdirs() }
            val store = AdjustmentPresetStore(directory)
            val file = File(directory, "presets.json")
            val json = "{\"registry_version\":1,\"presets\":[],\"retired_ids\":$value}"
            file.writeText(json)
            val bytes = file.readBytes()
            assertEquals(value, PresetFailure.CORRUPT_LIBRARY,
                assertThrows(value, AdjustmentPresetException::class.java) { store.list() }.reason)
            assertEquals(value, PresetFailure.CORRUPT_LIBRARY,
                assertThrows(value, AdjustmentPresetException::class.java) { store.create("Blocked", payload()) }.reason)
            assertArrayEquals(value, bytes, file.readBytes())
        }
    }

    @Test fun malformedLibraryAndDuplicateRenameNeverReplaceSavedData() {
        val directory = temporary.newFolder("bad")
        val store = AdjustmentPresetStore(directory)
        val first = store.create("A", payload()); store.create("B", payload(2.0))
        assertEquals(PresetFailure.DUPLICATE_NAME,
            assertThrows(AdjustmentPresetException::class.java) { store.rename(first, "B") }.reason)
        val badDir = temporary.newFolder("bad-json")
        val badStore = AdjustmentPresetStore(badDir)
        val file = File(badDir, "presets.json")
        file.writeText("{broken")
        assertThrows(AdjustmentPresetException::class.java) { badStore.list() }
        assertThrows(AdjustmentPresetException::class.java) { badStore.create("New", payload()) }
        assertEquals("{broken", file.readText())
    }
}
