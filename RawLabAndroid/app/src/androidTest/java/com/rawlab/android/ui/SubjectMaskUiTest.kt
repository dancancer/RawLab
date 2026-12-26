package com.rawlab.android.ui

import android.graphics.Bitmap
import androidx.activity.compose.LocalActivityResultRegistryOwner
import androidx.activity.result.ActivityResultRegistry
import androidx.activity.result.ActivityResultRegistryOwner
import androidx.activity.result.contract.ActivityResultContract
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsEnabled
import androidx.compose.ui.test.assertIsNotEnabled
import androidx.compose.ui.test.assertIsSelected
import androidx.compose.ui.test.assertTextEquals
import androidx.compose.ui.test.hasAnyAncestor
import androidx.compose.ui.test.hasTestTag
import androidx.compose.ui.test.hasText
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.compose.ui.test.onNodeWithContentDescription
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTouchInput
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.dp
import androidx.core.app.ActivityOptionsCompat
import com.rawlab.android.RawLabTheme
import com.rawlab.android.about.SettingsDialog
import com.rawlab.android.about.SubjectModelsStorageRow
import com.rawlab.android.about.UpdateState
import com.rawlab.android.editor.AdjustmentDraft
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.SubjectMaskDownload
import com.rawlab.android.editor.SubjectMaskNotice
import com.rawlab.android.editor.SubjectMaskPhase
import com.rawlab.android.editor.SubjectMaskUiState
import com.rawlab.android.editor.canvas.MaskCanvasState
import com.rawlab.android.editor.canvas.PhotoCanvas
import com.rawlab.android.editor.canvas.PhotoCanvasState
import com.rawlab.android.editor.controls.LocalMasksControls
import com.rawlab.android.editor.controls.SubjectMaskActions
import com.rawlab.android.editor.render.PreviewPair
import com.rawlab.android.engine.AiModelException
import com.rawlab.android.engine.AiModelFailure
import com.rawlab.android.engine.SubjectBox
import com.rawlab.android.engine.SubjectLevel
import com.rawlab.android.engine.SubjectLevel.BALANCED
import com.rawlab.android.engine.SubjectLevel.FAST
import com.rawlab.android.engine.SubjectLevel.FINE
import com.rawlab.android.settings.*
import com.rawlab.android.testing.ForegroundTestRule
import com.rawlab.android.testing.LanguageTestRule
import com.rawlab.android.testing.setChineseContent
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.RuleChain

/** 「选择主体」的面板、画框和设置里的删除，用德语检查。 */
class SubjectMaskUiTest {
    private val compose = createComposeRule()
    @get:Rule val rule = RuleChain.outerRule(LanguageTestRule("de")).around(ForegroundTestRule()).around(compose)

