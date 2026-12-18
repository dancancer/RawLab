package com.rawlab.android.format

import java.io.ByteArrayOutputStream
import java.io.File
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.CRC32

/**
 * Reads, preserves, and strips EXIF tag 0xA435 (LensSerialNumber) in TIFF/RAW, JPEG APP1, and PNG eXIf.
 *
 * androidx.exifinterface:exifinterface:1.4.2 declares TAG_LENS_SERIAL_NUMBER ("LensSerialNumber"),
 * but omits tag 0xA435 (42037) from IFD_EXIF_TAGS, causing saveAttributes() and getAttribute() to drop it.
 */
internal object ExifLensSerialSupport {
    private const val TAG_EXIF_IFD_POINTER = 0x8769
    private const val TAG_LENS_SERIAL_NUMBER = 0xA435
    private const val TYPE_BYTE = 1
    private const val TYPE_ASCII = 2
    private const val TYPE_LONG = 4
    private const val TYPE_UNDEFINED = 7
    private const val MAX_IFD_ENTRIES = 4096
    private const val MAX_ASCII_BYTES = 4096

    private val PNG_SIGNATURE = byteArrayOf(
        0x89.toByte(), 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
    )
    private val EXIF_HEADER = byteArrayOf(
        0x45, 0x78, 0x69, 0x66, 0x00, 0x00,
    )

    fun readFromFile(file: File, maxBytes: Long = Long.MAX_VALUE): String? {
        if (!file.isFile) return null
        val limit = minOf(file.length(), maxBytes)
        if (limit < 8L) return null
        return RandomAccessFile(file, "r").use { raf ->
            val head = readRange(raf, 0L, minOf(16L, limit).toInt(), limit) ?: return null
            when {
                isTiffHeader(head) -> readLensSerialFromTiff(0L, limit) { offset, len ->
                    readRange(raf, offset, len, limit)
                }
                head.size >= 2 && head[0] == 0xFF.toByte() && head[1] == 0xD8.toByte() ->
                    readFromJpeg(raf, limit)
                head.size >= 8 && head.copyOfRange(0, 8).contentEquals(PNG_SIGNATURE) ->
                    readFromPng(raf, limit)
                else -> null
            }
        }
    }

    fun writeToImage(file: File, value: String) {
        val trimmed = value.trim()
        if (trimmed.isEmpty()) {
            stripFromImage(file)
            return
        }
        patchImage(file, trimmed)
    }

    fun stripFromImage(file: File) {
        patchImage(file, null)
    }

    private fun patchImage(file: File, lensSerial: String?) {
        if (!file.isFile) return
        val bytes = file.readBytes()
        if (bytes.size < 8) return
        val patched = when {
            bytes[0] == 0xFF.toByte() && bytes[1] == 0xD8.toByte() -> patchJpegBytes(bytes, lensSerial)
            bytes.copyOfRange(0, 8).contentEquals(PNG_SIGNATURE) -> patchPngBytes(bytes, lensSerial)
            else -> null
        } ?: return
        file.writeBytes(patched)
    }

    private fun readFromJpeg(raf: RandomAccessFile, limit: Long): String? {
        var pos = 2L
        while (pos + 2L <= limit) {
            val pair = readRange(raf, pos, 2, limit) ?: return null
            if (pair[0] != 0xFF.toByte()) return null
            var markerPos = pos + 1L
            var marker = pair[1].toInt() and 0xFF
            while (marker == 0xFF) {
                markerPos++
                val next = readRange(raf, markerPos, 1, limit) ?: return null
                marker = next[0].toInt() and 0xFF
            }
            if (marker == 0xD9 || marker == 0xDA) return null
            if (marker == 0x00 || marker == 0x01 || marker in 0xD0..0xD7) {
                pos = markerPos + 1L
                continue
            }
            val lenBytes = readRange(raf, markerPos + 1L, 2, limit) ?: return null
            val segLen = ((lenBytes[0].toInt() and 0xFF) shl 8) or (lenBytes[1].toInt() and 0xFF)
            if (segLen < 2) return null
            val payloadStart = markerPos + 3L
            val nextPos = markerPos + 1L + segLen.toLong()
            if (nextPos > limit) return null
            if (marker == 0xE1 && segLen >= 8) {
                val sig = readRange(raf, payloadStart, 6, limit)
                if (sig != null && sig.contentEquals(EXIF_HEADER)) {
                    val tiffBase = payloadStart + 6L
                    return readLensSerialFromTiff(tiffBase, nextPos) { offset, len ->
                        readRange(raf, offset, len, nextPos)
                    }
                }
            }
            pos = nextPos
        }
        return null
    }

