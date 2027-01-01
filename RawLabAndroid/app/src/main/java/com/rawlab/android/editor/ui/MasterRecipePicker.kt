package com.rawlab.android.editor.ui

import android.graphics.Bitmap
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.CheckCircle
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.PlainTooltip
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TooltipBox
import androidx.compose.material3.TooltipDefaults
import androidx.compose.material3.rememberTooltipState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.snapshotFlow
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.i18n.AppStrings
import com.rawlab.android.looks.MasterRecipe
import com.rawlab.android.looks.localizedName
import com.rawlab.android.looks.localizedSubtitle
import com.rawlab.android.ui.AppIcons
import com.rawlab.android.ui.assetBitmap
import kotlinx.coroutines.flow.distinctUntilChanged

@OptIn(ExperimentalMaterial3Api::class)
@Composable
internal fun MasterRecipePicker(
    recipes: List<MasterRecipe>,
    selected: String?,
    enabled: Boolean,
    previews: Map<String, Bitmap> = emptyMap(),
    onVisibleIdsChange: (Set<String>) -> Unit = {},
    livePreviewsEnabled: Boolean = true,
    onLivePreviewsEnabledChange: (Boolean) -> Unit = {},
    applyFromOriginalEnabled: Boolean = false,
    onApplyFromOriginal: () -> Unit = {},
    onSelect: (MasterRecipe?) -> Unit,
) {
    val list = rememberLazyListState()
    val liveOnVisibleIdsChange by rememberUpdatedState(onVisibleIdsChange)
    LaunchedEffect(list) {
        snapshotFlow {
            list.layoutInfo.visibleItemsInfo
                .mapNotNull { (it.key as? String)?.takeIf { id -> id != "neutral" } }
                .toSet()
        }
            .distinctUntilChanged()
            .collect { visibleIds -> liveOnVisibleIdsChange(visibleIds) }
    }
    DisposableEffect(Unit) {
        onDispose { liveOnVisibleIdsChange(emptySet()) }
    }
    val hintText = stringResource(R.string.recipe_apply_from_original_hint)
    Column(Modifier.fillMaxWidth()) {
        Row(
            Modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 2.dp),
            horizontalArrangement = Arrangement.End,
            verticalAlignment = Alignment.CenterVertically,
        ) {
            TooltipBox(
                positionProvider = TooltipDefaults.rememberPlainTooltipPositionProvider(),
                tooltip = { PlainTooltip { Text(hintText) } },
                state = rememberTooltipState(),
            ) {
                TextButton(
                    onClick = onApplyFromOriginal,
                    enabled = applyFromOriginalEnabled,
                    contentPadding = PaddingValues(horizontal = 10.dp, vertical = 4.dp),
                    modifier = Modifier
                        .heightIn(min = 36.dp)
                        .testTag("master-recipe-apply-from-original")
                        .semantics { stateDescription = hintText },
                ) {
                    Text(
                        stringResource(R.string.recipe_apply_from_original),
                        style = MaterialTheme.typography.labelMedium,
                    )
                }
            }
            LookLivePreviewToggleButton(
                checked = livePreviewsEnabled,
                onCheckedChange = onLivePreviewsEnabledChange,
                testTag = "recipes.livePreviewToggle",
            )
        }
        LazyRow(
            state = list,
            modifier = Modifier.fillMaxWidth().testTag("master-recipe-choices"),
            contentPadding = PaddingValues(horizontal = 12.dp),
            horizontalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            items(listOf<MasterRecipe?>(null) + recipes, key = { it?.id ?: "neutral" }) { recipe ->
                val isSelected = selected == recipe?.id
                Column(
                    Modifier.width(LookPreviewCardSpec.CARD_WIDTH).selectable(
                        isSelected,
                        enabled = enabled,
                        role = Role.RadioButton,
                        onClick = { onSelect(recipe) },
                    ),
                    horizontalAlignment = Alignment.CenterHorizontally,
                ) {
                    val activeLive = recipe?.id?.let(previews::get)?.takeUnless { it.isRecycled }
                    val staticArtwork = if (activeLive == null) {
                        recipe?.let { assetBitmap("MasterRecipeIcons/${it.id}.png", 64.dp) }
                    } else {
                        null
                    }
                    LookPreviewFrame(
                        livePreview = activeLive,
                        staticArtwork = staticArtwork,
                        fallbackArtworkSize = LookPreviewCardSpec.FALLBACK_RECIPE_ARTWORK_SIZE,
                        fallbackIcon = AppIcons.Outlined.Layers,
                        fallbackIconTint = if (isSelected) MaterialTheme.colorScheme.primary
                        else MaterialTheme.colorScheme.onSurfaceVariant,
                        borderWidth = 1.dp,
                        borderColor = if (isSelected) MaterialTheme.colorScheme.primary
                        else MaterialTheme.colorScheme.outline,
                        artworkTestTag = "recipe-artwork-${recipe?.id}",
                    ) {
                        if (isSelected) Icon(
                            Icons.Outlined.CheckCircle,
                            null,
                            Modifier.align(Alignment.TopEnd)
                                .size(20.dp)
                                .background(MaterialTheme.colorScheme.surface, CircleShape)
                                .testTag("recipe-selected-${recipe?.id ?: "neutral"}"),
                            tint = MaterialTheme.colorScheme.primary,
                        )
                    }
                    Text(
                        recipe?.localizedName ?: stringResource(R.string.no_recipe),
                        Modifier.heightIn(min = 22.dp),
                        style = MaterialTheme.typography.labelMedium,
                        color = if (selected == recipe?.id) MaterialTheme.colorScheme.primary
                        else MaterialTheme.colorScheme.onSurface,
                    )
                    Text(
                        recipe?.localizedSubtitle ?: AppStrings.text(R.string.neutral_direct_output),
                        Modifier.heightIn(min = 36.dp),
                        style = MaterialTheme.typography.labelSmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
            }
        }
    }
}
