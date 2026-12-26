package com.rawlab.android.editor.objectmask

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Close
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.editor.canvas.PhotoInfoOverlay
import com.rawlab.android.photo.PhotoInfo

/** 照片顶上的出错说明，下面接着打开「选择物体」时怎样移动照片的提示。 */
@Composable
internal fun CanvasTopNotices(
    actions: ObjectSelectActions,
    tipAllowed: Boolean,
    info: PhotoInfo?,
    infoMode: Int,
    modifier: Modifier = Modifier,
    error: @Composable () -> Unit,
) {
    val showsTip = tipAllowed && actions.state.showsPanTip
    Column(modifier.fillMaxWidth(), horizontalAlignment = Alignment.CenterHorizontally) {
        Box {
            error()
            if (showsTip) {
                // 左上角的进度说明和照片信息由别处画，这里照样留出它们的高度，提示排在下面。
                BoxWithConstraints(Modifier.alpha(0f).clearAndSetSemantics { }) {
                    val availableHeight = maxHeight
                    Spacer(Modifier.height(48.dp))
                    Box(Modifier.padding(top = 48.dp)) { PhotoInfoOverlay(info, infoMode, {}, availableHeight, endInset = 64.dp, showsButton = false, tagged = false) }
                }
            }
        }
        if (showsTip) ObjectSelectPanTip(actions, Modifier.padding(start = 12.dp, end = 12.dp, top = 4.dp))
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun ObjectSelectPanTip(actions: ObjectSelectActions, modifier: Modifier) {
    FlowRow(
        // 点在卡片上不会落到照片上，旁边照常。
        modifier.widthIn(max = 560.dp).pointerInput(Unit) { }
            .background(Color.Black.copy(alpha = .72f), RoundedCornerShape(10.dp))
            .testTag("object.panTip")
            // 字号最大、画布又矮时放不下整张卡片，滚动后仍能点到按钮。
            .verticalScroll(rememberScrollState())
            .padding(start = 12.dp),
        itemVerticalAlignment = Alignment.CenterVertically,
    ) {
        Text(
            stringResource(R.string.object_pan_tip),
            Modifier.padding(top = 8.dp, bottom = 8.dp, end = 8.dp).testTag("object.panTip.text"),
            color = Color.White,
            style = MaterialTheme.typography.bodySmall,
        )
        Row(verticalAlignment = Alignment.CenterVertically) {
            TextButton(onClick = { actions.closePanTip(true) }, Modifier.testTag("object.panTip.never")) {
                Text(stringResource(R.string.object_pan_tip_never), style = MaterialTheme.typography.labelMedium)
            }
            IconButton(onClick = { actions.closePanTip(false) }, Modifier.testTag("object.panTip.close")) {
                Icon(Icons.Outlined.Close, stringResource(R.string.message_close), Modifier.size(18.dp), tint = Color.White)
            }
        }
    }
}
