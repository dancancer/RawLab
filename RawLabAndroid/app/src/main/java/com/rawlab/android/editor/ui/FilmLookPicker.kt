package com.rawlab.android.editor.ui

import android.graphics.Bitmap
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.selection.selectable
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Delete
import androidx.compose.material.icons.outlined.Edit
import androidx.compose.material.icons.outlined.MoreVert
import androidx.compose.material.icons.outlined.Warning
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Icon
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.VerticalDivider
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.snapshotFlow
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.analytics.UsageFilmKind
import com.rawlab.android.looks.FilmStripItem
import com.rawlab.android.looks.LookBrowserCategory
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.Film
import com.rawlab.android.ui.AppIcons
import com.rawlab.android.ui.ToolIcon
import com.rawlab.android.ui.assetBitmap
import kotlinx.coroutines.flow.distinctUntilChanged

@Composable
internal fun FilmLookPicker(
    filmItems: List<FilmStripItem>,
    bundledFilms: List<Film>,
    edits: EditSettings,
    parameterEnabled: Boolean,
    manageEnabled: Boolean,
    lookCategory: LookBrowserCategory,
    onCategoryChange: (LookBrowserCategory) -> Unit,
    lookQuery: String,
    onQueryChange: (String) -> Unit,
    lookSearchExpanded: Boolean,
    onSearchExpandedChange: (Boolean) -> Unit,
    onImportLook: () -> Unit,
    onSelectFilm: (String) -> Boolean,
    onFilmSelected: (UsageFilmKind) -> Unit,
    menuLookId: String?,
    onMenuLookIdChange: (String?) -> Unit,
    onRequestRenameLook: (id: String, currentName: String) -> Unit,
    onRequestDeleteLook: (id: String) -> Unit,
    previews: Map<String, Bitmap> = emptyMap(),
    onFilmWindowChange: (orderedIds: List<String>, visibleIds: Set<String>) -> Unit = { _, _ -> },
    livePreviewsEnabled: Boolean = true,
    onLivePreviewsEnabledChange: (Boolean) -> Unit = {},
) {
    val listState = rememberLazyListState()
    val orderedIds = remember(filmItems) { filmItems.map { it.look.id } }
    val liveOrderedIds by rememberUpdatedState(orderedIds)
    val liveOnWindowChange by rememberUpdatedState(onFilmWindowChange)

    LaunchedEffect(listState, orderedIds) {
        snapshotFlow {
            listState.layoutInfo.visibleItemsInfo.mapNotNull { it.key as? String }.toSet()
        }
            .distinctUntilChanged()
            .collect { visibleIds ->
                liveOnWindowChange(liveOrderedIds, visibleIds)
            }
    }
    DisposableEffect(Unit) {
        onDispose { liveOnWindowChange(emptyList(), emptySet()) }
    }

    LookBrowserControls(
        category = lookCategory,
        onCategory = onCategoryChange,
        query = lookQuery,
        onQuery = onQueryChange,
        searchExpanded = lookSearchExpanded,
        onSearchExpanded = onSearchExpandedChange,
        canImport = parameterEnabled,
        onImport = onImportLook,
        livePreviewsEnabled = livePreviewsEnabled,
        onLivePreviewsEnabledChange = onLivePreviewsEnabledChange,
    )
    if (filmItems.isEmpty()) {
        Column(Modifier.fillMaxWidth().testTag("looks.empty"), horizontalAlignment = Alignment.CenterHorizontally) {
            Text(stringResource(R.string.look_search_empty))
            TextButton({
                if (lookQuery.isEmpty()) onCategoryChange(LookBrowserCategory.ALL)
                else {
                    onQueryChange("")
                    onSearchExpandedChange(false)
                }
            }) {
                Text(stringResource(if (lookQuery.isEmpty()) R.string.look_category_all else R.string.look_search_clear))
            }
        }
    }
    LazyRow(
        state = listState,
        modifier = Modifier.fillMaxWidth().testTag("film-look-choices"),
        contentPadding = PaddingValues(horizontal = 12.dp, vertical = 4.dp),
        horizontalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        items(filmItems, key = { it.look.id }) { item ->
            FilmLookCard(
                item = item,
                bundledFilms = bundledFilms,
                edits = edits,
                parameterEnabled = parameterEnabled,
                manageEnabled = manageEnabled,
                livePreview = previews[item.look.id],
                menuExpanded = menuLookId == item.look.id,
                onSelectFilm = onSelectFilm,
                onFilmSelected = onFilmSelected,
                onMenuOpen = { onMenuLookIdChange(item.look.id) },
                onMenuDismiss = { onMenuLookIdChange(null) },
                onRequestRenameLook = onRequestRenameLook,
                onRequestDeleteLook = onRequestDeleteLook,
            )
        }
    }
}

