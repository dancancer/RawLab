package com.rawlab.android.editor.inspection

import android.graphics.Bitmap
import androidx.test.platform.app.InstrumentationRegistry
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.geometry.GeometrySettings
import java.io.ByteArrayOutputStream
import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class InspectionNativeTest {
    @Test
    fun rgbToHsbAndPatchSamplingMatchCoreContract() {
        val red = InspectionColorMath.fromRgb(255, 0, 0)
        assertEquals(0.0, red.hueDeg, 0.01)
        assertEquals(100.0, red.saturationPct, 0.01)
        assertEquals(100.0, red.brightnessPct, 0.01)
        assertEquals(0.2126, red.luminance, 1e-4)

        val bmp = Bitmap.createBitmap(4, 4, Bitmap.Config.ARGB_8888)
        for (y in 0 until 4) {
            for (x in 0 until 4) {
                val color = if (x < 2) (0xff shl 24) or (100 shl 16) or (100 shl 8) or 100
                else (0xff shl 24) or (200 shl 16) or (100 shl 8) or 50
                bmp.setPixel(x, y, color)
            }
        }
        val corner = InspectionBitmap.sampleBitmap(bmp, 0f, 0f, radiusPx = 0)
        assertNotNull(corner)
        assertEquals(100, corner!!.r)

        val straddle = InspectionBitmap.sampleBitmap(bmp, 1f / 3f, 0.5f, radiusPx = 1)
        assertNotNull(straddle)
        assertEquals(133, straddle!!.r)
    }

    @Test
    fun geometryMapperRoundTripsAndDetectsOutOfCrop() {
        val srcW = 4000
        val srcH = 3000
        val geom = GeometrySettings(0.1f, 0.2f, 0.6f, 0.5f, 1, true, false, 7.5f, 0.35f, -0.25f)
        for ((ox, oy) in listOf(0.5f to 0.5f, 0.35f to 0.6f, 0.68f to 0.42f)) {
            val src = InspectionGeometryMapper.outputNormToSourceNorm(ox, oy, srcW, srcH, geom)
            assertNotNull(src)
            val back = InspectionGeometryMapper.sourceNormToOutputNorm(src!!.first, src.second, srcW, srcH, geom)
            assertNotNull(back)
            assertEquals(ox, back!!.first, 1e-4f)
            assertEquals(oy, back.second, 1e-4f)
        }
        val cropped = GeometrySettings(0.25f, 0.25f, 0.5f, 0.5f)
        assertNull(InspectionGeometryMapper.sourceNormToOutputNorm(0.1f, 0.1f, srcW, srcH, cropped))
        assertNotNull(InspectionGeometryMapper.sourceNormToOutputNorm(0.5f, 0.5f, srcW, srcH, cropped))
    }

    @Test
    fun nativeRenderOverlayAppliesAllModesToBitmap() {
        val src = Bitmap.createBitmap(8, 8, Bitmap.Config.ARGB_8888)
        for (y in 0 until 8) {
            for (x in 0 until 8) {
                src.setPixel(x, y, (0xff shl 24) or (210 shl 16) or (130 shl 8) or 120)
            }
        }
        val dst = Bitmap.createBitmap(8, 8, Bitmap.Config.ARGB_8888)
        assertTrue(InspectionNative.nativeRenderOverlay(src, dst, InspectionOverlayMode.NEUTRAL_GRAY_50.ordinal))
        assertEquals(0xff808080.toInt(), dst.getPixel(0, 0))
    }

    @Test
    fun nativeInspectsSyntheticDngSubjectAreaAndNonRawAndProjectsWithGeometry() {
        val cacheDir = InstrumentationRegistry.getInstrumentation().targetContext.cacheDir
        val dngFile = File.createTempFile("focus-subject-", ".dng", cacheDir)
        val pngFile = File.createTempFile("focus-raster-", ".png", cacheDir)
        try {
            dngFile.writeBytes(buildSyntheticSubjectAreaDng(width = 640, height = 480, cx = 240, cy = 160, bw = 64, bh = 48))
            val info = FocusPointNative.inspect(dngFile)
            assertTrue("Expected available AF point from synthetic DNG, got $info", info.available)
            assertEquals(FocusPointStatus.AVAILABLE, info.status)
            assertEquals(FocusPointSource.EXIF_SUBJECT_AREA, info.source)
            assertEquals(640, info.orientedSourceWidth)
            assertEquals(480, info.orientedSourceHeight)
            assertTrue(info.hasBox)
            assertEquals((240.5 / 640.0), info.normX, 1e-4)
            assertEquals((160.5 / 480.0), info.normY, 1e-4)

            // Identity projection
            val idProj = FocusPointNative.project(info, GeometrySettings())
            assertNotNull(idProj)
            assertTrue(idProj!!.visible)
            assertTrue(idProj.hasBox)
            assertEquals(info.normX, idProj.normX, 1e-4)
            assertEquals(info.normY, idProj.normY, 1e-4)

            // 90 deg clockwise rotation: (x, y) -> (1 - y, x)
            val rotProj = FocusPointNative.project(info, GeometrySettings(quarterTurns = 1))
            assertNotNull(rotProj)
            assertTrue(rotProj!!.visible)
            assertEquals(1.0 - info.normY, rotProj.normX, 1e-3)
            assertEquals(info.normX, rotProj.normY, 1e-3)
            assertEquals(480, rotProj.outputWidth)
            assertEquals(640, rotProj.outputHeight)

            // Cropped out -> visible == false
            val outsideProj = FocusPointNative.project(info, GeometrySettings(cropX = 0.6f, cropY = 0.6f, cropWidth = 0.35f, cropHeight = 0.35f))
            assertNotNull(outsideProj)
            assertFalse(outsideProj!!.visible)

            // Session projection with live NativeProcessor handle
            NativeProcessor(NativeProcessor.CPU).use { processor ->
                val sessProj = FocusPointNative.project(processor.sessionHandle(), dngFile, info, GeometrySettings())
                assertNotNull(sessProj)
                assertTrue(sessProj!!.visible)
                assertEquals(info.normX, sessProj.normX, 1e-4)
                assertEquals(info.normY, sessProj.normY, 1e-4)
            }

            // Non-RAW PNG -> honest NOT_RAW
            val bmp = Bitmap.createBitmap(16, 16, Bitmap.Config.ARGB_8888)
            pngFile.outputStream().use { bmp.compress(Bitmap.CompressFormat.PNG, 100, it) }
            val nonRaw = FocusPointNative.inspect(pngFile)
            assertFalse(nonRaw.available)
            assertEquals(FocusPointStatus.NOT_RAW, nonRaw.status)
        } finally {
            dngFile.delete()
            pngFile.delete()
        }
    }

    private fun buildSyntheticSubjectAreaDng(
        width: Int,
        height: Int,
        cx: Int,
        cy: Int,
        bw: Int,
        bh: Int,
    ): ByteArray {
        val out = ByteArrayOutputStream()
        fun u16(v: Int) {
            out.write(v and 0xff)
            out.write((v ushr 8) and 0xff)
        }
        fun u32(v: Int) {
            out.write(v and 0xff)
            out.write((v ushr 8) and 0xff)
            out.write((v ushr 16) and 0xff)
            out.write((v ushr 24) and 0xff)
        }
        fun padEven() {
            if ((out.size() and 1) != 0) out.write(0)
        }
        data class Entry(val tag: Int, val type: Int, val count: Int, val payload: ByteArray? = null, val direct: Int = 0)
        fun asciiBytes(s: String) = (s + "\u0000").toByteArray(Charsets.US_ASCII)
        fun u16Bytes(vararg vals: Int): ByteArray {
            val b = ByteArray(vals.size * 2)
            for (i in vals.indices) {
                b[i * 2] = (vals[i] and 0xff).toByte()
                b[i * 2 + 1] = ((vals[i] ushr 8) and 0xff).toByte()
            }
            return b
        }
        fun u32Bytes(vararg vals: Int): ByteArray {
            val b = ByteArray(vals.size * 4)
            for (i in vals.indices) {
                b[i * 4] = (vals[i] and 0xff).toByte()
                b[i * 4 + 1] = ((vals[i] ushr 8) and 0xff).toByte()
                b[i * 4 + 2] = ((vals[i] ushr 16) and 0xff).toByte()
                b[i * 4 + 3] = ((vals[i] ushr 24) and 0xff).toByte()
            }
            return b
        }
        fun writeIfd(entries: List<Entry>): Int {
            val sorted = entries.sortedBy { it.tag }
            val resolved = IntArray(sorted.size)
            for (i in sorted.indices) {
                val e = sorted[i]
                val p = e.payload
                resolved[i] = when {
                    p == null -> e.direct
                    p.size <= 4 -> {
                        var packed = 0
                        for (b in p.indices) packed = packed or ((p[b].toInt() and 0xff) shl (8 * b))
                        packed
                    }
                    else -> {
                        padEven()
                        val off = out.size()
                        out.write(p)
                        off
                    }
                }
            }
            padEven()
            val ifdOff = out.size()
            u16(sorted.size)
            for (i in sorted.indices) {
                u16(sorted[i].tag)
                u16(sorted[i].type)
                u32(sorted[i].count)
                u32(resolved[i])
            }
            u32(0)
            return ifdOff
        }

        // TIFF LE header
        out.write('I'.code)
        out.write('I'.code)
        u16(42)
        u32(0) // IFD0 offset placeholder at byte 4

        val stripOff = out.size()
        out.write(ByteArray(64) { 0x11 })

        val exifIfdOff = writeIfd(
            listOf(
                Entry(0x9214, 3, 4, payload = u16Bytes(cx, cy, bw, bh)), // SubjectArea
                Entry(0xa002, 4, 1, direct = width), // PixelXDimension
                Entry(0xa003, 4, 1, direct = height), // PixelYDimension
            ),
        )
        val ifd0Off = writeIfd(
            listOf(
                Entry(256, 4, 1, direct = width),
                Entry(257, 4, 1, direct = height),
                Entry(258, 3, 1, payload = u16Bytes(12)),
                Entry(259, 3, 1, payload = u16Bytes(1)),
                Entry(262, 3, 1, payload = u16Bytes(34892)),
                Entry(271, 2, 7, payload = asciiBytes("RawLab")),
                Entry(272, 2, 9, payload = asciiBytes("SynthCam")),
                Entry(273, 4, 1, direct = stripOff),
                Entry(274, 3, 1, payload = u16Bytes(1)),
                Entry(277, 3, 1, payload = u16Bytes(1)),
                Entry(278, 4, 1, direct = height),
                Entry(279, 4, 1, direct = 64),
                Entry(284, 3, 1, payload = u16Bytes(1)),
                Entry(0x8769, 13, 1, direct = exifIfdOff),
                Entry(50706, 1, 4, payload = byteArrayOf(1, 4, 0, 0)),
            ),
        )
        val bytes = out.toByteArray()
        bytes[4] = (ifd0Off and 0xff).toByte()
        bytes[5] = ((ifd0Off ushr 8) and 0xff).toByte()
        bytes[6] = ((ifd0Off ushr 16) and 0xff).toByte()
        bytes[7] = ((ifd0Off ushr 24) and 0xff).toByte()
        return bytes
    }
}
