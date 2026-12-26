package com.rawlab.android.editor.objectmask

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.LiveRegionMode
import androidx.compose.ui.semantics.liveRegion
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.editor.SubjectMaskNotice
import com.rawlab.android.engine.AiModelFailure

private val COMPACT_BUTTON_PADDING = PaddingValues(horizontal = 8.dp, vertical = 8.dp)

/**
 * 「选择物体」打开时替代整个蒙版面板。标准字号下，320 dp 宽时每种语言的提示都放得进预留高度、按钮都排得成一行，
 * 切换状态不会让照片缩放。系统字号调大后放不下就长高、换行，「完成」和提示必须始终完整。
 */
@OptIn(ExperimentalLayoutApi::class)
@Composable
internal fun ObjectSelectControls(actions: ObjectSelectActions, enabled: Boolean) {
    val state = actions.state
    val hint = state.hint
    val missing = hint == ObjectSelectState.Hint.ModelMissing
    val working = hint == ObjectSelectState.Hint.Preparing ||
        hint == ObjectSelectState.Hint.Finding ||
        hint == ObjectSelectState.Hint.Refining

    Column(
        Modifier.fillMaxWidth().padding(vertical = 4.dp).testTag("object.controls"),
        verticalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        // 预留最长的提示：德语 320 dp 下模型说明加计费网络询问共 5 行。
        Row(
            Modifier.fillMaxWidth().heightIn(min = 86.dp * LocalDensity.current.fontScale),
            verticalAlignment = Alignment.Top,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            if (working) {
                CircularProgressIndicator(Modifier.padding(top = 2.dp).size(16.dp), strokeWidth = 2.dp)
            }
            val download = state.download
            if (missing && download != null) {
                ObjectDownloadProgress(download, Modifier.weight(1f))
            } else {
                Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                    Text(
                        text = objectHintText(state),
                        modifier = Modifier.testTag("object.hint").semantics { liveRegion = LiveRegionMode.Polite },
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                    if (missing && state.meteredPrompt) {
                        Text(
                            text = stringResource(R.string.subject_metered),
                            modifier = Modifier.testTag("object.metered").semantics { liveRegion = LiveRegionMode.Polite },
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                }
            }
        }

        FlowRow(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
            if (missing) {
                if (state.download == null) {
                    FilledTonalButton(
                        onClick = actions.download,
                        enabled = enabled,
                        contentPadding = COMPACT_BUTTON_PADDING,
                        modifier = Modifier.testTag("object.download"),
                    ) {
                        Text(stringResource(R.string.object_download_model))
                    }
                }
                TextButton(
                    onClick = actions.cancel,
                    contentPadding = COMPACT_BUTTON_PADDING,
                    modifier = Modifier.testTag("object.cancel"),
                ) {
                    Text(stringResource(R.string.cancel), maxLines = 1, softWrap = false, overflow = TextOverflow.Ellipsis)
                }
            } else {
                TextButton(
                    onClick = actions.stepBack,
                    enabled = enabled && state.canStepBack,
                    contentPadding = COMPACT_BUTTON_PADDING,
                    modifier = Modifier.testTag("object.stepBack"),
                ) {
                    Text(stringResource(R.string.object_step_back), maxLines = 1, softWrap = false, overflow = TextOverflow.Ellipsis)
                }
                TextButton(
                    onClick = actions.cancel,
                    contentPadding = COMPACT_BUTTON_PADDING,
                    modifier = Modifier.testTag("object.cancel"),
                ) {
                    Text(stringResource(R.string.cancel), maxLines = 1, softWrap = false, overflow = TextOverflow.Ellipsis)
                }
                FilledTonalButton(
                    onClick = actions.finish,
                    enabled = enabled && state.canFinish,
                    contentPadding = COMPACT_BUTTON_PADDING,
                    modifier = Modifier.testTag("object.done"),
                ) {
                    Text(stringResource(R.string.object_done), maxLines = 1, softWrap = false, overflow = TextOverflow.Ellipsis)
                }
            }
        }
    }
}

@Composable
private fun ObjectDownloadProgress(download: ObjectModelDownload, modifier: Modifier = Modifier) {
    val installing = download.doneMb >= download.totalMb
    Column(modifier, verticalArrangement = Arrangement.spacedBy(6.dp)) {
        Text(
            text = if (installing) stringResource(R.string.subject_installing)
            else stringResource(R.string.subject_downloading, download.doneMb, download.totalMb),
            modifier = Modifier.testTag("object.downloading"),
            style = MaterialTheme.typography.bodySmall,
        )
        if (installing) LinearProgressIndicator(Modifier.fillMaxWidth())
        else LinearProgressIndicator({ download.doneMb.toFloat() / download.totalMb }, Modifier.fillMaxWidth())
    }
}

@Composable
private fun objectHintText(state: ObjectSelectUiState): String = when (val hint = state.hint) {
    null -> ""
    ObjectSelectState.Hint.ModelMissing -> when {
        state.downloadFailure != null -> downloadFailureText(state.downloadFailure)
        state.damagedModel -> stringResource(R.string.subject_damaged_error)
        else -> stringResource(R.string.subject_model_needed, stringResource(R.string.object_select), state.megabytes)
    }
    ObjectSelectState.Hint.Preparing -> stringResource(R.string.object_hint_preparing)
    ObjectSelectState.Hint.Draw -> stringResource(R.string.object_hint_draw)
    ObjectSelectState.Hint.Finding -> stringResource(R.string.object_hint_finding)
    ObjectSelectState.Hint.Correct -> stringResource(R.string.object_hint_correct)
    ObjectSelectState.Hint.StillWrong -> stringResource(R.string.object_hint_still_wrong)
    ObjectSelectState.Hint.Refining -> stringResource(R.string.object_hint_refining)
    is ObjectSelectState.Hint.NoticeHint -> objectNoticeText(hint.notice)
}

@Composable
private fun downloadFailureText(failure: SubjectMaskNotice.DownloadFailed): String = when (failure.failure) {
    AiModelFailure.NETWORK -> stringResource(R.string.subject_net_error)
    AiModelFailure.SERVER, AiModelFailure.INVALID_CATALOG -> stringResource(R.string.subject_server_error)
    AiModelFailure.DISK_SPACE -> stringResource(R.string.subject_space_error, failure.requiredMb)
    AiModelFailure.FILE_SYSTEM -> stringResource(R.string.subject_write_error)
    AiModelFailure.DAMAGED -> stringResource(R.string.subject_damaged_error)
}

@Composable
internal fun objectNoticeText(notice: ObjectSelectState.Notice): String = when (notice) {
    ObjectSelectState.Notice.NOTHING_FOUND -> stringResource(R.string.object_notice_nothing_found)
    ObjectSelectState.Notice.EDGES_NOT_REFINED -> stringResource(R.string.object_notice_edges_not_refined)
    ObjectSelectState.Notice.PHOTO_CHANGED -> stringResource(R.string.object_notice_photo_changed)
    ObjectSelectState.Notice.TOO_MANY_POINTS -> stringResource(R.string.object_notice_too_many_points)
    ObjectSelectState.Notice.FAILED -> stringResource(R.string.object_failed)
    ObjectSelectState.Notice.UNSUPPORTED -> stringResource(R.string.object_unsupported)
    ObjectSelectState.Notice.MASK_TOO_LARGE -> stringResource(R.string.object_too_complex)
    ObjectSelectState.Notice.OUT_OF_MEMORY -> stringResource(R.string.subject_memory)
    ObjectSelectState.Notice.STACK_FULL -> stringResource(R.string.subject_stack_full)
}
