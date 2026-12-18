package com.rawlab.android.engine

import org.json.JSONObject
import kotlin.math.abs

data class AnalogHighlightRecoverySettings(
    val enabled: Boolean = false,
    val radius: Double = 8.0,
    val saturation: Double = 2.0,
    val clipStart: Double = 0.95,
)

data class OpticalDiffusionSettings(
    val enabled: Boolean = false,
    val family: String = "Shadow-Retaining Mist",
    val preset: String = "Light 1/4",
    val intensity: Double = 1.0,
    val focalMm: Double? = null,
    val edgeMode: String = "mirrored",
    val edgeGain: Double = 1.0,
    val highlightBoostEv: Double = 0.0,
    val highlightRecovery: AnalogHighlightRecoverySettings = AnalogHighlightRecoverySettings(),
) {
    fun isDefault(existingJson: String? = null): Boolean {
        if (enabled || family != DEFAULT.family || preset != DEFAULT.preset ||
            !sameDouble(intensity, DEFAULT.intensity) || focalMm != null ||
            edgeMode != DEFAULT.edgeMode || !sameDouble(edgeGain, DEFAULT.edgeGain) ||
            !sameDouble(highlightBoostEv, DEFAULT.highlightBoostEv) ||
            highlightRecovery.enabled ||
            !sameDouble(highlightRecovery.radius, DEFAULT.highlightRecovery.radius) ||
            !sameDouble(highlightRecovery.saturation, DEFAULT.highlightRecovery.saturation) ||
            !sameDouble(highlightRecovery.clipStart, DEFAULT.highlightRecovery.clipStart)
        ) {
            return false
        }
        return !hasUnknownDiffusionKeys(existingJson)
    }

    fun toNormalizedJson(existingJson: String? = null): String? =
        if (isDefault(existingJson)) null else toJson(existingJson)

    fun toJson(existingJson: String? = null): String {
        val obj = parseObjectOrEmpty(existingJson)
        obj.put("enabled", enabled)
        obj.put("family", family)
        obj.put("preset", preset)
        obj.put("intensity", intensity.coerceIn(0.0, 3.0))
        if (focalMm != null && focalMm.isFinite()) {
            obj.put("focal_mm", focalMm.coerceIn(12.0, 300.0))
        } else {
            obj.remove("focal_mm")
        }
        obj.put("edge_mode", if (edgeMode in VALID_EDGE_MODES) edgeMode else "mirrored")
        obj.put("edge_gain", edgeGain.coerceIn(0.0, 3.0))
        obj.put("highlight_boost_ev", highlightBoostEv.coerceIn(0.0, 4.0))

        val hr = obj.optJSONObject("highlight_recovery") ?: JSONObject()
        hr.put("enabled", highlightRecovery.enabled)
        hr.put("radius", highlightRecovery.radius.coerceIn(1.0, 32.0))
        hr.put("saturation", highlightRecovery.saturation.coerceIn(0.0, 3.0))
        hr.put("clip_start", highlightRecovery.clipStart.coerceIn(0.5, 8.0))
        obj.put("highlight_recovery", hr)
        return obj.toString()
    }

    companion object {
        val DEFAULT = OpticalDiffusionSettings()
        private val VALID_EDGE_MODES = setOf("mirrored", "repeated", "vignette")

        fun fromJson(raw: String?): OpticalDiffusionSettings {
            if (raw.isNullOrBlank()) return DEFAULT
            val obj = try { JSONObject(raw) } catch (_: Exception) { return DEFAULT }
            val focal = if (obj.has("focal_mm") && !obj.isNull("focal_mm")) {
                val v = obj.optDouble("focal_mm", Double.NaN)
                if (v.isFinite() && v > 1.0) v.coerceIn(12.0, 300.0) else null
            } else null
            val edge = obj.optString("edge_mode", "mirrored").takeIf { it in VALID_EDGE_MODES } ?: "mirrored"
            val hrObj = obj.optJSONObject("highlight_recovery")
            val hr = if (hrObj != null) {
                AnalogHighlightRecoverySettings(
                    enabled = hrObj.optBoolean("enabled", false),
                    radius = hrObj.optDouble("radius", 8.0).let { if (it.isFinite()) it.coerceIn(1.0, 32.0) else 8.0 },
                    saturation = hrObj.optDouble("saturation", 2.0).let { if (it.isFinite()) it.coerceIn(0.0, 3.0) else 2.0 },
                    clipStart = hrObj.optDouble("clip_start", 0.95).let { if (it.isFinite()) it.coerceIn(0.5, 8.0) else 0.95 },
                )
            } else AnalogHighlightRecoverySettings()

            return OpticalDiffusionSettings(
                enabled = obj.optBoolean("enabled", false),
                family = obj.optString("family", "Shadow-Retaining Mist").ifEmpty { "Shadow-Retaining Mist" },
                preset = obj.optString("preset", "Light 1/4").ifEmpty { "Light 1/4" },
                intensity = obj.optDouble("intensity", 1.0).let { if (it.isFinite()) it.coerceIn(0.0, 3.0) else 1.0 },
                focalMm = focal,
                edgeMode = edge,
                edgeGain = obj.optDouble("edge_gain", 1.0).let { if (it.isFinite()) it.coerceIn(0.0, 3.0) else 1.0 },
                highlightBoostEv = obj.optDouble("highlight_boost_ev", 0.0).let { if (it.isFinite()) it.coerceIn(0.0, 4.0) else 0.0 },
                highlightRecovery = hr,
            )
        }
    }
}

