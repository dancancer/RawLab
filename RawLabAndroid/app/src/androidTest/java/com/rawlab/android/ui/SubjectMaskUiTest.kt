package com.rawlab.android.ui

import androidx.activity.compose.LocalActivityResultRegistryOwner
import androidx.activity.result.ActivityResultRegistry
import androidx.activity.result.ActivityResultRegistryOwner
import androidx.activity.result.contract.ActivityResultContract
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.test.assertIsDisplayed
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
import com.rawlab.android.editor.controls.LocalMasksControls
import com.rawlab.android.editor.controls.SubjectMaskActions
import com.rawlab.android.engine.AiModelException
import com.rawlab.android.engine.AiModelFailure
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

/** 「选择主体」的面板和设置里的删除，用德语检查。 */
class SubjectMaskUiTest {
    private val compose = createComposeRule()
    @get:Rule val rule = RuleChain.outerRule(LanguageTestRule("de")).around(ForegroundTestRule()).around(compose)

    private var draft by mutableStateOf(AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, EditSettings()))
    private val ready = SubjectMaskUiState(available = true, installed = setOf(FAST), megabytes = SubjectLevel.entries.associateWith { 82 })
    private var state by mutableStateOf(ready)
    private val calls = mutableListOf<Any>()
    private fun actions() = SubjectMaskActions(state, { calls += "select" }, { calls += "cancel" }, { calls += "download" },
        { calls += "cancelDownload" }, { calls += it })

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
        for (tag in listOf("subject.select", "subject.level", "subject.notice")) compose.onNodeWithTag(tag).assertDoesNotExist()

        show(ready)
        assertTouchable("subject.select", "subject.level")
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
            SubjectMaskNotice.NoSubject to "Es wurde kein eindeutiges Motiv gefunden.",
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
