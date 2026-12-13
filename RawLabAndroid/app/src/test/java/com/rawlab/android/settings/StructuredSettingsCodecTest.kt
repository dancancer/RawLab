package com.rawlab.android.settings

import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.nio.file.Files
import java.util.Properties

class StructuredSettingsCodecTest {
    @Test fun atmosphereExtensionSurvivesStructuredSettings() {
        val json = org.json.JSONObject(SettingsCodec.encode(EditSettings()).removePrefix("v3:"))
        json.getJSONObject("settings").put("atmosphere", org.json.JSONObject().put("clarity", -37.25).put("dehaze", 42.5))
        val restored = SettingsCodec.decode("v3:$json")
        val result = org.json.JSONObject(SettingsCodec.encode(restored).removePrefix("v3:"))
        val atmosphere = result.getJSONObject("settings").getJSONObject("atmosphere")
        assertEquals(-37.25, atmosphere.getDouble("clarity"), 0.0)
        assertEquals(42.5, atmosphere.getDouble("dehaze"), 0.0)
    }

    @Test fun rawDetailPersistenceRoundTripsThroughStructuredCodecCanonicalStateAndSqlite() {
        val v4Off = EditSettings(exposure = 0.5f, processing = ProcessingIdentity.V4, rawDetail = false)
        val encodedV4Off = StructuredSettingsCodec.encode(v4Off, "photo_edit")
        val jsonV4Off = org.json.JSONObject(encodedV4Off.removePrefix("v3:")).getJSONObject("settings")
        assertFalse(jsonV4Off.getBoolean("rawDetail"))
        assertEquals(v4Off, StructuredSettingsCodec.decode(encodedV4Off, "photo_edit"))

        val v4On = EditSettings(exposure = 0.5f, processing = ProcessingIdentity.V4, rawDetail = true)
        val encodedV4On = StructuredSettingsCodec.encode(v4On, "photo_edit")
        assertFalse(org.json.JSONObject(encodedV4On.removePrefix("v3:")).getJSONObject("settings").has("rawDetail"))
        assertEquals(v4On, StructuredSettingsCodec.decode(encodedV4On, "photo_edit"))

        val v3 = EditSettings(exposure = 0.5f, processing = ProcessingIdentity.V3, rawDetail = true)
        val encodedV3 = StructuredSettingsCodec.encode(v3, "photo_edit")
        assertFalse(org.json.JSONObject(encodedV3.removePrefix("v3:")).getJSONObject("settings").has("rawDetail"))
        assertEquals(encodedV3, StructuredSettingsCodec.encode(StructuredSettingsCodec.decode(encodedV3, "photo_edit"), "photo_edit"))

        // Stale rawDetail:false on non-v4 repairs to true.
        val staleV3Json = org.json.JSONObject(encodedV3.removePrefix("v3:"))
        staleV3Json.getJSONObject("settings").put("rawDetail", false)
        val repaired = StructuredSettingsCodec.decode("v3:$staleV3Json", "photo_edit")
        assertEquals(ProcessingIdentity.V3, repaired.processing)
        assertTrue(repaired.rawDetail)

        // Non-boolean rawDetail is rejected.
        for (bad in listOf("0", "\"false\"", "null")) {
            val invalid = encodedV4Off.replace("\"rawDetail\":false", "\"rawDetail\":$bad")
            assertNotEquals(encodedV4Off, invalid)
            assertThrows(Exception::class.java) { StructuredSettingsCodec.decode(invalid, "photo_edit") }
        }

        // CanonicalStateCodec & SQLite EditStore round-trip.
        val directory = Files.createTempDirectory("rawlab-rawdetail-store").toFile()
        try {
            val store = EditStore(directory)
            val idOff = PhotoIdentity("v4-off")
            val idOn = PhotoIdentity("v4-on")
            val idV3 = PhotoIdentity("v3-default")
            store.save(idOff, v4Off)
            store.save(idOn, v4On)
            store.save(idV3, v3)
            assertEquals(v4Off, store.load(idOff))
            assertEquals(v4On, store.load(idOn))
            assertEquals(v3, store.load(idV3))

            val snap = org.json.JSONObject(StoreNativeLayout.withStore(directory) { StoreNative.nativeEditsExportSnapshot(it) })
            val recOff = snap.getJSONObject("records").getJSONObject("v4-off").getJSONObject("state").getJSONObject("settings")
            val recOn = snap.getJSONObject("records").getJSONObject("v4-on").getJSONObject("state").getJSONObject("settings")
            assertFalse(recOff.getBoolean("rawDetail"))
            assertFalse(recOn.has("rawDetail"))
        } finally {
            directory.deleteRecursively()
        }
    }

