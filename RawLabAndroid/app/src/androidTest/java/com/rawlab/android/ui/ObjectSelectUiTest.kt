package com.rawlab.android.ui

import android.content.Context
import android.content.res.Configuration
import android.graphics.Bitmap
import android.net.Uri
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.size
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.semantics.SemanticsActions
import androidx.compose.ui.test.assert
import androidx.compose.ui.test.assertHasClickAction
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsEnabled
import androidx.compose.ui.test.assertIsNotEnabled
import androidx.compose.ui.test.click
import androidx.compose.ui.test.hasContentDescription
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.compose.ui.test.onChildren
import androidx.compose.ui.test.onFirst
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onRoot
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performSemanticsAction
import androidx.compose.ui.test.performTouchInput
import androidx.compose.ui.text.TextLayoutResult
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import androidx.test.platform.app.InstrumentationRegistry
import com.rawlab.android.R
import com.rawlab.android.RawLabTheme
import com.rawlab.android.editor.AdjustmentDraft
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.EditorState
import com.rawlab.android.editor.SubjectMaskUiState
import com.rawlab.android.editor.canvas.MaskCanvasState
import com.rawlab.android.editor.canvas.MaskProjection
import com.rawlab.android.editor.canvas.PhotoCanvas
import com.rawlab.android.editor.canvas.PhotoCanvasState
import com.rawlab.android.editor.canvas.PhotoImageRect
import com.rawlab.android.editor.canvas.PhotoZoom
import com.rawlab.android.editor.controls.LocalMasksControls
import com.rawlab.android.editor.controls.SubjectMaskActions
import com.rawlab.android.editor.inspection.InspectionGeometryMapper
import com.rawlab.android.editor.objectmask.ObjectBox
import com.rawlab.android.editor.objectmask.ObjectModelDownload
import com.rawlab.android.editor.objectmask.ObjectPrompt
import com.rawlab.android.editor.objectmask.ObjectSelectActions
import com.rawlab.android.editor.objectmask.ObjectSelectState
import com.rawlab.android.editor.objectmask.ObjectSelectUiState
import com.rawlab.android.editor.render.HDRPreview
import com.rawlab.android.editor.render.HDRPreviewFrame
import com.rawlab.android.editor.render.PreviewPair
import com.rawlab.android.editor.ui.EditorCanvas
import com.rawlab.android.engine.AiModelFailure
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.photo.PhotoInfo
import java.io.File
import com.rawlab.android.settings.*
import com.rawlab.android.testing.ForegroundTestRule
import com.rawlab.android.testing.LanguageTestRule
import com.rawlab.android.testing.setChineseContent
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.RuleChain
import java.util.Locale

/** 「选择物体」面板布局稳定（提示切换不改变照片尺寸）及带几何变换 + 300% 缩放画布坐标对齐验证。 */
class ObjectSelectUiTest {
    private val compose = createComposeRule()
    @get:Rule val rule = RuleChain.outerRule(LanguageTestRule("de")).around(ForegroundTestRule()).around(compose)

    private val openState = ObjectSelectUiState(
        available = true,
        isOpen = true,
        hint = ObjectSelectState.Hint.Preparing,
        megabytes = 73,
    )
    private var language by mutableStateOf("de")
    private var fontScale by mutableStateOf(1f)
    private var objState by mutableStateOf(openState)
    private var photoSize = IntSize.Zero

