package com.rawlab.android.ui

import android.graphics.Bitmap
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
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsEnabled
import androidx.compose.ui.test.assertIsNotEnabled
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performTouchInput
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import com.rawlab.android.RawLabTheme
import com.rawlab.android.editor.AdjustmentDraft
import com.rawlab.android.editor.AdjustmentGroup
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
import com.rawlab.android.editor.render.PreviewPair
import com.rawlab.android.engine.AiModelFailure
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.settings.*
import com.rawlab.android.testing.ForegroundTestRule
import com.rawlab.android.testing.LanguageTestRule
import com.rawlab.android.testing.setChineseContent
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.RuleChain

/** 「选择物体」面板布局稳定（提示切换不改变照片尺寸）及带几何变换 + 300% 缩放画布坐标对齐验证。 */
class ObjectSelectUiTest {
    private val compose = createComposeRule()
    @get:Rule val rule = RuleChain.outerRule(LanguageTestRule("de")).around(ForegroundTestRule()).around(compose)

    @Test
    fun messagesNeverResizeThePhotoAcrossEveryHint() {
        var draft by mutableStateOf(AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, EditSettings()))
        var objState by mutableStateOf(
            ObjectSelectUiState(
                available = true,
                isOpen = true,
                hint = ObjectSelectState.Hint.Preparing,
                megabytes = 73,
            ),
        )
        var photoSize = IntSize.Zero
        compose.setChineseContent {
            val density = LocalDensity.current
            CompositionLocalProvider(LocalDensity provides Density(density.density, fontScale = 1.0f)) {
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
        compose.waitForIdle()
        val baselineHeight = photoSize.height
        assertTrue("photo area must have positive height", baselineHeight > 200)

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
        for (candidate in states) {
            compose.runOnIdle { objState = candidate }
            compose.waitForIdle()
            assertEquals("photo height changed for hint=${candidate.hint}", baselineHeight, photoSize.height)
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
}