    private fun readFromPng(raf: RandomAccessFile, limit: Long): String? {
        var pos = 8L
        while (pos + 12L <= limit) {
            val hdr = readRange(raf, pos, 8, limit) ?: return null
            val chunkLen = ByteBuffer.wrap(hdr, 0, 4).order(ByteOrder.BIG_ENDIAN).int.toLong() and 0xFFFFFFFFL
            val type = String(hdr, 4, 4, Charsets.US_ASCII)
            val dataStart = pos + 8L
            val nextPos = dataStart + chunkLen + 4L
            if (nextPos > limit) return null
            if (type == "eXIf" && chunkLen >= 8L) {
                return readLensSerialFromTiff(dataStart, dataStart + chunkLen) { offset, len ->
                    readRange(raf, offset, len, dataStart + chunkLen)
                }
            }
            if (type == "IEND") return null
            pos = nextPos
        }
        return null
    }

    private fun patchJpegBytes(bytes: ByteArray, lensSerial: String?): ByteArray? {
        var pos = 2
        while (pos + 2 <= bytes.size) {
            if (bytes[pos] != 0xFF.toByte()) return null
            var markerPos = pos + 1
            while (markerPos < bytes.size && bytes[markerPos] == 0xFF.toByte()) markerPos++
            if (markerPos >= bytes.size) return null
            val marker = bytes[markerPos].toInt() and 0xFF
            if (marker == 0xD9 || marker == 0xDA) return null
            if (marker == 0x00 || marker == 0x01 || marker in 0xD0..0xD7) {
                pos = markerPos + 1
                continue
            }
            if (markerPos + 3 > bytes.size) return null
            val segLen = ((bytes[markerPos + 1].toInt() and 0xFF) shl 8) or (bytes[markerPos + 2].toInt() and 0xFF)
            if (segLen < 2 || markerPos + 1 + segLen > bytes.size) return null
            val payloadStart = markerPos + 3
            val segEnd = markerPos + 1 + segLen
            if (marker == 0xE1 && segLen >= 8 &&
                bytes.copyOfRange(payloadStart, payloadStart + 6).contentEquals(EXIF_HEADER)
            ) {
                val tiff = bytes.copyOfRange(payloadStart + 6, segEnd)
                val patchedTiff = patchTiffExif(tiff, lensSerial) ?: return null
                val newSegLen = 2 + EXIF_HEADER.size + patchedTiff.size
                if (newSegLen > 0xFFFF) return null
                val out = ByteArrayOutputStream(bytes.size - tiff.size + patchedTiff.size)
                out.write(bytes, 0, markerPos + 1)
                out.write((newSegLen ushr 8) and 0xFF)
                out.write(newSegLen and 0xFF)
                out.write(EXIF_HEADER)
                out.write(patchedTiff)
                out.write(bytes, segEnd, bytes.size - segEnd)
                return out.toByteArray()
            }
            pos = segEnd
        }
        return null
    }

    private fun patchPngBytes(bytes: ByteArray, lensSerial: String?): ByteArray? {
        var pos = 8
        while (pos + 12 <= bytes.size) {
            val chunkLenLong = ByteBuffer.wrap(bytes, pos, 4).order(ByteOrder.BIG_ENDIAN).int.toLong() and 0xFFFFFFFFL
            if (chunkLenLong > Int.MAX_VALUE || pos + 12L + chunkLenLong > bytes.size) return null
            val chunkLen = chunkLenLong.toInt()
            val type = String(bytes, pos + 4, 4, Charsets.US_ASCII)
            val dataStart = pos + 8
            val chunkEnd = dataStart + chunkLen + 4
            if (type == "eXIf" && chunkLen >= 8) {
                val tiff = bytes.copyOfRange(dataStart, dataStart + chunkLen)
                val patchedTiff = patchTiffExif(tiff, lensSerial) ?: return null
                val typeBytes = "eXIf".toByteArray(Charsets.US_ASCII)
                val crc = CRC32().apply {
                    update(typeBytes)
                    update(patchedTiff)
                }.value.toInt()
                val out = ByteArrayOutputStream(bytes.size - tiff.size + patchedTiff.size)
                out.write(bytes, 0, pos)
                out.write(ByteBuffer.allocate(4).order(ByteOrder.BIG_ENDIAN).putInt(patchedTiff.size).array())
                out.write(typeBytes)
                out.write(patchedTiff)
                out.write(ByteBuffer.allocate(4).order(ByteOrder.BIG_ENDIAN).putInt(crc).array())
                out.write(bytes, chunkEnd, bytes.size - chunkEnd)
                return out.toByteArray()
            }
            if (type == "IEND") return null
            pos = chunkEnd
        }
        return null
    }

