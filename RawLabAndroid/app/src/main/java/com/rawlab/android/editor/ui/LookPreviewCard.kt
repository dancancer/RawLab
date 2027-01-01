package com.rawlab.android.editor.ui

import android.graphics.Bitmap
import androidx.compose.foundation.Image
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconToggleButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.PlainTooltip
import androidx.compose.material3.Text
import androidx.compose.material3.TooltipBox
import androidx.compose.material3.TooltipDefaults
import androidx.compose.material3.rememberTooltipState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.rememberUpdatedState
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.rawlab.android.R
import com.rawlab.android.editor.EditorViewModel
import com.rawlab.android.ui.AppIcons
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp

/** 大师配方与胶片外观卡片的共用尺寸规范：集中定义卡片宽度、4:3 小图框、圆角与占位图标尺寸。 */
internal object LookPreviewCardSpec {
    val MASTER_RECIPE_CARD_WIDTH: Dp = 112.dp
    val FILM_CARD_WIDTH: Dp = 96.dp
    val BUNDLED_FILM_CARD_WIDTH: Dp = 132.dp
    const val PREVIEW_ASPECT_RATIO: Float = 4f / 3f
    val PREVIEW_CORNER_RADIUS: Dp = 0.dp
    val PREVIEW_SHAPE: Shape = RoundedCornerShape(PREVIEW_CORNER_RADIUS)
    val FALLBACK_RECIPE_ARTWORK_SIZE: Dp = 64.dp
    val FALLBACK_FILM_ARTWORK_SIZE: Dp = 58.dp
    val FALLBACK_ICON_SIZE: Dp = 32.dp
    val FILM_GROUP_DIVIDER_HEIGHT: Dp = 106.dp

    fun filmCardWidth(isBundledAdditional: Boolean): Dp =
        if (isBundledAdditional) BUNDLED_FILM_CARD_WIDTH else FILM_CARD_WIDTH

    fun previewHeightForWidth(width: Dp): Dp = width / PREVIEW_ASPECT_RATIO
}

/** 打包传给编辑页与调节栏的实时小图状态和可见性回调。 */
data class LookPreviewUiState(
    val livePreviewsEnabled: Boolean = true,
    val onLivePreviewsEnabledChange: (Boolean) -> Unit = {},
    val masterRecipePreviews: Map<String, Bitmap> = emptyMap(),
    val filmPreviews: Map<String, Bitmap> = emptyMap(),
    val onMasterRecipePickerVisibilityChange: (Boolean) -> Unit = {},
    val onMasterRecipeVisibleIdsChange: (Set<String>) -> Unit = {},
    val onFilmPickerVisibilityChange: (Boolean) -> Unit = {},
    val onFilmWindowChange: (orderedIds: List<String>, visibleIds: Set<String>) -> Unit = { _, _ -> },
)

@Composable
internal fun rememberLookPreviewUiState(model: EditorViewModel): LookPreviewUiState {
    val livePreviewsEnabled by model.livePreviewsEnabled.collectAsStateWithLifecycle()
    val masterRecipePreviews by model.masterRecipePreviews.collectAsStateWithLifecycle()
    val filmPreviews by model.filmPreviews.collectAsStateWithLifecycle()
    return LookPreviewUiState(
        livePreviewsEnabled = livePreviewsEnabled,
        onLivePreviewsEnabledChange = model::setLivePreviewsEnabled,
        masterRecipePreviews = masterRecipePreviews,
        filmPreviews = filmPreviews,
        onMasterRecipePickerVisibilityChange = model::setMasterRecipePickerVisible,
        onMasterRecipeVisibleIdsChange = model::setVisibleMasterRecipeIds,
        onFilmPickerVisibilityChange = model::setFilmPickerVisible,
        onFilmWindowChange = model::setFilmWindow,
    )
}

