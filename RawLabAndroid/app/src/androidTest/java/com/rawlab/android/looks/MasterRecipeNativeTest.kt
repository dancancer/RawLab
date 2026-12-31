package com.rawlab.android.looks

import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import com.rawlab.android.engine.NativeProcessingException
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.photo.PhotoStorage
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.SettingsCodec

@RunWith(AndroidJUnit4::class)
class MasterRecipeNativeTest {
    private fun withoutCalibratedWhiteBalance(dng: ByteArray): ByteArray = dng.copyOf().also { bytes ->
        val tags = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        val ifd = tags.getInt(4)
        val asShotNeutral = (0 until tags.getShort(ifd).toInt())
            .map { ifd + 2 + it * 12 }
            .first { (tags.getShort(it).toInt() and 0xffff) == 50728 }
        assertEquals(5, tags.getShort(asShotNeutral + 2).toInt())
        assertEquals(3, tags.getInt(asShotNeutral + 4))
        tags.position(tags.getInt(asShotNeutral + 8))
        for (value in intArrayOf(1, 1, 1, 100, 1, 1)) tags.putInt(value)
    }

    @Test fun recipeWhiteBalanceFollowsTheRawAcrossEditsAndReplacement() {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val context = instrumentation.targetContext
        val input = File.createTempFile("recipe-wb-reuse-", ".dng", context.cacheDir)
        val replacement = File.createTempFile("recipe-wb-replacement-", ".dng", context.cacheDir)
        try {
            val dng = instrumentation.context.assets.open("bayer-demosaic.dng").use { it.readBytes() }
            input.writeBytes(dng)
            PhotoStorage(context).use { storage ->
                NativeProcessor(NativeProcessor.CPU).use { cpu ->
                    val recipe = MasterRecipe.load(context).first { it.id == "takashi_yasui_zen" }
                    val edits = EditSettings().applyRecipe(recipe)
                    val lut = storage.lookPath(edits)
                    if (recipe.lutFileNameForVersion(recipe.settingsVersion) == null) assertNull(lut) else assertNotNull(lut)
                    val first = cpu.preview(input, lut, edits, 64, false)
                    assertTrue(first.temperature.isFinite())
                    val changed = edits.copy(exposure = .4f, strength = .5f, tint = 12f)
                    val second = cpu.preview(input, lut, changed, 96, false)
                    assertTrue(second.width > first.width)
                    assertEquals(first.temperature, second.temperature, 0f)
                    assertEquals(first.tint, second.tint, 0f)

                    val modified = input.lastModified()
                    replacement.writeBytes(withoutCalibratedWhiteBalance(dng))
                    assertTrue(replacement.setLastModified(modified))
                    assertTrue(replacement.renameTo(input))
                    assertEquals(modified, input.lastModified())
                    assertEquals(dng.size.toLong(), input.length())
                    val replaced = cpu.preview(input, lut, changed, 96, false)
                    val expected = cpu.preview(input, lut, changed.copy(tint = 0f), 96, false)
                    assertTrue(replaced.temperature.isNaN())
                    assertArrayEquals(expected.pixels, replaced.pixels)
                }
            }
        } finally {
            input.delete()
            replacement.delete()
        }
    }

    @Test fun recipeSkipsTintWhenAsShotWhiteBalanceIsUnavailable() {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val context = instrumentation.targetContext
        val input = File.createTempFile("recipe-unavailable-wb-", ".dng", context.cacheDir)
        val expectedOutput = File.createTempFile("recipe-camera-wb-", ".jpg", context.cacheDir)
        val actualOutput = File.createTempFile("recipe-fallback-wb-", ".jpg", context.cacheDir)
        try {
            val dng = instrumentation.context.assets.open("bayer-demosaic.dng").use { it.readBytes() }
            input.writeBytes(withoutCalibratedWhiteBalance(dng))

            PhotoStorage(context).use { storage ->
                NativeProcessor(NativeProcessor.CPU).use { cpu ->
                    val neutral = cpu.preview(input, null, EditSettings(), 160, false)
                    assertTrue(neutral.temperature.isNaN())
                    val recipe = MasterRecipe.load(context).first { it.id == "hamada_daylight_v2" }
                    val edits = EditSettings().applyRecipe(recipe)
                    val overlay = requireNotNull(edits.activeRecipeOverlay)
                    assertEquals(recipe.tint, overlay.tint, 0f)
                    assertTrue(overlay.tint != 0f)
                    val lut = storage.lookPath(edits)
                    val cameraWb = edits.copy(recipeOverlay = overlay.copy(tint = 0f))
                    val expected = cpu.preview(input, lut, cameraWb, 160, false)
                    assertFalse("Recipe must still change pixels", neutral.pixels.contentEquals(expected.pixels))
                    assertTrue(cpu.autoExposure(input, cameraWb).isFinite())
                    cpu.export(input, lut, cameraWb, expectedOutput, ExportFormat.JPEG)
                    assertTrue(expectedOutput.length() > 0)

                    // 安卓请求固定带 uncalibrated_fallback=error：无校准白平衡且配方带色调偏移时直接报错，不再静默跳过。
                    val previewError = assertThrows(NativeProcessingException::class.java) {
                        cpu.preview(input, lut, edits, 160, false)
                    }
                    assertEquals(NativeProcessingException.UNSUPPORTED, previewError.status)
                    val autoExposureError = assertThrows(NativeProcessingException::class.java) {
                        cpu.autoExposure(input, edits)
                    }
                    assertEquals(NativeProcessingException.UNSUPPORTED, autoExposureError.status)
                    val exportError = assertThrows(NativeProcessingException::class.java) {
                        cpu.export(input, lut, edits, actualOutput, ExportFormat.JPEG)
                    }
                    assertEquals(NativeProcessingException.UNSUPPORTED, exportError.status)
                    assertEquals(0L, actualOutput.length())
                }
            }
        } finally {
            input.delete()
            expectedOutput.delete()
            actualOutput.delete()
        }
    }