    private var draft by mutableStateOf(AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, EditSettings()))
    private val ready = SubjectMaskUiState(available = true, installed = setOf(FAST), megabytes = SubjectLevel.entries.associateWith { 82 })
    private var state by mutableStateOf(ready)
    private val calls = mutableListOf<Any>()
    private fun actions() = SubjectMaskActions(state, { calls += "select" }, { calls += "cancel" }, { calls += "download" },
        { calls += "cancelDownload" }, { calls += it }, { state = state.copy(boxMode = it) }, { state = state.copy(box = it) })

    /** 小屏手机、最大字号，加上较长的德语文案。 */
    private fun showPanel(fontScale: Float = 2f, comparing: Boolean = false) = compose.setChineseContent {
        val density = LocalDensity.current
        CompositionLocalProvider(LocalDensity provides Density(density.density, fontScale = fontScale)) {
            RawLabTheme {
                Box(Modifier.size(320.dp, 640.dp).verticalScroll(rememberScrollState())) {
                    LocalMasksControls(draft, enabled = true, colorEyedropperEnabled = false, onToggleColorEyedropper = {},
                        subjectMask = actions(), comparing = comparing) { next, _ -> draft = next }
                }
            }
        }
    }

    private fun show(next: SubjectMaskUiState) = compose.runOnIdle { state = next }

    private fun assertTouchable(vararg tags: String) {
        val least = with(compose.density) { 47.5.dp.toPx() }
        for (tag in tags) {
            val target = compose.onNodeWithTag(tag).performScrollTo().assertIsDisplayed().fetchSemanticsNode().touchBoundsInRoot
            assertTrue("$tag is ${target.width} x ${target.height}, not $least", target.width >= least && target.height >= least)
        }
    }

    @Test fun theRowFitsASmallScreenAndStaysInPlaceWhileSelecting() {
        show(SubjectMaskUiState())
        showPanel()
        for (tag in listOf("subject.select", "subject.box", "subject.level", "subject.notice")) compose.onNodeWithTag(tag).assertDoesNotExist()

        show(ready)
        assertTouchable("subject.select", "subject.box", "subject.level")
        compose.onNodeWithContentDescription("Detailstufe: Ausgewogen").assertExists()
        fun below() = compose.onNodeWithText("Tippe auf +", substring = true).fetchSemanticsNode().positionInRoot
        compose.onNodeWithTag("subject.select").performScrollTo().performClick()
        val before = below()
        show(ready.copy(phase = SubjectMaskPhase.Detecting))
        assertEquals("nothing below moves", before, below())
        compose.onNodeWithTag("subject.select").assertDoesNotExist()
        compose.onNodeWithText("Motiv wird erkannt …").assertIsDisplayed()
        assertTouchable("subject.cancel")
        compose.onNodeWithTag("subject.cancel").performClick()

        show(ready.copy(phase = SubjectMaskPhase.NeedsModel(BALANCED, insteadOf = FINE, megabytes = 82, metered = true)))
        assertTouchable("subject.download", "subject.dismiss")
        compose.onNodeWithTag("subject.prompt").assertTextEquals("„Detailliert“ ist diesmal nicht möglich. Stattdessen können Sie " +
            "„Ausgewogen“ verwenden. Dafür muss einmalig ein Modell geladen werden (ca. 82 MB).")
        compose.onNodeWithText("In diesem Netzwerk können Kosten für die Datennutzung anfallen.").performScrollTo().assertIsDisplayed()
        compose.onNodeWithTag("subject.download").performScrollTo().performClick()
        compose.onNodeWithTag("subject.dismiss").performScrollTo().performClick()
        show(ready.copy(phase = SubjectMaskPhase.NeedsModel(BALANCED, null, 82, metered = false), download = SubjectMaskDownload(FINE, 12, 82)))
        compose.onNodeWithTag("subject.prompt").assertTextEquals("Für „Ausgewogen“ muss einmalig ein Modell geladen werden (ca. 82 MB).")
        compose.onNodeWithTag("subject.download").assertIsNotEnabled()
        compose.onNodeWithTag("subject.downloading").assertTextEquals("Modell wird geladen … 12 / 82 MB")
        assertTouchable("subject.cancelDownload")
        show(ready.copy(download = SubjectMaskDownload(FINE, 82, 82)))
        compose.onNodeWithTag("subject.downloading").assertTextEquals("Modell wird geprüft und installiert …")
        compose.onNodeWithTag("subject.cancelDownload").performScrollTo().performClick()
        compose.runOnIdle { assertEquals(listOf("select", "cancel", "download", "cancel", "cancelDownload"), calls) }
    }

    @Test fun everyOutcomeIsExplainedInItsOwnWords() {
        showPanel(fontScale = 1f)
        fun failed(failure: AiModelFailure, megabytes: Int = 0) = SubjectMaskNotice.DownloadFailed(failure, megabytes)
        val expected = mapOf(
            SubjectMaskNotice.Added(true, false, chosen = FINE, used = FAST) to "„Detailliert“ konnte diesmal nicht abgeschlossen werden. Stattdessen wurde „Schnell“ verwendet.",
            SubjectMaskNotice.Added(false, false, BALANCED, BALANCED) to "Die Maske „Motiv“ wurde hinzugefügt.",
            SubjectMaskNotice.Added(false, true, BALANCED, BALANCED) to "Die Maske „Motiv“ wurde hinzugefügt. „Maskenüberlagerung“ ist aus, daher sieht das Foto unverändert aus.",
            SubjectMaskNotice.NoSubject(inBox = false, finest = true) to "Es wurde kein eindeutiges Motiv gefunden.\nSchalten Sie „Auf Rahmen begrenzen“ ein, ziehen Sie einen Rahmen um das Motiv und versuchen Sie es erneut.",
            SubjectMaskNotice.NoSubject(inBox = true, finest = false) to "Im Rahmen wurde kein eindeutiges Motiv gefunden. Ziehen Sie einen größeren Rahmen oder wählen Sie eine höhere Detailstufe.",
            SubjectMaskNotice.NoSubject(inBox = true, finest = true) to "Im Rahmen wurde kein eindeutiges Motiv gefunden. Ziehen Sie einen größeren Rahmen und versuchen Sie es erneut.",
            failed(AiModelFailure.NETWORK) to "Der Download wurde nicht abgeschlossen. Prüfen Sie die Verbindung und versuchen Sie es erneut.",
            failed(AiModelFailure.SERVER) to "Das Modell ist derzeit nicht verfügbar. Versuchen Sie es später erneut oder aktualisieren Sie RawLab.",
            failed(AiModelFailure.DISK_SPACE, 246) to "Nicht genügend Speicherplatz. Es müssen etwa 246 MB frei sein.",
            failed(AiModelFailure.FILE_SYSTEM) to "Das Modell konnte nicht gespeichert werden. Prüfen Sie den Speicherplatz und versuchen Sie es erneut.",
            failed(AiModelFailure.DAMAGED) to "Die geladene Datei war unvollständig und wurde gelöscht. Laden Sie sie erneut.",
            SubjectMaskNotice.OutOfMemory to "Es ist nicht genügend Arbeitsspeicher frei. Schließen Sie einige Apps und versuchen Sie es erneut.",
            SubjectMaskNotice.TooComplex to "Der Umriss des Motivs ist zu komplex, die Maske überschreitet die maximale Größe.",
            SubjectMaskNotice.StackFull to "Die Maskendaten haben das Limit erreicht. Löschen Sie zuerst nicht mehr benötigte Masken.",
            SubjectMaskNotice.Failed to "Das Motiv konnte nicht ausgewählt werden. Versuchen Sie es erneut.\nWenn das wiederholt passiert, löschen Sie die Modelle unter „Einstellungen → Speicher & Cache“ und laden Sie sie erneut.",
        )
        val notice = compose.onNodeWithTag("subject.notice")
        for ((what, text) in expected) {
            show(ready.copy(notice = what))
            notice.performScrollTo().assertIsDisplayed().assertTextEquals(text)
        }
        show(ready.copy(unsupported = true))
        notice.assertTextEquals("„Motiv auswählen“ wird auf diesem Gerät nicht unterstützt.")
        compose.onNodeWithTag("subject.select").assertIsNotEnabled()
        show(ready.copy(lensChanged = true))
        notice.assertTextEquals("Die Fotoeinstellungen haben sich geändert. Wählen Sie das Motiv erneut aus.")
        show(ready.copy(lensChanged = true, phase = SubjectMaskPhase.Detecting))
        notice.assertDoesNotExist()
        show(ready)
        notice.assertDoesNotExist()
    }

    @Test fun theLevelMenuSaysWhatEachLevelCosts() {
        showPanel(fontScale = 1f)
        compose.onNodeWithTag("subject.level").performClick()
        fun line(level: SubjectLevel, text: String) =
            compose.onNode(hasText(text) and (hasTestTag("subject.level.$level") or hasAnyAncestor(hasTestTag("subject.level.$level"))))
        line(FAST, "Geladen").assertExists()
        line(BALANCED, "82 MB Download").assertExists()
        line(FINE, "Am langsamsten, mit den feinsten Kanten. Benötigt am meisten Arbeitsspeicher.").assertExists()
        compose.onNodeWithTag("subject.level.BALANCED").assertIsSelected()
        compose.onNodeWithTag("subject.level.FINE").performClick()
        compose.onNodeWithTag("subject.level.FINE").assertDoesNotExist()
        compose.runOnIdle { assertEquals(listOf<Any>(FINE), calls) }
    }

    @Test fun theBoxSwitchAsksForABoxFirst() {
        var comparing by mutableStateOf(false)
        compose.setChineseContent {
            RawLabTheme {
                Column(Modifier.size(320.dp, 640.dp)) {
                    LocalMasksControls(draft, true, false, {}, actions(), comparing) { next, _ -> draft = next }
                }
            }
        }
        compose.onNodeWithTag("subject.select").assertIsEnabled()
        compose.onNodeWithTag("subject.box").performClick().assertIsSelected()
        compose.onNodeWithTag("subject.select").assertIsNotEnabled()
        val hint = compose.onNodeWithTag("subject.boxHint")
        hint.assertTextEquals("Ziehen Sie auf dem Foto einen Rahmen um das Motiv. Gesucht wird nur darin.")
        show(state.copy(box = SubjectBox(.2f, .2f, .6f, .6f)))
        hint.assertTextEquals("Ecke ziehen: Größe ändern. Innen ziehen: verschieben. Außerhalb ziehen: neuen Rahmen zeichnen.")
        compose.onNodeWithTag("subject.select").assertIsEnabled()
        // 对比视图里画不了框：不能打开，已经打开的还能关掉。
        compose.runOnIdle { comparing = true }
        hint.assertDoesNotExist()
        compose.onNodeWithTag("subject.box").assertIsEnabled().performClick()
        compose.onNodeWithTag("subject.box").assertIsNotEnabled()
    }

    @Test fun aFingerDrawsTheBoxInsteadOfPaintingAndASecondFingerTakesItBack() {
        val image = LocalMaskComponent(id = "image", kind = MaskComponentKind.RASTER, raster = RasterMask(4, 4, "AQ+/Zg=="))
        draft = AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS,
            EditSettings(localMasks = LocalMaskStackSettings(listOf(LocalMaskLayer(id = "layer", components = listOf(image))))))
        val start = draft
        state = ready.copy(boxMode = true)
        val pair = Bitmap.createBitmap(600, 600, Bitmap.Config.ARGB_8888).let { PreviewPair(it, it, 5500f, 0f) }
        compose.setChineseContent {
            RawLabTheme {
                Box(Modifier.size(with(LocalDensity.current) { 600.toDp() })) {
                    PhotoCanvas(pair = pair, compare = false, filename = "test.jpg", state = remember { PhotoCanvasState() }, showOverlays = false,
                        maskCanvas = MaskCanvasState(draft, onUpdateDraft = { next, _ -> draft = next }, subject = actions()))
                }
            }
        }
        val canvas = compose.onNodeWithTag("photo-canvas")
        val outline = compose.onNodeWithTag("subject.boxOutline")
        outline.assertDoesNotExist()
        canvas.performTouchInput { down(Offset(150f, 150f)); moveTo(Offset(300f, 300f)); moveTo(Offset(450f, 450f)) }
        outline.assertExists()
        canvas.performTouchInput { up() }
        val box = compose.runOnIdle { state.box!! }
        assertArrayEquals(floatArrayOf(.25f, .25f, .75f, .75f), floatArrayOf(box.x0, box.y0, box.x1, box.y1), .01f)

        canvas.performTouchInput { down(0, Offset(300f, 300f)); moveTo(0, Offset(360f, 360f)) }
        compose.runOnIdle { assertNotEquals(box, state.box) }
        canvas.performTouchInput { down(1, Offset(500f, 500f)); moveTo(1, Offset(550f, 550f)); up(1); up(0) }
        compose.runOnIdle {
            assertEquals(box, state.box)
            assertSame("nothing was painted", start, draft)
        }

        show(state.copy(phase = SubjectMaskPhase.Detecting))
        outline.assertExists()
        canvas.performTouchInput { down(Offset(100f, 300f)); moveTo(Offset(300f, 300f)); up() }
        compose.runOnIdle {
            assertEquals(box, state.box)
            assertEquals("the brush works while selecting", 2, draft.value.localMasks.layers.single().components.size)
        }
    }

    @Test fun theModelsCanBeRemovedInTheSettings() {
        var bytes by mutableStateOf(0L)
        var busy by mutableStateOf(true)
        var fails = true
        val results = object : ActivityResultRegistryOwner {
            override val activityResultRegistry = object : ActivityResultRegistry() {
                override fun <I, O> onLaunch(requestCode: Int, contract: ActivityResultContract<I, O>, input: I, options: ActivityOptionsCompat?) = Unit
            }
        }
        compose.setChineseContent {
            CompositionLocalProvider(LocalActivityResultRegistryOwner provides results) {
                RawLabTheme {
                    SettingsDialog(UpdateState("1.0"), {}, {}, {}, subjectModels = {
                        SubjectModelsStorageRow(busy, { bytes }) {
                            if (fails) throw AiModelException(AiModelFailure.FILE_SYSTEM, "test")
                            bytes = 0
                        }
                    })
                }
            }
        }
        val remove = compose.onNodeWithTag("settings.removeSubjectModels")
        compose.onNodeWithTag("settings.tab.storage").performScrollTo().performClick()
        compose.waitForIdle()
        remove.assertDoesNotExist()

        compose.runOnIdle { bytes = 96_000_000; busy = false }
        compose.onNodeWithTag("settings.subjectModelsSize").performScrollTo().assertIsDisplayed().assertTextEquals("96 MB")
        compose.runOnIdle { busy = true }
        remove.assertIsNotEnabled()
        compose.runOnIdle { busy = false }
        remove.performScrollTo().performClick()
        compose.onNodeWithText("Dadurch werden ca. 96 MB Speicherplatz frei.", substring = true).assertIsDisplayed()
        compose.onNodeWithTag("settings.removeSubjectModels.confirm").performClick()
        compose.onNodeWithTag("settings.subjectModelsFailed").performScrollTo().assertIsDisplayed()

        fails = false
        remove.performScrollTo().performClick()
        compose.onNodeWithTag("settings.removeSubjectModels.confirm").performClick()
        compose.waitForIdle()
        remove.assertDoesNotExist()
    }
}
