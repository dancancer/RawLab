package com.rawlab.android.settings

import org.json.JSONArray
import org.json.JSONObject
import java.util.UUID

internal object LocalMaskConstants {
    const val MAX_LAYERS = 16
    const val MAX_COMPONENTS_PER_LAYER = 16
    const val MAX_BRUSH_STROKES_PER_COMPONENT = 128
    const val MAX_BRUSH_POINTS_PER_STROKE = 512
    const val MAX_TOTAL_BRUSH_POINTS = 32768
    const val MAX_CURVE_POINTS = 33
    const val MAX_ID_BYTES = 64
    const val MAX_NAME_BYTES = 128

    const val MAX_SPOT_ITEMS = 128
    const val MAX_SPOT_STROKE_POINTS = 256
    const val MAX_TOTAL_SPOT_STROKE_POINTS = 8192
}

internal fun sanitizeMaskLabel(raw: String): String =
    raw.filterNot { ch -> ch.code < 0x20 || ch.code == 0x7F }

private fun requireUtf8Bytes(value: String, minBytes: Int, maxBytes: Int, field: String) {
    require(value.none { ch -> ch.code < 0x20 || ch.code == 0x7F }) {
        "$field contains disallowed control characters"
    }
    val len = value.toByteArray(Charsets.UTF_8).size
    require(len in minBytes..maxBytes) { "$field UTF-8 length $len out of $minBytes..$maxBytes" }
}

private fun requireRange(value: Float, min: Float, max: Float, field: String) {
    require(value.isFinite() && value in min..max) { "$field=$value out of $min..$max" }
}

data class MaskPoint(
    val x: Float = 0.5f,
    val y: Float = 0.5f,
) {
    init {
        require(x.isFinite() && y.isFinite()) { "MaskPoint coordinates must be finite" }
    }

    fun canonicalZeros(): MaskPoint = copy(x = x.canonicalZero(), y = y.canonicalZero())
}

enum class MaskComponentKind(val wireValue: String, val tlvCode: Int) {
    LINEAR_GRADIENT("linear_gradient", 0),
    RADIAL_GRADIENT("radial_gradient", 1),
    BRUSH("brush", 2),
    LUMINANCE_RANGE("luminance_range", 3),
    COLOR_RANGE("color_range", 4),
    LOW_SAT_PROTECT("low_sat_protect", 5),
    RASTER("raster", 6);

    companion object {
        fun fromWire(value: String): MaskComponentKind = entries.firstOrNull { it.wireValue == value }
            ?: throw IllegalArgumentException("Unknown mask component kind: $value")
    }
}

enum class MaskBoolOp(val wireValue: String, val tlvCode: Int) {
    ADD("add", 0),
    SUBTRACT("subtract", 1),
    INTERSECT("intersect", 2);

    companion object {
        fun fromWire(value: String): MaskBoolOp = entries.firstOrNull { it.wireValue == value }
            ?: throw IllegalArgumentException("Unknown mask bool op: $value")
    }
}

data class LinearGradientMask(
    val start: MaskPoint = MaskPoint(0.25f, 0.25f),
    val end: MaskPoint = MaskPoint(0.75f, 0.75f),
    val feather: Float = 50f,
) {
    init {
        requireRange(start.x, -2f, 3f, "linear.start.x")
        requireRange(start.y, -2f, 3f, "linear.start.y")
        requireRange(end.x, -2f, 3f, "linear.end.x")
        requireRange(end.y, -2f, 3f, "linear.end.y")
        requireRange(feather, 0f, 100f, "linear.feather")
    }

    fun canonicalZeros(): LinearGradientMask = copy(
        start = start.canonicalZeros(),
        end = end.canonicalZeros(),
        feather = feather.canonicalZero(),
    )
}

data class RadialGradientMask(
    val center: MaskPoint = MaskPoint(0.5f, 0.5f),
    val radiusX: Float = 0.25f,
    val radiusY: Float = 0.25f,
    val rotationDeg: Float = 0f,
    val feather: Float = 50f,
    val midpoint: Float = 50f,
) {
    init {
        requireRange(center.x, -2f, 3f, "radial.center.x")
        requireRange(center.y, -2f, 3f, "radial.center.y")
        requireRange(radiusX, 0.0001f, 4f, "radial.radiusX")
        requireRange(radiusY, 0.0001f, 4f, "radial.radiusY")
        requireRange(rotationDeg, -180f, 180f, "radial.rotationDeg")
        requireRange(feather, 0f, 100f, "radial.feather")
        requireRange(midpoint, 0f, 100f, "radial.midpoint")
    }

    fun canonicalZeros(): RadialGradientMask = copy(
        center = center.canonicalZeros(),
        radiusX = radiusX.canonicalZero(),
        radiusY = radiusY.canonicalZero(),
        rotationDeg = rotationDeg.canonicalZero(),
        feather = feather.canonicalZero(),
        midpoint = midpoint.canonicalZero(),
    )
}

data class BrushStroke(
    val radius: Float = 0.05f,
    val feather: Float = 50f,
    val flow: Float = 100f,
    val density: Float = 100f,
    val autoMask: Boolean = false,
    val erase: Boolean = false,
    val points: List<MaskPoint>,
) {
    init {
        requireRange(radius, 0.0005f, 0.5f, "brush.stroke.radius")
        requireRange(feather, 0f, 100f, "brush.stroke.feather")
        requireRange(flow, 0f, 100f, "brush.stroke.flow")
        requireRange(density, 0f, 100f, "brush.stroke.density")
        require(points.size in 1..LocalMaskConstants.MAX_BRUSH_POINTS_PER_STROKE) {
            "BrushStroke point count ${points.size} out of 1..${LocalMaskConstants.MAX_BRUSH_POINTS_PER_STROKE}"
        }
        for (pt in points) {
            requireRange(pt.x, -1f, 2f, "brush.point.x")
            requireRange(pt.y, -1f, 2f, "brush.point.y")
        }
    }

    fun canonicalZeros(): BrushStroke = copy(
        radius = radius.canonicalZero(),
        feather = feather.canonicalZero(),
        flow = flow.canonicalZero(),
        density = density.canonicalZero(),
        points = points.map { it.canonicalZeros() },
    )
}