data class AnalogHalationSettings(
    val enabled: Boolean = false,
    val amount: Double = 0.65,
    val thresholdEv: Double = 1.6,
    val radiusScale: Double = 1.0,
    val amberRatio: Double = 0.26,
)

data class AnalogGrainSettings(
    val enabled: Boolean = false,
    val amount: Double = 1.0,
    val iso: Double = 0.0,
    val chromaCoupling: Double? = null,
    val exposureCoupling: Double = 1.0,
    val seed: Long? = null,
)

data class AnalogLabSettings(
    val vibrance: Double = 0.0,
    val density: Double = 0.0,
    val separation: Double = 0.0,
)

data class AnalogAcutanceSettings(
    val enabled: Boolean = false,
    val amount: Double = 0.25,
    val radius: Double = 1.5,
    val ringing: Double = 0.25,
)

data class AnalogNegativeScanSettings(
    val redNm: Double = 650.0,
    val greenNm: Double = 545.0,
    val blueNm: Double = 450.0,
    val bandwidthNm: Double = 40.0,
    val autoWb: String = "off",
    val exposureEv: Double = 0.0,
    val contrast: Double = 1.0,
    val cyan: Double = 0.0,
    val magenta: Double = 0.0,
    val yellow: Double = 0.0,
) {
    val isDefault: Boolean
        get() = sameDouble(redNm, DEFAULT.redNm) &&
            sameDouble(greenNm, DEFAULT.greenNm) &&
            sameDouble(blueNm, DEFAULT.blueNm) &&
            sameDouble(bandwidthNm, DEFAULT.bandwidthNm) &&
            autoWb == DEFAULT.autoWb &&
            sameDouble(exposureEv, DEFAULT.exposureEv) &&
            sameDouble(contrast, DEFAULT.contrast) &&
            sameDouble(cyan, DEFAULT.cyan) &&
            sameDouble(magenta, DEFAULT.magenta) &&
            sameDouble(yellow, DEFAULT.yellow)

    companion object {
        val DEFAULT = AnalogNegativeScanSettings()
    }
}

