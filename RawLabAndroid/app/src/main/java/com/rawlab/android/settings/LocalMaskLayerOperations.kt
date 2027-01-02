package com.rawlab.android.settings

import java.text.BreakIterator

/** 复制蒙版图层失败的原因。 */
internal enum class LocalMaskDuplicateFailure {
    LAYER_NOT_FOUND,
    LAYER_LIMIT_REACHED,
    STACK_BUDGET_EXCEEDED,
}

/** 复制蒙版图层成功后的新蒙版栈、新图层与插入位置。 */
internal data class LocalMaskDuplicateResult(
    val stack: LocalMaskStackSettings,
    val layer: LocalMaskLayer,
    val index: Int,
)

/** 复制蒙版图层的结果。 */
internal sealed interface LocalMaskDuplicateOutcome {
    data class Success(val result: LocalMaskDuplicateResult) : LocalMaskDuplicateOutcome
    data class Failure(val reason: LocalMaskDuplicateFailure) : LocalMaskDuplicateOutcome
}

/** 清理控制字符与首尾空白，并按 UTF-8 字节上限截断，保证不拆断多字节字符或组合表情符号。 */
internal fun clampedMaskLayerName(
    raw: String,
    maxBytes: Int = LocalMaskConstants.MAX_NAME_BYTES,
): String {
    val stripped = sanitizeMaskLabel(raw).trim()
    if (maxBytes <= 0 || stripped.isEmpty()) return ""
    if (stripped.toByteArray(Charsets.UTF_8).size <= maxBytes) return stripped
    val out = StringBuilder()
    var bytes = 0
    for (cluster in graphemeClusters(stripped)) {
        val len = cluster.toByteArray(Charsets.UTF_8).size
        if (bytes + len > maxBytes) break
        out.append(cluster)
        bytes += len
    }
    return out.toString().trim()
}

private fun graphemeClusters(text: String): List<String> {
    val iterator = BreakIterator.getCharacterInstance()
    iterator.setText(text)
    val merged = ArrayList<String>()
    var start = iterator.first()
    var end = iterator.next()
    while (end != BreakIterator.DONE) {
        val piece = text.substring(start, end)
        if (merged.isNotEmpty() && shouldJoinCluster(merged.last(), piece)) {
            merged[merged.lastIndex] = merged.last() + piece
        } else {
            merged.add(piece)
        }
        start = end
        end = iterator.next()
    }
    return merged
}

private fun shouldJoinCluster(prev: String, next: String): Boolean {
    if (prev.endsWith('\u200D') || next.startsWith('\u200D')) return true
    val cp = next.codePointAt(0)
    return cp == 0xFE0E || cp == 0xFE0F || cp == 0x20E3 ||
        cp in 0x1F3FB..0x1F3FF || cp in 0xE0020..0xE007F ||
        Character.getType(cp).toByte() in setOf(
            Character.NON_SPACING_MARK,
            Character.COMBINING_SPACING_MARK,
            Character.ENCLOSING_MARK,
        )
}

/**
 * 生成复制图层名称（例如“主体 副本”、“Subject copy”）。
 * 超出 UTF-8 字节上限时截断原名，尽量保留“副本”后缀且不拆断字符。
 */
internal fun duplicatedMaskLayerName(
    baseName: String,
    suffix: String,
    maxBytes: Int = LocalMaskConstants.MAX_NAME_BYTES,
): String {
    val cleanSuffix = clampedMaskLayerName(suffix, maxBytes)
    val cleanBase = clampedMaskLayerName(baseName, maxBytes)
    if (cleanSuffix.isEmpty()) return cleanBase
    if (cleanBase.isEmpty()) return cleanSuffix
    val joined = "$cleanBase $cleanSuffix"
    if (joined.toByteArray(Charsets.UTF_8).size <= maxBytes) return joined
    val tail = " $cleanSuffix"
    val maxBaseBytes = maxBytes - tail.toByteArray(Charsets.UTF_8).size
    if (maxBaseBytes <= 0) return cleanSuffix
    val truncatedBase = clampedMaskLayerName(cleanBase, maxBaseBytes)
    if (truncatedBase.isEmpty()) return cleanSuffix
    return truncatedBase + tail
}

/**
 * 复制指定图层并紧跟原图层之后插入，所有新图层与组件均分配新编号。
 * [invert] 为 true 时反转状态取反、局部调整清零、数量重置为 100%。
 * 若图层数、图像蒙版总量或画笔总点数超出核心限制，则拒绝写入并返回失败。
 */
internal fun LocalMaskStackSettings.duplicatingLayer(
    id: String,
    invert: Boolean,
    copySuffix: String,
    fallbackName: (Int) -> String = { "" },
    makeLayerId: () -> String = ::newMaskLayerId,
    makeComponentId: () -> String = ::newMaskComponentId,
): LocalMaskDuplicateOutcome {
    val index = layers.indexOfFirst { it.id == id }
    if (index < 0) return LocalMaskDuplicateOutcome.Failure(LocalMaskDuplicateFailure.LAYER_NOT_FOUND)
    if (layers.size >= LocalMaskConstants.MAX_LAYERS) {
        return LocalMaskDuplicateOutcome.Failure(LocalMaskDuplicateFailure.LAYER_LIMIT_REACHED)
    }
    val source = layers[index]
    val baseName = source.name.ifBlank { fallbackName(index) }
    val copyName = duplicatedMaskLayerName(baseName, copySuffix)
    val newComponents = source.components.map { it.copy(id = makeComponentId()) }
    val duplicated = if (invert) {
        source.copy(
            id = makeLayerId(),
            name = copyName,
            inverted = !source.inverted,
            amount = 100f,
            components = newComponents,
            adjustments = LocalMaskAdjustments(),
        )
    } else {
        source.copy(
            id = makeLayerId(),
            name = copyName,
            components = newComponents,
        )
    }
    val insertIndex = index + 1
    val nextLayers = layers.toMutableList().apply { add(insertIndex, duplicated) }
    val nextStack = try {
        LocalMaskStackSettings(nextLayers)
    } catch (_: IllegalArgumentException) {
        return LocalMaskDuplicateOutcome.Failure(LocalMaskDuplicateFailure.STACK_BUDGET_EXCEEDED)
    }
    return LocalMaskDuplicateOutcome.Success(LocalMaskDuplicateResult(nextStack, duplicated, insertIndex))
}

/** 临时“只看这一层”：仅保留该图层并在预览中当作启用；图层不存在时返回 null。 */
internal fun LocalMaskStackSettings.isolatingLayer(id: String): LocalMaskStackSettings? {
    val layer = layers.firstOrNull { it.id == id } ?: return null
    return LocalMaskStackSettings(listOf(layer.copy(enabled = true)))
}

/** 生成“只看这一层”的临时预览参数；保留全部全局调整，HDR 模式或找不到图层时原样返回。 */
internal fun EditSettings.isolatingMaskLayer(id: String): EditSettings {
    if (isHDREditing) return this
    val isolated = localMasks.isolatingLayer(id) ?: return this
    return copy(localMasks = isolated)
}
