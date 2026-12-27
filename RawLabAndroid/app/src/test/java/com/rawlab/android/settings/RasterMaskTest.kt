package com.rawlab.android.settings

import com.rawlab.android.engine.CanonicalEditRecipe
import com.rawlab.android.engine.toCanonicalRecipeJson
import com.rawlab.android.engine.toSdrSessionStateJson
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import java.nio.file.Files

class RasterMaskTest {
    // zlib(b"\x00\x40\x80\xff\x10\x20")，3x2。
    private val data = "eJxjcGj4L6AAAAaDAfA="

    private fun raster(data: String = this.data, width: Int = 3, height: Int = 2, source: String? = "apple-vision/subject/1") =
        RasterMask(width, height, data, source)

    private fun component(id: String, raster: RasterMask) = LocalMaskComponent(id = id, kind = MaskComponentKind.RASTER, raster = raster)

    private fun stack(vararg components: LocalMaskComponent) =
        LocalMaskStackSettings(listOf(LocalMaskLayer(id = "l1", name = "Subject", components = components.toList())))

    @Test fun roundTripsEveryRasterFieldThroughSettingsRecordsAndSnapshots() {
        val comp = component("c1", raster().copy(feather = 22.3f, rect = RasterMaskRect(0.1, 1.0 / 3, 0.123456789012345, 1.0))).copy(
            op = MaskBoolOp.SUBTRACT, enabled = false, inverted = true, opacity = 40f,
        )
        val settings = EditSettings(exposure = 0.5f, localMasks = stack(comp, component("c2", raster(source = null))))

        val decoded = StructuredSettingsCodec.decode(StructuredSettingsCodec.encode(settings, "photo_edit"), "photo_edit")
        assertEquals(settings, decoded)
        assertEquals(data, decoded.localMasks.layers.single().components.first().raster?.data)
        assertEquals(settings, StructuredSettingsCodec.decode(StructuredSettingsCodec.encode(settings, "batch_settings"), "batch_settings"))

        val record = JSONObject(CanonicalStateCodec.encodeRecordJson(settings))
        assertEquals(settings, CanonicalStateCodec.decodeStateJson(record.getJSONObject("state")))
    }

    @Test fun editStoreAndSnapshotsKeepRasterDataByteForByte() {
        val directory = Files.createTempDirectory("raster-store").toFile()
        try {
            val settings = EditSettings(localMasks = stack(component("c1", raster(data = "A+/9".repeat(65_536)))))
            val photo = PhotoIdentity("content://photos/raster")
            EditStore(directory).save(photo, settings)
            assertEquals(settings.localMasks, EditStore(directory).readState(photo, false).settings?.localMasks)

            val created = EditStore(directory).createSnapshot(photo, EditSnapshotRendition.SDR, "Subject", settings)
            val payload = JSONObject(requireNotNull(EditStore(directory).getSnapshot(created.snapshotId)).payloadJson)
            assertEquals(
                settings.localMasks,
                LocalMaskSpotHealJson.decodeLocalMasksJson(payload.getJSONObject("settings").getJSONObject("localMasks")),
            )
        } finally { directory.deleteRecursively() }
    }

    @Test fun readsTheContractObjectAndWritesItBackWithTheSameKeys() {
        val wire = """{"layers":[{"id":"l1","name":"Subject","enabled":true,"inverted":false,"amount":100,"components":[
            {"id":"c1","kind":"raster","op":"add","enabled":true,"inverted":false,"opacity":100,"raster":{
            "width":3,"height":2,"encoding":"zlib-r8","data":"$data","source":"apple-vision/subject/1"}}],"adjustments":{}}]}"""
        val decoded = LocalMaskSpotHealJson.decodeLocalMasksJson(JSONObject(wire))
        assertEquals(raster(), decoded.layers.single().components.single().raster)

        val out = LocalMaskSpotHealJson.encodeLocalMasksJson(decoded)
            .getJSONArray("layers").getJSONObject(0).getJSONArray("components").getJSONObject(0)
        assertEquals("raster", out.getString("kind"))
        assertEquals(setOf("id", "kind", "op", "enabled", "inverted", "opacity", "raster"), out.keys().asSequence().toSet())
        val body = out.getJSONObject("raster")
        assertEquals(setOf("width", "height", "encoding", "data", "source"), body.keys().asSequence().toSet())
        assertEquals(3, body.get("width"))
        assertEquals(2, body.get("height"))
        assertEquals("zlib-r8", body.get("encoding"))
        assertEquals(data, body.get("data"))

        val anonymous = raster(source = null).toJson()
        assertFalse(anonymous.has("source") || anonymous.has("feather"))

        val soft = raster().copy(feather = 12.5f)
        assertEquals(12.5, soft.toJson().getDouble("feather"), 0.0)
        assertEquals(soft, RasterMask.fromJson(soft.toJson()))
        for (bad in listOf<Any>(-1, 100.5, "10")) {
            assertThrows(IllegalArgumentException::class.java) { RasterMask.fromJson(raster().toJson().put("feather", bad)) }
        }
    }

