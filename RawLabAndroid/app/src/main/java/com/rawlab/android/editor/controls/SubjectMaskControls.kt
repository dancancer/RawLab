package com.rawlab.android.editor.controls

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.ArrowDropDown
import androidx.compose.material.icons.outlined.Check
import androidx.compose.material.icons.outlined.Person
import com.rawlab.android.ui.AppIcons
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Icon
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.input.pointer.PointerEventPass
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.LiveRegionMode
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.liveRegion
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.editor.AdjustmentDraft
import com.rawlab.android.editor.SubjectMaskDownload
import com.rawlab.android.editor.SubjectMaskNotice
import com.rawlab.android.editor.SubjectMaskPhase
import com.rawlab.android.editor.SubjectMaskUiState
import com.rawlab.android.editor.objectmask.ObjectSelectActions
import com.rawlab.android.editor.objectmask.objectNoticeText
import com.rawlab.android.engine.AiModelFailure
import com.rawlab.android.engine.SubjectBox
import com.rawlab.android.engine.SubjectLevel
import com.rawlab.android.settings.selectsOnlyObjects

data class SubjectMaskActions(
    val state: SubjectMaskUiState = SubjectMaskUiState(),
    val select: () -> Unit = {},
    val cancel: () -> Unit = {},
    val download: () -> Unit = {},
    val cancelDownload: () -> Unit = {},
    val setLevel: (SubjectLevel) -> Unit = {},
    val setBoxMode: (Boolean) -> Unit = {},
    val setBox: (SubjectBox?) -> Unit = {},
    val back: () -> Unit = {},
    val setWindowReady: (Boolean) -> Unit = {},
    val latestDraft: () -> AdjustmentDraft? = { null },
    val objectSelect: ObjectSelectActions = ObjectSelectActions(),
) {
    val handlesBack: Boolean get() = objectSelect.state.handlesBack || state.handlesBack
    fun handleBack() = if (objectSelect.state.handlesBack) objectSelect.back() else back()
}

private val SubjectLevel.label: Int
    get() = when (this) {
        SubjectLevel.FAST -> R.string.subject_level_fast
        SubjectLevel.BALANCED -> R.string.subject_level_balanced
        SubjectLevel.FINE -> R.string.subject_level_detailed
    }

private val SubjectLevel.hint: Int
    get() = when (this) {
        SubjectLevel.FAST -> R.string.subject_level_fast_hint
        SubjectLevel.BALANCED -> R.string.subject_level_balanced_hint
        SubjectLevel.FINE -> R.string.subject_level_detailed_hint
    }

/** 告诉 [onTouching] 屏幕上有没有按着的手指。比里面的控件先知道，也不影响它们；界面重建时系统会补发一次抬起。 */
internal fun Modifier.reportTouching(onTouching: (Boolean) -> Unit): Modifier = pointerInput(Unit) {
    awaitPointerEventScope {
        while (true) onTouching(awaitPointerEvent(PointerEventPass.Initial).changes.any { it.pressed })
    }
}