data class BrushMask(
    val strokes: List<BrushStroke> = emptyList(),
) {
    init {
        require(strokes.size <= LocalMaskConstants.MAX_BRUSH_STROKES_PER_COMPONENT) {
            "Brush strokes ${strokes.size} exceeds ${LocalMaskConstants.MAX_BRUSH_STROKES_PER_COMPONENT}"
        }
        val total = strokes.sumOf { it.points.size }
        require(total <= LocalMaskConstants.MAX_TOTAL_BRUSH_POINTS) {
            "Brush points $total exceeds ${LocalMaskConstants.MAX_TOTAL_BRUSH_POINTS}"
        }
    }

    fun canonicalZeros(): BrushMask = copy(strokes = strokes.map { it.canonicalZeros() })
}

data class LuminanceRangeMask(
    val low: Float = 0f,
    val high: Float = 1f,
    val lowFeather: Float = 0.1f,
    val highFeather: Float = 0.1f,
) {
    init {
        requireRange(low, 0f, 1f, "luminance_range.low")
        requireRange(high, 0f, 1f, "luminance_range.high")
        require(low <= high) { "luminance_range.low ($low) > high ($high)" }
        requireRange(lowFeather, 0f, 1f, "luminance_range.lowFeather")
        requireRange(highFeather, 0f, 1f, "luminance_range.highFeather")
    }

    fun canonicalZeros(): LuminanceRangeMask = copy(
        low = low.canonicalZero(),
        high = high.canonicalZero(),
        lowFeather = lowFeather.canonicalZero(),
        highFeather = highFeather.canonicalZero(),
    )
}

data class ColorRangeMask(
    val srcHue: Float = 0f,
    val srcSaturation: Float = 0.5f,
    val srcLuminance: Float = 0.5f,
    val range: Float = 50f,
    val hueRange: Float = 50f,
    val satRange: Float = 50f,
    val lumRange: Float = 50f,
) {
    init {
        require(srcHue.isFinite() && srcHue >= 0f && srcHue < 360f) { "color_range.srcHue=$srcHue out of [0,360)" }
        requireRange(srcSaturation, 0f, 1f, "color_range.srcSaturation")
        requireRange(srcLuminance, 0f, 1f, "color_range.srcLuminance")
        requireRange(range, 0f, 100f, "color_range.range")
        requireRange(hueRange, 0f, 100f, "color_range.hueRange")
        requireRange(satRange, 0f, 100f, "color_range.satRange")
        requireRange(lumRange, 0f, 100f, "color_range.lumRange")
    }

    fun canonicalZeros(): ColorRangeMask = copy(
        srcHue = srcHue.canonicalZero(),
        srcSaturation = srcSaturation.canonicalZero(),
        srcLuminance = srcLuminance.canonicalZero(),
        range = range.canonicalZero(),
        hueRange = hueRange.canonicalZero(),
        satRange = satRange.canonicalZero(),
        lumRange = lumRange.canonicalZero(),
    )
}

data class LowSatProtectMask(
    val threshold: Float = 0.15f,
    val feather: Float = 0.15f,
    val strength: Float = 100f,
) {
    init {
        requireRange(threshold, 0f, 1f, "low_sat_protect.threshold")
        requireRange(feather, 0f, 1f, "low_sat_protect.feather")
        requireRange(strength, 0f, 100f, "low_sat_protect.strength")
    }

    fun canonicalZeros(): LowSatProtectMask = copy(
        threshold = threshold.canonicalZero(),
        feather = feather.canonicalZero(),
        strength = strength.canonicalZero(),
    )
}

data class LocalMaskComponent(
    val id: String = newMaskComponentId(),
    val kind: MaskComponentKind,
    val op: MaskBoolOp = MaskBoolOp.ADD,
    val enabled: Boolean = true,
    val inverted: Boolean = false,
    val opacity: Float = 100f,
    val linear: LinearGradientMask = LinearGradientMask(),
    val radial: RadialGradientMask = RadialGradientMask(),
    val brush: BrushMask = BrushMask(),
    val luminanceRange: LuminanceRangeMask = LuminanceRangeMask(),
    val colorRange: ColorRangeMask = ColorRangeMask(),
    val lowSatProtect: LowSatProtectMask = LowSatProtectMask(),
    val raster: RasterMask? = null,
) {
    init {
        requireUtf8Bytes(id, 1, LocalMaskConstants.MAX_ID_BYTES, "component.id")
        requireRange(opacity, 0f, 100f, "component.opacity")
        require((kind == MaskComponentKind.RASTER) == (raster != null)) { "Only raster components carry raster data" }
    }

    fun canonicalZeros(): LocalMaskComponent = copy(
        opacity = opacity.canonicalZero(),
        linear = linear.canonicalZeros(),
        radial = radial.canonicalZeros(),
        brush = brush.canonicalZeros(),
        luminanceRange = luminanceRange.canonicalZeros(),
        colorRange = colorRange.canonicalZeros(),
        lowSatProtect = lowSatProtect.canonicalZeros(),
    )
}

