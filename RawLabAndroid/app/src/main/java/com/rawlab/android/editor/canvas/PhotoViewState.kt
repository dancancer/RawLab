package com.rawlab.android.editor.canvas

import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

enum class ComparisonMode { SIDE_BY_SIDE, WIPE }

data class PhotoViewOptions(
    val comparisonEnabled: Boolean = false,
    val preferredMode: ComparisonMode = ComparisonMode.SIDE_BY_SIDE,
    val margins: Boolean = false,
    val infoMode: Int = 0,
    val purePreview: Boolean = false,
    val holdingBefore: Boolean = false,
) {
    fun toggleComparison() = copy(comparisonEnabled = !comparisonEnabled, holdingBefore = false)
    fun selectComparison(mode: ComparisonMode) = copy(comparisonEnabled = true, preferredMode = mode, holdingBefore = false)
    fun beginHold(allowed: Boolean) = copy(holdingBefore = allowed && !comparisonEnabled)
    fun cancelHold() = copy(holdingBefore = false)
    fun enterPure(allowed: Boolean) = if (allowed) copy(purePreview = true, holdingBefore = false) else cancelHold()
    fun forNewPhoto() = copy(purePreview = false, holdingBefore = false, infoMode = 0)
}

data class PhotoImageRect(val left: Float, val top: Float, val right: Float, val bottom: Float) {
    val width get() = (right - left).coerceAtLeast(0f)
    val height get() = (bottom - top).coerceAtLeast(0f)
    fun splitX(split: Float) = left + width * split.coerceIn(0f, 1f)
    fun splitAt(x: Float) = if (width > 0f) ((x - left) / width).coerceIn(0f, 1f) else .5f
}

fun photoFullImageRect(viewport: PhotoViewport, zoom: PhotoZoom): PhotoImageRect {
    val width = viewport.imageWidth * zoom.scale
    val height = viewport.imageHeight * zoom.scale
    val left = (viewport.width - width) / 2f + zoom.x
    val top = (viewport.height - height) / 2f + zoom.y
    return PhotoImageRect(left, top, left + width, top + height)
}

fun photoImageRect(viewport: PhotoViewport, zoom: PhotoZoom): PhotoImageRect {
    val full = photoFullImageRect(viewport, zoom)
    return PhotoImageRect(max(0f, full.left), max(0f, full.top), min(viewport.width, full.right), min(viewport.height, full.bottom))
}

/**
 * 手指按在画布里的 ([x], [y]) 时，用来把屏幕位置换成照片位置的矩形。必须是整张照片，放大后它有一部分在画布外；
 * [photoImageRect] 只是看得见的那部分。按在画布外时返回 null，否则会改到看不见的地方。
 */
internal fun touchedPhotoRect(viewport: PhotoViewport, zoom: PhotoZoom, x: Float, y: Float): PhotoImageRect? =
    if (x in 0f..viewport.width && y in 0f..viewport.height) photoFullImageRect(viewport, zoom) else null

internal data class DetailTileDstRect(val left: Int, val top: Int, val right: Int, val bottom: Int) {
    val width: Int get() = right - left
    val height: Int get() = bottom - top
}

internal fun detailTileDstRect(
    fullImage: PhotoImageRect,
    normalizedRect: NormalizedRect,
    viewportWidth: Float,
    viewportHeight: Float,
): DetailTileDstRect? {
    if (!fullImage.left.isFinite() || !fullImage.top.isFinite() ||
        !fullImage.right.isFinite() || !fullImage.bottom.isFinite() ||
        fullImage.width <= 0f || fullImage.height <= 0f ||
        viewportWidth <= 0f || viewportHeight <= 0f
    ) {
        return null
    }
    val left = (fullImage.left + normalizedRect.x0 * fullImage.width).roundToInt()
    val top = (fullImage.top + normalizedRect.y0 * fullImage.height).roundToInt()
    val right = (fullImage.left + normalizedRect.x1 * fullImage.width).roundToInt()
    val bottom = (fullImage.top + normalizedRect.y1 * fullImage.height).roundToInt()
    if (right <= left || bottom <= top) return null
    if (right <= 0 || bottom <= 0 || left >= viewportWidth || top >= viewportHeight) return null
    return DetailTileDstRect(left, top, right, bottom)
}

fun hslTargetCoordinates(viewport: PhotoViewport, zoom: PhotoZoom, x: Float, y: Float,
    wipeSplit: Float? = null, dividerRadius: Float = 0f): Pair<Float, Float>? {
    if (!x.isFinite() || !y.isFinite() || x !in 0f..viewport.width || y !in 0f..viewport.height) return null
    val visible = photoImageRect(viewport, zoom)
    if (x !in visible.left..visible.right || y !in visible.top..visible.bottom) return null
    if (wipeSplit != null && x <= visible.splitX(wipeSplit) + dividerRadius) return null
    val width = viewport.imageWidth * zoom.scale; val height = viewport.imageHeight * zoom.scale
    if (!width.isFinite() || !height.isFinite() || width <= 0 || height <= 0) return null
    val left = (viewport.width-width)/2 + zoom.x; val top = (viewport.height-height)/2 + zoom.y
    return ((x-left)/width) to ((y-top)/height)
}