    @Test fun allFourteenRecipesMatchExplicitControlsOnRaw() {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val context = instrumentation.targetContext
        val input = File(context.cacheDir, "recipe-native.dng")
        instrumentation.context.assets.open("sample.RAW").use { from -> input.outputStream().use { from.copyTo(it) } }
        val storage = PhotoStorage(context)
        try {
            NativeProcessor(NativeProcessor.CPU).use { cpu ->
                NativeProcessor(NativeProcessor.AUTO).use { auto ->
                    val neutral = cpu.preview(input, null, EditSettings(), 160, false)
                    val recipes = MasterRecipe.load(context)
                    assertEquals(14, recipes.size)
                    val selectable = recipes.selectable()
                    assertEquals(13, selectable.size)
                    for (recipe in selectable) {
                        assertTrue(context.assets.open("MasterRecipeIcons/${recipe.id}.png").use { it.read() } >= 0)
                        val preset = EditSettings().applyRecipe(recipe).copy(hsl = recipe.hsl.withValue(0, 7, 37f))
                        val overlay = requireNotNull(preset.activeRecipeOverlay)
                        val lut = storage.lookPath(preset)
                        if (recipe.lutFileNameForVersion(recipe.settingsVersion) == null) assertNull(lut) else assertNotNull(lut)
                        for (strength in listOf(0f, .5f, 1f, 2f)) {
                            val current = preset.copy(strength = strength)
                            val manual = EditSettings(strength = strength,
                                exposure = (current.exposure + overlay.exposure * strength).coerceIn(-5f, 5f),
                                shadows = (current.shadows + overlay.shadows * strength).coerceIn(-1f, 1f),
                                highlights = (current.highlights + overlay.highlights * strength).coerceIn(-1f, 1f),
                                contrast = 1f + (current.contrast - 1f) * strength, saturation = 1f + (current.saturation - 1f) * strength,
                                customWb = strength != 0f && overlay.tint != 0f, temperature = neutral.temperature,
                                tint = (neutral.tint + overlay.tint * strength).coerceIn(-150f, 150f),
                                hsl = current.renderHsl, toneCurve = current.renderToneCurve, curve = current.renderCurve,
                                blackPoint = current.renderBlackPoint, whitePoint = current.renderWhitePoint,
                                vibrance = current.renderVibrance, clarity = current.renderClarity,
                                dehaze = current.renderDehaze, texture = current.renderTexture,
                                calibration = current.renderCalibration, selectiveColor = current.renderSelectiveColor,
                                filmOptics = current.renderFilmOptics, effects = current.renderEffects,
                                colorGrading = current.renderColorGrading,
                                opticalDiffusionJson = current.renderOpticalDiffusionJson,
                                filmEmulsionJson = current.renderFilmEmulsionJson)
                            val actual = cpu.preview(input, lut, current, 160, false)
                            assertArrayEquals("${recipe.id} strength $strength", cpu.preview(input, lut, manual, 160, false).pixels, actual.pixels)
                            val automatic = auto.preview(input, lut, current, 160, false)
                            val maximum = actual.pixels.indices.maxOf { index ->
                                kotlin.math.abs((actual.pixels[index].toInt() and 255) - (automatic.pixels[index].toInt() and 255))
                            }
                            assertTrue("${recipe.id} Auto/CPU max $maximum", maximum <= 2)
                            if (strength == 0f) assertArrayEquals(neutral.pixels, actual.pixels)
                            assertEquals(current, SettingsCodec.decode(SettingsCodec.encode(current)))
                        }
                    }
                    assertArrayEquals(neutral.pixels, cpu.preview(input, null, EditSettings(), 160, false).pixels)
                }
            }
        } finally { storage.close(); input.delete() }
    }
}