/** 「选择主体」那一行，和它下面的说明、下载进度。[comparing] 时照片上画不了框。 */
@OptIn(ExperimentalLayoutApi::class)
@Composable
internal fun SubjectMaskControls(subject: SubjectMaskActions, draft: AdjustmentDraft, enabled: Boolean, comparing: Boolean) {
    val state = subject.state
    val detecting = state.phase == SubjectMaskPhase.Detecting
    Column(Modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Box(contentAlignment = Alignment.CenterStart) {
            // 识别时这一行藏起来但仍占着位置，下面的内容不会上下跳。
            FlowRow(
                if (detecting) Modifier.alpha(0f).clearAndSetSemantics {} else Modifier,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalArrangement = Arrangement.Center,
            ) {
                FilledTonalButton(
                    onClick = subject.select,
                    enabled = enabled && state.canSelect(draft),
                    contentPadding = PaddingValues(horizontal = 12.dp, vertical = 6.dp),
                    modifier = Modifier.testTag("subject.select"),
                ) {
                    Icon(Icons.Outlined.Person, null, Modifier.size(18.dp))
                    Spacer(Modifier.width(4.dp))
                    Text(stringResource(R.string.subject_select))
                }
                if (subject.objectSelect.state.available) FilledTonalButton(
                    onClick = subject.objectSelect.open,
                    enabled = enabled && subject.objectSelect.state.canOpen(draft, comparing, detecting),
                    contentPadding = PaddingValues(horizontal = 12.dp, vertical = 6.dp),
                    modifier = Modifier.testTag("object.select"),
                ) {
                    Icon(AppIcons.Outlined.CenterFocusStrong, null, Modifier.size(18.dp))
                    Spacer(Modifier.width(4.dp))
                    Text(stringResource(R.string.object_select))
                }
                FilterChip(
                    selected = state.boxMode,
                    onClick = { subject.setBoxMode(!state.boxMode) },
                    enabled = enabled && !detecting && (!comparing || state.boxMode),
                    label = { Text(stringResource(R.string.subject_box)) },
                    modifier = Modifier.testTag("subject.box"),
                )
                SubjectLevelMenu(state, enabled && !detecting, subject.setLevel)
            }
            if (detecting) Row(
                Modifier.testTag("subject.detecting"),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                CircularProgressIndicator(Modifier.padding(start = 4.dp).size(18.dp), strokeWidth = 2.dp)
                Text(
                    stringResource(R.string.subject_detecting),
                    Modifier.weight(1f, fill = false).semantics { liveRegion = LiveRegionMode.Polite },
                    style = MaterialTheme.typography.labelLarge,
                )
                TextButton(onClick = subject.cancel, modifier = Modifier.testTag("subject.cancel")) {
                    Text(stringResource(R.string.cancel))
                }
            }
        }
        val notices = listOfNotNull(
            state.notice?.let { noticeText(it) },
            subject.objectSelect.state.closedNotice?.let { objectNoticeText(it) },
            if (state.unsupported) stringResource(R.string.subject_unsupported) else null,
            if (state.lensChanged && !detecting) stringResource(
                if (draft.value.localMasks.selectsOnlyObjects) R.string.object_notice_photo_changed else R.string.subject_lens_changed,
            ) else null,
        )
        for (notice in notices) Text(
            notice,
            Modifier.testTag("subject.notice").semantics { liveRegion = LiveRegionMode.Polite },
            style = MaterialTheme.typography.bodySmall,
        )
        if (state.boxMode && !detecting && !comparing && state.notice == null) Text(
            stringResource(if (state.box == null) R.string.subject_box_draw else R.string.subject_box_adjust),
            Modifier.testTag("subject.boxHint"),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        (state.phase as? SubjectMaskPhase.NeedsModel)?.let { prompt ->
            SubjectModelPrompt(prompt, enabled && state.download == null, subject)
        }
        state.download?.let { SubjectDownloadProgress(it, subject.cancelDownload) }
    }
}

@Composable
private fun SubjectLevelMenu(state: SubjectMaskUiState, enabled: Boolean, onLevel: (SubjectLevel) -> Unit) {
    var open by remember { mutableStateOf(false) }
    val action = stringResource(R.string.subject_level_action, stringResource(state.level.label))
    Box {
        TextButton(
            onClick = { open = true },
            enabled = enabled,
            contentPadding = PaddingValues(start = 12.dp, end = 4.dp),
            modifier = Modifier.testTag("subject.level"),
        ) {
            Text(stringResource(state.level.label), Modifier.clearAndSetSemantics { contentDescription = action })
            Icon(Icons.Outlined.ArrowDropDown, null)
        }
        DropdownMenu(open, { open = false }) {
            for (level in SubjectLevel.entries) DropdownMenuItem(
                text = {
                    Column(Modifier.padding(vertical = 6.dp)) {
                        Text(stringResource(level.label))
                        Text(
                            stringResource(level.hint),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                        Text(
                            if (level in state.installed) stringResource(R.string.subject_level_downloaded)
                            else stringResource(R.string.subject_level_size, state.megabytes[level] ?: 0),
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                },
                leadingIcon = { if (level == state.level) Icon(Icons.Outlined.Check, null) },
                onClick = { open = false; onLevel(level) },
                modifier = Modifier.testTag("subject.level.${level.name}").semantics { selected = level == state.level },
            )
        }
    }
}

/** 用某一档要先下载。[canDownload] 为 false 时另一档正在下载。 */
@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun SubjectModelPrompt(prompt: SubjectMaskPhase.NeedsModel, canDownload: Boolean, subject: SubjectMaskActions) {
    val level = stringResource(prompt.level.label)
    Text(
        if (prompt.insteadOf == null) stringResource(R.string.subject_model_needed, level, prompt.megabytes)
        else stringResource(R.string.subject_model_lower, stringResource(prompt.insteadOf.label), level, prompt.megabytes),
        Modifier.testTag("subject.prompt").semantics { liveRegion = LiveRegionMode.Polite },
        style = MaterialTheme.typography.bodySmall,
    )
    if (prompt.metered) Text(
        stringResource(R.string.subject_metered),
        Modifier.semantics { liveRegion = LiveRegionMode.Polite },
        style = MaterialTheme.typography.bodySmall,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
    )
    FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        FilledTonalButton(onClick = subject.download, enabled = canDownload, modifier = Modifier.testTag("subject.download")) {
            Text(stringResource(R.string.subject_download))
        }
        TextButton(onClick = subject.cancel, modifier = Modifier.testTag("subject.dismiss")) {
            Text(stringResource(R.string.cancel))
        }
    }
}

@Composable
private fun SubjectDownloadProgress(download: SubjectMaskDownload, onCancel: () -> Unit) {
    val installing = download.doneMb >= download.totalMb
    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            Text(
                if (installing) stringResource(R.string.subject_installing)
                else stringResource(R.string.subject_downloading, download.doneMb, download.totalMb),
                Modifier.testTag("subject.downloading"),
                style = MaterialTheme.typography.bodySmall,
            )
            if (installing) LinearProgressIndicator(Modifier.fillMaxWidth())
            else LinearProgressIndicator({ download.doneMb.toFloat() / download.totalMb }, Modifier.fillMaxWidth())
        }
        TextButton(onClick = onCancel, modifier = Modifier.testTag("subject.cancelDownload")) {
            Text(stringResource(R.string.cancel))
        }
    }
}

@Composable
private fun noticeText(notice: SubjectMaskNotice): String = when (notice) {
    is SubjectMaskNotice.Added -> listOfNotNull(
        if (notice.used == notice.chosen) null
        else stringResource(R.string.subject_used_lower, stringResource(notice.chosen.label), stringResource(notice.used.label)),
        when {
            notice.overlayHidden -> stringResource(R.string.subject_added_hidden)
            !notice.selected -> stringResource(R.string.subject_added)
            else -> null
        },
    ).joinToString("\n")
    is SubjectMaskNotice.NoSubject -> when {
        !notice.inBox -> stringResource(R.string.subject_none) + "\n" + stringResource(R.string.subject_none_hint)
        notice.finest -> stringResource(R.string.subject_none_in_box_finest)
        else -> stringResource(R.string.subject_none_in_box)
    }
    is SubjectMaskNotice.DownloadFailed -> when (notice.failure) {
        AiModelFailure.NETWORK -> stringResource(R.string.subject_net_error)
        AiModelFailure.SERVER, AiModelFailure.INVALID_CATALOG -> stringResource(R.string.subject_server_error)
        AiModelFailure.DISK_SPACE -> stringResource(R.string.subject_space_error, notice.requiredMb)
        AiModelFailure.FILE_SYSTEM -> stringResource(R.string.subject_write_error)
        AiModelFailure.DAMAGED -> stringResource(R.string.subject_damaged_error)
    }
    SubjectMaskNotice.OutOfMemory -> stringResource(R.string.subject_memory)
    SubjectMaskNotice.TooComplex -> stringResource(R.string.subject_too_complex)
    SubjectMaskNotice.StackFull -> stringResource(R.string.subject_stack_full)
    SubjectMaskNotice.Failed -> stringResource(R.string.subject_failed) + "\n" + stringResource(R.string.subject_failed_hint)
}
