package com.rawlab.android.engine

import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.settings.DenoiseSettings
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.LensSettings
import com.rawlab.android.settings.LocalMaskLayer
import com.rawlab.android.settings.LocalMaskStackSettings
import org.junit.Assert.assertEquals
import org.junit.Test

class SubjectMaskPictureTest {
    @Test fun thePictureKeepsTheLensAndDropsGeometryAndLooks() {
        val kept = EditSettings(exposure = 0.8f, customWb = true, temperature = 5200f, lens = LensSettings(distortion = true, autoCrop = false))
        val edited = kept.copy(
            geometry = GeometrySettings(cropWidth = 0.5f, quarterTurns = 1, straightenDegrees = 5f, perspectiveVertical = 0.2f),
            denoise = DenoiseSettings(enabled = true, luma = 40f),
            displayChromaDenoise = 2,
            opticalDiffusionJson = OpticalDiffusionSettings(enabled = true).toJson(),
            filmEmulsionJson = FilmEmulsionSettings(enabled = true).toJson(),
            film = "velvia",
            contrast = 1.4f,
            localMasks = LocalMaskStackSettings(listOf(LocalMaskLayer(id = "layer"))),
        )
        assertEquals(kept, subjectPictureSettings(edited, PhotoInputKind.RAW))
    }
}