    @Test fun rectIsKeptAndLeftOutForTheWholePhoto() {
        val part = raster().copy(rect = RasterMaskRect(0.1, 0.25, 0.7, 1.0))
        assertEquals("[0.1,0.25,0.7,1]", part.toJson().getJSONArray("rect").toString())
        assertEquals(part, RasterMask.fromJson(JSONObject(part.toJson().toString())))
        assertNotEquals(part, raster())
        assertFalse(raster().toJson().has("rect"))
        assertEquals(raster(), RasterMask.fromJson(raster().toJson().put("rect", JSONArray("[0,0,1,1]"))))

        for (bad in listOf(
            "[0,0,1]", "[0,0,1,1,1]", "[]", "[\"0\",0,1,1]", "[null,0,1,1]", "[0.5,0,0.5,1]", "[0,0.5,1,0.5]", "[0.6,0,0.4,1]",
            "[0,0.6,1,0.4]", "[-0.1,0,1,1]", "[0,0,1,1.5]", "[0,0,1e-6,1]", "[0.5,0,0.5000000001,1]",
        )) {
            assertThrows(bad, IllegalArgumentException::class.java) { RasterMask.fromJson(raster().toJson().put("rect", JSONArray(bad))) }
        }
        for (bad in listOf(JSONObject.NULL, 1, "[0,0,1,1]")) {
            assertThrows(IllegalArgumentException::class.java) { RasterMask.fromJson(raster().toJson().put("rect", bad)) }
        }
        for (bad in listOf(Double.NaN, Double.POSITIVE_INFINITY)) {
            assertThrows(IllegalArgumentException::class.java) { RasterMaskRect(0.0, 0.0, bad, 1.0) }
        }
    }

    @Test fun usesSchema28OnlyWhenARasterComponentIsPresent() {
        fun schema(settings: EditSettings, isRaster: Boolean = false) =
            JSONObject(settings.toCanonicalRecipeJson(isRaster = isRaster)).getInt("schema_version")
        val masked = EditSettings(exposureMode = 1, localMasks = stack(component("c1", raster())))
        assertEquals(28, schema(masked))
        assertEquals(28, schema(masked, isRaster = true))
        assertEquals(28, JSONObject(masked.toSdrSessionStateJson(isRaster = false)).getInt("schema_version"))
        val hidden = EditSettings(exposureMode = 1, localMasks = stack(component("c1", raster()).copy(enabled = false)))
        assertEquals(28, schema(hidden))
        val sharpened = masked.copy(
            processing = masked.processing.copy(version = 4),
            captureSharpening = CaptureSharpeningSettings(antiRinging = false),
        )
        assertEquals(28, schema(sharpened))
        assertEquals(27, schema(sharpened.copy(localMasks = LocalMaskStackSettings())))

        val vector = EditSettings(exposureMode = 1, localMasks = stack(LocalMaskComponent(id = "c1", kind = MaskComponentKind.BRUSH)))
        assertEquals(22, schema(vector))
        assertFalse(StructuredSettingsCodec.encode(vector, "photo_edit").contains("raster"))
    }

    @Test fun schema28RecipePassesNativeValidation() {
        for (isRaster in listOf(false, true)) {
            val recipe = JSONObject(EditSettings(localMasks = stack(component("c1", raster()))).toCanonicalRecipeJson(isRaster = isRaster))
            recipe.getJSONObject("input").put("path", if (isRaster) "/tmp/in.jpg" else "/tmp/in.arw")
            recipe.put("output", JSONObject().put("path", "/tmp/out.jpg").put("format", "jpeg"))
            CanonicalEditRecipe.validateRecipeJson(recipe.toString())
        }
    }

    @Test fun acceptsTheContractLimitsAndRejectsOneStepBeyondThem() {
        fun rejects(block: () -> Unit) { assertThrows(IllegalArgumentException::class.java) { block() } }
        val largest = "A".repeat(262_144)
        assertEquals(262_144, raster(data = largest, width = 2048, height = 2048).data.length)
        rejects { raster(data = "A".repeat(262_148)) }
        rejects { raster(width = 2049) }
        rejects { raster(height = 0) }
        rejects { raster(data = "") }
        rejects { raster(data = "AAA") }
        rejects { raster(data = "AA A") }
        rejects { raster(data = "A===") }
        rejects { raster(data = "AA=A") }
        rejects { raster(data = "AA-_") }
        assertEquals(64, raster(source = "s".repeat(64)).source?.length)
        rejects { raster(source = "s".repeat(65)) }
        rejects { raster(source = "主体") }

        val chars = "A".repeat(655_360 - 2 * 262_144)
        stack(component("a", raster(largest)), component("b", raster(largest)), component("c", raster(chars)))
        rejects { stack(component("a", raster(largest)), component("b", raster(largest)), component("c", raster(chars + "AAAA"))) }
        val full = raster(width = 2048, height = 2048)
        stack(component("a", full), component("b", full))
        rejects { stack(component("a", full), component("b", full), component("c", raster(width = 1, height = 1))) }

        rejects { LocalMaskComponent(id = "c", kind = MaskComponentKind.RASTER) }
        rejects { LocalMaskComponent(id = "c", kind = MaskComponentKind.BRUSH, raster = raster()) }
        val body = raster().toJson()
        rejects { RasterMask.fromJson(JSONObject(body.toString()).put("encoding", "raw")) }
        rejects { RasterMask.fromJson(JSONObject(body.toString()).put("future", 1)) }
        rejects { RasterMask.fromJson(JSONObject(body.toString()).put("width", 1.5)) }
        rejects { RasterMask.fromJson(JSONObject(body.toString()).put("width", "3")) }
    }

    @Test fun textDescriptionNeverContainsTheData() {
        assertFalse(EditSettings(localMasks = stack(component("c1", raster()))).toString().contains(data))
    }
}
