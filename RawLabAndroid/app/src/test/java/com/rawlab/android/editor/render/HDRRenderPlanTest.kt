package com.rawlab.android.editor.render

import android.net.TestUri
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.photo.HDRSourceInfo
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.HDRMode
import com.rawlab.android.settings.HDRSettings
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.settings.ProcessingIdentity
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Test
import java.io.File

class HDRRenderPlanTest {
    @Test
    fun referenceKeyDistinguishesV4CameraRawDetail() {
        val photo = ImportedPhoto(
            uri = TestUri.of("/1", authority = "photos"),
            name = "sample.dng",
            file = File("/tmp/sample.dng"),
            identity = PhotoIdentity("sample.dng"),
            inputKind = PhotoInputKind.RAW,
            validateOriginal = null,
            hdrSource = HDRSourceInfo(
                width = 4000,
                height = 3000,
                orientation = 1,
                container = HDRSourceInfo.CONTAINER_CAMERA_RAW,
                protocol = 0,
                colorDescription = 1,
                contentHeadroom = 0f,
                headroomKind = 0,
                fingerprint = ByteArray(32),
                supportsBayerDevelopment = true,
                supportsRawDetail = true,
                cameraProcessingVersion = 4,
            ),
        )
        val editsOn = EditSettings(
            processing = ProcessingIdentity.V4,
            rawDetail = true,
            hdr = HDRSettings(mode = HDRMode.HDR),
        )
        val editsOff = editsOn.copy(rawDetail = false)

        val planOn = buildHDRRenderPlan("stamp-1", photo, editsOn, GeometrySettings(), 1600, 4, cameraRawDetail = true)
        val planOff = buildHDRRenderPlan("stamp-1", photo, editsOff, GeometrySettings(), 1600, 4, cameraRawDetail = false)
        val planOnAgain = buildHDRRenderPlan("stamp-1", photo, editsOn, GeometrySettings(), 1600, 4, cameraRawDetail = true)

        assertEquals(planOn.referenceKey, planOnAgain.referenceKey)
        assertNotEquals(planOn.referenceKey, planOff.referenceKey)
    }
}