    /** 320 dp 宽的蒙版面板，上面是照片。 */
    private fun showPanel() {
        var draft by mutableStateOf(AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, EditSettings()))
        compose.setContent {
            val base = LocalContext.current
            val context = remember(language, fontScale) { contextIn(base, language, fontScale) }
            CompositionLocalProvider(
                LocalContext provides context,
                LocalConfiguration provides context.resources.configuration,
                LocalDensity provides Density(context),
            ) {
                RawLabTheme {
                    Column(Modifier.size(320.dp, 640.dp)) {
                        Box(Modifier.weight(1f).fillMaxWidth().onSizeChanged { photoSize = it })
                        LocalMasksControls(
                            draft = draft,
                            enabled = true,
                            colorEyedropperEnabled = false,
                            onToggleColorEyedropper = {},
                            subjectMask = SubjectMaskActions(
                                state = SubjectMaskUiState(available = true),
                                objectSelect = ObjectSelectActions(state = objState),
                            ),
                        ) { next, _ -> draft = next }
                    }
                }
            }
        }
    }

    private fun assertComplete(tag: String, where: String) {
        val node = compose.onNodeWithTag(tag, useUnmergedTree = true).assertIsDisplayed()
        val text = if (tag in BUTTONS) node.onChildren().onFirst() else node
        val layouts = mutableListOf<TextLayoutResult>()
        text.performSemanticsAction(SemanticsActions.GetTextLayoutResult) { it(layouts) }
        val paragraph = layouts.single().multiParagraph
        val size = text.fetchSemanticsNode().size
        val fits = paragraph.height <= size.height + 1 && (paragraph.lineCount > 1 || paragraph.maxIntrinsicWidth <= size.width + 1)
        assertTrue("$tag is cut: $where, text $size", fits)
    }

    @Test
    fun everyHintAndButtonStaysCompleteWithALargeSystemFont() {
        showPanel()
        val working = openState.copy(hint = ObjectSelectState.Hint.StillWrong, canStepBack = true, canFinish = true)
        val metered = openState.copy(hint = ObjectSelectState.Hint.ModelMissing, meteredPrompt = true)
        for (tag in LANGUAGES.keys) for (scale in listOf(1f, 1.3f, 1.5f, 2f)) {
            val where = "$tag, font $scale"
            compose.runOnIdle { language = tag; fontScale = scale; objState = working }
            compose.waitForIdle()
            for (part in listOf("object.hint", "object.stepBack", "object.cancel", "object.done")) assertComplete(part, where)
            compose.runOnIdle { objState = metered }
            compose.waitForIdle()
            for (part in listOf("object.hint", "object.metered", "object.download", "object.cancel")) assertComplete(part, where)
        }
    }

    @Test
    fun messagesNeverResizeThePhotoAcrossEveryHint() {
        showPanel()
        val states = listOf(
            objState.copy(hint = ObjectSelectState.Hint.Preparing),
            objState.copy(hint = ObjectSelectState.Hint.Draw),
            objState.copy(hint = ObjectSelectState.Hint.Finding, canStepBack = true, canFinish = true),
            objState.copy(hint = ObjectSelectState.Hint.Correct, canStepBack = true, canFinish = true),
            objState.copy(hint = ObjectSelectState.Hint.StillWrong, canStepBack = true, canFinish = true),
            objState.copy(hint = ObjectSelectState.Hint.Refining, isFinishing = true, canStepBack = true),
            objState.copy(hint = ObjectSelectState.Hint.NoticeHint(ObjectSelectState.Notice.NOTHING_FOUND)),
            objState.copy(hint = ObjectSelectState.Hint.NoticeHint(ObjectSelectState.Notice.TOO_MANY_POINTS)),
            objState.copy(hint = ObjectSelectState.Hint.NoticeHint(ObjectSelectState.Notice.PHOTO_CHANGED)),
            objState.copy(hint = ObjectSelectState.Hint.NoticeHint(ObjectSelectState.Notice.FAILED)),
            objState.copy(hint = ObjectSelectState.Hint.NoticeHint(ObjectSelectState.Notice.OUT_OF_MEMORY)),
            objState.copy(hint = ObjectSelectState.Hint.ModelMissing),
            objState.copy(hint = ObjectSelectState.Hint.ModelMissing, meteredPrompt = true),
            objState.copy(hint = ObjectSelectState.Hint.ModelMissing, damagedModel = true),
            objState.copy(hint = ObjectSelectState.Hint.ModelMissing, download = ObjectModelDownload(35, 73)),
            objState.copy(hint = ObjectSelectState.Hint.ModelMissing, download = ObjectModelDownload(73, 73)),
            objState.copy(
                hint = ObjectSelectState.Hint.ModelMissing,
                downloadFailure = com.rawlab.android.editor.SubjectMaskNotice.DownloadFailed(AiModelFailure.NETWORK, 0),
            ),
        )
        for (tag in LANGUAGES.keys) {
            compose.runOnIdle { language = tag; objState = openState }
            compose.waitForIdle()
            val baselineHeight = photoSize.height
            assertTrue("photo area must have positive height", baselineHeight > 200)
            for (candidate in states) {
                compose.runOnIdle { objState = candidate }
                compose.waitForIdle()
                assertEquals("photo height changed for hint=${candidate.hint} in $tag", baselineHeight, photoSize.height)
            }
        }
    }

    @Test
    fun objectPanelButtonsWireActionsAndHideWhenUnavailable() {
        var draft by mutableStateOf(AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, EditSettings()))
        var objState by mutableStateOf(ObjectSelectUiState(available = false))
        val events = mutableListOf<String>()
        compose.setChineseContent {
            RawLabTheme {
                Column(Modifier.size(320.dp, 640.dp)) {
                    LocalMasksControls(
                        draft = draft,
                        enabled = true,
                        colorEyedropperEnabled = false,
                        onToggleColorEyedropper = {},
                        subjectMask = SubjectMaskActions(
                            state = SubjectMaskUiState(available = true),
                            objectSelect = ObjectSelectActions(
                                state = objState,
                                open = { events += "open" },
                                stepBack = { events += "stepBack" },
                                cancel = { events += "cancel" },
                                finish = { events += "done" },
                                download = { events += "download" },
                            ),
                        ),
                    ) { next, _ -> draft = next }
                }
            }
        }
        compose.onNodeWithTag("object.select").assertDoesNotExist()

        compose.runOnIdle { objState = ObjectSelectUiState(available = true) }
        compose.onNodeWithTag("object.select").assertIsDisplayed().performClick()

        compose.runOnIdle {
            objState = ObjectSelectUiState(
                available = true,
                isOpen = true,
                hint = ObjectSelectState.Hint.Correct,
                canStepBack = true,
                canFinish = true,
            )
        }
        compose.onNodeWithTag("object.stepBack").assertIsEnabled().performClick()
        compose.onNodeWithTag("object.done").assertIsEnabled().performClick()
        compose.onNodeWithTag("object.cancel").assertIsEnabled().performClick()

        compose.runOnIdle {
            objState = ObjectSelectUiState(
                available = true,
                isOpen = true,
                hint = ObjectSelectState.Hint.ModelMissing,
                megabytes = 73,
            )
        }
        compose.onNodeWithTag("object.download").assertIsDisplayed().performClick()
        compose.onNodeWithTag("object.done").assertDoesNotExist()
        compose.runOnIdle {
            assertEquals(listOf("open", "stepBack", "done", "cancel", "download"), events)
        }
    }

    @Test
    fun markerUnderDistortionCropStraightenRotateMirrorAnd300PercentZoomHitsMarker() {
        // 源图标记位于蒙版坐标 (0.62, 0.38)；叠加裁剪、拉直、旋转、镜像与 300% 缩放后，点屏幕投影位置必须命中该标记。
        val geometry = GeometrySettings(
            cropX = 0.08f,
            cropY = 0.08f,
            cropWidth = 0.84f,
            cropHeight = 0.84f,
            straightenDegrees = 7.5f,
            quarterTurns = 1,
            flipHorizontal = true,
        )
        val bitmap = Bitmap.createBitmap(600, 600, Bitmap.Config.ARGB_8888).apply {
            Canvas(this).drawColor(Color.DKGRAY)
            Canvas(this).drawCircle(300f, 300f, 30f, Paint().apply { color = Color.RED })
        }
        val pair = PreviewPair(bitmap, bitmap, 5500f, 0f, renderedGeometry = geometry)
        val draft = AdjustmentDraft.begin(
            AdjustmentGroup.LOCAL_MASKS,
            EditSettings(lens = LensSettings(distortion = true), geometry = geometry),
        )
        val drawn = mutableListOf<ObjectBox>()
        val clicked = mutableListOf<Pair<Double, Double>>()
        var objState by mutableStateOf(ObjectSelectUiState(available = true, isOpen = true, hint = ObjectSelectState.Hint.Draw))
        val canvasState = PhotoCanvasState()

        compose.setChineseContent {
            RawLabTheme {
                Box(Modifier.size(with(LocalDensity.current) { 600.toDp() })) {
                    PhotoCanvas(
                        pair = pair,
                        compare = false,
                        filename = "marker.dng",
                        state = canvasState,
                        showOverlays = false,
                        maskCanvas = MaskCanvasState(
                            draft = draft,
                            subject = SubjectMaskActions(
                                objectSelect = ObjectSelectActions(
                                    state = objState,
                                    draw = { drawn += it },
                                    click = { x, y, _ -> clicked += x to y },
                                    setDrag = { objState = objState.copy(drag = it) },
                                    isDragging = { objState.drag != null },
                                ),
                            ),
                        ),
                    )
                }
            }
        }
        compose.waitForIdle()
        // viewport 首帧就绪后再设置 300% 缩放，否则 setter 会因 viewport == null 被忽略。
        compose.runOnIdle { canvasState.zoom = PhotoZoom(3f) }
        compose.waitForIdle()
        assertEquals(3f, compose.runOnIdle { canvasState.zoom!!.scale }, 0.05f)
        // 300% 放大居中时，600x600 面板中的整张照片占 (-600, -600) 到 (1200, 1200)。
        val fullImage = PhotoImageRect(-600f, -600f, 1200f, 1200f)
        val srcSize = InspectionGeometryMapper.inferSourceSize(pair.nativeWidth, pair.nativeHeight, geometry)
        val marker = MaskPoint(0.54f, 0.46f)
        val screenTarget = requireNotNull(MaskProjection.sourceToCanvas(marker, fullImage, srcSize.first, srcSize.second, geometry))
        assertTrue("marker must be visible inside 600x600 viewport at 300% zoom: $screenTarget",
            screenTarget.x in 40f..560f && screenTarget.y in 40f..560f)

        val canvas = compose.onNodeWithTag("photo-canvas")
        canvas.performTouchInput { down(screenTarget); up() }
        compose.runOnIdle {
            assertEquals(1, clicked.size)
            assertEquals(marker.x.toDouble(), clicked[0].first, 0.02)
            assertEquals(marker.y.toDouble(), clicked[0].second, 0.02)
        }

        // 在标记周围拖一个框：映射回蒙版坐标的框必须包住标记。
        canvas.performTouchInput {
            down(screenTarget - Offset(50f, 50f))
            moveTo(screenTarget + Offset(50f, 50f))
            up()
        }
        compose.runOnIdle {
            assertEquals(1, drawn.size)
            val box = drawn.single()
            assertTrue("box $box must contain marker $marker", marker.x in box.x0..box.x1 && marker.y in box.y0..box.y1)
        }
    }

    /** 放大后的照片加上「选择物体」，手势走真实的画布。 */
    @Test
    fun twoFingersMoveThePhotoAndLeaveNeitherBoxNorPoint() {
        val bitmap = Bitmap.createBitmap(600, 600, Bitmap.Config.ARGB_8888)
        val drawn = mutableListOf<ObjectBox>()
        val clicked = mutableListOf<Pair<Double, Double>>()
        val canvasState = PhotoCanvasState()
        var state by mutableStateOf(ObjectSelectUiState(available = true, isOpen = true, hint = ObjectSelectState.Hint.Draw))
        compose.setChineseContent {
            RawLabTheme {
                Box(Modifier.size(with(LocalDensity.current) { 600.toDp() })) {
                    PhotoCanvas(
                        pair = PreviewPair(bitmap, bitmap, 5500f, 0f), compare = false, filename = "pan.dng", state = canvasState, showOverlays = false,
                        maskCanvas = MaskCanvasState(
                            draft = AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, EditSettings()),
                            subject = SubjectMaskActions(
                                objectSelect = ObjectSelectActions(
                                    state = state,
                                    draw = { drawn += it },
                                    click = { x, y, _ -> clicked += x to y },
                                    setDrag = { state = state.copy(drag = it) },
                                    isDragging = { state.drag != null },
                                ),
                            ),
                        ),
                    )
                }
            }
        }
        compose.waitForIdle()
        compose.runOnIdle { canvasState.zoom = PhotoZoom(3f) }
        val canvas = compose.onNodeWithTag("photo-canvas")

        // 第一根手指已经拖出一个框，第二根再放下：框作废，照片跟着两根手指走。
        canvas.performTouchInput {
            down(0, Offset(200f, 300f))
            moveTo(0, Offset(260f, 300f))
        }
        compose.runOnIdle { assertTrue(state.drag != null) }
        canvas.performTouchInput {
            down(1, Offset(400f, 300f))
            repeat(5) { step ->
                updatePointerTo(0, Offset(260f + 24f * (step + 1), 300f - 16f * (step + 1)))
                updatePointerTo(1, Offset(400f + 24f * (step + 1), 300f - 16f * (step + 1)))
                move()
            }
            up(1)
            moveTo(0, Offset(500f, 100f))
            up(0)
        }
        compose.runOnIdle {
            val zoom = canvasState.zoom!!
            assertEquals(3f, zoom.scale, 0.01f)
            assertEquals(120f, zoom.x, 1f)
            assertEquals(-80f, zoom.y, 1f)
            assertNull(state.drag)
            assertTrue("no box: $drawn", drawn.isEmpty())
            assertTrue("no point: $clicked", clicked.isEmpty())
        }

        // 照片宽 1800，左上角现在在 (-600 + 120, -600 - 80)。下一次点和下一个框都按新位置算。
        canvas.performTouchInput { down(Offset(330f, 220f)); up() }
        canvas.performTouchInput { down(Offset(150f, 130f)); moveTo(Offset(300f, 300f)); moveTo(Offset(420f, 400f)); up() }
        compose.runOnIdle {
            val (x, y) = clicked.single()
            assertEquals((330.0 + 480.0) / 1800.0, x, 2e-3)
            assertEquals((220.0 + 680.0) / 1800.0, y, 2e-3)
            val box = drawn.single()
            assertEquals((150.0 + 480.0) / 1800.0, box.x0, 2e-3)
            assertEquals((130.0 + 680.0) / 1800.0, box.y0, 2e-3)
            assertEquals((420.0 + 480.0) / 1800.0, box.x1, 2e-3)
            assertEquals((400.0 + 680.0) / 1800.0, box.y1, 2e-3)
        }
    }

    private var infoMode by mutableStateOf(0)
    private var error by mutableStateOf<String?>(null)
    private var histogram by mutableStateOf(false)
    private var hdr by mutableStateOf<HDRPreview?>(null)
    private val clicked = mutableListOf<Pair<Double, Double>>()
    private val closed = mutableListOf<Boolean>()

    /** 320 dp 宽的编辑画布，刚打开「选择物体」。 */
    private fun showCanvas(height: Dp = 600.dp) {
        val bitmap = Bitmap.createBitmap(320, 600, Bitmap.Config.ARGB_8888)
        val draft = AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, EditSettings())
        objState = openState.copy(hint = ObjectSelectState.Hint.Draw, panTipOpen = true)
        compose.setContent {
            val base = LocalContext.current
            val context = remember(language, fontScale) { contextIn(base, language, fontScale) }
            CompositionLocalProvider(
                LocalContext provides context,
                LocalConfiguration provides context.resources.configuration,
                LocalDensity provides Density(context),
            ) {
                RawLabTheme {
                    EditorCanvas(
                        EditorState(
                            photo = ImportedPhoto(Uri.parse("content://rawlab.test/pan"), "pan.dng", File("pan.dng")),
                            preview = PreviewPair(bitmap, bitmap, 5500f, 0f, hdr = hdr),
                            exact = error == null,
                            draft = draft,
                            error = error,
                        ),
                        compare = false, remember { PhotoCanvasState() },
                        photoInfo = PhotoInfo("pan.dng", camera = "Camera", lens = "Lens"), infoMode = infoMode, onInfoClick = {},
                        modifier = Modifier.size(320.dp, height), onAlbum = {}, onFile = {}, onLicenses = {}, onPreviewSizeChange = {},
                        onDraftEdit = { _, _ -> }, onSaveRetry = {}, workspaceControls = true,
                        histogramExpanded = histogram, onHistogramExpandedChange = { histogram = it },
                        subjectMask = SubjectMaskActions(
                            objectSelect = ObjectSelectActions(
                                state = objState,
                                click = { x, y, _ -> clicked += x to y },
                                setDrag = { objState = objState.copy(drag = it) },
                                isDragging = { objState.drag != null },
                                closePanTip = { closed += it },
                            ),
                        ),
                    )
                }
            }
        }
    }

    private fun bounds(tag: String) = compose.onNodeWithTag(tag, useUnmergedTree = true).fetchSemanticsNode().boundsInRoot

    /** 提示卡在照片顶上：按钮放得完整，点卡片不算点照片，点旁边照常，不挡住照片信息和出错说明。 */
    @Test
    fun panTipSitsAboveThePhotoAndLetsTouchesBesideItThrough() {
        showCanvas()
        for (tag in LANGUAGES.keys) for (scale in listOf(1f, 1.5f)) {
            compose.runOnIdle { language = tag; fontScale = scale }
            compose.waitForIdle()
            for (part in listOf("object.panTip.text", "object.panTip.never")) assertComplete(part, "$tag, font $scale")
            val tip = bounds("object.panTip")
            val canvas = bounds("editor-canvas")
            assertTrue("$tag: $tip in $canvas", tip.left >= canvas.left && tip.right <= canvas.right && tip.top > canvas.top && tip.bottom < canvas.bottom / 2)
            compose.onNodeWithTag("object.panTip.close").assertHasClickAction()
                .assert(hasContentDescription(contextIn(baseContext(), tag, 1f).getString(R.string.message_close)))
        }

        val tip = bounds("object.panTip")
        val root = compose.onRoot()
        root.performTouchInput { click(bounds("object.panTip.text").center) }
        compose.runOnIdle { assertTrue("a tap on the card is not a point: $clicked", clicked.isEmpty()) }
        root.performTouchInput { click(Offset(tip.center.x, tip.bottom + 12f)) }
        compose.runOnIdle { assertEquals("a tap below it is", 1, clicked.size) }
        root.performTouchInput { click(Offset(tip.center.x, tip.top - 12f)) }
        compose.runOnIdle { assertEquals("a tap above it is", 2, clicked.size) }

        compose.runOnIdle { infoMode = 2 }
        assertTrue("clear of the photo information", bounds("object.panTip").top >= bounds("photo-info-panel").bottom)
        compose.runOnIdle { infoMode = 0; error = "Something went wrong while rendering this photo" }
        assertTrue("clear of the error", bounds("object.panTip").top >= bounds("preview.retry").bottom - 1f)
        compose.runOnIdle { error = null }

        compose.onNodeWithTag("object.panTip.close").performClick()
        compose.onNodeWithTag("object.panTip.never").performClick()
        compose.runOnIdle { assertEquals(listOf(false, true), closed) }
        for (hidden in listOf(objState.copy(panTipOpen = false), objState.copy(hint = ObjectSelectState.Hint.ModelMissing), objState.copy(isOpen = false))) {
            compose.runOnIdle { objState = hidden }
            compose.onNodeWithTag("object.panTip").assertDoesNotExist()
        }
    }

    /** 直方图小窗会盖住提示卡：开着时先不显示提示，关上后再显示。 */
    @Test
    fun panTipWaitsUntilTheHistogramIsClosed() {
        histogram = true
        showCanvas()
        compose.onNodeWithTag("rgb-histogram-popup").assertIsDisplayed()
        compose.onNodeWithTag("object.panTip").assertDoesNotExist()
        compose.onNodeWithTag("rgb-histogram-close").performClick()
        compose.onNodeWithTag("rgb-histogram-popup").assertDoesNotExist()
        compose.onNodeWithTag("object.panTip").assertIsDisplayed()

        // HDR 照片不画直方图，这个开关留着也不该挡住提示。
        val frame = HDRPreviewFrame(8, 8, FloatArray(8 * 8 * 3) { 1f }, FloatArray(8 * 8 * 3) { 0.5f }, 1f, 4f)
        compose.runOnIdle { histogram = true; hdr = HDRPreview(frame, frame) }
        compose.onNodeWithTag("rgb-histogram-popup").assertDoesNotExist()
        compose.onNodeWithTag("object.panTip").assertIsDisplayed()
        compose.onNodeWithTag("object.panTip.close").performClick()
        compose.runOnIdle { assertEquals(listOf(false), closed) }
    }

    /** 手机横放、字号最大时画布很矮，卡片放不下也要能滚到按钮、关得掉。 */
    @Test
    fun panTipCanBeClosedInALowCanvasWithTheLargestText() {
        fontScale = 2f
        showCanvas(height = 170.dp)
        val hidden = compose.onNodeWithTag("object.panTip.close").fetchSemanticsNode()
        assertTrue("the button is cut off before scrolling: ${hidden.boundsInRoot}", hidden.boundsInRoot.height < hidden.size.height / 2)
        for (tag in listOf("de", "zh-Hans")) {
            compose.runOnIdle { language = tag; closed.clear() }
            compose.waitForIdle()
            assertTrue("$tag: the card stays in the canvas", bounds("object.panTip").bottom <= bounds("editor-canvas").bottom + 1f)
            for ((button, forever) in listOf("object.panTip.never" to true, "object.panTip.close" to false)) {
                compose.onNodeWithTag(button).performScrollTo()
                val at = bounds(button).center
                assertTrue("$tag: $button at $at", bounds("object.panTip").contains(at))
                compose.onRoot().performTouchInput { click(at) }
                compose.runOnIdle { assertEquals("$tag: $button", forever, closed.lastOrNull()) }
            }
            compose.runOnIdle { assertEquals("$tag: no point on the photo", 0, clicked.size) }
        }
    }

    private fun baseContext(): Context = InstrumentationRegistry.getInstrumentation().targetContext

    private companion object {
        val LANGUAGES = mapOf("en" to "Language", "zh-Hans" to "语言", "de" to "Sprache", "es" to "Idioma", "fr" to "Langue", "ja" to "言語")
        val BUTTONS = listOf("object.stepBack", "object.cancel", "object.done", "object.download", "object.panTip.never")

        fun contextIn(base: Context, language: String, fontScale: Float): Context {
            val wanted = Locale.forLanguageTag(language)
            val configuration = Configuration(base.resources.configuration)
            configuration.setLocale(wanted)
            // 测试平板的系统只认这个旧字段：只用 setLocale(s) 时语言还是系统的。
            @Suppress("DEPRECATION")
            configuration.locale = wanted
            configuration.fontScale = fontScale
            return base.createConfigurationContext(configuration).also {
                check(it.resources.getString(R.string.language) == LANGUAGES[language]) { "No $language texts" }
            }
        }
    }
}