data class FilmEmulsionSettings(
    val enabled: Boolean = false,
    val stock: String = "Portra 160",
    val printProfile: String = "auto",
    val format: String = "35mm",
    val strength: Double = 1.0,
    val exposureEv: Double = 0.0,
    val halation: AnalogHalationSettings = AnalogHalationSettings(),
    val grain: AnalogGrainSettings = AnalogGrainSettings(),
    val lab: AnalogLabSettings = AnalogLabSettings(),
    val acutance: AnalogAcutanceSettings = AnalogAcutanceSettings(),
    val outputMode: String = "print",
    val negativeScan: AnalogNegativeScanSettings = AnalogNegativeScanSettings(),
) {
    val usesNegativeScan: Boolean
        get() = outputMode == "negative_scan" || !negativeScan.isDefault

    val usesProAdvanced: Boolean
        get() = abs(lab.vibrance) > 1e-4 || abs(lab.density) > 1e-4 ||
            abs(lab.separation) > 1e-4 || (acutance.enabled && acutance.amount > 1e-4)

    fun isDefault(existingJson: String? = null): Boolean {
        if (enabled || stock != DEFAULT.stock || printProfile != DEFAULT.printProfile ||
            format != DEFAULT.format || !sameDouble(strength, DEFAULT.strength) ||
            !sameDouble(exposureEv, DEFAULT.exposureEv) ||
            halation.enabled ||
            !sameDouble(halation.amount, DEFAULT.halation.amount) ||
            !sameDouble(halation.thresholdEv, DEFAULT.halation.thresholdEv) ||
            !sameDouble(halation.radiusScale, DEFAULT.halation.radiusScale) ||
            !sameDouble(halation.amberRatio, DEFAULT.halation.amberRatio) ||
            grain.enabled ||
            !sameDouble(grain.amount, DEFAULT.grain.amount) ||
            !sameDouble(grain.iso, DEFAULT.grain.iso) ||
            grain.chromaCoupling != null ||
            !sameDouble(grain.exposureCoupling, DEFAULT.grain.exposureCoupling) ||
            grain.seed != null ||
            !sameDouble(lab.vibrance, DEFAULT.lab.vibrance) ||
            !sameDouble(lab.density, DEFAULT.lab.density) ||
            !sameDouble(lab.separation, DEFAULT.lab.separation) ||
            acutance.enabled ||
            !sameDouble(acutance.amount, DEFAULT.acutance.amount) ||
            !sameDouble(acutance.radius, DEFAULT.acutance.radius) ||
            !sameDouble(acutance.ringing, DEFAULT.acutance.ringing) ||
            usesNegativeScan
        ) {
            return false
        }
        return !hasUnknownFilmKeys(existingJson)
    }

    fun toNormalizedJson(existingJson: String? = null): String? =
        if (isDefault(existingJson)) null else toJson(existingJson)

    fun toJson(existingJson: String? = null): String {
        val obj = parseObjectOrEmpty(existingJson)
        obj.put("enabled", enabled)
        obj.put("stock", stock)
        obj.put("print_profile", printProfile)
        obj.put("format", if (format in VALID_FORMATS) format else "35mm")
        obj.put("strength", strength.coerceIn(0.0, 1.0))
        obj.put("exposure_ev", exposureEv.coerceIn(-4.0, 4.0))

        val ho = obj.optJSONObject("halation") ?: JSONObject()
        ho.put("enabled", halation.enabled)
        ho.put("amount", halation.amount.coerceIn(0.0, 2.5))
        ho.put("threshold_ev", halation.thresholdEv.coerceIn(-1.0, 5.0))
        ho.put("radius_scale", halation.radiusScale.coerceIn(0.25, 4.0))
        ho.put("amber_ratio", halation.amberRatio.coerceIn(0.0, 1.0))
        obj.put("halation", ho)

        val go = obj.optJSONObject("grain") ?: JSONObject()
        go.put("enabled", grain.enabled)
        go.put("amount", grain.amount.coerceIn(0.0, 2.5))
        go.put("iso", grain.iso.coerceIn(0.0, 6400.0))
        if (grain.chromaCoupling != null && grain.chromaCoupling.isFinite()) {
            go.put("chroma_coupling", grain.chromaCoupling.coerceIn(0.0, 1.0))
        } else {
            go.remove("chroma_coupling")
        }
        go.put("exposure_coupling", grain.exposureCoupling.coerceIn(0.0, 2.0))
        if (grain.seed != null) go.put("seed", grain.seed)
        obj.put("grain", go)

        val lo = obj.optJSONObject("lab") ?: JSONObject()
        lo.put("vibrance", lab.vibrance.coerceIn(-1.0, 1.0))
        lo.put("density", lab.density.coerceIn(-1.0, 1.0))
        lo.put("separation", lab.separation.coerceIn(-1.0, 1.0))
        obj.put("lab", lo)

        val ao = obj.optJSONObject("acutance") ?: JSONObject()
        ao.put("enabled", acutance.enabled)
        ao.put("amount", acutance.amount.coerceIn(0.0, 1.5))
        ao.put("radius", acutance.radius.coerceIn(0.4, 6.0))
        ao.put("ringing", acutance.ringing.coerceIn(0.0, 1.0))
        obj.put("acutance", ao)

        if (usesNegativeScan) {
            obj.put("output_mode", if (outputMode in VALID_OUTPUT_MODES) outputMode else "print")
            if (!negativeScan.isDefault) {
                val nso = obj.optJSONObject("negative_scan") ?: JSONObject()
                nso.put("red_nm", negativeScan.redNm.coerceIn(590.0, 700.0))
                nso.put("green_nm", negativeScan.greenNm.coerceIn(500.0, 590.0))
                nso.put("blue_nm", negativeScan.blueNm.coerceIn(410.0, 495.0))
                nso.put("bandwidth_nm", negativeScan.bandwidthNm.coerceIn(10.0, 100.0))
                nso.put("auto_wb", if (negativeScan.autoWb in VALID_SCAN_AUTOWB_MODES) negativeScan.autoWb else "off")
                nso.put("exposure_ev", negativeScan.exposureEv.coerceIn(-4.0, 4.0))
                nso.put("contrast", negativeScan.contrast.coerceIn(0.5, 2.0))
                nso.put("cyan", negativeScan.cyan.coerceIn(-1.0, 1.0))
                nso.put("magenta", negativeScan.magenta.coerceIn(-1.0, 1.0))
                nso.put("yellow", negativeScan.yellow.coerceIn(-1.0, 1.0))
                obj.put("negative_scan", nso)
            } else {
                obj.remove("negative_scan")
            }
        } else {
            obj.remove("output_mode")
            obj.remove("negative_scan")
        }

        return obj.toString()
    }

    companion object {
        val DEFAULT = FilmEmulsionSettings()
        val STANDARD_FORMATS = listOf("8mm", "16mm", "35mm", "120", "65mm")
        val VALID_FORMATS = setOf("8mm", "16mm", "35mm", "135", "120", "645", "65mm", "6x7", "4x5")
        val VALID_OUTPUT_MODES = setOf("print", "negative_scan")
        val VALID_SCAN_AUTOWB_MODES = setOf("off", "smaller_cast")

        fun fromJson(raw: String?): FilmEmulsionSettings {
            if (raw.isNullOrBlank()) return DEFAULT
            val obj = try { JSONObject(raw) } catch (_: Exception) { return DEFAULT }
            val fmt = obj.optString("format", "35mm").takeIf { it in VALID_FORMATS } ?: "35mm"
            val outputMode = obj.optString("output_mode", "print").takeIf { it in VALID_OUTPUT_MODES } ?: "print"
            val ho = obj.optJSONObject("halation")
            val hal = if (ho != null) {
                AnalogHalationSettings(
                    enabled = ho.optBoolean("enabled", false),
                    amount = ho.optDouble("amount", 0.65).let { if (it.isFinite()) it.coerceIn(0.0, 2.5) else 0.65 },
                    thresholdEv = ho.optDouble("threshold_ev", 1.6).let { if (it.isFinite()) it.coerceIn(-1.0, 5.0) else 1.6 },
                    radiusScale = ho.optDouble("radius_scale", 1.0).let { if (it.isFinite()) it.coerceIn(0.25, 4.0) else 1.0 },
                    amberRatio = ho.optDouble("amber_ratio", 0.26).let { if (it.isFinite()) it.coerceIn(0.0, 1.0) else 0.26 },
                )
            } else AnalogHalationSettings()

            val go = obj.optJSONObject("grain")
            val grain = if (go != null) {
                val chroma = if (go.has("chroma_coupling") && !go.isNull("chroma_coupling")) {
                    go.optDouble("chroma_coupling", Double.NaN).takeIf { it.isFinite() }?.coerceIn(0.0, 1.0)
                } else null
                val seed = if (go.has("seed") && !go.isNull("seed")) go.optLong("seed", -1L).takeIf { it in 0L..0xFFFFFFFFL } else null
                AnalogGrainSettings(
                    enabled = go.optBoolean("enabled", false),
                    amount = go.optDouble("amount", 1.0).let { if (it.isFinite()) it.coerceIn(0.0, 2.5) else 1.0 },
                    iso = go.optDouble("iso", 0.0).let { if (it.isFinite()) it.coerceIn(0.0, 6400.0) else 0.0 },
                    chromaCoupling = chroma,
                    exposureCoupling = go.optDouble("exposure_coupling", 1.0).let { if (it.isFinite()) it.coerceIn(0.0, 2.0) else 1.0 },
                    seed = seed,
                )
            } else AnalogGrainSettings()

            val lo = obj.optJSONObject("lab")
            val lab = if (lo != null) {
                AnalogLabSettings(
                    vibrance = lo.optDouble("vibrance", 0.0).let { if (it.isFinite()) it.coerceIn(-1.0, 1.0) else 0.0 },
                    density = lo.optDouble("density", 0.0).let { if (it.isFinite()) it.coerceIn(-1.0, 1.0) else 0.0 },
                    separation = lo.optDouble("separation", 0.0).let { if (it.isFinite()) it.coerceIn(-1.0, 1.0) else 0.0 },
                )
            } else AnalogLabSettings()

            val ao = obj.optJSONObject("acutance")
            val ac = if (ao != null) {
                AnalogAcutanceSettings(
                    enabled = ao.optBoolean("enabled", false),
                    amount = ao.optDouble("amount", 0.25).let { if (it.isFinite()) it.coerceIn(0.0, 1.5) else 0.25 },
                    radius = ao.optDouble("radius", 1.5).let { if (it.isFinite()) it.coerceIn(0.4, 6.0) else 1.5 },
                    ringing = ao.optDouble("ringing", 0.25).let { if (it.isFinite()) it.coerceIn(0.0, 1.0) else 0.25 },
                )
            } else AnalogAcutanceSettings()

            val nso = obj.optJSONObject("negative_scan")
            val ns = if (nso != null) {
                AnalogNegativeScanSettings(
                    redNm = nso.optDouble("red_nm", 650.0).let { if (it.isFinite()) it.coerceIn(590.0, 700.0) else 650.0 },
                    greenNm = nso.optDouble("green_nm", 545.0).let { if (it.isFinite()) it.coerceIn(500.0, 590.0) else 545.0 },
                    blueNm = nso.optDouble("blue_nm", 450.0).let { if (it.isFinite()) it.coerceIn(410.0, 495.0) else 450.0 },
                    bandwidthNm = nso.optDouble("bandwidth_nm", 40.0).let { if (it.isFinite()) it.coerceIn(10.0, 100.0) else 40.0 },
                    autoWb = nso.optString("auto_wb", "off").takeIf { it in VALID_SCAN_AUTOWB_MODES } ?: "off",
                    exposureEv = nso.optDouble("exposure_ev", 0.0).let { if (it.isFinite()) it.coerceIn(-4.0, 4.0) else 0.0 },
                    contrast = nso.optDouble("contrast", 1.0).let { if (it.isFinite()) it.coerceIn(0.5, 2.0) else 1.0 },
                    cyan = nso.optDouble("cyan", 0.0).let { if (it.isFinite()) it.coerceIn(-1.0, 1.0) else 0.0 },
                    magenta = nso.optDouble("magenta", 0.0).let { if (it.isFinite()) it.coerceIn(-1.0, 1.0) else 0.0 },
                    yellow = nso.optDouble("yellow", 0.0).let { if (it.isFinite()) it.coerceIn(-1.0, 1.0) else 0.0 },
                )
            } else AnalogNegativeScanSettings()

            return FilmEmulsionSettings(
                enabled = obj.optBoolean("enabled", false),
                stock = obj.optString("stock", "Portra 160").ifEmpty { "Portra 160" },
                printProfile = obj.optString("print_profile", "auto").ifEmpty { "auto" },
                format = fmt,
                strength = obj.optDouble("strength", 1.0).let { if (it.isFinite()) it.coerceIn(0.0, 1.0) else 1.0 },
                exposureEv = obj.optDouble("exposure_ev", 0.0).let { if (it.isFinite()) it.coerceIn(-4.0, 4.0) else 0.0 },
                halation = hal,
                grain = grain,
                lab = lab,
                acutance = ac,
                outputMode = outputMode,
                negativeScan = ns,
            )
        }
    }
}