    @Test fun atmosphereIsOptionalStrictAndPreservedByPhotoStore() {
        val settings = EditSettings(clarity = -37.251234f, dehaze = 42.5f)
        assertEquals(settings, SettingsCodec.decode(SettingsCodec.encode(settings)))
        val old = org.json.JSONObject(SettingsCodec.encode(settings).removePrefix("v3:"))
        old.getJSONObject("settings").remove("atmosphere")
        assertEquals(EditSettings(), SettingsCodec.decode("v3:$old"))
        for (value in listOf("null", "{}", "{\"clarity\":1}", "{\"clarity\":0,\"dehaze\":101}",
            "{\"clarity\":0,\"dehaze\":0,\"extra\":1}", "{\"clarity\":\"1\",\"dehaze\":0}")) {
            val invalid = old.toString().replace("\"settings\":{", "\"settings\":{\"atmosphere\":$value,")
            assertThrows(Exception::class.java) { SettingsCodec.decode("v3:$invalid") }
        }
        for (bad in listOf(-100.1f, 100.1f, Float.NaN, Float.POSITIVE_INFINITY)) {
            assertThrows(IllegalArgumentException::class.java) { settings.copy(clarity = bad) }
            assertThrows(IllegalArgumentException::class.java) { settings.copy(dehaze = bad) }
        }
        val directory = Files.createTempDirectory("rawlab-atmosphere").toFile()
        try {
            val identity = PhotoIdentity("image")
            EditStore(directory).save(identity, settings)
            assertEquals(settings, EditStore(directory).load(identity))
        } finally { directory.deleteRecursively() }
    }

    @Test fun gradingPendingHueSurvivesStructuredSettings() {
        val json = org.json.JSONObject(SettingsCodec.encode(EditSettings()).removePrefix("v3:"))
        val grading = org.json.JSONObject("""{"shadows":{"hue":231.25,"saturation":0},"midtones":{"hue":0,"saturation":0},"highlights":{"hue":0,"saturation":0}}""")
        json.getJSONObject("settings").put("colorGrading", grading)
        val restored = SettingsCodec.decode("v3:$json")
        val result = org.json.JSONObject(SettingsCodec.encode(restored).removePrefix("v3:"))
        assertEquals(231.25, result.getJSONObject("settings").getJSONObject("colorGrading").getJSONObject("shadows").getDouble("hue"), 0.0)
    }
    @Test fun batchSettingsWritesExplicitV3AndRoundTripsDelimitedNames() {
        val settings = EditSettings(film = "look|,\n特殊", recipeID = "recipe|name")
        val encoded = SettingsCodec.encode(settings)
        assertTrue("Batch settings use a versioned structured record", encoded.startsWith("v3:"))
        assertEquals(settings, SettingsCodec.decode(encoded))
        assertThrows(Exception::class.java) { SettingsCodec.decode(encoded.replaceFirst("v3:", "v4:")) }
    }
    @Test fun photoEditWritesV3UnderTheExistingRecordKey() {
        val directory = Files.createTempDirectory("rawlab-v3-record").toFile()
        try {
            val settings = EditSettings(exposure = .75f)
            val identity = PhotoIdentity("image")
            EditStore(directory).save(identity, settings)
            assertTrue(File(directory, "Edits/edits.db").isFile)
            val snap = StoreNativeLayout.withStore(directory) { StoreNative.nativeEditsExportSnapshot(it) }
            val record = org.json.JSONObject(snap).getJSONObject("records").getJSONObject("image")
            assertEquals(2, record.getJSONObject("state").getJSONObject("settings").getInt("settingsVersion"))
            assertEquals(settings, EditStore(directory).load(identity))
        } finally { directory.deleteRecursively() }
    }
    @Test fun toneValuesRoundTripAndRejectMalformedOrFutureRecords() {
        val settings = EditSettings(blackPoint = -37.25f, whitePoint = 42.5f, vibrance = 18.125f,
            film = "look|,\n特殊", lens = LensSettings(manual = true, profileId = "lens|,\n特殊"))
        val encoded = SettingsCodec.encode(settings)
        assertEquals(settings, SettingsCodec.decode(encoded))
        val json = org.json.JSONObject(encoded.removePrefix("v3:"))
        val variants = listOf(
            encoded.replace("\"version\":3", "\"version\":4"),
            encoded.replace("\"version\":3", "\"version\":3.0"),
            encoded.replace("\"blackPoint\":-37.25", "\"blackPoint\":-100.1"),
            encoded.replace("\"blackPoint\":-37.25", "\"blackPoint\":\"-37.25\""),
            encoded.replace("\"vibrance\":18.125", "\"vibrance\":18.125,\"vibrance\":0"),
            "v3:" + org.json.JSONObject(json.toString()).put("future", true),
            encoded + " trailing")
        for (invalid in variants) {
            assertNotEquals(encoded, invalid)
            assertThrows(Exception::class.java) { SettingsCodec.decode(invalid) }
        }
        for (bad in listOf(-100.1f, 100.1f, Float.NaN, Float.POSITIVE_INFINITY)) {
            assertThrows(IllegalArgumentException::class.java) { settings.copy(blackPoint = bad) }
            assertThrows(IllegalArgumentException::class.java) { settings.copy(whitePoint = bad) }
            assertThrows(IllegalArgumentException::class.java) { settings.copy(vibrance = bad) }
        }
    }