data class LocalMaskToneCurve(
    val mode: ToneCurveMode = ToneCurveMode.LEGACY,
    val points: List<ToneCurvePoint> = emptyList(),
) {
    val cleanPoints: List<ToneCurvePoint> = if (mode == ToneCurveMode.LEGACY) emptyList() else {
        points.map { ToneCurvePoint(it.x.canonicalZero(), it.y.canonicalZero()) }
    }

    init {
        if (mode == ToneCurveMode.LEGACY) {
            require(points.isEmpty()) { "Legacy local mask tone curve must have no points" }
        } else {
            require(points.size in 2..LocalMaskConstants.MAX_CURVE_POINTS) {
                "Local mask custom curve point count ${points.size} out of 2..${LocalMaskConstants.MAX_CURVE_POINTS}"
            }
            require(points.all { it.x.isFinite() && it.y.isFinite() && it.x in 0.0..1.0 && it.y in 0.0..1.0 }) {
                "Local mask curve points out of [0,1]"
            }
            require(points.zipWithNext().all { (a, b) -> a.x < b.x && a.y <= b.y }) {
                "Local mask curve points must have strictly increasing x and non-decreasing y"
            }
        }
    }

    val isDefault: Boolean get() = mode == ToneCurveMode.LEGACY

    val isIdentity: Boolean
        get() = isDefault || (cleanPoints.size == 2 &&
            cleanPoints.first() == ToneCurvePoint(0.0, 0.0) &&
            cleanPoints.last() == ToneCurvePoint(1.0, 1.0))

    fun asShape(): ToneCurveShape = if (mode == ToneCurveMode.LEGACY) ToneCurveShape.identity else ToneCurveShape(ToneCurveMode.CUSTOM, cleanPoints)

    fun canonicalZeros(): LocalMaskToneCurve = copy(points = cleanPoints)

    companion object {
        val IDENTITY_CUSTOM = LocalMaskToneCurve(
            ToneCurveMode.CUSTOM,
            listOf(ToneCurvePoint(0.0, 0.0), ToneCurvePoint(1.0, 1.0)),
        )

        fun fromShape(shape: ToneCurveShape): LocalMaskToneCurve = if (shape.mode == ToneCurveMode.LEGACY || shape.isIdentity) {
            LocalMaskToneCurve()
        } else {
            LocalMaskToneCurve(ToneCurveMode.CUSTOM, shape.points)
        }
    }
}

data class LocalMaskAdjustments(
    val exposureEv: Float = 0f,
    val contrast: Float = 0f,
    val highlights: Float = 0f,
    val shadows: Float = 0f,
    val blackPoint: Float = 0f,
    val whitePoint: Float = 0f,
    val temperature: Float = 0f,
    val tint: Float = 0f,
    val toneCurve: LocalMaskToneCurve = LocalMaskToneCurve(),
    val saturation: Float = 0f,
    val hueShift: Float = 0f,
    val texture: Float = 0f,
    val clarity: Float = 0f,
    val dehaze: Float = 0f,
    val sharpening: Float = 0f,
    val denoise: Float = 0f,
) {
    init {
        requireRange(exposureEv, -4f, 4f, "adj.exposure_ev")
        requireRange(contrast, -1f, 1f, "adj.contrast")
        requireRange(highlights, -1f, 1f, "adj.highlights")
        requireRange(shadows, -1f, 1f, "adj.shadows")
        requireRange(blackPoint, -1f, 1f, "adj.black_point")
        requireRange(whitePoint, -1f, 1f, "adj.white_point")
        requireRange(temperature, -100f, 100f, "adj.temperature")
        requireRange(tint, -100f, 100f, "adj.tint")
        requireRange(saturation, -1f, 1f, "adj.saturation")
        requireRange(hueShift, -180f, 180f, "adj.hue_shift")
        requireRange(texture, -1f, 1f, "adj.texture")
        requireRange(clarity, -1f, 1f, "adj.clarity")
        requireRange(dehaze, -1f, 1f, "adj.dehaze")
        requireRange(sharpening, -1f, 1f, "adj.sharpening")
        requireRange(denoise, 0f, 1f, "adj.denoise")
    }

    val isDefault: Boolean
        get() = exposureEv == 0f && contrast == 0f && highlights == 0f && shadows == 0f &&
            blackPoint == 0f && whitePoint == 0f && temperature == 0f && tint == 0f &&
            toneCurve.isDefault && saturation == 0f && hueShift == 0f && texture == 0f &&
            clarity == 0f && dehaze == 0f && sharpening == 0f && denoise == 0f

    fun canonicalZeros(): LocalMaskAdjustments = copy(
        exposureEv = exposureEv.canonicalZero(),
        contrast = contrast.canonicalZero(),
        highlights = highlights.canonicalZero(),
        shadows = shadows.canonicalZero(),
        blackPoint = blackPoint.canonicalZero(),
        whitePoint = whitePoint.canonicalZero(),
        temperature = temperature.canonicalZero(),
        tint = tint.canonicalZero(),
        toneCurve = toneCurve.canonicalZeros(),
        saturation = saturation.canonicalZero(),
        hueShift = hueShift.canonicalZero(),
        texture = texture.canonicalZero(),
        clarity = clarity.canonicalZero(),
        dehaze = dehaze.canonicalZero(),
        sharpening = sharpening.canonicalZero(),
        denoise = denoise.canonicalZero(),
    )
}