private fun sameDouble(a: Double, b: Double): Boolean = abs(a - b) <= 1e-9

private val KNOWN_DIFFUSION_ROOT_KEYS = setOf(
    "enabled", "family", "preset", "intensity", "focal_mm",
    "edge_mode", "edge_gain", "highlight_boost_ev", "highlight_recovery",
)
private val KNOWN_DIFFUSION_HR_KEYS = setOf("enabled", "radius", "saturation", "clip_start")

private val KNOWN_FILM_ROOT_KEYS = setOf(
    "enabled", "stock", "print_profile", "format", "strength", "exposure_ev",
    "halation", "grain", "lab", "acutance", "output_mode", "negative_scan",
)
private val KNOWN_FILM_HALATION_KEYS = setOf("enabled", "amount", "threshold_ev", "radius_scale", "amber_ratio")
private val KNOWN_FILM_GRAIN_KEYS = setOf("enabled", "amount", "iso", "chroma_coupling", "exposure_coupling", "seed")
private val KNOWN_FILM_LAB_KEYS = setOf("vibrance", "density", "separation")
private val KNOWN_FILM_ACUTANCE_KEYS = setOf("enabled", "amount", "radius", "ringing")
private val KNOWN_FILM_NEG_SCAN_KEYS = setOf(
    "red_nm", "green_nm", "blue_nm", "bandwidth_nm",
    "auto_wb", "exposure_ev", "contrast", "cyan", "magenta", "yellow",
)