    @Test fun legacyRecordsStayReadableAndOnlyTheEditedPhotoMigrates() {
        val directory = Files.createTempDirectory("rawlab-v2-migration").toFile()
        try {
            val file = File(directory, "edits.properties")
            val original = EditSettings(exposure = .75f)
            val values = legacyCSVSettings(original).split(',')
            val properties = Properties()
            for (count in listOf(11, 15, 24, 49)) {
                val key = java.util.Base64.getUrlEncoder().withoutPadding().encodeToString("legacy-$count".toByteArray())
                properties.setProperty("record.$key.values", values.take(count).joinToString(","))
            }
            file.outputStream().use { properties.store(it, null) }
            val store = EditStore(directory)
            for (count in listOf(11, 15, 24, 49)) {
                val identity = PhotoIdentity("legacy-$count")
                val old = store.readState(identity, isX3f = false)
                assertEquals(.75f, old.settings!!.exposure)
                assertEquals(0f, old.settings.blackPoint); assertEquals(0f, old.settings.whitePoint); assertEquals(0f, old.settings.vibrance)
                assertEquals(old, store.save(old.identity, old.settings))
            }
            val identity = PhotoIdentity("legacy-49")
            val before = store.readState(identity, isX3f = false)
            val changed = before.settings!!.copy(blackPoint = -37.25f, whitePoint = 42.5f, vibrance = 18.125f)
            store.save(before.identity, changed)
            assertEquals(changed, EditStore(directory).load(identity))

            val futureDir = Files.createTempDirectory("rawlab-v4-isolation").toFile()
            try {
                val futProps = Properties()
                val enc = java.util.Base64.getUrlEncoder().withoutPadding().encodeToString(identity.value.toByteArray())
                val futureValue = StructuredSettingsCodec.encode(changed, "photo_edit").replaceFirst("v3:", "v4:")
                futProps.setProperty("record.$enc.values", futureValue)
                File(futureDir, "edits.properties").outputStream().use { futProps.store(it, null) }
                val futStore = EditStore(futureDir)
                assertThrows(UnusableEditRecordException::class.java) { futStore.save(identity, EditSettings()) }
                val other = PhotoIdentity("other")
                futStore.save(other, EditSettings(exposure = .25f))
                assertEquals(.25f, EditStore(futureDir).readState(other, isX3f = false).settings?.exposure)
                val snap = org.json.JSONObject(StoreNativeLayout.withStore(futureDir) { StoreNative.nativeEditsExportSnapshot(it) })
                val rawUnusable = org.json.JSONObject(snap.getJSONObject("unusable").getString(identity.value))
                assertEquals(futureValue, rawUnusable.getString("values"))
            } finally { futureDir.deleteRecursively() }
        } finally { directory.deleteRecursively() }
    }