data class LocalMaskLayer(
    val id: String = newMaskLayerId(),
    val name: String = "Mask",
    val enabled: Boolean = true,
    val inverted: Boolean = false,
    val amount: Float = 100f,
    val components: List<LocalMaskComponent> = emptyList(),
    val adjustments: LocalMaskAdjustments = LocalMaskAdjustments(),
) {
    init {
        requireUtf8Bytes(id, 1, LocalMaskConstants.MAX_ID_BYTES, "layer.id")
        requireUtf8Bytes(name, 0, LocalMaskConstants.MAX_NAME_BYTES, "layer.name")
        requireRange(amount, 0f, 100f, "layer.amount")
        require(components.size <= LocalMaskConstants.MAX_COMPONENTS_PER_LAYER) {
            "Layer components ${components.size} exceeds ${LocalMaskConstants.MAX_COMPONENTS_PER_LAYER}"
        }
    }

    fun canonicalZeros(): LocalMaskLayer = copy(
        amount = amount.canonicalZero(),
        components = components.map { it.canonicalZeros() },
        adjustments = adjustments.canonicalZeros(),
    )
}

data class LocalMaskStackSettings(
    val layers: List<LocalMaskLayer> = emptyList(),
) {
    val totalBrushPoints: Int = layers.sumOf { layer ->
        layer.components.sumOf { comp ->
            if (comp.kind == MaskComponentKind.BRUSH) comp.brush.strokes.sumOf { it.points.size } else 0
        }
    }

    init {
        require(layers.size <= LocalMaskConstants.MAX_LAYERS) {
            "Local mask layers ${layers.size} exceeds ${LocalMaskConstants.MAX_LAYERS}"
        }
        require(totalBrushPoints <= LocalMaskConstants.MAX_TOTAL_BRUSH_POINTS) {
            "Total brush points $totalBrushPoints exceeds ${LocalMaskConstants.MAX_TOTAL_BRUSH_POINTS}"
        }
        requireRasterBudget(layers)
    }

    val isDefault: Boolean get() = layers.isEmpty()

    fun canonicalZeros(): LocalMaskStackSettings = copy(layers = layers.map { it.canonicalZeros() })
}

enum class SpotHealMode(val wireValue: String, val tlvCode: Int) {
    HEAL("heal", 0),
    CLONE("clone", 1);

    companion object {
        fun fromWire(value: String): SpotHealMode = entries.firstOrNull { it.wireValue == value }
            ?: throw IllegalArgumentException("Unknown spot heal mode: $value")
    }
}

enum class SpotHealShape(val wireValue: String, val tlvCode: Int) {
    CIRCLE("circle", 0),
    STROKE("stroke", 1);

    companion object {
        fun fromWire(value: String): SpotHealShape = entries.firstOrNull { it.wireValue == value }
            ?: throw IllegalArgumentException("Unknown spot heal shape: $value")
    }
}

enum class SpotHealSourceMode(val wireValue: String, val tlvCode: Int) {
    AUTO("auto", 0),
    MANUAL("manual", 1);

    companion object {
        fun fromWire(value: String): SpotHealSourceMode = entries.firstOrNull { it.wireValue == value }
            ?: throw IllegalArgumentException("Unknown spot heal sourceMode: $value")
    }
}

data class SpotHealItem(
    val id: String = newSpotHealId(),
    val mode: SpotHealMode = SpotHealMode.HEAL,
    val shape: SpotHealShape = SpotHealShape.CIRCLE,
    val sourceMode: SpotHealSourceMode = SpotHealSourceMode.AUTO,
    val enabled: Boolean = true,
    val radius: Float = 0.03f,
    val feather: Float = 50f,
    val opacity: Float = 100f,
    val target: MaskPoint = MaskPoint(0.5f, 0.5f),
    val source: MaskPoint? = null,
    val points: List<MaskPoint> = emptyList(),
) {
    init {
        requireUtf8Bytes(id, 1, LocalMaskConstants.MAX_ID_BYTES, "spot.id")
        requireRange(radius, 0.0005f, 0.25f, "spot.radius")
        requireRange(feather, 0f, 100f, "spot.feather")
        requireRange(opacity, 0f, 100f, "spot.opacity")
        requireRange(target.x, 0f, 1f, "spot.target.x")
        requireRange(target.y, 0f, 1f, "spot.target.y")
        if (sourceMode == SpotHealSourceMode.MANUAL) {
            val s = requireNotNull(source) { "Manual spot heal requires source point" }
            requireRange(s.x, 0f, 1f, "spot.source.x")
            requireRange(s.y, 0f, 1f, "spot.source.y")
        } else {
            require(source == null) { "Auto spot heal must have null source" }
        }
        if (shape == SpotHealShape.CIRCLE) {
            require(points.isEmpty()) { "Circle spot heal must have empty points" }
        } else {
            require(points.size in 2..LocalMaskConstants.MAX_SPOT_STROKE_POINTS) {
                "Stroke spot heal point count ${points.size} out of 2..${LocalMaskConstants.MAX_SPOT_STROKE_POINTS}"
            }
            for (pt in points) {
                requireRange(pt.x, 0f, 1f, "spot.point.x")
                requireRange(pt.y, 0f, 1f, "spot.point.y")
            }
        }
    }

    fun canonicalZeros(): SpotHealItem = copy(
        radius = radius.canonicalZero(),
        feather = feather.canonicalZero(),
        opacity = opacity.canonicalZero(),
        target = target.canonicalZeros(),
        source = source?.canonicalZeros(),
        points = points.map { it.canonicalZeros() },
    )
}

