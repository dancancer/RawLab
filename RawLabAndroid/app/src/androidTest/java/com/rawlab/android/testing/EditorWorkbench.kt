package com.rawlab.android.testing

import androidx.compose.ui.test.*
import androidx.compose.ui.test.junit4.ComposeTestRule
import android.view.KeyEvent
import androidx.test.platform.app.InstrumentationRegistry

fun ComposeTestRule.returnToWorkbench() {
    if (onAllNodesWithTag("workspace-more").fetchSemanticsNodes().isNotEmpty()) {
        InstrumentationRegistry.getInstrumentation().sendKeyDownUpSync(KeyEvent.KEYCODE_BACK)
        waitUntil(5_000) { onAllNodesWithTag("editor-groups").fetchSemanticsNodes().isNotEmpty() }
    }
    onNodeWithTag("editor-groups").assertIsDisplayed()
}

fun ComposeTestRule.requestWorkbenchLeave() {
    onNodeWithTag("workspace-more").assertIsDisplayed()
    InstrumentationRegistry.getInstrumentation().sendKeyDownUpSync(KeyEvent.KEYCODE_BACK)
    val title = com.rawlab.android.i18n.AppStrings.text(com.rawlab.android.R.string.adjustment_leave)
    waitUntil(5_000) { onAllNodesWithText(title).fetchSemanticsNodes().isNotEmpty() }
    onNodeWithText(title).assertIsDisplayed()
}

fun ComposeTestRule.selectWorkbenchGroup(group: String) {
    returnToWorkbench()
    onNodeWithTag("editor-groups").performScrollToNode(hasTestTag("editor-group-$group"))
    onNodeWithTag("editor-group-$group").performClick().assertIsSelected()
}

fun ComposeTestRule.workbenchTool(tool: Int): SemanticsNodeInteraction {
    val group = when (tool) {
        0, 15 -> "looks"
        2, 3, 4, 5, 6, 18, 19 -> "light"
        7, 8, 14, 20, 21 -> "color"
        10, 11 -> "detail"
        16, 17 -> "geometry"
        12, 13, 22, 23 -> "effects"
        24, 25, 26, 27 -> "hdrRendition"
        33, 34 -> "local"
        else -> error("No workbench grid entry for tool $tool")
    }
    selectWorkbenchGroup(group)
    return onNodeWithTag("editor-tool-$tool").performScrollTo().assertIsDisplayed()
}

fun ComposeTestRule.openWorkbenchTool(tool: Int) {
    workbenchTool(tool).assertIsEnabled().performClick()
    onNodeWithTag("editor-parameters").assertIsDisplayed()
    onNodeWithTag("editor-groups").assertDoesNotExist()
}

fun ComposeTestRule.openWorkbenchMore() {
    onNodeWithTag("workspace-more").assertIsDisplayed().performTouchInput { click() }
}

fun ComposeTestRule.dismissWorkbenchMenu() {
    InstrumentationRegistry.getInstrumentation().sendKeyDownUpSync(KeyEvent.KEYCODE_BACK)
    waitUntil(5_000) { onAllNodesWithTag("adjustment-fine").fetchSemanticsNodes().isEmpty() }
    onNodeWithTag("editor-parameters").assertIsDisplayed()
}

fun ComposeTestRule.openEditorMenu() {
    onNodeWithTag("editor-menu").assertIsDisplayed().performTouchInput { click() }
}

fun ComposeTestRule.toggleWorkbenchFine() {
    openWorkbenchMore()
    onNodeWithTag("adjustment-fine").performScrollTo().assertIsDisplayed().performClick()
}

fun ComposeTestRule.assertWorkbenchFine(selected: Boolean) {
    openWorkbenchMore()
    val item = onNodeWithTag("adjustment-fine").performScrollTo().assertIsDisplayed().assertHasClickAction()
    if (selected) item.assertIsSelected() else item.assertIsNotSelected()
    dismissWorkbenchMenu()
}

fun ComposeTestRule.toggleWorkbenchHistogram() {
    if (onAllNodesWithTag("workspace-more").fetchSemanticsNodes().isNotEmpty()) {
        openWorkbenchMore()
        onNodeWithTag("workspace-histogram").assertIsDisplayed().performClick()
    } else {
        openEditorMenu()
        onNodeWithText(com.rawlab.android.i18n.AppStrings.text(com.rawlab.android.R.string.editor_rgb_histogram))
            .performScrollTo().assertIsDisplayed().performClick()
    }
}

fun ComposeTestRule.chooseGeometryMenuItem(tag: String) {
    onNodeWithTag("geometry.ratios").performScrollTo().assertIsDisplayed().performClick()
    onNodeWithTag(tag).performScrollTo().assertIsDisplayed().performClick()
}

fun ComposeTestRule.openGeometryDimensions() {
    chooseGeometryMenuItem("geometry.dimensions")
    onNodeWithTag("adjustment-value-${com.rawlab.android.R.string.geometry_crop_width}").assertIsDisplayed()
}

fun ComposeTestRule.cycleWorkbenchPhotoInfo(label: String) {
    if (onAllNodesWithTag("workspace-more").fetchSemanticsNodes().isNotEmpty()) openWorkbenchMore()
    else openEditorMenu()
    onNodeWithText(label).performScrollTo().assertIsDisplayed().performClick()
}

fun ComposeTestRule.waitUntilEditorReady(model: com.rawlab.android.editor.EditorViewModel, timeoutMs: Long = 180_000) {
    waitUntil(timeoutMs) { model.state.value.let { (it.canExport && !it.previewResizePending) || it.error != null || it.openFailure != null } }
    org.junit.Assert.assertNull(model.state.value.error)
    org.junit.Assert.assertNull(model.state.value.openFailure)
}

fun ComposeTestRule.waitUntilDraftReady(model: com.rawlab.android.editor.EditorViewModel, timeoutMs: Long = 120_000) {
    waitUntil(timeoutMs) { model.state.value.let { it.draftReady || it.error != null } }
    org.junit.Assert.assertNull(model.state.value.error)
}

fun ComposeTestRule.applyWorkbenchDraft(model: com.rawlab.android.editor.EditorViewModel) {
    waitUntilDraftReady(model)
    onNodeWithTag("draft.apply").assertIsEnabled().performClick()
    waitUntilEditorReady(model)
    org.junit.Assert.assertNull(model.state.value.draft)
}

fun ComposeTestRule.cancelWorkbenchDraft(model: com.rawlab.android.editor.EditorViewModel) {
    onNodeWithTag("draft.cancel").assertIsEnabled().performClick()
    waitUntil(30_000) { model.state.value.draft == null }
}

fun ComposeTestRule.setNumericAdjustmentValue(stringResId: Int, text: String) {
    onNodeWithTag("adjustment-value-$stringResId").performScrollTo().performClick()
    onNodeWithTag("adjustment-input").performTextReplacement(text)
    onNodeWithTag("adjustment-input-apply").performClick()
}

fun ComposeTestRule.openWorkbenchMenuItem(tag: String) {
    openEditorMenu()
    onNodeWithTag(tag).performScrollTo().performClick()
}
