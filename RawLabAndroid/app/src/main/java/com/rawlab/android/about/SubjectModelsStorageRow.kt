package com.rawlab.android.about

import android.text.format.Formatter
import android.util.Log
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import com.rawlab.android.R
import java.io.IOException
import kotlinx.coroutines.launch

/** 「选择主体」下载过的模型，磁盘上没有时不显示。[busy] 是正在识别或下载，这时不能删。 */
@Composable
internal fun SubjectModelsStorageRow(busy: Boolean, inspect: suspend () -> Long, remove: suspend () -> Unit) {
    val scope = rememberCoroutineScope()
    var bytes by remember { mutableLongStateOf(0L) }
    var confirming by remember { mutableStateOf(false) }
    var removing by remember { mutableStateOf(false) }
    var failed by remember { mutableStateOf(false) }
    LaunchedEffect(busy) { bytes = inspect() }
    if (bytes == 0L) return
    val size = Formatter.formatShortFileSize(LocalContext.current, bytes)
    CacheItemRow(
        title = stringResource(R.string.settings_subject_models),
        sizeText = size,
        buttonLabel = stringResource(R.string.preset_delete),
        buttonTag = "settings.removeSubjectModels",
        sizeTag = "settings.subjectModelsSize",
        enabled = !busy && !removing,
        cleared = false,
        onClear = { confirming = true },
    )
    if (failed) Text(
        stringResource(R.string.settings_subject_models_failed),
        Modifier.testTag("settings.subjectModelsFailed"),
        style = MaterialTheme.typography.bodySmall,
        color = MaterialTheme.colorScheme.error,
    )
    if (confirming) AlertDialog(
        onDismissRequest = { confirming = false },
        title = { Text(stringResource(R.string.settings_subject_models_remove)) },
        text = { Text(stringResource(R.string.object_model_remove_confirm, ((bytes + 500_000) / 1_000_000).toInt().coerceAtLeast(1))) },
        confirmButton = {
            TextButton(
                onClick = {
                    confirming = false
                    scope.launch {
                        removing = true
                        failed = false
                        try {
                            remove()
                        } catch (error: IOException) {
                            Log.w("RawLabSubjectMask", "Unable to remove the models", error)
                            failed = true
                        } finally {
                            bytes = inspect()
                            removing = false
                        }
                    }
                },
                enabled = !busy,
                modifier = Modifier.testTag("settings.removeSubjectModels.confirm"),
            ) { Text(stringResource(R.string.preset_delete)) }
        },
        dismissButton = { TextButton(onClick = { confirming = false }) { Text(stringResource(R.string.cancel)) } },
    )
}
