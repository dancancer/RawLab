package com.rawlab.android.ui

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.produceState
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.Dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

internal fun artworkSampleSize(width: Int, height: Int, target: Int): Int {
    var sample = 1
    while (target > 0 && minOf(width, height) / (sample * 2) >= target) sample *= 2
    return sample
}

private fun decodeAsset(context: Context, path: String, target: Int): Bitmap? = runCatching {
    val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
    context.assets.open(path).use { BitmapFactory.decodeStream(it, null, bounds) }
    val options = BitmapFactory.Options().apply { inSampleSize = artworkSampleSize(bounds.outWidth, bounds.outHeight, target) }
    context.assets.open(path).use { BitmapFactory.decodeStream(it, null, options) }
}.getOrNull()

@Composable
internal fun assetBitmap(path: String, size: Dp): Bitmap? {
    val context = LocalContext.current
    val target = with(LocalDensity.current) { size.roundToPx() }
    val bitmap by produceState<Bitmap?>(null, path, target) {
        value = withContext(Dispatchers.IO) { decodeAsset(context, path, target) }
    }
    return bitmap
}
