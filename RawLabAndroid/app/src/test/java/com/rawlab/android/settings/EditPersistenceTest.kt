package com.rawlab.android.settings

import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.nio.file.Files
import com.rawlab.android.geometry.GeometrySettings

class EditPersistenceTest {
    @Test fun concurrentStoreInstancesDoNotReplaceUnrelatedRecords() {
        val directory = Files.createTempDirectory("rawlab-edit-instances").toFile()
        try {
            val first = EditStore(directory)
            val second = EditStore(directory)
            first.save(PhotoIdentity("a"), EditSettings(exposure = .5f))
            second.save(PhotoIdentity("b"), EditSettings(exposure = -.5f))
            assertEquals(.5f, EditStore(directory).load(PhotoIdentity("a"))?.exposure)
            assertEquals(-.5f, first.load(PhotoIdentity("b"))?.exposure)
        } finally { directory.deleteRecursively() }
    }

    @Test fun previewDisplayAndLegacyPreviewRoundTripThroughEditStoreUnchanged() {
        val directory = Files.createTempDirectory("rawlab-exposure-modes").toFile()
        try {
            val legacyId = PhotoIdentity("content://legacy-preview")
            EditStore(directory).save(legacyId, EditSettings(exposureMode = 1))
            val loadedLegacy = requireNotNull(EditStore(directory).load(legacyId))
            assertEquals(1, loadedLegacy.exposureMode)
            EditStore(directory).save(legacyId, loadedLegacy)
            assertEquals(1, EditStore(directory).load(legacyId)?.exposureMode)

            val newId = PhotoIdentity("content://preview-display")
            EditStore(directory).save(newId, EditSettings(exposureMode = 3))
            val loadedNew = requireNotNull(EditStore(directory).load(newId))
            assertEquals(3, loadedNew.exposureMode)
            val canonical = CanonicalStateCodec.encodeRecordJson(loadedNew)
            assertTrue(canonical.contains("\"preview_display\""))
        } finally { directory.deleteRecursively() }
    }

    @Test fun failedReplacementKeepsLastDurableValueInMemory() {
        val root = Files.createTempDirectory("rawlab-atomic").toFile()
        try {
            val directory = File(root, "store")
            val store = EditStore(directory)
            val identity = PhotoIdentity("original")
            store.save(identity, EditSettings(exposure = .5f))
            assertTrue(directory.renameTo(File(root, "backup")))
            directory.writeText("blocked")
            assertThrows(Exception::class.java) { store.save(identity, EditSettings(exposure = 1f)) }
            assertEquals(.5f, store.load(identity)?.exposure)
        } finally { root.deleteRecursively() }
    }
    @Test fun uriIdentityRoundTripsAcrossStoreInstancesAndResets() {
        val directory = Files.createTempDirectory("rawlab-edits").toFile()
        try {
            val identity = PhotoIdentity("content://media/external/images/media/7")
            val changed = EditSettings(film = "velvia", exposure = .75f, contrast = 1.25f,
                exposureMode = 2, hsl = HslSettings().withValue(1, 0, -60f),
                highlights = -.25f, customWb = true, temperature = 4200f,
                denoise = DenoiseSettings(true, 10f, 72f, 100f), displayChromaDenoise = 2,
                effects = PhotoEffectsSettings(vignetteAmount = -40f, vignetteMidpoint = 20f,
                    grainAmount = 65f, grainSize = 70f),
                recipeID = "recipe",
                lens = LensSettings(true, true, false, true, "Maker\n镜头 Model,|\nMount\n1.000000"),
                geometry = GeometrySettings(.2f, .1f, .8f, .7f, 3, true, true, -10f, .45f, -.3f))
            EditStore(directory).save(identity, changed)
            val reopened = EditStore(directory)
            assertEquals(changed, reopened.load(identity))
            assertTrue(File(directory, "Edits/edits.db").isFile)
            assertNull(reopened.load(PhotoIdentity("content://media/external/images/media/8")))
            reopened.reset(identity)
            assertNull(EditStore(directory).load(identity))

            val legacyDir = Files.createTempDirectory("rawlab-legacy-csv").toFile()
            try {
                val encoded = java.util.Base64.getUrlEncoder().withoutPadding()
                    .encodeToString(identity.value.toByteArray(Charsets.UTF_8))
                val properties = java.util.Properties()
                val key = "record.$encoded.values"
                properties.setProperty(key, legacyCSVSettings(changed))
                properties.setProperty("record.$encoded.recipe", changed.recipeID!!)
                properties.setProperty("record.$encoded.film", java.util.Base64.getUrlEncoder().withoutPadding().encodeToString(changed.film.toByteArray()))
                properties.setProperty("record.$encoded.processing", changed.processing.encode())
                properties.setProperty("record.$encoded.lens", changed.lens.encode())
                properties.setProperty("record.$encoded.geometry", "1,0.2,0.1,0.8,0.7,3,1,1,-10.0")
                val file = File(legacyDir, "edits.properties")
                file.outputStream().use { properties.store(it, null) }
                assertEquals(changed.copy(x3fMode = X3fMode.LEGACY, geometry = changed.geometry.copy(perspectiveHorizontal = 0f,
                    perspectiveVertical = 0f)), EditStore(legacyDir).load(identity))
                assertTrue(File(legacyDir, "Edits/edits.db").isFile)
                assertTrue(File(legacyDir, "Edits/edits.properties.migrated").isFile)

                val legacy24Dir = Files.createTempDirectory("rawlab-legacy-24").toFile()
                try {
                    val props24 = java.util.Properties()
                    props24.setProperty(key, legacyCSVSettings(changed).split(',').take(24).joinToString(","))
                    props24.setProperty("record.$encoded.film", java.util.Base64.getUrlEncoder().withoutPadding().encodeToString(changed.film.toByteArray()))
                    File(legacy24Dir, "edits.properties").outputStream().use { props24.store(it, null) }
                    val legacy = EditStore(legacy24Dir).load(identity)!!
                    assertEquals(0, legacy.exposureMode)
                    assertTrue(legacy.hsl.isIdentity)
                    assertEquals(LensSettings(), legacy.lens)
                    assertEquals(GeometrySettings(), legacy.geometry)
                } finally { legacy24Dir.deleteRecursively() }
            } finally { legacyDir.deleteRecursively() }
        } finally { directory.deleteRecursively() }
    }

