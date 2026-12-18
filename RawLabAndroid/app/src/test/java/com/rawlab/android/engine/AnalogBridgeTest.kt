package com.rawlab.android.engine

import android.content.Context
import android.content.ContextWrapper
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

class AnalogBridgeTest {
    private val sampleCatalogJson = """
        {
          "diffusion": [
            {"family": "Synthetic Diffusion", "preset": "Light", "scales": 2, "tier": "free"}
          ],
          "stocks": [
            {"name": "Synthetic Neg 160", "system": "C-41", "default_print": "Synthetic Print", "monochrome": false, "reversal": false, "native_iso": 160, "grain_factor": 0.85, "tier": "free"}
          ],
          "prints": ["Synthetic Print"],
          "formats": ["35mm"]
        }
    """.trimIndent()

    private fun stubContext(): Context = object : ContextWrapper(null) {
        override fun getApplicationContext(): Context = this
    }

    private class FakeNativeOps(private val catalogPayload: String? = null) : AnalogNativeOps {
        val events = mutableListOf<String>()
        var assetsDirSet: String? = null
        var libraryLoaded = true

        override fun isLibraryLoaded(): Boolean = libraryLoaded

        override fun available(): Boolean {
            val ready = assetsDirSet != null
            events.add("available:$ready")
            return ready
        }

        override fun setAssetsDir(path: String) {
            events.add("setAssetsDir:$path")
            assetsDirSet = path
        }

        override fun copyCatalogJson(): String? {
            events.add("copyCatalogJson")
            return if (assetsDirSet != null) catalogPayload else null
        }

        override fun trimMemory() {
            events.add("trimMemory")
        }
    }

    @After
    fun tearDown() {
        AnalogBridge.resetForTest()
    }

    @Test
    fun catalogExtractsAndSetsAssetsDirBeforeQueryingAvailabilityOnColdStart() {
        val ops = FakeNativeOps(sampleCatalogJson)
        val expectedDir = File("/tmp/synthetic-analog-assets")
        AnalogBridge.resetForTest(
            context = stubContext(),
            ops = ops,
            extractor = {
                ops.events.add("extract")
                AnalogAssetExtractResult.Ready(expectedDir)
            },
        )

        val catalog = AnalogBridge.catalog()
        assertNotNull("Cold-start catalog() must extract assets before querying nativeAvailable()", catalog)
        assertEquals("Synthetic Neg 160", catalog?.stocks?.single()?.name)
        assertTrue(AnalogBridge.isInitializedForTest())
        assertTrue(AnalogBridge.isAvailable())

        val setIdx = ops.events.indexOf("setAssetsDir:${expectedDir.absolutePath}")
        val extractIdx = ops.events.indexOf("extract")
        val firstAvailIdx = ops.events.indexOfFirst { it.startsWith("available:") }
        assertTrue("extract must run first", extractIdx == 0)
        assertTrue("setAssetsDir must run right after extract and before any available() query", setIdx in 1 until firstAvailIdx)
        assertFalse("available:false must never happen before setAssetsDir", ops.events.contains("available:false"))
    }

    @Test
    fun awaitReadyExtractsAndMarksInitializedEvenWhenColdStartInitiallyUnavailable() {
        val ops = FakeNativeOps(sampleCatalogJson)
        val expectedDir = File("/tmp/synthetic-analog-ready")
        AnalogBridge.resetForTest(
            context = stubContext(),
            ops = ops,
            extractor = {
                ops.events.add("extract")
                AnalogAssetExtractResult.Ready(expectedDir)
            },
        )

        assertFalse("Cold start before assets dir reports unavailable", AnalogBridge.isAvailable())
        AnalogBridge.awaitReady()
        assertTrue("awaitReady must mark initializedOnce after extracting & setting dir", AnalogBridge.isInitializedForTest())
        assertTrue("After awaitReady, nativeAvailable becomes true", AnalogBridge.isAvailable())
    }

    @Test
    fun failedExtractionDoesNotLockInitializedOnceSoNextCallRetries() {
        val ops = FakeNativeOps(sampleCatalogJson)
        var attempts = 0
        val expectedDir = File("/tmp/synthetic-analog-retry")
        AnalogBridge.resetForTest(
            context = stubContext(),
            ops = ops,
            extractor = {
                attempts += 1
                if (attempts == 1) AnalogAssetExtractResult.Failed else AnalogAssetExtractResult.Ready(expectedDir)
            },
        )

        AnalogBridge.awaitReady()
        assertFalse("Transient extraction failure must not lock initializedOnce=true", AnalogBridge.isInitializedForTest())
        assertNull(ops.assetsDirSet)

        val catalog = AnalogBridge.catalog()
        assertNotNull("Retry via catalog() succeeds after transient failure", catalog)
        assertEquals(2, attempts)
        assertTrue(AnalogBridge.isInitializedForTest())
    }

