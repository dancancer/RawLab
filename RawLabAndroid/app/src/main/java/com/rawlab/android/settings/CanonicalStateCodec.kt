package com.rawlab.android.settings

import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.nio.file.StandardCopyOption

internal object StoreNativeLayout {
    fun resolveDataDir(
        directory: File,
        canonicalSubdir: String,
        legacySubdir: String,
        legacyFileName: String,
        dbFileName: String,
    ): File {
        val dataDir = when (directory.name) {
            canonicalSubdir, legacySubdir -> directory.parentFile ?: directory
            else -> directory
        }
        val targetSubdir = File(dataDir, canonicalSubdir)
        val dbFile = File(targetSubdir, dbFileName)
        val targetLegacyFile = File(targetSubdir, legacyFileName)

        // Stage legacy flat files into <dataDir>/<Edits|Presets>/<legacyFileName> on first open
        // when the SQLite store does not yet exist.
        if (!dbFile.exists() && !targetLegacyFile.exists()) {
            val candidates = listOfNotNull(
                File(directory, legacyFileName).takeIf { it.isFile },
                File(dataDir, "$legacySubdir/$legacyFileName").takeIf { it.isFile },
                File(dataDir, legacyFileName).takeIf { directory != dataDir && it.isFile },
            )
            val sourceLegacy = candidates.firstOrNull()
            if (sourceLegacy != null && sourceLegacy.canonicalFile != targetLegacyFile.canonicalFile) {
                if (!targetSubdir.exists() && !targetSubdir.mkdirs() && !targetSubdir.isDirectory) {
                    throw IOException("Cannot create store directory: ${targetSubdir.absolutePath}")
                }
                Files.copy(sourceLegacy.toPath(), targetLegacyFile.toPath(), StandardCopyOption.REPLACE_EXISTING)
            }
        }
        return dataDir
    }

    fun <T> withStore(
        dataDir: File,
        runMigration: Boolean = false,
        onMigrated: ((JSONObject) -> Unit)? = null,
        block: (Long) -> T,
    ): T {
        val handle = StoreNative.nativeOpenStore(dataDir.absolutePath, StoreNative.PLATFORM_ANDROID)
        try {
            if (runMigration) {
                val summaryJson = StoreNative.nativeMigrateLegacy(handle)
                if (onMigrated != null && summaryJson.isNotEmpty()) {
                    onMigrated(JSONObject(summaryJson))
                }
            }
            return block(handle)
        } finally {
            StoreNative.nativeCloseStore(handle)
        }
    }
}

internal object CanonicalStateCodec {
    private val knownRootSettingsKeys = setOf(
        "settingsVersion", "film", "strength", "x3fMode", "exposure", "exposureMode",
        "highlights", "shadows", "contrast", "toneCurve", "saturation", "sharpening",
        "whiteBalanceMode", "customWb", "temperature", "tint", "masterRecipeID", "recipeID",
        "masterRecipeSettingsVersion", "chromaNoiseReduction", "displayChromaDenoise",
        "hsl", "toneControls", "tone", "waveletNoiseReduction", "denoise",
        "photoEffects", "effects", "lensCorrection", "lens", "geometry", "processing",
        "toneCurveConfig", "curve", "colorGrading", "atmosphere", "cameraCalibration",
        "pointColor", "selectiveColor", "bwMixer", "sharpenV2", "filmOptics",
        "opticalDiffusion", "filmEmulsion", "localMasks", "spotHeal",
        "hdr", "proRAWDecodeVersion", "sdrSnapshot", "rawDetail", "inputProfile",
    )

    private val allowedTier1ExtensionKeys: Map<String, Set<String>> = mapOf(
        "toneControls" to setOf("blackPoint", "whitePoint", "vibrance"),
        "atmosphere" to setOf("clarity", "dehaze", "texture"),
        "geometry" to setOf(
            "cropX", "cropY", "cropWidth", "cropHeight", "quarterTurns",
            "flipHorizontal", "flipVertical", "straightenDegrees",
            "perspectiveHorizontal", "perspectiveVertical",
        ),
        "lensCorrection" to setOf(
            "distortion", "tca", "vignetting", "autoCrop", "manual", "profileId",
            "focalLength", "cropFactor",
            "defringePurpleAmount", "defringePurpleHue", "defringeGreenAmount", "defringeGreenHue",
        ),
        "waveletNoiseReduction" to setOf("enabled", "luma", "chroma", "coarse"),
        "photoEffects" to setOf(
            "vignetteAmount", "vignetteMidpoint", "vignetteRoundness", "vignetteFeather",
            "vignetteHighlights", "grainAmount", "grainSize", "grainRoughness",
            "grainToneCurve", "grainFormatPreset",
        ),
    )

