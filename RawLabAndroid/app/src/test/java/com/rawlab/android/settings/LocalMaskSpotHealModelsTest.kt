package com.rawlab.android.settings

import com.rawlab.android.engine.CanonicalEditRecipe
import com.rawlab.android.engine.toCanonicalRecipeJson
import com.rawlab.android.engine.toSdrSessionStateJson
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class LocalMaskSpotHealModelsTest {
    private fun sampleMasks(): LocalMaskStackSettings = LocalMaskStackSettings(
        layers = listOf(
            LocalMaskLayer(
                id = "layer-1",
                name = "Foreground Subject",
                enabled = true,
                inverted = false,
                amount = 85f,
                components = listOf(
                    LocalMaskComponent(
                        id = "c-lin",
                        kind = MaskComponentKind.LINEAR_GRADIENT,
                        op = MaskBoolOp.ADD,
                        linear = LinearGradientMask(MaskPoint(0.1f, 0.2f), MaskPoint(0.8f, 0.9f), feather = 65f),
                    ),
                    LocalMaskComponent(
                        id = "c-rad",
                        kind = MaskComponentKind.RADIAL_GRADIENT,
                        op = MaskBoolOp.INTERSECT,
                        inverted = true,
                        opacity = 80f,
                        radial = RadialGradientMask(
                            center = MaskPoint(0.5f, 0.45f),
                            radiusX = 0.35f,
                            radiusY = 0.25f,
                            rotationDeg = -15f,
                            feather = 45f,
                            midpoint = 60f,
                        ),
                    ),
                    LocalMaskComponent(
                        id = "c-brush",
                        kind = MaskComponentKind.BRUSH,
                        op = MaskBoolOp.SUBTRACT,
                        brush = BrushMask(
                            listOf(
                                BrushStroke(
                                    radius = 0.04f,
                                    feather = 40f,
                                    flow = 90f,
                                    density = 95f,
                                    autoMask = true,
                                    erase = true,
                                    points = listOf(MaskPoint(0.2f, 0.3f), MaskPoint(0.3f, 0.4f)),
                                ),
                            ),
                        ),
                    ),
                    LocalMaskComponent(
                        id = "c-lum",
                        kind = MaskComponentKind.LUMINANCE_RANGE,
                        op = MaskBoolOp.INTERSECT,
                        luminanceRange = LuminanceRangeMask(0.2f, 0.8f, 0.05f, 0.12f),
                    ),
                    LocalMaskComponent(
                        id = "c-col",
                        kind = MaskComponentKind.COLOR_RANGE,
                        op = MaskBoolOp.ADD,
                        colorRange = ColorRangeMask(210f, 0.7f, 0.55f, 60f, 40f, 55f, 45f),
                    ),
                    LocalMaskComponent(
                        id = "c-lsp",
                        kind = MaskComponentKind.LOW_SAT_PROTECT,
                        op = MaskBoolOp.SUBTRACT,
                        lowSatProtect = LowSatProtectMask(0.18f, 0.1f, 75f),
                    ),
                ),
                adjustments = LocalMaskAdjustments(
                    exposureEv = -1.25f,
                    contrast = 0.35f,
                    highlights = -0.4f,
                    shadows = 0.3f,
                    blackPoint = -0.15f,
                    whitePoint = 0.2f,
                    temperature = -12f,
                    tint = 8f,
                    toneCurve = LocalMaskToneCurve(
                        ToneCurveMode.CUSTOM,
                        listOf(ToneCurvePoint(0.0, 0.05), ToneCurvePoint(0.5, 0.6), ToneCurvePoint(1.0, 0.95)),
                    ),
                    saturation = 0.25f,
                    hueShift = 18f,
                    texture = 0.3f,
                    clarity = 0.25f,
                    dehaze = 0.15f,
                    sharpening = 0.4f,
                    denoise = 0.2f,
                ),
            ),
        ),
    )

    private fun sampleSpotHeal(): SpotHealSettings = SpotHealSettings(
        items = listOf(
            SpotHealItem(
                id = "spot-1",
                mode = SpotHealMode.HEAL,
                shape = SpotHealShape.CIRCLE,
                sourceMode = SpotHealSourceMode.AUTO,
                enabled = true,
                radius = 0.025f,
                feather = 55f,
                opacity = 100f,
                target = MaskPoint(0.45f, 0.32f),
                source = null,
                points = emptyList(),
            ),
            SpotHealItem(
                id = "spot-2",
                mode = SpotHealMode.CLONE,
                shape = SpotHealShape.STROKE,
                sourceMode = SpotHealSourceMode.MANUAL,
                enabled = true,
                radius = 0.03f,
                feather = 40f,
                opacity = 85f,
                target = MaskPoint(0.6f, 0.6f),
                source = MaskPoint(0.25f, 0.55f),
                points = listOf(MaskPoint(0.6f, 0.6f), MaskPoint(0.64f, 0.62f), MaskPoint(0.68f, 0.63f)),
            ),
        ),
    )

    @Test fun roundTripsStructuredAndCanonicalCodecsWithUnknownSlices() {
        val settings = EditSettings(
            exposure = 0.5f,
            localMasks = sampleMasks(),
            spotHeal = sampleSpotHeal(),
        )
        val v3 = StructuredSettingsCodec.encode(settings, "photo_edit")
        assertEquals(settings, StructuredSettingsCodec.decode(v3, "photo_edit"))

        val unknownSlices = JSONObject().put("futurePlugin", JSONObject().put("flag", true))
        val recordJson = CanonicalStateCodec.encodeRecordJson(settings, unknownSlices)
        val recordObj = JSONObject(recordJson)
        assertEquals(unknownSlices.toString(), recordObj.getJSONObject("unknown_slices").toString())
        val decodedState = CanonicalStateCodec.decodeStateJson(recordObj.getJSONObject("state"))
        assertEquals(settings, decodedState)
    }

    private fun withCliIo(recipeJson: String, isRaster: Boolean): String {
        val root = JSONObject(recipeJson)
        root.getJSONObject("input").put("path", if (isRaster) "/tmp/in.jpg" else "/tmp/in.arw")
        val out = root.optJSONObject("output") ?: JSONObject()
        out.put("path", "/tmp/out.jpg").put("format", "jpeg")
        root.put("output", out)
        return root.toString()
    }

    @Test fun emitsSchemaVersion22IffLocalMasksOrSpotHealNonEmptyAndPassesNativeValidation() {
        val plain = EditSettings(exposure = 0.4f, exposureMode = 1)
        val plainRecipe = JSONObject(plain.toCanonicalRecipeJson(isRaster = false))
        assertTrue(plainRecipe.getInt("schema_version") <= 20)
        assertFalse(plainRecipe.getJSONObject("edits").has("local_masks"))
        assertFalse(plainRecipe.getJSONObject("edits").has("spot_heal"))

        val withMasks = EditSettings(exposureMode = 1, localMasks = sampleMasks())
        val maskStateJson = withMasks.toSdrSessionStateJson(isRaster = false)
        val maskStateRoot = JSONObject(maskStateJson)
        assertEquals(22, maskStateRoot.getInt("schema_version"))
        assertTrue(maskStateRoot.getJSONObject("edits").has("local_masks"))
        assertFalse(maskStateRoot.getJSONObject("edits").has("spot_heal"))
        CanonicalEditRecipe.validateRecipeJson(withCliIo(withMasks.toCanonicalRecipeJson(isRaster = false), isRaster = false))

        val withSpot = EditSettings(spotHeal = sampleSpotHeal())
        val spotStateJson = withSpot.toSdrSessionStateJson(isRaster = true)
        val spotStateRoot = JSONObject(spotStateJson)
        assertEquals(22, spotStateRoot.getInt("schema_version"))
        assertTrue(spotStateRoot.getJSONObject("edits").has("spot_heal"))
        val spotItem0 = spotStateRoot.getJSONObject("edits").getJSONObject("spot_heal").getJSONArray("items").getJSONObject(0)
        assertTrue(spotItem0.isNull("source"))
        assertTrue(spotItem0.isNull("points"))
        CanonicalEditRecipe.validateRecipeJson(withCliIo(withSpot.toCanonicalRecipeJson(isRaster = true), isRaster = true))
    }

    @Test fun enforcesCapacityBoundsAndDecimatesStrokes() {
        assertThrows(IllegalArgumentException::class.java) {
            LocalMaskStackSettings(List(17) { LocalMaskLayer(id = "l$it") })
        }
        assertThrows(IllegalArgumentException::class.java) {
            LocalMaskLayer(
                id = "l0",
                components = List(17) { LocalMaskComponent(id = "c$it", kind = MaskComponentKind.LINEAR_GRADIENT) },
            )
        }
        assertThrows(IllegalArgumentException::class.java) {
            SpotHealSettings(List(129) { SpotHealItem(id = "s$it") })
        }
        assertThrows(IllegalArgumentException::class.java) {
            SpotHealItem(id = "bad", sourceMode = SpotHealSourceMode.AUTO, source = MaskPoint(0.1f, 0.1f))
        }
        assertThrows(IllegalArgumentException::class.java) {
            SpotHealItem(id = "bad2", shape = SpotHealShape.CIRCLE, points = listOf(MaskPoint(0.1f, 0.1f)))
        }
        val raw = List(1000) { i -> MaskPoint(i / 1000f, 0.5f) }
        val decBrush = decimateMaskPoints(raw, LocalMaskConstants.MAX_BRUSH_POINTS_PER_STROKE)
        assertEquals(512, decBrush.size)
        assertEquals(raw.first(), decBrush.first())
        assertEquals(raw.last(), decBrush.last())
        val decSpot = decimateMaskPoints(raw, LocalMaskConstants.MAX_SPOT_STROKE_POINTS)
        assertEquals(256, decSpot.size)

        assertThrows(IllegalArgumentException::class.java) {
            LocalMaskLayer(id = "bad\nid", name = "Ok")
        }
        assertThrows(IllegalArgumentException::class.java) {
            LocalMaskLayer(id = "ok-id", name = "Bad\u0007Name")
        }
        assertThrows(IllegalArgumentException::class.java) {
            LocalMaskComponent(id = "c\u007Fid", kind = MaskComponentKind.LINEAR_GRADIENT)
        }
        assertThrows(IllegalArgumentException::class.java) {
            SpotHealItem(id = "s\u0001id")
        }
        assertEquals("Clean Name", sanitizeMaskLabel("Clean\u0000\n\u007F Name"))
    }
}