    @Test
    fun missingBundledAssetsMarksInitializedOnceCleanly() {
        val ops = FakeNativeOps(sampleCatalogJson)
        AnalogBridge.resetForTest(
            context = stubContext(),
            ops = ops,
            extractor = { AnalogAssetExtractResult.Missing },
        )

        AnalogBridge.awaitReady()
        assertTrue(AnalogBridge.isInitializedForTest())
        assertFalse(AnalogBridge.isAvailable())
        assertNull(ops.assetsDirSet)
    }

    @Test
    fun nativeProcessorUnconditionallyAwaitsAnalogReadyOnColdStart() {
        val repoFile = listOf(
            File("src/main/java/com/rawlab/android/engine/NativeProcessor.kt"),
            File("app/src/main/java/com/rawlab/android/engine/NativeProcessor.kt"),
            File("RawLabAndroid/app/src/main/java/com/rawlab/android/engine/NativeProcessor.kt"),
        ).first { it.isFile }
        val text = repoFile.readText()
        assertFalse(
            "NativeProcessor must call AnalogBridge.awaitReady() unconditionally, not gated on AnalogBridge.isAvailable()",
            text.contains("if (AnalogBridge.isAvailable()) AnalogBridge.awaitReady()"),
        )
        assertTrue(text.contains("AnalogBridge.awaitReady()"))
    }

    @Test
    fun availableFlowUpdatesReactivelyAndCatalogParsesDisplayNameAndHalationDefaults() {
        val payload = """
            {
              "diffusion": [
                {"family": "Shadow-Retaining Mist", "preset": "Light 1/4", "scales": 4, "tier": "free"}
              ],
              "stocks": [
                {
                  "name": "CineStill 800T",
                  "display_name": "800T Halation-Free",
                  "system": "PhotoColor",
                  "default_print": "photocolor_std",
                  "monochrome": false,
                  "reversal": false,
                  "unbacked_halation": true,
                  "halation_default_amount": 1.35,
                  "halation_default_amber": 0.22,
                  "native_iso": 800,
                  "grain_factor": 1.06,
                  "tier": "pro"
                },
                {
                  "name": "Portra 160",
                  "system": "PhotoColor",
                  "default_print": "photocolor_std",
                  "monochrome": false,
                  "reversal": false,
                  "native_iso": 160,
                  "grain_factor": 0.87,
                  "tier": "free"
                }
              ],
              "prints": ["photocolor_std"],
              "formats": ["35mm"]
            }
        """.trimIndent()
        val ops = FakeNativeOps(payload)
        val expectedDir = File("/tmp/synthetic-analog-reactive")
        AnalogBridge.resetForTest(
            context = stubContext(),
            ops = ops,
            extractor = { AnalogAssetExtractResult.Ready(expectedDir) },
        )
        assertFalse(AnalogBridge.availableFlow.value)
        assertNull(AnalogBridge.catalogFlow.value)

        val catalog = AnalogBridge.catalog()
        assertNotNull(catalog)
        assertTrue(AnalogBridge.availableFlow.value)
        assertEquals(catalog, AnalogBridge.catalogFlow.value)

        val unbacked = catalog!!.findStock("CineStill 800T")!!
        assertEquals("800T Halation-Free", unbacked.displayName)
        assertTrue(unbacked.unbackedHalation)
        assertEquals(1.35, unbacked.halationDefaultAmount, 1e-6)
        assertEquals(0.22, unbacked.halationDefaultAmber, 1e-6)

        val fallback = catalog.findStock("Portra 160")!!
        assertEquals("Portra 160", fallback.displayName)
        assertFalse(fallback.unbackedHalation)
        assertEquals(0.65, fallback.halationDefaultAmount, 1e-6)
        assertEquals(0.26, fallback.halationDefaultAmber, 1e-6)
    }

    @Test
    fun analogBridgeUnpacksV4FilmPack() {
        val repoFile = listOf(
            File("src/main/java/com/rawlab/android/engine/AnalogBridge.kt"),
            File("app/src/main/java/com/rawlab/android/engine/AnalogBridge.kt"),
            File("RawLabAndroid/app/src/main/java/com/rawlab/android/engine/AnalogBridge.kt"),
        ).first { it.isFile }
        val text = repoFile.readText()
        assertTrue(text.contains("film_pack_v4.rfilm"))
        assertFalse(text.contains("film_pack_v3.rfilm"))
    }
}
