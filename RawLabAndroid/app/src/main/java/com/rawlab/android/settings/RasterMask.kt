package com.rawlab.android.settings

import org.json.JSONArray
import org.json.JSONObject

/** 蒙版盖住照片的哪一块：未裁切、已转正的源图坐标，左上原点。 */
data class RasterMaskRect(val x0: Double, val y0: Double, val x1: Double, val y1: Double) {
    val edges: List<Double> get() = listOf(x0, y0, x1, y1)

    init {
        // lutools 用单精度计算，所以宽高也按单精度检查。
        require(
            edges.all { it in 0.0..1.0 } && x1.toFloat() - x0.toFloat() >= MIN_SIDE && y1.toFloat() - y0.toFloat() >= MIN_SIDE,
        ) { "raster.rect $edges is not a rectangle within 0..1" }
    }

    companion object {
        const val MIN_SIDE = 1f / 65_536
        val WHOLE = RasterMaskRect(0.0, 0.0, 1.0, 1.0)
    }
}

/**
 * 冻结的栅格蒙版（Edit JSON v28，zlib-r8）。[data] 是不透明的 base64 文本：客户端只检查上限和字符集，
 * 解压、长度核对与规范性由 lutools 负责。坐标为未裁切、已转正的源图。
 */
data class RasterMask(
    val width: Int,
    val height: Int,
    val data: String,
    val source: String? = null,
    /** 渲染时柔化选区边缘；[data] 始终是羽化前的蒙版。 */
    val feather: Float = 0f,
    /** [data] 盖住的范围，之外都没选中。 */
    val rect: RasterMaskRect = RasterMaskRect.WHOLE,
) {
    init {
        require(width in 1..MAX_SIDE && height in 1..MAX_SIDE) { "raster size ${width}x$height out of 1..$MAX_SIDE" }
        require(data.length in 4..MAX_DATA_CHARS && data.length % 4 == 0) { "raster.data length ${data.length} is invalid" }
        val body = data.length - data.takeLast(2).count { it == '=' }
        require((0 until body).all { isBase64(data[it]) }) { "raster.data is not base64" }
        require(feather in 0f..MAX_FEATHER) { "raster.feather $feather out of 0..$MAX_FEATHER" }
        require(source == null || (source.length <= MAX_SOURCE_BYTES && source.all { it.code in 0x20..0x7E })) {
            "raster.source must be printable ASCII up to $MAX_SOURCE_BYTES bytes"
        }
    }

    // 数据可达 256 KB，不进入日志和异常文本。
    override fun toString(): String = "RasterMask(${width}x$height, ${data.length} chars, source=$source, feather=$feather, rect=${rect.edges})"

    fun toJson(): JSONObject = JSONObject()
        .put("width", width)
        .put("height", height)
        .put("encoding", ENCODING)
        .put("data", data)
        .apply {
            source?.let { put("source", it) }
            if (feather != 0f) put("feather", feather.toDouble())
            if (rect != RasterMaskRect.WHOLE) put("rect", JSONArray(rect.edges))
        }

    companion object {
        const val ENCODING = "zlib-r8"
        const val MAX_SIDE = 2048
        const val MAX_DATA_CHARS = 262_144
        const val MAX_SOURCE_BYTES = 64
        const val MAX_FEATHER = 100f
        const val MAX_STACK_DATA_CHARS = 655_360
        const val MAX_STACK_PIXELS = 8_388_608L
        private val KEYS = setOf("width", "height", "encoding", "data", "source", "feather", "rect")

        private fun isBase64(ch: Char) = ch in 'A'..'Z' || ch in 'a'..'z' || ch in '0'..'9' || ch == '+' || ch == '/'

        private fun rect(value: Any?): RasterMaskRect {
            require(value is JSONArray && value.length() == 4) { "Expected four numbers for raster.rect" }
            fun edge(index: Int): Double {
                val number = value.opt(index)
                require(number is Number) { "Expected number in raster.rect" }
                return number.toDouble()
            }
            return RasterMaskRect(edge(0), edge(1), edge(2), edge(3))
        }

        fun fromJson(obj: JSONObject): RasterMask {
            val keys = obj.keys().asSequence().toSet()
            require(KEYS.containsAll(keys)) { "Unknown key in raster: ${keys - KEYS}" }
            require(obj.opt("encoding") == ENCODING) { "Unsupported raster encoding" }
            fun side(key: String): Int {
                val value = (obj.opt(key) as? Number)?.toDouble()
                require(value != null && value in 1.0..MAX_SIDE.toDouble() && value % 1.0 == 0.0) { "raster.$key is invalid" }
                return value.toInt()
            }
            val data = obj.opt("data")
            require(data is String) { "Expected string for raster.data" }
            val source = obj.opt("source")
            require(source == null || source is String) { "Expected string for raster.source" }
            val feather = obj.opt("feather")
            require(feather == null || feather is Number) { "Expected number for raster.feather" }
            return RasterMask(
                side("width"), side("height"), data, source as String?, (feather as Number?)?.toFloat() ?: 0f,
                if (obj.has("rect")) rect(obj.opt("rect")) else RasterMaskRect.WHOLE,
            )
        }
    }
}