private fun JSONObject.hasKeyOutside(allowed: Set<String>): Boolean {
    val iter = keys()
    while (iter.hasNext()) {
        if (iter.next() !in allowed) return true
    }
    return false
}

private fun hasUnknownDiffusionKeys(raw: String?): Boolean {
    if (raw.isNullOrBlank()) return false
    val obj = try { JSONObject(raw) } catch (_: Exception) { return false }
    if (obj.hasKeyOutside(KNOWN_DIFFUSION_ROOT_KEYS)) return true
    val hr = obj.optJSONObject("highlight_recovery")
    return hr != null && hr.hasKeyOutside(KNOWN_DIFFUSION_HR_KEYS)
}

private fun hasUnknownFilmKeys(raw: String?): Boolean {
    if (raw.isNullOrBlank()) return false
    val obj = try { JSONObject(raw) } catch (_: Exception) { return false }
    if (obj.hasKeyOutside(KNOWN_FILM_ROOT_KEYS)) return true
    if (obj.optJSONObject("halation")?.hasKeyOutside(KNOWN_FILM_HALATION_KEYS) == true) return true
    if (obj.optJSONObject("grain")?.hasKeyOutside(KNOWN_FILM_GRAIN_KEYS) == true) return true
    if (obj.optJSONObject("lab")?.hasKeyOutside(KNOWN_FILM_LAB_KEYS) == true) return true
    if (obj.optJSONObject("acutance")?.hasKeyOutside(KNOWN_FILM_ACUTANCE_KEYS) == true) return true
    if (obj.optJSONObject("negative_scan")?.hasKeyOutside(KNOWN_FILM_NEG_SCAN_KEYS) == true) return true
    return false
}