    @Test fun sameBasenameAndFailedWriteDoNotCrossContaminate() {
        val directory = Files.createTempDirectory("rawlab-edits").toFile()
        try {
            val first = PhotoIdentity("content://one/IMG_0001.ARW")
            val second = PhotoIdentity("content://two/IMG_0001.ARW")
            EditStore(directory).save(first, EditSettings(exposure = .5f))
            EditStore(directory).save(second, EditSettings(exposure = -.5f))
            assertEquals(.5f, EditStore(directory).load(first)?.exposure)
            assertEquals(-.5f, EditStore(directory).load(second)?.exposure)

            val broken = File(directory, "not-a-directory")
            broken.writeText("occupied")
            assertThrows(Exception::class.java) { EditStore(File(broken, "child")).save(first, EditSettings()) }
        } finally { directory.deleteRecursively() }
    }

    @Test fun readAfterWriteReusesSnapshotWithoutReReadingFile() {
        val directory = Files.createTempDirectory("rawlab-edit-cache").toFile()
        try {
            val store = EditStore(directory)
            val identity = PhotoIdentity("cache-hit")
            store.save(identity, EditSettings(exposure = .5f))
            val readsAfterSave = store.fileReadCount
            assertEquals(.5f, store.load(identity)?.exposure)
            assertEquals("A read after a successful write must reuse the parsed snapshot",
                readsAfterSave, store.fileReadCount)
            EditStore(directory).save(PhotoIdentity("other"), EditSettings(exposure = 1f))
            assertEquals(.5f, store.load(identity)?.exposure)
            assertEquals("An externally modified file must force exactly one re-read",
                readsAfterSave + 1, store.fileReadCount)
        } finally { directory.deleteRecursively() }
    }

    @Test fun legacyPropertiesCsvAndV2JsonUpgradeToCanonicalValuesAndPersistAsV3() {
        val directory = Files.createTempDirectory("rawlab-legacy-upgrade").toFile()
        try {
            val csvIdentity = PhotoIdentity("legacy-csv-1")
            val csvEncoded = java.util.Base64.getUrlEncoder().withoutPadding()
                .encodeToString(csvIdentity.value.toByteArray(Charsets.UTF_8))
            val propsFile = File(directory, "edits.properties")
            val props = java.util.Properties().apply {
                setProperty("record.$csvEncoded.values", "1.0,0.5,-0.4,0.2,0.25,0.0,-0.15,0.0,6500.0,0.0,0.1")
            }
            propsFile.outputStream().use { props.store(it, null) }

            val store = EditStore(directory)
            val loadedCsv = store.readState(csvIdentity, isX3f = false).settings!!
            assertEquals(0.4f, loadedCsv.highlights, 1e-6f)
            assertEquals(1.25f, loadedCsv.contrast, 1e-6f)
            assertEquals(0.85f, loadedCsv.saturation, 1e-6f)

            store.save(csvIdentity, loadedCsv.copy(exposure = 0.6f))
            assertTrue(File(directory, "Edits/edits.db").isFile)
            assertTrue(File(directory, "Edits/edits.properties.migrated").isFile)
            val reloadedV3 = EditStore(directory).readState(csvIdentity, isX3f = false).settings!!
            assertEquals(0.6f, reloadedV3.exposure, 1e-6f)
            assertEquals(0.4f, reloadedV3.highlights, 1e-6f)
            assertEquals(1.25f, reloadedV3.contrast, 1e-6f)
            assertEquals(0.85f, reloadedV3.saturation, 1e-6f)
        } finally { directory.deleteRecursively() }
    }
}
