package com.rawlab.android.settings

import org.json.JSONObject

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
    override fun toString(): String = "RasterMask(${width}x$height, ${data.length} chars, source=$source, feather=$feather)"

    fun toJson(): JSONObject = JSONObject()
        .put("width", width)
        .put("height", height)
        .put("encoding", ENCODING)
        .put("data", data)
        .apply {
            source?.let { put("source", it) }
            if (feather != 0f) put("feather", feather.toDouble())
        }

    companion object {
        const val ENCODING = "zlib-r8"
        const val MAX_SIDE = 2048
        const val MAX_DATA_CHARS = 262_144
        const val MAX_SOURCE_BYTES = 64
        const val MAX_FEATHER = 100f
        const val MAX_STACK_DATA_CHARS = 655_360
        const val MAX_STACK_PIXELS = 8_388_608L
        private val KEYS = setOf("width", "height", "encoding", "data", "source", "feather")

        private fun isBase64(ch: Char) = ch in 'A'..'Z' || ch in 'a'..'z' || ch in '0'..'9' || ch == '+' || ch == '/'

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
            return RasterMask(side("width"), side("height"), data, source as String?, (feather as Number?)?.toFloat() ?: 0f)
        }
    }
}

internal val LocalMaskStackSettings.hasRaster: Boolean
    get() = layers.any { layer -> layer.components.any { it.raster != null } }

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