data class SpotHealSettings(
    val items: List<SpotHealItem> = emptyList(),
) {
    init {
        require(items.size <= LocalMaskConstants.MAX_SPOT_ITEMS) {
            "Spot heal items ${items.size} exceeds ${LocalMaskConstants.MAX_SPOT_ITEMS}"
        }
        val totalPts = items.sumOf { if (it.shape == SpotHealShape.STROKE) it.points.size else 0 }
        require(totalPts <= LocalMaskConstants.MAX_TOTAL_SPOT_STROKE_POINTS) {
            "Total spot heal stroke points $totalPts exceeds ${LocalMaskConstants.MAX_TOTAL_SPOT_STROKE_POINTS}"
        }
    }

    val isDefault: Boolean get() = items.isEmpty()

    fun canonicalZeros(): SpotHealSettings = copy(items = items.map { it.canonicalZeros() })
}

internal fun newMaskLayerId(): String = "mask-" + UUID.randomUUID().toString().replace("-", "").take(16)
internal fun newMaskComponentId(): String = "comp-" + UUID.randomUUID().toString().replace("-", "").take(16)
internal fun newSpotHealId(): String = "spot-" + UUID.randomUUID().toString().replace("-", "").take(16)

internal fun decimateMaskPoints(raw: List<MaskPoint>, maxPoints: Int): List<MaskPoint> {
    if (raw.size <= maxPoints) return raw
    if (maxPoints <= 1) return raw.take(1)
    if (maxPoints == 2) return listOf(raw.first(), raw.last())
    val out = ArrayList<MaskPoint>(maxPoints)
    val lastIdx = raw.lastIndex
    for (i in 0 until maxPoints) {
        val idx = ((i.toLong() * lastIdx) / (maxPoints - 1)).toInt().coerceIn(0, lastIdx)
        out.add(raw[idx])
    }
    out[0] = raw.first()
    out[out.lastIndex] = raw.last()
    return out
}

internal object LocalMaskSpotHealJson {
    private val LAYER_KEYS = setOf("id", "name", "enabled", "inverted", "amount", "components", "adjustments")
    private val COMP_KEYS = setOf(
        "id", "kind", "op", "enabled", "inverted", "opacity",
        "linear", "radial", "brush", "luminance_range", "color_range", "low_sat_protect", "raster",
    )
    private val ADJ_KEYS = setOf(
        "exposure_ev", "contrast", "highlights", "shadows", "black_point", "white_point",
        "temperature", "tint", "tone_curve", "saturation", "hue_shift", "texture",
        "clarity", "dehaze", "sharpening", "denoise",
    )
    private val SPOT_ITEM_KEYS = setOf(
        "id", "mode", "shape", "source_mode", "enabled", "radius", "feather", "opacity",
        "target", "source", "points",
    )

    private fun ptJson(p: MaskPoint): JSONObject = JSONObject()
        .put("x", p.x.toDouble())
        .put("y", p.y.toDouble())

    private fun decodePt(raw: Any?): MaskPoint {
        val obj = raw as? JSONObject ?: throw IllegalArgumentException("Expected point object {x, y}")
        requireKnownKeys(obj, setOf("x", "y"), "point")
        require(obj.has("x") && obj.has("y")) { "Point object must contain x and y" }
        val x = num(obj.get("x"))
        val y = num(obj.get("y"))
        return MaskPoint(x, y)
    }

    private fun optId(obj: JSONObject, key: String, fallback: () -> String): String {
        if (!obj.has(key) || obj.isNull(key)) return fallback()
        val v = obj.opt(key)
        require(v is String) { "Expected string for $key" }
        return v.ifBlank { fallback() }
    }

    private fun num(raw: Any?): Float {
        require(raw is Number && raw.toDouble().isFinite()) { "Expected finite number" }
        return raw.toFloat().canonicalZero().also { require(it.isFinite()) }
    }

    private fun dbl(raw: Any?): Double {
        require(raw is Number && raw.toDouble().isFinite()) { "Expected finite double" }
        return raw.toDouble().canonicalZero()
    }

    private fun bool(obj: JSONObject, key: String, default: Boolean? = null): Boolean {
        if (!obj.has(key)) return default ?: throw IllegalArgumentException("Missing boolean key: $key")
        val v = obj.get(key)
        require(v is Boolean) { "Expected boolean for $key" }
        return v
    }

    private fun str(obj: JSONObject, key: String): String {
        val v = obj.opt(key)
        require(v is String) { "Expected string for $key" }
        return v
    }

    private fun requireKnownKeys(obj: JSONObject, allowed: Set<String>, label: String) {
        val keys = obj.keys().asSequence().toSet()
        require(allowed.containsAll(keys)) { "Unknown key in $label: ${keys - allowed}" }
    }