    private fun exposureModeToString(mode: Int): String = when (mode) {
        0 -> "scene"
        1 -> "preview"
        2 -> "sensor"
        else -> throw IllegalArgumentException("Unsupported exposureMode: $mode")
    }

    private fun exposureModeFromAny(raw: Any?): Int = when (raw) {
        is Number -> {
            val v = raw.toDouble()
            require(v == v.toInt().toDouble() && v.toInt() in 0..2) { "Unsupported exposureMode: $raw" }
            v.toInt()
        }
        is String -> when (raw) {
            "scene", "标准显影" -> 0
            "preview", "匹配内嵌预览" -> 1
            "sensor", "传感器基准" -> 2
            else -> throw IllegalArgumentException("Unsupported exposureMode: $raw")
        }
        else -> throw IllegalArgumentException("Missing exposureMode")
    }

    fun encodeRecordJson(settings: EditSettings, existingUnknownSlices: JSONObject? = null): String {
        val v3Encoded = StructuredSettingsCodec.encode(settings, "photo_edit")
        val v3Root = JSONObject(v3Encoded.removePrefix("v3:"))
        val v3Settings = v3Root.getJSONObject("settings")

        val filmId = v3Settings.getString("film")
        val recipeIdAny = v3Settings.opt("recipeID") ?: JSONObject.NULL
        val exposureModeInt = v3Settings.getInt("exposureMode")
        val customWb = v3Settings.getBoolean("customWb")
        val chroma = v3Settings.getInt("displayChromaDenoise")
        val packedHsl = v3Settings.getJSONArray("hsl")
        require(packedHsl.length() == 24)

        val hue = JSONArray()
        val sat = JSONArray()
        val lum = JSONArray()
        for (i in 0 until 8) hue.put(packedHsl.get(i))
        for (i in 8 until 16) sat.put(packedHsl.get(i))
        for (i in 16 until 24) lum.put(packedHsl.get(i))

        val canonicalSettings = JSONObject()
        canonicalSettings.put("settingsVersion", 2)
        canonicalSettings.put("strength", v3Settings.get("strength"))
        canonicalSettings.put("x3fMode", v3Settings.opt("x3fMode") ?: "legacy")
        canonicalSettings.put("exposure", v3Settings.get("exposure"))
        canonicalSettings.put("exposureMode", exposureModeToString(exposureModeInt))
        canonicalSettings.put("highlights", v3Settings.get("highlights"))
        canonicalSettings.put("shadows", v3Settings.get("shadows"))
        canonicalSettings.put("contrast", v3Settings.get("contrast"))
        canonicalSettings.put("toneCurve", v3Settings.get("toneCurve"))
        canonicalSettings.put("saturation", v3Settings.get("saturation"))
        canonicalSettings.put("sharpening", v3Settings.get("sharpening"))
        canonicalSettings.put("whiteBalanceMode", if (customWb) "custom" else "camera")
        canonicalSettings.put("temperature", v3Settings.get("temperature"))
        canonicalSettings.put("tint", v3Settings.get("tint"))
        canonicalSettings.put("chromaNoiseReduction", chroma)
        canonicalSettings.put("masterRecipeID", recipeIdAny)
        canonicalSettings.put("masterRecipeSettingsVersion", v3Settings.opt("masterRecipeSettingsVersion") ?: 3)
        canonicalSettings.put("hsl", JSONObject().put("hue", hue).put("saturation", sat).put("lightness", lum))
        canonicalSettings.put("toneControls", v3Settings.getJSONObject("tone"))
        canonicalSettings.put("waveletNoiseReduction", v3Settings.getJSONObject("denoise"))
        canonicalSettings.put("photoEffects", v3Settings.getJSONObject("effects"))
        canonicalSettings.put("lensCorrection", v3Settings.getJSONObject("lens"))
        canonicalSettings.put("geometry", v3Settings.getJSONObject("geometry"))
        canonicalSettings.put("processing", v3Settings.getJSONObject("processing"))
        canonicalSettings.put("toneCurveConfig", v3Settings.getJSONObject("curve"))
        if (v3Settings.has("colorGrading")) canonicalSettings.put("colorGrading", v3Settings.getJSONObject("colorGrading"))
        if (v3Settings.has("atmosphere")) canonicalSettings.put("atmosphere", v3Settings.getJSONObject("atmosphere"))
        if (v3Settings.has("cameraCalibration")) canonicalSettings.put("cameraCalibration", v3Settings.getJSONObject("cameraCalibration"))
        if (v3Settings.has("pointColor")) canonicalSettings.put("pointColor", v3Settings.getJSONObject("pointColor"))
        if (v3Settings.has("selectiveColor")) canonicalSettings.put("selectiveColor", v3Settings.getJSONObject("selectiveColor"))
        if (v3Settings.has("bwMixer")) canonicalSettings.put("bwMixer", v3Settings.getJSONObject("bwMixer"))
        if (v3Settings.has("sharpenV2")) canonicalSettings.put("sharpenV2", v3Settings.getJSONObject("sharpenV2"))
        if (v3Settings.has("filmOptics")) canonicalSettings.put("filmOptics", v3Settings.getJSONObject("filmOptics"))
        if (v3Settings.has("opticalDiffusion")) canonicalSettings.put("opticalDiffusion", v3Settings.getJSONObject("opticalDiffusion"))
        if (v3Settings.has("filmEmulsion")) canonicalSettings.put("filmEmulsion", v3Settings.getJSONObject("filmEmulsion"))
        if (v3Settings.has("localMasks")) canonicalSettings.put("localMasks", v3Settings.getJSONObject("localMasks"))
        if (v3Settings.has("spotHeal")) canonicalSettings.put("spotHeal", v3Settings.getJSONObject("spotHeal"))
        if (v3Settings.has("hdr")) canonicalSettings.put("hdr", v3Settings.getJSONObject("hdr"))
        if (v3Settings.has("sdrSnapshot")) canonicalSettings.put("sdrSnapshot", v3Settings.get("sdrSnapshot"))
        if (v3Settings.has("proRAWDecodeVersion")) canonicalSettings.put("proRAWDecodeVersion", v3Settings.get("proRAWDecodeVersion"))
        if (v3Settings.has("rawDetail")) canonicalSettings.put("rawDetail", v3Settings.getBoolean("rawDetail"))
        if (v3Settings.has("inputProfile")) canonicalSettings.put("inputProfile", v3Settings.getJSONObject("inputProfile"))

        val stateObj = JSONObject()
            .put("filmID", filmId)
            .put("masterRecipeID", recipeIdAny)
            .put("settings", canonicalSettings)

        val recordObj = JSONObject().put("state", stateObj)
        if (existingUnknownSlices != null && existingUnknownSlices.length() > 0) {
            recordObj.put("unknown_slices", existingUnknownSlices)
        }
        return recordObj.toString()
    }