@Composable
private fun FilmLookCard(
    item: FilmStripItem,
    bundledFilms: List<Film>,
    edits: EditSettings,
    parameterEnabled: Boolean,
    manageEnabled: Boolean,
    livePreview: Bitmap?,
    menuExpanded: Boolean,
    onSelectFilm: (String) -> Boolean,
    onFilmSelected: (UsageFilmKind) -> Unit,
    onMenuOpen: () -> Unit,
    onMenuDismiss: () -> Unit,
    onRequestRenameLook: (id: String, currentName: String) -> Unit,
    onRequestDeleteLook: (id: String) -> Unit,
) {
    val look = item.look
    val builtIn = bundledFilms.firstOrNull { it.id == look.id }
    val activeLive = livePreview?.takeUnless { it.isRecycled }
    val staticArtwork = if (activeLive == null && builtIn?.file != null) {
        assetBitmap("artwork/${builtIn.artworkName}.png", 80.dp)
    } else {
        null
    }
    val isSelected = edits.film == look.id
    Row(verticalAlignment = Alignment.CenterVertically) {
        if (item.startsGroup) {
            VerticalDivider(
                Modifier
                    .height(LookPreviewCardSpec.FILM_GROUP_DIVIDER_HEIGHT)
                    .padding(horizontal = 12.dp)
                    .testTag("film-group-divider-${look.id}"),
            )
        }
        Box(Modifier.width(LookPreviewCardSpec.CARD_WIDTH)) {
            Column(
                Modifier
                    .fillMaxWidth()
                    .selectable(
                        selected = isSelected,
                        enabled = parameterEnabled && look.available,
                        role = Role.RadioButton,
                        onClick = {
                            if (onSelectFilm(look.id) && filmSelectionChanged(edits, look.id)) {
                                onFilmSelected(
                                    when {
                                        look.managed -> UsageFilmKind.Custom
                                        look.id == "neutral" -> UsageFilmKind.None
                                        else -> UsageFilmKind.BuiltIn
                                    },
                                )
                            }
                        },
                    ),
                horizontalAlignment = Alignment.CenterHorizontally,
            ) {
                LookPreviewFrame(
                    livePreview = activeLive,
                    staticArtwork = staticArtwork,
                    fallbackArtworkSize = LookPreviewCardSpec.FALLBACK_FILM_ARTWORK_SIZE,
                    fallbackIcon = AppIcons.Outlined.Image,
                    fallbackIconTint = LocalContentColor.current,
                    borderWidth = if (isSelected) 2.dp else 0.dp,
                    borderColor = if (isSelected) MaterialTheme.colorScheme.primary else Color.Transparent,
                    artworkTestTag = "film-artwork-${look.id}",
                ) {
                    if (look.compatibilityMode != 0) {
                        Icon(
                            Icons.Outlined.Warning,
                            stringResource(R.string.lut_compatibility_title),
                            Modifier
                                .align(Alignment.TopStart)
                                .size(20.dp)
                                .testTag("film-compatibility-${look.id}"),
                            tint = MaterialTheme.colorScheme.primary,
                        )
                    }
                }
                Text(
                    if (look.id == "neutral") stringResource(R.string.neutral_look) else {
                        look.name + when (look.compatibilityMode) {
                            7 -> " · " + stringResource(R.string.lut_compatibility_notice)
                            8 -> " · " + stringResource(R.string.lut_approximate_badge)
                            else -> if (look.appearanceUnverified) " · " + stringResource(R.string.lut_appearance_unverified) else ""
                        }
                    },
                    Modifier
                        .heightIn(min = LookPreviewCardSpec.FILM_LABEL_MIN_HEIGHT)
                        .padding(top = LookPreviewCardSpec.FILM_LABEL_TOP_PADDING),
                    style = MaterialTheme.typography.labelSmall,
                    maxLines = LookPreviewCardSpec.FILM_LABEL_MAX_LINES,
                    overflow = TextOverflow.Ellipsis,
                )
            }
            if (look.managed) {
                Box(Modifier.align(Alignment.TopEnd)) {
                    ToolIcon(Icons.Outlined.MoreVert, R.string.more, manageEnabled, onClick = onMenuOpen)
                    DropdownMenu(expanded = menuExpanded, onDismissRequest = onMenuDismiss) {
                        DropdownMenuItem(
                            text = { Text(stringResource(R.string.rename_look)) },
                            leadingIcon = { Icon(Icons.Outlined.Edit, null) },
                            onClick = {
                                onMenuDismiss()
                                onRequestRenameLook(look.id, look.name)
                            },
                        )
                        DropdownMenuItem(
                            text = { Text(stringResource(R.string.delete_look)) },
                            leadingIcon = { Icon(Icons.Outlined.Delete, null) },
                            onClick = {
                                onMenuDismiss()
                                onRequestDeleteLook(look.id)
                            },
                        )
                    }
                }
            }
        }
    }
}
