package com.rawlab.android.editor

import android.graphics.Bitmap
import com.rawlab.android.editor.render.MaskOverlayRenderKey
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.BrushMask
import com.rawlab.android.settings.BrushStroke
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.LensSettings
import com.rawlab.android.settings.LocalMaskComponent
import com.rawlab.android.settings.LocalMaskLayer
import com.rawlab.android.settings.LocalMaskStackSettings
import com.rawlab.android.settings.MaskComponentKind
import com.rawlab.android.settings.MaskPoint
import com.rawlab.android.settings.RasterMask
import com.rawlab.android.settings.X3fMode
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/** 照片上的蒙版区域。用单独的处理器在后台画，与照片的渲染互不影响。 */
internal class EditorMaskOverlayStateHolder(private val session: EditorDocumentSession) {
    private val storage get() = session.storage
    private val mutableOverlay = MutableStateFlow<Bitmap?>(null)
    val overlay: StateFlow<Bitmap?> = mutableOverlay.asStateFlow()

    private var job: Job? = null
    private var rendering: MaskOverlayRenderKey? = null
    private var shown: MaskOverlayRenderKey? = null
    @OptIn(ExperimentalCoroutinesApi::class)
    private val worker = Dispatchers.Default.limitedParallelism(1)
    private var nativeProcessor: NativeProcessor? = null

    /** 自动蒙版刚打开，照片还没有解码；[loadingPixels] 是正在解码。 */
    private var pixelsWanted = false
    private var loadingPixels = false

    /** 「选择物体」工具打开且有选区时提供临时栅格蒙版，覆盖常规蒙版叠加设置。 */
    var objectSelectionProvider: () -> RasterMask? = { null }

    /** 「选择物体」打开着：照片上只有它的选区，还没有选区时什么都不画，免得把别的图层当成选中的物体。 */
    var objectToolShown: () -> Boolean = { false }

    fun clear(releaseProcessor: Boolean = false) {
        cancelRender()
        shown = null
        mutableOverlay.value = null
        if (releaseProcessor) {
            pixelsWanted = false  // 内存紧张时也会到这里，不能马上又去解码。
            val stale = nativeProcessor
            nativeProcessor = null
            if (stale != null) CoroutineScope(SupervisorJob() + worker).launch { runCatching { stale.close() } }
        }
    }

    /** 在画蒙版区域的线程上使用它的处理器，失败时返回 null。 */
    suspend fun <T> withProcessor(block: (NativeProcessor) -> T): T? =
        withContext(worker) { runCatching { block(acquireProcessor()) }.getOrNull() }

    /** 自动蒙版要看照片像素，RAW 解码要好几秒：打开开关后就在后台解码，不等到第一次落笔。调用后要接着 [refresh]。 */
    fun preparePixels() {
        pixelsWanted = session.state.value.photo?.inputKind == PhotoInputKind.RAW
    }

    fun refresh() {
        val wanted = wanted() ?: return clear()
        // 手指移动比画一张蒙版区域快，每次都取消重来的话，停下之前什么也看不到。
        if (rendering == wanted || (wanted.interactive && rendering?.interactive == true)) return
        // 正在解码的就是它要看的照片，取消重来反而更慢；解码完会再来一次。
        if (loadingPixels && wanted.readsPhoto) return
        if (rendering != null || shown != wanted) cancelRender()
        if (shown == wanted) return loadPixels(wanted)
        val photo = session.state.value.photo ?: return
        val edits = session.state.value.visibleEdits
        rendering = wanted
        job = session.scope.launch {
            val bitmap = draw(photo, edits, wanted)
            rendering = null
            val latest = wanted()
            // 画完时已经不要它了就不显示；拖动中例外，先显示稍早的位置，区域才跟得上手指。
            if (latest == wanted || (wanted.interactive && latest?.interactive == true)) {
                shown = wanted.takeIf { bitmap != null }
                mutableOverlay.value = bitmap
            }
            if (latest != wanted) refresh() else loadPixels(wanted)
        }
    }

    private fun acquireProcessor(): NativeProcessor =
        nativeProcessor ?: NativeProcessor(NativeProcessor.CPU, storage.lensDatabase(), storage.cameraInputProfileDirectory)
            .also { nativeProcessor = it }

    private fun cancelRender() {
        job?.cancel()
        job = null
        rendering = null
        loadingPixels = false
        nativeProcessor?.cancelPreview()
    }