    fun encodeLocalMasksJson(stack: LocalMaskStackSettings): JSONObject {
        val clean = stack.canonicalZeros()
        val layersArr = JSONArray()
        for (layer in clean.layers) {
            val compsArr = JSONArray()
            for (c in layer.components) {
                val cObj = JSONObject()
                    .put("id", c.id)
                    .put("kind", c.kind.wireValue)
                    .put("op", c.op.wireValue)
                    .put("enabled", c.enabled)
                    .put("inverted", c.inverted)
                    .put("opacity", c.opacity.toDouble())
                when (c.kind) {
                    MaskComponentKind.LINEAR_GRADIENT -> cObj.put(
                        "linear",
                        JSONObject()
                            .put("start", ptJson(c.linear.start))
                            .put("end", ptJson(c.linear.end))
                            .put("feather", c.linear.feather.toDouble()),
                    )
                    MaskComponentKind.RADIAL_GRADIENT -> cObj.put(
                        "radial",
                        JSONObject()
                            .put("center", ptJson(c.radial.center))
                            .put("radius_x", c.radial.radiusX.toDouble().coerceAtLeast(0.0001))
                            .put("radius_y", c.radial.radiusY.toDouble().coerceAtLeast(0.0001))
                            .put("rotation_deg", c.radial.rotationDeg.toDouble())
                            .put("feather", c.radial.feather.toDouble())
                            .put("midpoint", c.radial.midpoint.toDouble()),
                    )
                    MaskComponentKind.BRUSH -> cObj.put(
                        "brush",
                        JSONObject().put(
                            "strokes",
                            JSONArray().apply {
                                for (s in c.brush.strokes) {
                                    put(
                                        JSONObject()
                                            .put("radius", s.radius.toDouble())
                                            .put("feather", s.feather.toDouble())
                                            .put("flow", s.flow.toDouble())
                                            .put("density", s.density.toDouble())
                                            .put("auto_mask", s.autoMask)
                                            .put("erase", s.erase)
                                            .put("points", JSONArray().apply { s.points.forEach { put(ptJson(it)) } }),
                                    )
                                }
                            },
                        ),
                    )
                    MaskComponentKind.LUMINANCE_RANGE -> cObj.put(
                        "luminance_range",
                        JSONObject()
                            .put("low", c.luminanceRange.low.toDouble())
                            .put("high", c.luminanceRange.high.toDouble())
                            .put("low_feather", c.luminanceRange.lowFeather.toDouble())
                            .put("high_feather", c.luminanceRange.highFeather.toDouble()),
                    )
                    MaskComponentKind.COLOR_RANGE -> cObj.put(
                        "color_range",
                        JSONObject()
                            .put("src_hue", c.colorRange.srcHue.toDouble())
                            .put("src_saturation", c.colorRange.srcSaturation.toDouble())
                            .put("src_luminance", c.colorRange.srcLuminance.toDouble())
                            .put("range", c.colorRange.range.toDouble())
                            .put("hue_range", c.colorRange.hueRange.toDouble())
                            .put("sat_range", c.colorRange.satRange.toDouble())
                            .put("lum_range", c.colorRange.lumRange.toDouble()),
                    )
                    MaskComponentKind.LOW_SAT_PROTECT -> cObj.put(
                        "low_sat_protect",
                        JSONObject()
                            .put("threshold", c.lowSatProtect.threshold.toDouble())
                            .put("feather", c.lowSatProtect.feather.toDouble())
                            .put("strength", c.lowSatProtect.strength.toDouble()),
                    )
                    MaskComponentKind.RASTER -> cObj.put("raster", requireNotNull(c.raster).toJson())
                }
                compsArr.put(cObj)
            }
            val adj = layer.adjustments
            val curvePts = JSONArray()
            for (pt in adj.toneCurve.cleanPoints) {
                curvePts.put(JSONArray().put(pt.x).put(pt.y))
            }
            val adjObj = JSONObject()
                .put("exposure_ev", adj.exposureEv.toDouble())
                .put("contrast", adj.contrast.toDouble())
                .put("highlights", adj.highlights.toDouble())
                .put("shadows", adj.shadows.toDouble())
                .put("black_point", adj.blackPoint.toDouble())
                .put("white_point", adj.whitePoint.toDouble())
                .put("temperature", adj.temperature.toDouble())
                .put("tint", adj.tint.toDouble())
                .put(
                    "tone_curve",
                    JSONObject()
                        .put("mode", adj.toneCurve.mode.id)
                        .put("points", curvePts),
                )
                .put("saturation", adj.saturation.toDouble())
                .put("hue_shift", adj.hueShift.toDouble())
                .put("texture", adj.texture.toDouble())
                .put("clarity", adj.clarity.toDouble())
                .put("dehaze", adj.dehaze.toDouble())
                .put("sharpening", adj.sharpening.toDouble())
                .put("denoise", adj.denoise.toDouble())
            layersArr.put(
                JSONObject()
                    .put("id", layer.id)
                    .put("name", layer.name)
                    .put("enabled", layer.enabled)
                    .put("inverted", layer.inverted)
                    .put("amount", layer.amount.toDouble())
                    .put("components", compsArr)
                    .put("adjustments", adjObj),
            )
        }
        return JSONObject().put("layers", layersArr)
    }

