package com.rawlab.android.ui

import org.junit.Assert.assertEquals
import org.junit.Test

class AssetArtworkTest {
    @Test fun filmCoverKeepsQuarterSampleAtTileSize() {
        assertEquals(4, artworkSampleSize(1254, 1254, 240))
    }

    @Test fun recipeArtworkIsNotDownsampledBelowTileSize() {
        assertEquals(1, artworkSampleSize(256, 256, 192))
        assertEquals(2, artworkSampleSize(256, 256, 96))
    }

    @Test fun unknownTargetOrEmptyImageDecodesAtFullResolution() {
        assertEquals(1, artworkSampleSize(256, 256, 0))
        assertEquals(1, artworkSampleSize(0, 0, 192))
    }
}