    private fun readLensSerialFromTiff(
        baseOffset: Long,
        endOffset: Long,
        readAt: (offset: Long, len: Int) -> ByteArray?,
    ): String? {
        val header = readAt(baseOffset, 8) ?: return null
        val order = tiffByteOrder(header) ?: return null
        val ifd0Rel = u32(header, 4, order)
        val exifRel = findIfdPointer(baseOffset, endOffset, ifd0Rel, TAG_EXIF_IFD_POINTER, order, readAt) ?: return null
        if (exifRel < 8L || baseOffset + exifRel + 2L > endOffset) return null
        val cntBytes = readAt(baseOffset + exifRel, 2) ?: return null
        val count = u16(cntBytes, 0, order)
        if (count <= 0 || count > MAX_IFD_ENTRIES) return null
        val entriesBytes = readAt(baseOffset + exifRel + 2L, count * 12) ?: return null
        for (i in 0 until count) {
            val off = i * 12
            val tag = u16(entriesBytes, off, order)
            if (tag != TAG_LENS_SERIAL_NUMBER) continue
            val type = u16(entriesBytes, off + 2, order)
            if (type != TYPE_ASCII && type != TYPE_BYTE && type != TYPE_UNDEFINED) return null
            val byteCountLong = u32(entriesBytes, off + 4, order)
            if (byteCountLong <= 0L || byteCountLong > MAX_ASCII_BYTES) return null
            val byteCount = byteCountLong.toInt()
            val raw = if (byteCount <= 4) {
                entriesBytes.copyOfRange(off + 8, off + 8 + byteCount)
            } else {
                val valRel = u32(entriesBytes, off + 8, order)
                readAt(baseOffset + valRel, byteCount) ?: return null
            }
            return decodeAscii(raw)
        }
        return null
    }

    private fun findIfdPointer(
        baseOffset: Long,
        endOffset: Long,
        startRel: Long,
        targetTag: Int,
        order: ByteOrder,
        readAt: (offset: Long, len: Int) -> ByteArray?,
    ): Long? {
        var rel = startRel
        val visited = HashSet<Long>()
        while (rel >= 8L && visited.size < 16 && visited.add(rel)) {
            if (baseOffset + rel + 2L > endOffset) return null
            val cntBytes = readAt(baseOffset + rel, 2) ?: return null
            val count = u16(cntBytes, 0, order)
            if (count < 0 || count > MAX_IFD_ENTRIES) return null
            val body = readAt(baseOffset + rel + 2L, count * 12 + 4) ?: return null
            for (i in 0 until count) {
                val off = i * 12
                if (u16(body, off, order) == targetTag) {
                    return u32(body, off + 8, order)
                }
            }
            rel = u32(body, count * 12, order)
            if (rel == 0L) return null
        }
        return null
    }

    private data class IfdEntry(
        val tag: Int,
        val raw12: ByteArray,
    )