    fun decodeLocalMasksJson(obj: JSONObject): LocalMaskStackSettings {
        requireKnownKeys(obj, setOf("layers"), "local_masks")
        val arr = obj.optJSONArray("layers") ?: return LocalMaskStackSettings()
        val layers = (0 until arr.length()).map { i ->
            val lObj = arr.getJSONObject(i)
            requireKnownKeys(lObj, LAYER_KEYS, "local_masks.layer")
            val compsArr = lObj.optJSONArray("components") ?: JSONArray()
            val comps = (0 until compsArr.length()).map { j ->
                val cObj = compsArr.getJSONObject(j)
                requireKnownKeys(cObj, COMP_KEYS, "local_masks.component")
                val kind = MaskComponentKind.fromWire(str(cObj, "kind"))
                val op = if (cObj.has("op")) MaskBoolOp.fromWire(str(cObj, "op")) else MaskBoolOp.ADD
                val enabled = bool(cObj, "enabled", true)
                val inverted = bool(cObj, "inverted", false)
                val opacity = if (cObj.has("opacity")) num(cObj.get("opacity")) else 100f
                var linear = LinearGradientMask()
                var radial = RadialGradientMask()
                var brush = BrushMask()
                var lumRange = LuminanceRangeMask()
                var colorRange = ColorRangeMask()
                var lowSat = LowSatProtectMask()
                var raster: RasterMask? = null
                when (kind) {
                    MaskComponentKind.LINEAR_GRADIENT -> {
                        val sub = cObj.getJSONObject("linear")
                        requireKnownKeys(sub, setOf("start", "end", "feather"), "linear")
                        linear = LinearGradientMask(
                            start = decodePt(sub.get("start")),
                            end = decodePt(sub.get("end")),
                            feather = if (sub.has("feather")) num(sub.get("feather")) else 50f,
                        )
                    }
                    MaskComponentKind.RADIAL_GRADIENT -> {
                        val sub = cObj.getJSONObject("radial")
                        requireKnownKeys(sub, setOf("center", "radius_x", "radius_y", "rotation_deg", "feather", "midpoint"), "radial")
                        radial = RadialGradientMask(
                            center = decodePt(sub.get("center")),
                            radiusX = num(sub.get("radius_x")),
                            radiusY = num(sub.get("radius_y")),
                            rotationDeg = if (sub.has("rotation_deg")) num(sub.get("rotation_deg")) else 0f,
                            feather = if (sub.has("feather")) num(sub.get("feather")) else 50f,
                            midpoint = if (sub.has("midpoint")) num(sub.get("midpoint")) else 50f,
                        )
                    }
                    MaskComponentKind.BRUSH -> {
                        val sub = cObj.getJSONObject("brush")
                        requireKnownKeys(sub, setOf("strokes"), "brush")
                        val strokesArr = sub.getJSONArray("strokes")
                        val strokes = (0 until strokesArr.length()).map { k ->
                            val sObj = strokesArr.getJSONObject(k)
                            requireKnownKeys(sObj, setOf("radius", "feather", "flow", "density", "auto_mask", "erase", "points"), "brush.stroke")
                            val ptsArr = sObj.getJSONArray("points")
                            BrushStroke(
                                radius = num(sObj.get("radius")),
                                feather = if (sObj.has("feather")) num(sObj.get("feather")) else 50f,
                                flow = if (sObj.has("flow")) num(sObj.get("flow")) else 100f,
                                density = if (sObj.has("density")) num(sObj.get("density")) else 100f,
                                autoMask = bool(sObj, "auto_mask", false),
                                erase = bool(sObj, "erase", false),
                                points = (0 until ptsArr.length()).map { p -> decodePt(ptsArr.get(p)) },
                            )
                        }
                        brush = BrushMask(strokes)
                    }
                    MaskComponentKind.LUMINANCE_RANGE -> {
                        val sub = cObj.getJSONObject("luminance_range")
                        requireKnownKeys(sub, setOf("low", "high", "low_feather", "high_feather"), "luminance_range")
                        lumRange = LuminanceRangeMask(
                            low = num(sub.get("low")),
                            high = num(sub.get("high")),
                            lowFeather = if (sub.has("low_feather")) num(sub.get("low_feather")) else 0.1f,
                            highFeather = if (sub.has("high_feather")) num(sub.get("high_feather")) else 0.1f,
                        )
                    }
                    MaskComponentKind.COLOR_RANGE -> {
                        val sub = cObj.getJSONObject("color_range")
                        requireKnownKeys(
                            sub,
                            setOf("src_hue", "src_saturation", "src_luminance", "range", "hue_range", "sat_range", "lum_range"),
                            "color_range",
                        )
                        colorRange = ColorRangeMask(
                            srcHue = num(sub.get("src_hue")),
                            srcSaturation = num(sub.get("src_saturation")),
                            srcLuminance = num(sub.get("src_luminance")),
                            range = if (sub.has("range")) num(sub.get("range")) else 50f,
                            hueRange = if (sub.has("hue_range")) num(sub.get("hue_range")) else 50f,
                            satRange = if (sub.has("sat_range")) num(sub.get("sat_range")) else 50f,
                            lumRange = if (sub.has("lum_range")) num(sub.get("lum_range")) else 50f,
                        )
                    }
                    MaskComponentKind.LOW_SAT_PROTECT -> {
                        val sub = cObj.getJSONObject("low_sat_protect")
                        requireKnownKeys(sub, setOf("threshold", "feather", "strength"), "low_sat_protect")
                        lowSat = LowSatProtectMask(
                            threshold = if (sub.has("threshold")) num(sub.get("threshold")) else 0.15f,
                            feather = if (sub.has("feather")) num(sub.get("feather")) else 0.15f,
                            strength = if (sub.has("strength")) num(sub.get("strength")) else 100f,
                        )
                    }
                    MaskComponentKind.RASTER -> raster = RasterMask.fromJson(cObj.getJSONObject("raster"))
                }
                LocalMaskComponent(
                    id = optId(cObj, "id", ::newMaskComponentId),
                    kind = kind,
                    op = op,
                    enabled = enabled,
                    inverted = inverted,
                    opacity = opacity,
                    linear = linear,
                    radial = radial,
                    brush = brush,
                    luminanceRange = lumRange,
                    colorRange = colorRange,
                    lowSatProtect = lowSat,
                    raster = raster,
                )
            }
            val adjObj = lObj.optJSONObject("adjustments") ?: JSONObject()
            requireKnownKeys(adjObj, ADJ_KEYS, "local_masks.adjustments")
            val curve = if (adjObj.has("tone_curve")) {
                val tc = adjObj.getJSONObject("tone_curve")
                requireKnownKeys(tc, setOf("mode", "points"), "local_masks.tone_curve")
                val modeStr = str(tc, "mode")
                val mode = ToneCurveMode.entries.firstOrNull { it.id == modeStr }
                    ?: throw IllegalArgumentException("Unknown local mask curve mode: $modeStr")
                val ptsArr = tc.optJSONArray("points") ?: JSONArray()
                val pts = if (mode == ToneCurveMode.LEGACY) emptyList() else (0 until ptsArr.length()).map { idx ->
                    val pair = ptsArr.getJSONArray(idx)
                    require(pair.length() == 2)
                    ToneCurvePoint(dbl(pair.get(0)), dbl(pair.get(1)))
                }
                LocalMaskToneCurve(mode, pts)
            } else {
                LocalMaskToneCurve()
            }
            val adj = LocalMaskAdjustments(
                exposureEv = if (adjObj.has("exposure_ev")) num(adjObj.get("exposure_ev")) else 0f,
                contrast = if (adjObj.has("contrast")) num(adjObj.get("contrast")) else 0f,
                highlights = if (adjObj.has("highlights")) num(adjObj.get("highlights")) else 0f,
                shadows = if (adjObj.has("shadows")) num(adjObj.get("shadows")) else 0f,
                blackPoint = if (adjObj.has("black_point")) num(adjObj.get("black_point")) else 0f,
                whitePoint = if (adjObj.has("white_point")) num(adjObj.get("white_point")) else 0f,
                temperature = if (adjObj.has("temperature")) num(adjObj.get("temperature")) else 0f,
                tint = if (adjObj.has("tint")) num(adjObj.get("tint")) else 0f,
                toneCurve = curve,
                saturation = if (adjObj.has("saturation")) num(adjObj.get("saturation")) else 0f,
                hueShift = if (adjObj.has("hue_shift")) num(adjObj.get("hue_shift")) else 0f,
                texture = if (adjObj.has("texture")) num(adjObj.get("texture")) else 0f,
                clarity = if (adjObj.has("clarity")) num(adjObj.get("clarity")) else 0f,
                dehaze = if (adjObj.has("dehaze")) num(adjObj.get("dehaze")) else 0f,
                sharpening = if (adjObj.has("sharpening")) num(adjObj.get("sharpening")) else 0f,
                denoise = if (adjObj.has("denoise")) num(adjObj.get("denoise")) else 0f,
            )
            LocalMaskLayer(
                id = optId(lObj, "id", ::newMaskLayerId),
                name = if (lObj.has("name") && !lObj.isNull("name")) str(lObj, "name") else "Mask",
                enabled = bool(lObj, "enabled", true),
                inverted = bool(lObj, "inverted", false),
                amount = if (lObj.has("amount")) num(lObj.get("amount")) else 100f,
                components = comps,
                adjustments = adj,
            )
        }
        return LocalMaskStackSettings(layers).canonicalZeros()
    }