private fun parseObjectOrEmpty(raw: String?): JSONObject {
    if (raw.isNullOrBlank()) return JSONObject()
    return try { JSONObject(raw) } catch (_: Exception) { JSONObject() }
}

data class AnalogDiffusionCatalogItem(
    val family: String,
    val preset: String,
    val scales: Int,
    val tier: String,
) {
    val isFree: Boolean get() = tier.equals("free", ignoreCase = true)
}

data class AnalogStockCatalogItem(
    val name: String,
    val system: String,
    val defaultPrint: String,
    val monochrome: Boolean,
    val reversal: Boolean,
    val nativeIso: Double,
    val grainFactor: Double,
    val tier: String,
    val displayName: String = name,
    val unbackedHalation: Boolean = false,
    val halationDefaultAmount: Double = 0.65,
    val halationDefaultAmber: Double = 0.26,
) {
    val isFree: Boolean get() = tier.equals("free", ignoreCase = true)
}

data class AnalogCatalog(
    val diffusion: List<AnalogDiffusionCatalogItem>,
    val stocks: List<AnalogStockCatalogItem>,
    val prints: List<String>,
    val formats: List<String>,
) {
    val diffusionFamilies: List<String> by lazy { diffusion.map { it.family }.distinct() }
    fun presetsForFamily(family: String): List<AnalogDiffusionCatalogItem> = diffusion.filter { it.family == family }
    fun findDiffusion(family: String, preset: String): AnalogDiffusionCatalogItem? =
        diffusion.firstOrNull { it.family == family && it.preset == preset }
    fun findStock(name: String): AnalogStockCatalogItem? = stocks.firstOrNull { it.name == name }
}
