package com.rawlab.android.settings

import java.security.MessageDigest

/**
 * 畸变校正会移动画面内容，而冻结的蒙版不跟着动，主体边缘可能错开，要提醒用户重新选择。
 * 生成蒙版时的镜头设置记在它的 source 末尾。写法必须与 SubjectMaskLensMark.swift 相同，否则换设备打开会误报。
 */
internal class SubjectMaskLensMark(settings: EditSettings, isX3f: Boolean) {
    internal val text: String

    init {
        // X3F 的普通模式不能校正镜头，留在设置里的开关不起作用。
        val lens = settings.repairLegacyNormalX3f(isX3f).lens
        text = PREFIX + if (!lens.distortion) "off" else {
            // Float.toString 与 Swift 的 Double 写法相同（35.0、1.53）；先转成 Double 会多出尾数。
            val parts = listOf(lens.autoCrop, lens.coreProfileId, lens.focalLength ?: "", lens.cropFactor ?: "")
            MessageDigest.getInstance("SHA-256").digest(parts.joinToString("\n").toByteArray())
                .take(4).joinToString("") { "%02x".format(it) }
        }
    }

    override fun equals(other: Any?): Boolean = other is SubjectMaskLensMark && text == other.text
    override fun hashCode(): Int = text.hashCode()
    override fun toString(): String = text

    /** 加上记录后 source 超出长度上限时保持原样：蒙版本身可用，只是以后不再提醒。 */
    fun addTo(raster: RasterMask): RasterMask {
        val source = raster.source.orEmpty() + text
        return if (source.length > RasterMask.MAX_SOURCE_BYTES) raster else raster.copy(source = source)
    }

    /** 没有记录的蒙版无从判断，不参与；只要有一个蒙版与当前镜头设置相符就不提醒。 */
    fun isMisaligned(stack: LocalMaskStackSettings): Boolean {
        val made = stack.layers.flatMap { it.components }.mapNotNull { MARK.find(it.raster?.source.orEmpty())?.value }
        return made.isNotEmpty() && text !in made
    }

    private companion object {
        const val PREFIX = ";lens="
        // 别的工具也可能写出相似的 source，格式不完全相符的不当作记录。
        val MARK = Regex("$PREFIX(off|[0-9a-f]{8})$")
    }
}