/** 胶片与大师配方两栏共用的实时预览开关按钮：无照片或导出期间也可随时切换，两处状态永远同步。 */
@OptIn(ExperimentalMaterial3Api::class)
@Composable
internal fun LookLivePreviewToggleButton(
    checked: Boolean,
    onCheckedChange: (Boolean) -> Unit,
    testTag: String,
) {
    val label = stringResource(R.string.look_live_preview)
    val hint = stringResource(R.string.look_live_preview_hint)
    TooltipBox(
        positionProvider = TooltipDefaults.rememberPlainTooltipPositionProvider(),
        tooltip = { PlainTooltip { Text(hint) } },
        state = rememberTooltipState(),
    ) {
        IconToggleButton(
            checked = checked,
            onCheckedChange = onCheckedChange,
            modifier = Modifier
                .size(48.dp)
                .testTag(testTag)
                .semantics { contentDescription = label },
        ) {
            Icon(
                AppIcons.Outlined.Image,
                contentDescription = null,
                tint = if (checked) MaterialTheme.colorScheme.primary
                else MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }
}

@Composable
internal fun BindLookPreviewVisibility(
    masterRecipeVisible: Boolean,
    filmVisible: Boolean,
    lookPreviews: LookPreviewUiState,
) {
    val liveMasterVisibility by rememberUpdatedState(lookPreviews.onMasterRecipePickerVisibilityChange)
    val liveFilmVisibility by rememberUpdatedState(lookPreviews.onFilmPickerVisibilityChange)
    LaunchedEffect(masterRecipeVisible) { liveMasterVisibility(masterRecipeVisible) }
    LaunchedEffect(filmVisible) { liveFilmVisibility(filmVisible) }
    DisposableEffect(Unit) {
        onDispose {
            liveMasterVisibility(false)
            liveFilmVisibility(false)
        }
    }
}

/**
 * 胶片与大师配方共用的 4:3 小图展示框：
 * - 有实时小图时铺满整个 4:3 框并居中裁切；
 * - 无实时小图时将原有图标或静态画居中放在同一个框内，出图前后高度完全一致不跳动。
 */
@Composable
internal fun LookPreviewFrame(
    livePreview: Bitmap?,
    staticArtwork: Bitmap?,
    fallbackArtworkSize: Dp,
    fallbackIcon: ImageVector,
    fallbackIconTint: Color,
    borderWidth: Dp,
    borderColor: Color,
    artworkTestTag: String?,
    modifier: Modifier = Modifier,
    overlay: @Composable BoxScope.() -> Unit = {},
) {
    val activeLive = livePreview?.takeUnless { it.isRecycled }
    val shape = LookPreviewCardSpec.PREVIEW_SHAPE
    val frameModifier = modifier
        .fillMaxWidth()
        .aspectRatio(LookPreviewCardSpec.PREVIEW_ASPECT_RATIO)
        .clip(shape)
        .let { base ->
            if (borderWidth > 0.dp) base.border(borderWidth, borderColor, shape) else base
        }
    Box(frameModifier, contentAlignment = Alignment.Center) {
        val tagModifier = if (artworkTestTag != null) Modifier.testTag(artworkTestTag) else Modifier
        when {
            activeLive != null -> Image(
                bitmap = activeLive.asImageBitmap(),
                contentDescription = null,
                modifier = Modifier.fillMaxSize().clipToBounds().then(tagModifier),
                contentScale = ContentScale.Crop,
            )
            staticArtwork != null -> Image(
                bitmap = staticArtwork.asImageBitmap(),
                contentDescription = null,
                modifier = Modifier.size(fallbackArtworkSize).then(tagModifier),
                contentScale = ContentScale.Fit,
            )
            else -> Icon(
                imageVector = fallbackIcon,
                contentDescription = null,
                modifier = Modifier.size(LookPreviewCardSpec.FALLBACK_ICON_SIZE),
                tint = fallbackIconTint,
            )
        }
        overlay()
    }
}