    private fun patchTiffExif(tiff: ByteArray, lensSerial: String?): ByteArray? {
        if (tiff.size < 8) return null
        val order = tiffByteOrder(tiff) ?: return null
        val ifd0Rel = u32(tiff, 4, order).toInt()
        if (ifd0Rel < 8 || ifd0Rel + 2 > tiff.size) return null
        val ifd0Count = u16(tiff, ifd0Rel, order)
        if (ifd0Count < 0 || ifd0Count > MAX_IFD_ENTRIES || ifd0Rel + 2 + ifd0Count * 12 + 4 > tiff.size) return null

        var exifPtrValueOffset = -1
        var exifIfdRel = -1
        val ifd0Entries = ArrayList<IfdEntry>(ifd0Count)
        for (i in 0 until ifd0Count) {
            val eOff = ifd0Rel + 2 + i * 12
            val tag = u16(tiff, eOff, order)
            ifd0Entries += IfdEntry(tag, tiff.copyOfRange(eOff, eOff + 12))
            if (tag == TAG_EXIF_IFD_POINTER && exifPtrValueOffset < 0) {
                exifPtrValueOffset = eOff + 8
                exifIfdRel = u32(tiff, eOff + 8, order).toInt()
            }
        }
        val ifd0Next = u32(tiff, ifd0Rel + 2 + ifd0Count * 12, order).toInt()

        if (lensSerial == null) {
            if (exifIfdRel < 8 || exifIfdRel + 2 > tiff.size) return null
            val exifCount = u16(tiff, exifIfdRel, order)
            if (exifCount <= 0 || exifCount > MAX_IFD_ENTRIES || exifIfdRel + 2 + exifCount * 12 + 4 > tiff.size) return null
            val kept = ArrayList<ByteArray>(exifCount)
            var found = false
            val out = tiff.copyOf()
            for (i in 0 until exifCount) {
                val eOff = exifIfdRel + 2 + i * 12
                val tag = u16(out, eOff, order)
                if (tag == TAG_LENS_SERIAL_NUMBER) {
                    found = true
                    val cnt = u32(out, eOff + 4, order).toInt()
                    if (cnt > 4) {
                        val valOff = u32(out, eOff + 8, order).toInt()
                        if (valOff in 8 until out.size && valOff + cnt <= out.size) {
                            out.fill(0, valOff, valOff + cnt)
                        }
                    }
                } else {
                    kept += out.copyOfRange(eOff, eOff + 12)
                }
            }
            if (!found) return null
            val nextExifIfd = out.copyOfRange(exifIfdRel + 2 + exifCount * 12, exifIfdRel + 2 + exifCount * 12 + 4)
            writeU16(out, exifIfdRel, kept.size, order)
            var w = exifIfdRel + 2
            for (entry in kept) {
                entry.copyInto(out, w)
                w += 12
            }
            nextExifIfd.copyInto(out, w)
            w += 4
            out.fill(0, w, exifIfdRel + 2 + exifCount * 12 + 4)
            return out
        }

        val encoded = (lensSerial + "\u0000").toByteArray(Charsets.UTF_8)
        val working = tiff.copyOf()
        val exifEntries = ArrayList<IfdEntry>()
        var exifNextIfd = 0
        if (exifPtrValueOffset >= 0 && exifIfdRel >= 8 && exifIfdRel + 2 <= working.size) {
            val exifCount = u16(working, exifIfdRel, order)
            if (exifCount in 0..MAX_IFD_ENTRIES && exifIfdRel + 2 + exifCount * 12 + 4 <= working.size) {
                for (i in 0 until exifCount) {
                    val eOff = exifIfdRel + 2 + i * 12
                    val tag = u16(working, eOff, order)
                    if (tag == TAG_LENS_SERIAL_NUMBER) {
                        val oldCnt = u32(working, eOff + 4, order).toInt()
                        if (oldCnt > 4) {
                            val oldValOff = u32(working, eOff + 8, order).toInt()
                            if (oldValOff in 8 until working.size && oldValOff + oldCnt <= working.size) {
                                working.fill(0, oldValOff, oldValOff + oldCnt)
                            }
                        }
                    } else {
                        exifEntries += IfdEntry(tag, working.copyOfRange(eOff, eOff + 12))
                    }
                }
                exifNextIfd = u32(working, exifIfdRel + 2 + exifCount * 12, order).toInt()
            }
        }

        val alignedStart = (working.size + 1) and 1.inv()
        val valuePadLen = if (encoded.size > 4) (encoded.size + 1) and 1.inv() else 0
        val newExifIfdOffset = alignedStart + valuePadLen
        val newEntry12 = ByteArray(12)
        writeU16(newEntry12, 0, TAG_LENS_SERIAL_NUMBER, order)
        writeU16(newEntry12, 2, TYPE_ASCII, order)
        writeU32(newEntry12, 4, encoded.size.toLong(), order)
        if (encoded.size <= 4) {
            encoded.copyInto(newEntry12, 8)
        } else {
            writeU32(newEntry12, 8, alignedStart.toLong(), order)
        }
        exifEntries += IfdEntry(TAG_LENS_SERIAL_NUMBER, newEntry12)
        exifEntries.sortBy { it.tag and 0xFFFF }

        val exifIfdSize = 2 + exifEntries.size * 12 + 4
        if (exifPtrValueOffset >= 0) {
            val out = ByteArray(newExifIfdOffset + exifIfdSize)
            working.copyInto(out)
            if (encoded.size > 4) encoded.copyInto(out, alignedStart)
            writeIfd(out, newExifIfdOffset, exifEntries, exifNextIfd, order)
            writeU32(out, exifPtrValueOffset, newExifIfdOffset.toLong(), order)
            return out
        }

        val newIfd0Offset = newExifIfdOffset + exifIfdSize
        val ptr12 = ByteArray(12)
        writeU16(ptr12, 0, TAG_EXIF_IFD_POINTER, order)
        writeU16(ptr12, 2, TYPE_LONG, order)
        writeU32(ptr12, 4, 1L, order)
        writeU32(ptr12, 8, newExifIfdOffset.toLong(), order)
        ifd0Entries.removeAll { it.tag == TAG_EXIF_IFD_POINTER }
        ifd0Entries += IfdEntry(TAG_EXIF_IFD_POINTER, ptr12)
        ifd0Entries.sortBy { it.tag and 0xFFFF }
        val newIfd0Size = 2 + ifd0Entries.size * 12 + 4

        val out = ByteArray(newIfd0Offset + newIfd0Size)
        working.copyInto(out)
        if (encoded.size > 4) encoded.copyInto(out, alignedStart)
        writeIfd(out, newExifIfdOffset, exifEntries, exifNextIfd, order)
        writeIfd(out, newIfd0Offset, ifd0Entries, ifd0Next, order)
        writeU32(out, 4, newIfd0Offset.toLong(), order)
        return out
    }