    @Test fun legacyBatchLengthsNeverAcquireToneValues() {
        val values = legacyPipeSettings(EditSettings()).split('|')
        for (length in listOf(12, 16, 25, 50, 51, 52, 53, 54)) {
            val old = SettingsCodec.decode(values.take(length).joinToString("|"))
            assertEquals(0f, old.blackPoint); assertEquals(0f, old.whitePoint); assertEquals(0f, old.vibrance)
        }
    }
    @Test fun unknownOuterRecordPropertiesBlockSaveAndPreserveBytes() {
        val dir1 = Files.createTempDirectory("rawlab-future-property-1").toFile()
        val dir2 = Files.createTempDirectory("rawlab-future-property-2").toFile()
        try {
            val props1 = Properties().apply {
                setProperty("record.YQ.values", legacyCSVSettings(EditSettings()))
                setProperty("record.YQ.future", "future-editor-state")
            }
            File(dir1, "edits.properties").outputStream().use { props1.store(it, null) }
            val store1 = EditStore(dir1)
            assertThrows(UnusableEditRecordException::class.java) { store1.save(PhotoIdentity("a"), EditSettings(blackPoint = 10f)) }
            store1.save(PhotoIdentity("b"), EditSettings(exposure = 0.5f))
            val snap1 = org.json.JSONObject(StoreNativeLayout.withStore(dir1) { StoreNative.nativeEditsExportSnapshot(it) })
            assertTrue(snap1.getJSONObject("unusable").getString("a").contains("future-editor-state"))

            val props2 = Properties().apply {
                setProperty("record.YQ.values", StructuredSettingsCodec.encode(EditSettings(), "photo_edit"))
                setProperty("record.YQ.processing", "rawlab,99,standard")
            }
            File(dir2, "edits.properties").outputStream().use { props2.store(it, null) }
            val store2 = EditStore(dir2)
            assertThrows(UnusableEditRecordException::class.java) { store2.save(PhotoIdentity("a"), EditSettings(whitePoint = 10f)) }
            store2.save(PhotoIdentity("b"), EditSettings(exposure = 0.25f))
            val snap2 = org.json.JSONObject(StoreNativeLayout.withStore(dir2) { StoreNative.nativeEditsExportSnapshot(it) })
            assertTrue(snap2.getJSONObject("unusable").getString("a").contains("rawlab,99,standard"))
        } finally {
            dir1.deleteRecursively()
            dir2.deleteRecursively()
        }
    }

    @Test fun oldFilmNamesWithVersionPrefixRemainReadable() {
        for (name in listOf("v2:custom-look", "v2:{custom-look}", "v3:future-named-look")) {
            val settings = EditSettings(film = name)
            assertEquals(settings.copy(x3fMode = X3fMode.LEGACY), SettingsCodec.decode(legacyPipeSettings(settings)))
        }
    }

    @Test fun malformedLegacyBooleansCannotMigrateIntoValidSettings() {
        val fields = legacyPipeSettings(EditSettings()).split('|')
        for (index in listOf(8, 12)) for (bad in listOf("garbage", "2")) {
            val invalid = fields.toMutableList().also { it[index] = bad }.joinToString("|")
            assertThrows(Exception::class.java) { SettingsCodec.decode(invalid) }
        }
        val directory = Files.createTempDirectory("rawlab-invalid-old-boolean").toFile()
        try {
            for (index in listOf(7, 11)) for (bad in listOf("2", "NaN")) {
                val fields = legacyCSVSettings(EditSettings()).split(',').toMutableList().also { it[index] = bad }
                val file = File(directory, "edits.properties")
                Properties().apply { setProperty("record.YQ.values", fields.joinToString(",")) }
                    .also { props -> file.outputStream().use { props.store(it, null) } }
                val bytes = file.readBytes()
                val reopened = EditStore(directory)
                assertThrows(UnusableEditRecordException::class.java) { reopened.load(PhotoIdentity("a")) }
                assertThrows(UnusableEditRecordException::class.java) { reopened.readState(PhotoIdentity("a"), isX3f = false) }
                assertThrows(UnusableEditRecordException::class.java) { reopened.save(PhotoIdentity("a"), EditSettings()) }
                assertArrayEquals(bytes, file.readBytes())
            }
        } finally { directory.deleteRecursively() }
    }