internal data class RasterMaskBudget(val pixels: Long, val characters: Int)

internal val LocalMaskStackSettings.hasRaster: Boolean
    get() = layers.any { layer -> layer.components.any { it.raster != null } }

internal val LocalMaskStackSettings.freeRasterBudget: RasterMaskBudget
    get() {
        val rasters = layers.flatMap { layer -> layer.components.mapNotNull { it.raster } }
        val usedPixels = rasters.sumOf { it.width.toLong() * it.height }
        val usedChars = rasters.sumOf { it.data.length }
        return RasterMaskBudget(
            pixels = (RasterMask.MAX_STACK_PIXELS - usedPixels).coerceAtLeast(0L),
            characters = (RasterMask.MAX_STACK_DATA_CHARS - usedChars).coerceAtLeast(0),
        )
    }

/** 还能不能再加一个物体：图层没满，剩下的额度放得下一张长边 512 的蒙版。 */
internal val LocalMaskStackSettings.hasRoomForObjectMask: Boolean
    get() {
        val free = freeRasterBudget
        return layers.size < LocalMaskConstants.MAX_LAYERS && free.pixels >= 512L * 512L && free.characters >= 32_768
    }

/** 识别出来的蒙版都来自「选择物体」，没有一个是主体。 */
internal val LocalMaskStackSettings.selectsOnlyObjects: Boolean
    get() {
        val sources = layers.flatMap { layer -> layer.components.mapNotNull { it.raster?.source } }
        return sources.any { "/object/" in it } && sources.none { "/subject/" in it }
    }

internal fun requireRasterBudget(layers: List<LocalMaskLayer>) {
    val rasters = layers.flatMap { layer -> layer.components.mapNotNull { it.raster } }
    val chars = rasters.sumOf { it.data.length }
    require(chars <= RasterMask.MAX_STACK_DATA_CHARS) { "Total raster data $chars exceeds ${RasterMask.MAX_STACK_DATA_CHARS}" }
    val pixels = rasters.sumOf { it.width.toLong() * it.height }
    require(pixels <= RasterMask.MAX_STACK_PIXELS) { "Total raster pixels $pixels exceeds ${RasterMask.MAX_STACK_PIXELS}" }
}

/** 没有栅格组件时原样返回同一个对象，保证旧记录的编码不受影响。 */
internal fun EditSettings.mapRasterData(transform: (String) -> String): EditSettings =
    if (!localMasks.hasRaster) this else copy(
        localMasks = LocalMaskStackSettings(
            localMasks.layers.map { layer ->
                layer.copy(
                    components = layer.components.map { comp ->
                        comp.raster?.let { comp.copy(raster = it.copy(data = transform(it.data))) } ?: comp
                    },
                )
            },
        ),
    )
