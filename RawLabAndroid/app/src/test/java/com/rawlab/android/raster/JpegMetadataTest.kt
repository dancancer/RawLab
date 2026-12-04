package com.rawlab.android.raster

import java.io.InputStream
import java.nio.ByteBuffer
import org.junit.Assert.*
import org.junit.Test

class JpegMetadataTest {
    @Test fun motionPhotoMp4AndSamsungSeftTailsAreIgnored() {
        for (tail in listOf(byteArrayOf(0, 0, 0, 24) + "ftypmp42".toByteArray(),
            "SEFT".toByteArray() + byteArrayOf(0, 1, 2), byteArrayOf(-1), byteArrayOf(-1, 0))) {
            val result = RasterContainerValidator.inspect(jpeg() + tail)
            assertTrue(result.error, result.isValid)
        }
    }

    @Test fun trailingBytesIncludingAnotherJpegAfterEoiAreIgnored() {
        assertTrue(RasterContainerValidator.inspect(jpeg() + jpeg()).isValid)
        assertTrue(RasterContainerValidator.inspect(jpeg() + byteArrayOf(0) + jpeg()).isValid)
    }

    @Test fun validationDoesNotReadTheMotionVideo() {
        val header = jpeg() + byteArrayOf(0, 0)
        val stream = object : InputStream() {
            var count = 0
            override fun read(): Int {
                check(count < header.size) { "Video tail was read" }
                return header[count++].toInt() and 0xff
            }
            override fun read(bytes: ByteArray, offset: Int, length: Int): Int {
                val remaining = header.size - count
                check(remaining > 0) { "Video tail was read" }
                val size = minOf(length, remaining)
                header.copyInto(bytes, offset, count, count + size)
                count += size
                return size
            }
        }
        assertTrue(RasterContainerValidator.inspect(stream).isValid)
    }

    @Test fun app11AndNonXmpMetadataAreIgnoredWithoutFalseGainMapRejections() {
        val c2paBody = c2paBox("c2pa", "gainmap provenance".toByteArray())
        assertTrue(RasterContainerValidator.inspect(jpeg(segment(0xeb, packet(1, c2paBody)))).isValid)
        assertTrue(RasterContainerValidator.inspect(jpeg(segment(0xeb, "JPEG XT or vendor APP11".toByteArray()))).isValid)
        assertTrue(RasterContainerValidator.inspect(jpeg(segment(0xe1, "Exif\u0000\u0000MakerNote gainmap".toByteArray()))).isValid)
        assertTrue(RasterContainerValidator.inspect(jpeg(segment(0xe1, "http://ns.adobe.com/xap/1.0/\u0000<x:xmpmeta>ordinary gainmap note</x:xmpmeta>".toByteArray()))).isValid)
    }

    @Test fun explicitHdrGainMapXmpAndIsoApp2MarkersRequireSecondaryJpegStream() {
        val xmpPrefix = "http://ns.adobe.com/xap/1.0/\u0000"
        val payloads = listOf(
            xmpPrefix + "<rdf:Description xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" hdrgm:Version=\"1.0\"/>",
            xmpPrefix + "<rdf:Description Item:Semantic=\"urn:com:apple:photo:2020:aux:hdrgainmap\"/>",
            xmpPrefix + "<rdf:Description android:gainmap=\"1\"/>",
            xmpPrefix + "<rdf:Description xmlns:Item=\"http://ns.google.com/photos/1.0/container/item/\" Item:Semantic=\"GainMap\"/>",
            xmpPrefix + "<rdf:Description><Item:Semantic>GainMap</Item:Semantic></rdf:Description>",
        )
        for (payload in payloads) {
            val singleStream = jpeg(segment(0xe1, payload.toByteArray()))
            assertTrue("Orphan single-stream XMP should be accepted as SDR: $payload",
                RasterContainerValidator.inspect(singleStream).isValid)
            assertTrue("Orphan single-stream XMP with MP4 trailer should be accepted as SDR: $payload",
                RasterContainerValidator.inspect(singleStream + byteArrayOf(0, 0, 0, 24) + "ftypmp42".toByteArray()).isValid)
            assertFalse("Multi-stream XMP gain map must be rejected: $payload",
                RasterContainerValidator.inspect(singleStream + jpeg()).isValid)
            assertFalse("Zero-padded multi-stream XMP gain map must be rejected: $payload",
                RasterContainerValidator.inspect(singleStream + byteArrayOf(0, 0) + jpeg()).isValid)
        }
        val isoGainMap = "urn:iso:std:iso:ts:21496:-1\u0000payload".toByteArray()
        assertTrue(RasterContainerValidator.inspect(jpeg(segment(0xe2, isoGainMap))).isValid)
        assertFalse(RasterContainerValidator.inspect(jpeg(segment(0xe2, isoGainMap)) + jpeg()).isValid)
    }

    private fun packet(sequence: Int, body: ByteArray): ByteArray =
        byteArrayOf(0x4a, 0x50, 0, 1) + ByteBuffer.allocate(4).putInt(sequence).array() + body

    private fun c2paBox(label: String, content: ByteArray = byteArrayOf()): ByteArray {
        val uuid = byteArrayOf(0x63, 0x32, 0x70, 0x61, 0, 0x11, 0, 0x10,
            0x80.toByte(), 0, 0, 0xaa.toByte(), 0, 0x38, 0x9b.toByte(), 0x71)
        return box("jumb", box("jumd", uuid + byteArrayOf(3) + label.toByteArray() + byteArrayOf(0)) + content)
    }

    private fun box(type: String, body: ByteArray): ByteArray =
        ByteBuffer.allocate(4).putInt(body.size + 8).array() + type.toByteArray() + body

    private fun jpeg(metadata: ByteArray = byteArrayOf()): ByteArray = byteArrayOf(-1, -40) + metadata +
        segment(0xc0, byteArrayOf(8, 0, 1, 0, 1, 3, 1, 17, 0, 2, 17, 0, 3, 17, 0)) +
        segment(0xda, byteArrayOf(3, 1, 0, 2, 0, 3, 0, 0, 63, 0)) + byteArrayOf(1, -1, -39)

    private fun segment(marker: Int, body: ByteArray): ByteArray =
        byteArrayOf(-1, marker.toByte(), ((body.size + 2) shr 8).toByte(), (body.size + 2).toByte()) + body
}