    fun encodeSpotHealJson(spotHeal: SpotHealSettings): JSONObject {
        val clean = spotHeal.canonicalZeros()
        val itemsArr = JSONArray()
        for (item in clean.items) {
            val obj = JSONObject()
                .put("id", item.id)
                .put("mode", item.mode.wireValue)
                .put("shape", item.shape.wireValue)
                .put("source_mode", item.sourceMode.wireValue)
                .put("enabled", item.enabled)
                .put("radius", item.radius.toDouble())
                .put("feather", item.feather.toDouble())
                .put("opacity", item.opacity.toDouble())
                .put("target", ptJson(item.target))
                .put("source", if (item.sourceMode == SpotHealSourceMode.MANUAL && item.source != null) ptJson(item.source) else JSONObject.NULL)
                .put(
                    "points",
                    if (item.shape == SpotHealShape.STROKE) {
                        JSONArray().apply { item.points.forEach { put(ptJson(it)) } }
                    } else {
                        JSONObject.NULL
                    },
                )
            itemsArr.put(obj)
        }
        return JSONObject().put("items", itemsArr)
    }

    fun decodeSpotHealJson(obj: JSONObject): SpotHealSettings {
        requireKnownKeys(obj, setOf("items"), "spot_heal")
        val arr = obj.optJSONArray("items") ?: return SpotHealSettings()
        val items = (0 until arr.length()).map { i ->
            val itemObj = arr.getJSONObject(i)
            requireKnownKeys(itemObj, SPOT_ITEM_KEYS, "spot_heal.item")
            val mode = SpotHealMode.fromWire(str(itemObj, "mode"))
            val shape = SpotHealShape.fromWire(str(itemObj, "shape"))
            val sourceMode = SpotHealSourceMode.fromWire(str(itemObj, "source_mode"))
            val enabled = bool(itemObj, "enabled", true)
            val radius = num(itemObj.get("radius"))
            val feather = if (itemObj.has("feather")) num(itemObj.get("feather")) else 50f
            val opacity = if (itemObj.has("opacity")) num(itemObj.get("opacity")) else 100f
            val target = decodePt(itemObj.get("target"))
            val source = if (itemObj.has("source") && !itemObj.isNull("source")) decodePt(itemObj.get("source")) else null
            val points = if (itemObj.has("points") && !itemObj.isNull("points")) {
                val ptsArr = itemObj.getJSONArray("points")
                (0 until ptsArr.length()).map { k -> decodePt(ptsArr.get(k)) }
            } else {
                emptyList()
            }
            SpotHealItem(
                id = optId(itemObj, "id", ::newSpotHealId),
                mode = mode,
                shape = shape,
                sourceMode = sourceMode,
                enabled = enabled,
                radius = radius,
                feather = feather,
                opacity = opacity,
                target = target,
                source = source,
                points = points,
            )
        }
        return SpotHealSettings(items).canonicalZeros()
    }
}
