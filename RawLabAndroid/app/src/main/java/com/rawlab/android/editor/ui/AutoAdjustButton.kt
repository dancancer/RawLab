package com.rawlab.android.editor.ui

import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.size
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.PlainTooltip
import androidx.compose.material3.Text
import androidx.compose.material3.TooltipBox
import androidx.compose.material3.TooltipDefaults
import androidx.compose.material3.rememberTooltipState
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.editor.EditorState
import com.rawlab.android.engine.AutoAdjustDisabledReason
import com.rawlab.android.ui.AppIcons

/** 自动调整按钮的界面呈现状态，供界面和单元测试共用。 */
internal sealed interface AutoAdjustButtonPresentation {
    data object Enabled : AutoAdjustButtonPresentation
    data object Running : AutoAdjustButtonPresentation
    data class Unsupported(val reason: AutoAdjustDisabledReason) : AutoAdjustButtonPresentation
    data object Disabled : AutoAdjustButtonPresentation
}

internal fun resolveAutoAdjustButtonPresentation(state: EditorState): AutoAdjustButtonPresentation = when {
    state.autoAdjusting -> AutoAdjustButtonPresentation.Running
    state.canAutoAdjust -> AutoAdjustButtonPresentation.Enabled
    state.autoAdjustDisabledReason != null && state.photo != null && state.controlsEnabled && state.draft == null ->
        AutoAdjustButtonPresentation.Unsupported(state.autoAdjustDisabledReason!!)
    else -> AutoAdjustButtonPresentation.Disabled
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
internal fun WorkspaceAutoAdjustButton(
    state: EditorState,
    onAutoAdjust: () -> Unit,
    onUnavailableClick: (String) -> Unit,
    modifier: Modifier = Modifier,
) {
    val presentation = resolveAutoAdjustButtonPresentation(state)
    val label = stringResource(R.string.auto_adjust)
    val runningLabel = stringResource(R.string.auto_adjusting)
    val reasonText = (presentation as? AutoAdjustButtonPresentation.Unsupported)
        ?.let { stringResource(it.reason.messageRes) }
    val tooltipText = when (presentation) {
        AutoAdjustButtonPresentation.Running -> runningLabel
        is AutoAdjustButtonPresentation.Unsupported -> reasonText ?: label
        else -> label
    }
    val clickable = presentation is AutoAdjustButtonPresentation.Enabled ||
        presentation is AutoAdjustButtonPresentation.Unsupported

    TooltipBox(
        positionProvider = TooltipDefaults.rememberPlainTooltipPositionProvider(),
        tooltip = { PlainTooltip { Text(tooltipText) } },
        state = rememberTooltipState(),
    ) {
        IconButton(
            onClick = {
                when (presentation) {
                    AutoAdjustButtonPresentation.Enabled -> onAutoAdjust()
                    is AutoAdjustButtonPresentation.Unsupported -> reasonText?.let(onUnavailableClick)
                    AutoAdjustButtonPresentation.Running, AutoAdjustButtonPresentation.Disabled -> Unit
                }
            },
            enabled = clickable,
            modifier = modifier
                .testTag("workspace-auto-adjust")
                .semantics {
                    contentDescription = label
                    when (presentation) {
                        AutoAdjustButtonPresentation.Running -> stateDescription = runningLabel
                        is AutoAdjustButtonPresentation.Unsupported -> if (reasonText != null) stateDescription = reasonText
                        else -> Unit
                    }
                },
        ) {
            // 计算时隐藏图标但保留占位并叠加小转圈，避免工具栏跳动。
            Box(contentAlignment = Alignment.Center) {
                val iconAlpha = when (presentation) {
                    AutoAdjustButtonPresentation.Running -> 0f
                    is AutoAdjustButtonPresentation.Unsupported -> 0.38f
                    else -> 1f
                }
                Icon(AppIcons.Outlined.AutoFixHigh, contentDescription = null, modifier = Modifier.alpha(iconAlpha))
                if (presentation is AutoAdjustButtonPresentation.Running) {
                    CircularProgressIndicator(
                        modifier = Modifier.size(18.dp),
                        strokeWidth = 2.dp,
                        color = LocalContentColor.current,
                    )
                }
            }
        }
    }
}
