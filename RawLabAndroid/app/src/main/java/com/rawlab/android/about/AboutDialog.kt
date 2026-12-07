package com.rawlab.android.about

import android.content.ActivityNotFoundException
import android.content.Intent
import android.net.Uri
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.DialogProperties
import com.rawlab.android.R
import com.rawlab.android.i18n.AppStrings
import com.rawlab.android.i18n.LanguageChoice
import com.rawlab.android.ui.AppIcons

@Composable
fun AboutDialog(
    state: UpdateState,
    onClose: () -> Unit,
    onOpenSettings: () -> Unit = {},
) {
    val context = LocalContext.current
    var linkFailed by remember { mutableStateOf(false) }
    fun open(url: String) {
        try { context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url))) }
        catch (_: ActivityNotFoundException) { linkFailed = true }
    }
    AlertDialog(
        onDismissRequest = onClose,
        properties = DialogProperties(usePlatformDefaultWidth = false),
        modifier = Modifier.padding(horizontal = 24.dp, vertical = 16.dp).widthIn(max = 420.dp),
        title = { Text(stringResource(R.string.about_rawlab)) },
        text = {
            Column(
                Modifier.verticalScroll(rememberScrollState()),
                verticalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                Text(stringResource(R.string.app_version, state.version))
                HorizontalDivider()
                Text(stringResource(R.string.project_author), style = MaterialTheme.typography.titleSmall)
                TextButton(onClick = { open(UpdateRelease.REPOSITORY) }) {
                    Icon(AppIcons.AutoMirrored.Outlined.OpenInNew, null)
                    Spacer(Modifier.width(8.dp))
                    Text(stringResource(R.string.github_repository))
                }
                TextButton(onClick = { open(UpdateRelease.AUTHOR) }) {
                    Icon(AppIcons.AutoMirrored.Outlined.OpenInNew, null)
                    Spacer(Modifier.width(8.dp))
                    Text(stringResource(R.string.author_xiaohongshu))
                }
                if (linkFailed) {
                    Text(stringResource(R.string.browser_unavailable), color = MaterialTheme.colorScheme.error)
                }
            }
        },
        dismissButton = {
            TextButton(
                onClick = {
                    onClose()
                    onOpenSettings()
                },
                modifier = Modifier.testTag("about.openSettings"),
            ) {
                Text(stringResource(R.string.open_settings_button))
            }
        },
        confirmButton = {
            TextButton(onClick = onClose) {
                Text(stringResource(R.string.confirm))
            }
        },
    )
}

@Composable
internal fun LanguageMenu() {
    val context = LocalContext.current
    var expanded by remember { mutableStateOf(false) }
    var failed by remember { mutableStateOf(false) }
    val preference = AppStrings.preference(context)
    val index = LanguageChoice.codes.indexOf(preference).coerceAtLeast(0)
    val systemName = stringResource(R.string.follow_system)
    val label = if (index == 0) systemName else LanguageChoice.nativeNames[index]
    Column {
        Text(stringResource(R.string.language), style = MaterialTheme.typography.labelLarge)
        Box {
            OutlinedButton(onClick = { expanded = true }) { Text(label) }
            DropdownMenu(expanded = expanded, onDismissRequest = { expanded = false }) {
                LanguageChoice.codes.forEachIndexed { i, code ->
                    DropdownMenuItem(text = { Text(if (i == 0) systemName else LanguageChoice.nativeNames[i]) }, onClick = {
                        expanded = false
                        if (code != preference) {
                            try {
                                AppStrings.setPreference(context, code)
                                if (android.os.Build.VERSION.SDK_INT < 33) (context as? android.app.Activity)?.recreate()
                            } catch (_: IllegalStateException) { failed = true }
                        }
                    })
                }
            }
        }
        if (failed) Text(stringResource(R.string.language_save_error), color = MaterialTheme.colorScheme.error)
    }
}