    fun decodeStateJson(stateObj: JSONObject, tolerateTier1Unknowns: Boolean = true): EditSettings {
        val rawSettings = stateObj.optJSONObject("settings")
            ?: throw UnusableEditRecordException("Missing canonical settings object")

        val filmId = when {
            stateObj.has("filmID") && stateObj.get("filmID") is String -> stateObj.getString("filmID")
            rawSettings.has("film") && rawSettings.get("film") is String -> rawSettings.getString("film")
            else -> throw UnusableEditRecordException("Missing filmID")
        }
        val masterRecipeId = when {
            stateObj.has("masterRecipeID") -> stateObj.get("masterRecipeID")
            rawSettings.has("masterRecipeID") -> rawSettings.get("masterRecipeID")
            rawSettings.has("recipeID") -> rawSettings.get("recipeID")
            else -> JSONObject.NULL
        }

        val v3Settings = JSONObject()
        for (key in rawSettings.keys()) {
            if (tolerateTier1Unknowns && key !in knownRootSettingsKeys) {
                continue
            }
            v3Settings.put(key, rawSettings.get(key))
        }

        // Normalize canonical keys back to Android v3 JSON keys so StructuredSettingsCodec validates all fields & ranges.
        v3Settings.remove("settingsVersion")
        v3Settings.remove("film")
        v3Settings.put("film", filmId)
        v3Settings.remove("masterRecipeID")
        v3Settings.put("recipeID", masterRecipeId)

        if (v3Settings.has("exposureMode")) {
            v3Settings.put("exposureMode", exposureModeFromAny(v3Settings.get("exposureMode")))
        }
        if (v3Settings.has("whiteBalanceMode")) {
            val wb = v3Settings.remove("whiteBalanceMode")
            val customWb = when (wb) {
                "custom", "自定义", "temperature" -> true
                "camera", "拍摄时设置", "auto", "none", "relative" -> false
                is Boolean -> !wb
                else -> throw UnusableEditRecordException("Unsupported whiteBalanceMode: $wb")
            }
            v3Settings.put("customWb", customWb)
        }
        if (v3Settings.has("chromaNoiseReduction")) {
            v3Settings.put("displayChromaDenoise", v3Settings.remove("chromaNoiseReduction"))
        }

        val hslRaw = v3Settings.opt("hsl")
        if (hslRaw is JSONObject) {
            val hue = hslRaw.getJSONArray("hue")
            val sat = hslRaw.getJSONArray("saturation")
            val lum = hslRaw.getJSONArray("lightness")
            require(hue.length() == 8 && sat.length() == 8 && lum.length() == 8)
            val packed = JSONArray()
            for (i in 0 until 8) packed.put(hue.get(i))
            for (i in 0 until 8) packed.put(sat.get(i))
            for (i in 0 until 8) packed.put(lum.get(i))
            v3Settings.put("hsl", packed)
        }

        fun renameAndCleanTier1(canonicalKey: String, v3Key: String) {
            if (!v3Settings.has(canonicalKey)) return
            val obj = v3Settings.remove(canonicalKey)
            if (obj !is JSONObject) {
                v3Settings.put(v3Key, obj)
                return
            }
            val cleaned = if (tolerateTier1Unknowns) {
                val allowed = allowedTier1ExtensionKeys.getValue(canonicalKey)
                JSONObject().apply {
                    for (k in obj.keys()) {
                        if (k in allowed) put(k, obj.get(k))
                    }
                }
            } else {
                obj
            }
            v3Settings.put(v3Key, cleaned)
        }

        renameAndCleanTier1("toneControls", "tone")
        renameAndCleanTier1("waveletNoiseReduction", "denoise")
        renameAndCleanTier1("photoEffects", "effects")
        renameAndCleanTier1("lensCorrection", "lens")
        // Handle optional nested geometry / atmosphere when canonicalized
        if (v3Settings.has("geometry")) {
            val g = v3Settings.opt("geometry")
            if (g is JSONObject && tolerateTier1Unknowns) {
                val allowed = allowedTier1ExtensionKeys.getValue("geometry")
                v3Settings.put("geometry", JSONObject().apply {
                    for (k in g.keys()) if (k in allowed) put(k, g.get(k))
                })
            }
        }
        if (v3Settings.has("atmosphere")) {
            val a = v3Settings.opt("atmosphere")
            if (a is JSONObject && tolerateTier1Unknowns) {
                val allowed = allowedTier1ExtensionKeys.getValue("atmosphere")
                v3Settings.put("atmosphere", JSONObject().apply {
                    for (k in a.keys()) if (k in allowed) put(k, a.get(k))
                })
            }
        }
        if (v3Settings.has("toneCurveConfig")) {
            v3Settings.put("curve", v3Settings.remove("toneCurveConfig"))
        }

        // Fill canonical neutral defaults for optional legacy-omitted groups (e.g. 11/15/24-float CSV migrations).
        if (!v3Settings.has("hsl")) {
            v3Settings.put("hsl", JSONArray(List(24) { 0.0 }))
        }
        if (!v3Settings.has("tone")) {
            v3Settings.put("tone", JSONObject().put("blackPoint", 0.0).put("whitePoint", 0.0).put("vibrance", 0.0))
        }
        if (!v3Settings.has("denoise")) {
            v3Settings.put("denoise", JSONObject().put("enabled", false).put("luma", 0.0).put("chroma", 46.0).put("coarse", 50.0))
        }
        if (!v3Settings.has("effects")) {
            v3Settings.put("effects", JSONObject()
                .put("vignetteAmount", 0.0).put("vignetteMidpoint", 50.0).put("vignetteRoundness", 0.0)
                .put("vignetteFeather", 50.0).put("vignetteHighlights", 0.0)
                .put("grainAmount", 0.0).put("grainSize", 25.0).put("grainRoughness", 50.0))
        }
        if (!v3Settings.has("lens")) {
            v3Settings.put("lens", JSONObject()
                .put("distortion", false).put("tca", false).put("autoCrop", true)
                .put("manual", false).put("profileId", JSONObject.NULL))
        }
        if (!v3Settings.has("geometry")) {
            v3Settings.put("geometry", JSONObject()
                .put("cropX", 0.0).put("cropY", 0.0).put("cropWidth", 1.0).put("cropHeight", 1.0)
                .put("quarterTurns", 0).put("flipHorizontal", false).put("flipVertical", false)
                .put("straightenDegrees", 0.0).put("perspectiveHorizontal", 0.0).put("perspectiveVertical", 0.0))
        } else {
            val g = v3Settings.optJSONObject("geometry")
            if (g != null) {
                if (!g.has("perspectiveHorizontal")) g.put("perspectiveHorizontal", 0.0)
                if (!g.has("perspectiveVertical")) g.put("perspectiveVertical", 0.0)
            }
        }
        if (!v3Settings.has("recipeID")) {
            v3Settings.put("recipeID", JSONObject.NULL)
        }

        val root = JSONObject()
            .put("format", "photo_edit")
            .put("version", 3)
            .put("settings", v3Settings)
        return try {
            StructuredSettingsCodec.decode("v3:$root", "photo_edit")
        } catch (error: UnusableEditRecordException) {
            throw error
        } catch (error: Exception) {
            throw UnusableEditRecordException(error.message ?: "Unusable canonical edit state", error)
        }
    }
}