    @Test fun structuredNumericValuesRemainFiniteAndNullableFieldsRoundTrip() {
        val settings = EditSettings(exposure = .25f, film = "特殊\n\"look\\", recipeID = null)
        for (format in listOf("photo_edit", "batch_settings")) {
            val encoded = StructuredSettingsCodec.encode(settings, format)
            assertEquals(settings, StructuredSettingsCodec.decode(encoded, format))
            val scientific = encoded.replace("\"exposure\":0.25", "\"exposure\":2.5e-1")
            assertNotEquals(encoded, scientific)
            assertEquals(settings, StructuredSettingsCodec.decode(scientific, format))
            for (number in listOf("1e309", "-1e309", "NaN", "Infinity", "\"0.25\"", "true", "null")) {
                val invalid = encoded.replace("\"exposure\":0.25", "\"exposure\":$number")
                assertNotEquals(encoded, invalid)
                assertThrows(Exception::class.java) { StructuredSettingsCodec.decode(invalid, format) }
            }
        }
    }

    @Test fun toneBoundsAreCheckedBeforeFloatRounding() {
        val settings = EditSettings()
        for (field in listOf("blackPoint", "whitePoint", "vibrance")) for (invalid in listOf(-100.000001, 100.000001)) {
            val json = org.json.JSONObject(SettingsCodec.encode(settings).removePrefix("v3:"))
            json.getJSONObject("settings").getJSONObject("tone").put(field, invalid)
            assertThrows(Exception::class.java) { SettingsCodec.decode("v3:$json") }
        }
    }

    @Test fun legacyV2JsonAndPipeRecordsUpgradeToCanonicalV3AndRejectOutOfRange() {
        val canonical = EditSettings(highlights = 0.4f, contrast = 0.75f, saturation = 1.3f)
        for (format in listOf("photo_edit", "batch_settings")) {
            val v3Root = org.json.JSONObject(StructuredSettingsCodec.encode(canonical, format).removePrefix("v3:"))
            val v2Root = org.json.JSONObject(v3Root.toString()).put("version", 2)
            v2Root.getJSONObject("settings")
                .put("contrast", -0.25)
                .put("saturation", 0.3)
                .put("highlights", -0.4)
            val v2Encoded = "v2:$v2Root"
            val decoded = StructuredSettingsCodec.decode(v2Encoded, format)
            assertEquals(canonical, decoded)
            assertTrue(StructuredSettingsCodec.encode(decoded, format).startsWith("v3:"))

            for (badField in listOf(
                { s: org.json.JSONObject -> s.put("contrast", -1.1) },
                { s: org.json.JSONObject -> s.put("contrast", 1.1) },
                { s: org.json.JSONObject -> s.put("saturation", -1.1) },
                { s: org.json.JSONObject -> s.put("saturation", 1.1) },
            )) {
                val badRoot = org.json.JSONObject(v2Root.toString())
                badField(badRoot.getJSONObject("settings"))
                assertThrows(IllegalArgumentException::class.java) {
                    StructuredSettingsCodec.decode("v2:$badRoot", format)
                }
            }
            val mismatched = org.json.JSONObject(v2Root.toString()).put("version", 3)
            assertThrows(IllegalArgumentException::class.java) {
                StructuredSettingsCodec.decode("v2:$mismatched", format)
            }
        }

        val pipeDecoded = SettingsCodec.decode(legacyPipeSettings(canonical))
        assertEquals(canonical.copy(x3fMode = X3fMode.LEGACY), pipeDecoded)

        val v2SnapshotRoot = org.json.JSONObject(StructuredSettingsCodec.encode(canonical, "batch_settings").removePrefix("v3:")).put("version", 2)
        v2SnapshotRoot.getJSONObject("settings")
            .put("contrast", -0.25)
            .put("saturation", 0.3)
            .put("highlights", -0.4)
        val v2SdrSnapshot = "v2:$v2SnapshotRoot"
        val hdrWithV2Snapshot = EditSettings(hdr = HDRSettings(mode = HDRMode.HDR), sdrSnapshot = v2SdrSnapshot)
        val encodedHdr = StructuredSettingsCodec.encode(hdrWithV2Snapshot, "photo_edit")
        val decodedHdr = StructuredSettingsCodec.decode(encodedHdr, "photo_edit")
        assertEquals(v2SdrSnapshot, decodedHdr.sdrSnapshot)
        val restoredSdr = decodedHdr.withHDRMode(enabled = false, sourceIsHDR = true)
        assertEquals(canonical.highlights, restoredSdr.highlights, 1e-6f)
        assertEquals(canonical.contrast, restoredSdr.contrast, 1e-6f)
        assertEquals(canonical.saturation, restoredSdr.saturation, 1e-6f)
    }
}