    private fun writeIfd(
        out: ByteArray,
        offset: Int,
        entries: List<IfdEntry>,
        nextIfdOffset: Int,
        order: ByteOrder,
    ) {
        writeU16(out, offset, entries.size, order)
        var w = offset + 2
        for (entry in entries) {
            entry.raw12.copyInto(out, w)
            w += 12
        }
        writeU32(out, w, nextIfdOffset.toLong(), order)
    }

    private fun isTiffHeader(bytes: ByteArray): Boolean = tiffByteOrder(bytes) != null

    private fun tiffByteOrder(bytes: ByteArray): ByteOrder? {
        if (bytes.size < 8) return null
        return when {
            bytes[0] == 0x49.toByte() && bytes[1] == 0x49.toByte() &&
                bytes[2] == 0x2A.toByte() && bytes[3] == 0x00.toByte() -> ByteOrder.LITTLE_ENDIAN
            bytes[0] == 0x4D.toByte() && bytes[1] == 0x4D.toByte() &&
                bytes[2] == 0x00.toByte() && bytes[3] == 0x2A.toByte() -> ByteOrder.BIG_ENDIAN
            else -> null
        }
    }

    private fun readRange(raf: RandomAccessFile, offset: Long, len: Int, limit: Long): ByteArray? {
        if (len < 0 || offset < 0L || offset + len.toLong() > limit) return null
        if (len == 0) return ByteArray(0)
        val buf = ByteArray(len)
        raf.seek(offset)
        var read = 0
        while (read < len) {
            val n = raf.read(buf, read, len - read)
            if (n < 0) return null
            read += n
        }
        return buf
    }

    private fun decodeAscii(raw: ByteArray): String? {
        val nul = raw.indexOf(0)
        val len = if (nul >= 0) nul else raw.size
        return String(raw, 0, len, Charsets.UTF_8).trim().takeIf { it.isNotEmpty() }
    }

    private fun u16(bytes: ByteArray, offset: Int, order: ByteOrder): Int =
        ByteBuffer.wrap(bytes, offset, 2).order(order).short.toInt() and 0xFFFF

    private fun u32(bytes: ByteArray, offset: Int, order: ByteOrder): Long =
        ByteBuffer.wrap(bytes, offset, 4).order(order).int.toLong() and 0xFFFFFFFFL

    private fun writeU16(bytes: ByteArray, offset: Int, value: Int, order: ByteOrder) {
        ByteBuffer.wrap(bytes, offset, 2).order(order).putShort((value and 0xFFFF).toShort())
    }

    private fun writeU32(bytes: ByteArray, offset: Int, value: Long, order: ByteOrder) {
        ByteBuffer.wrap(bytes, offset, 4).order(order).putInt(value.toInt())
    }
}