    /** 照片上现在应该显示的蒙版区域；不该显示时为 null。 */
    private fun wanted(): MaskOverlayRenderKey? {
        val current = session.state.value
        val draft = current.draft
        val photo = current.photo
        if (draft == null || draft.group != AdjustmentGroup.LOCAL_MASKS ||
            photo == null || current.visibleEdits.isHDREditing
        ) return null
        val edits = current.visibleEdits
        // 「选择物体」打开时只画它自己的临时选区，不管「蒙版叠加」开没开，也不要求已有图层。
        val objectRaster = objectSelectionProvider()
        if (objectRaster != null) {
            val edge = minOf(1600, maxOf(current.preview?.nativeWidth ?: 1200, current.preview?.nativeHeight ?: 1200)).coerceAtLeast(256)
            val previewLayer = LocalMaskLayer(
                id = OBJECT_PREVIEW_LAYER_ID,
                components = listOf(LocalMaskComponent(id = OBJECT_PREVIEW_COMP_ID, kind = MaskComponentKind.RASTER, raster = objectRaster)),
            )
            val previewEdits = edits.copy(localMasks = LocalMaskStackSettings(listOf(previewLayer)))
            return MaskOverlayRenderKey.from(
                session.sourceRevision, photo.file.absolutePath, photo.inputKind, previewEdits, edge,
                OBJECT_PREVIEW_LAYER_ID, 0, interactive = false,
            )
        }
        if (objectToolShown() || !draft.maskOverlayVisible || draft.value.localMasks.layers.isEmpty()) return null
        val layerId = draft.activeMaskLayerId ?: draft.value.localMasks.layers.first().id
        // 拖动时画小图，跟得上手指；停下后补一张清楚的。
        val edge = if (draft.interacting) 512 else
            minOf(1600, maxOf(current.preview?.nativeWidth ?: 1200, current.preview?.nativeHeight ?: 1200)).coerceAtLeast(256)
        return MaskOverlayRenderKey.from(session.sourceRevision, photo.file.absolutePath, photo.inputKind, edits, edge, layerId,
            edits.localMasks.layers.indexOfFirst { it.id == layerId }, draft.interacting)
    }

    /** 没有别的要画时才解码。被别的打断后，等那次画完再来。 */
    private fun loadPixels(wanted: MaskOverlayRenderKey) {
        val current = session.state.value
        val photo = current.photo ?: return
        if (!pixelsWanted || loadingPixels || wanted.interactive || current.draft?.brushAutoMask != true) return
        val edits = current.visibleEdits.copy(localMasks = PIXEL_READER)
        loadingPixels = true
        job = session.scope.launch {
            // 核心没有单独的解码入口：按同样大小画一个要看照片的蒙版，解码结果就留在处理器里了。
            draw(photo, edits, wanted.copy(layerId = null, layerIndex = 0))
            loadingPixels = false
            pixelsWanted = false
            refresh()
        }
    }

    private suspend fun draw(photo: ImportedPhoto, edits: EditSettings, key: MaskOverlayRenderKey): Bitmap? {
        var renderEdits = if (key.layerId == OBJECT_PREVIEW_LAYER_ID && key.activeLayerShape != null) {
            edits.copy(localMasks = LocalMaskStackSettings(listOf(key.activeLayerShape)))
        } else edits
        // 不看像素的区域只要照片的长宽比：普通模式要解码整张 X3F 才知道尺寸，Legacy 读文件头就有。
        if (photo.isX3f && edits.x3fMode == X3fMode.NORMAL && key.layerId != null && !key.readsPhoto) {
            renderEdits = renderEdits.copy(x3fMode = X3fMode.LEGACY, lens = LensSettings())
        }
        session.dependencies.maskOverlayRenderer?.let { render -> return withContext(worker) { render(renderEdits, key) } }
        return withProcessor { processor ->
            processor.renderMaskOverlay(
                input = photo.file, lut = storage.lookPath(renderEdits), settings = renderEdits,
                edge = key.edge, interactive = key.interactive, inputKind = photo.inputKind,
                layerIndex = key.layerIndex, layerId = key.layerId,
                opacity = 0.55f, tintR = 1.0f, tintG = 0.15f, tintB = 0.75f,
                applyGeometry = true, reusableBitmap = null,
                cancellationGeneration = processor.cancellationGeneration(),
            )
        }
    }

    private companion object {
        const val OBJECT_PREVIEW_LAYER_ID = "__object_select_preview__"
        const val OBJECT_PREVIEW_COMP_ID = "__object_select_raster__"
        val PIXEL_READER = LocalMaskStackSettings(listOf(LocalMaskLayer(id = "pixels", components = listOf(LocalMaskComponent(
            id = "pixels", kind = MaskComponentKind.BRUSH,
            brush = BrushMask(listOf(BrushStroke(autoMask = true, points = listOf(MaskPoint(0.5f, 0.5f))))),
        )))))

        /** 画这个图层要看照片像素：有自动蒙版的笔画，或者按亮度、颜色选取。 */
        val MaskOverlayRenderKey.readsPhoto: Boolean
            get() = activeLayerShape?.enabled == true && activeLayerShape.components.any { component ->
                component.enabled && when (component.kind) {
                    MaskComponentKind.LINEAR_GRADIENT, MaskComponentKind.RADIAL_GRADIENT, MaskComponentKind.RASTER -> false
                    MaskComponentKind.BRUSH -> component.brush.strokes.any(BrushStroke::autoMask)
                    else -> true
                }
            }
    }
}
