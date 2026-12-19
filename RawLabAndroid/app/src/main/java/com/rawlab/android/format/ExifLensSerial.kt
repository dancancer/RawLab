package com.rawlab.android.format

import java.io.File
import java.io.FileOutputStream
import java.io.RandomAccessFile
import java.nio.file.AtomicMoveNotSupportedException
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.util.zip.CRC32

/**
 * EXIF 2.3 tag 0xA435 (42037, LensSerialNumber, ASCII in Exif IFD).
 *
 * androidx.exifinterface 1.4.2 (and 1.5.0-beta03) defines `TAG_LENS_SERIAL_NUMBER = "LensSerialNumber"`
 * as a public constant but omits it from `IFD_EXIF_TAGS`, so `ExifInterface` silently drops it on both
 * read and write. This helper performs bounded seeking reads across raw/raster containers and streaming
 * in-place EXIF TIFF patching for exported JPEG (`APP1 Exif\0\0`) and PNG (`eXIf`) files without loading
 * image pixel data into the Java heap.
 */
internal object ExifLensSerial {
    const val TAG_ID = 0xA435

    private const val TAG_EXIF_IFD_POINTER = 0x8769
    private const val TIFF_TYPE_ASCII = 2
    private const val TIFF_TYPE_LONG = 4
    private const val TIFF_TYPE_IFD = 13
    private const val TIFF_TYPE_LONG8 = 16
    private const val TIFF_TYPE_IFD8 = 18

    private const val MAX_EXIF_BLOCK_BYTES = 2 * 1024 * 1024
    private const val MAX_META_BOX_BYTES = 4 * 1024 * 1024
    private const val MAX_STRING_BYTES = 1024
    private const val MAX_IFD_ENTRIES = 512
    private const val MAX_CONTAINER_ITEMS = 4096
    private const val MAX_IFD_CHAIN = 4
    private const val STREAM_BUFFER_BYTES = 64 * 1024

    private val EXIF_APP1_PREFIX = byteArrayOf('E'.code.toByte(), 'x'.code.toByte(), 'i'.code.toByte(), 'f'.code.toByte(), 0, 0)
    private val PNG_SIGNATURE = byteArrayOf(0x89.toByte(), 'P'.code.toByte(), 'N'.code.toByte(), 'G'.code.toByte(), 0x0D, 0x0A, 0x1A, 0x0A)
    private val RAF_SIGNATURE = "FUJIFILMCCD-RAW ".toByteArray(Charsets.US_ASCII)
    private val CR3_CANON_UUID = byteArrayOf(
        0x85.toByte(), 0xC0.toByte(), 0xB6.toByte(), 0x87.toByte(),
        0x82.toByte(), 0x0F, 0x11, 0xE0.toByte(),
        0x81.toByte(), 0x11, 0xF4.toByte(), 0xCE.toByte(),
        0x46, 0x2B, 0x6A, 0x48,
    )

    fun read(file: File): String? {
        if (!file.isFile) return null
        val length = file.length()
        if (length < 8L) return null
        return runCatching {
            RandomAccessFile(file, "r").use { raf ->
                val head = ByteArray(minOf(16L, length).toInt())
                raf.readFully(head)
                when {
                    head.size >= 2 && head[0] == 0xFF.toByte() && head[1] == 0xD8.toByte() ->
                        readFromJpeg(raf, 0L, length)
                    head.size >= 8 && head.matchesAt(0, PNG_SIGNATURE) ->
                        readFromPng(raf, length)
                    head.size >= 12 && head.asciiAt(0, 4) == "RIFF" && head.asciiAt(8, 4) == "WEBP" ->
                        readFromWebP(raf, length)
                    head.size >= 16 && head.matchesAt(0, RAF_SIGNATURE) ->
                        readFromRaf(raf, length)
                    head.size >= 12 && head.asciiAt(4, 4) == "ftyp" ->
                        if (head.asciiAt(8, 4) == "crx ") readFromCr3(raf, length)
                        else readFromIsoBmff(raf, length)
                    else ->
                        readFromTiff(RafByteSource(raf, 0L, length), allowExtendedMagic = true, directExifIfd = false)
                }
            }
        }.getOrNull()
    }

    fun write(file: File, lensSerialNumber: String): Boolean {
        val clean = lensSerialNumber.substringBefore('\u0000')
        if (clean.isEmpty() || !file.isFile) return false
        val length = file.length()
        if (length < 8L) return false
        val head = ByteArray(8)
        RandomAccessFile(file, "r").use { raf -> raf.readFully(head) }
        return when {
            head[0] == 0xFF.toByte() && head[1] == 0xD8.toByte() -> writeToJpeg(file, length, clean)
            head.matchesAt(0, PNG_SIGNATURE) -> writeToPng(file, length, clean)
            else -> false
        }
    }

    // -------------------------------------------------------------------------
    // Container readers
    // -------------------------------------------------------------------------

    private fun readFromJpeg(raf: RandomAccessFile, start: Long, end: Long): String? {
        val loc = findJpegExifSegment(raf, start, end) ?: return null
        val tiff = ByteArray(loc.tiffLength)
        raf.seek(loc.tiffStart)
        raf.readFully(tiff)
        return readFromTiff(ByteArraySource(tiff), allowExtendedMagic = false, directExifIfd = false)
    }

    private fun readFromPng(raf: RandomAccessFile, length: Long): String? {
        val loc = findPngExifChunk(raf, length) ?: return null
        val tiff = ByteArray(loc.tiffLength)
        raf.seek(loc.tiffStart)
        raf.readFully(tiff)
        return readFromTiff(ByteArraySource(tiff), allowExtendedMagic = false, directExifIfd = false)
    }

    private fun readFromWebP(raf: RandomAccessFile, length: Long): String? {
        var pos = 12L
        var chunks = 0
        val hdr = ByteArray(8)
        while (pos + 8L <= length && chunks++ < MAX_CONTAINER_ITEMS) {
            raf.seek(pos)
            raf.readFully(hdr)
            val fourCC = hdr.asciiAt(0, 4)
            val size = hdr.u32(4, le = true)
            val dataStart = pos + 8L
            if (size > length - dataStart) break
            if (fourCC == "EXIF" && size in 8L..MAX_EXIF_BLOCK_BYTES.toLong()) {
                val raw = ByteArray(size.toInt())
                raf.readFully(raw)
                val tiff = if (raw.size > 6 && raw.matchesAt(0, EXIF_APP1_PREFIX)) {
                    raw.copyOfRange(6, raw.size)
                } else {
                    raw
                }
                readFromTiff(ByteArraySource(tiff), allowExtendedMagic = false, directExifIfd = false)?.let { return it }
            }
            val padded = size + (size and 1L)
            if (padded > length - dataStart) break
            pos = dataStart + padded
        }
        return null
    }

    private fun readFromRaf(raf: RandomAccessFile, length: Long): String? {
        if (length < 92L) return null
        val buf = ByteArray(8)
        raf.seek(84L)
        raf.readFully(buf)
        val jpegOffset = buf.u32(0, le = false)
        val jpegLength = buf.u32(4, le = false)
        if (jpegOffset < 92L || jpegLength < 4L || jpegOffset > length - jpegLength) return null
        return readFromJpeg(raf, jpegOffset, jpegOffset + jpegLength)
    }

    private fun readFromCr3(raf: RandomAccessFile, length: Long): String? {
        val moov = findBox(raf, 0L, length, "moov") ?: return null
        var pos = moov.dataStart
        var count = 0
        val uuidBuf = ByteArray(16)
        while (pos + 8L <= moov.end && count++ < MAX_CONTAINER_ITEMS) {
            val box = readBoxHeader(raf, pos, moov.end) ?: break
            if (box.type == "uuid" && box.end - box.dataStart >= 16L) {
                raf.seek(box.dataStart)
                raf.readFully(uuidBuf)
                if (uuidBuf.contentEquals(CR3_CANON_UUID)) {
                    val cmt2 = findBox(raf, box.dataStart + 16L, box.end, "CMT2")
                    if (cmt2 != null) {
                        val payloadLen = cmt2.end - cmt2.dataStart
                        if (payloadLen in 8L..MAX_EXIF_BLOCK_BYTES.toLong()) {
                            val bytes = ByteArray(payloadLen.toInt())
                            raf.seek(cmt2.dataStart)
                            raf.readFully(bytes)
                            return readFromTiff(ByteArraySource(bytes), allowExtendedMagic = false, directExifIfd = true)
                        }
                    }
                }
            }
            pos = box.end
        }
        return null
    }

    private fun readFromIsoBmff(raf: RandomAccessFile, length: Long): String? {
        val meta = findBox(raf, 0L, length, "meta") ?: return null
        val bodySize = meta.end - meta.dataStart
        if (bodySize < 4L || bodySize > MAX_META_BOX_BYTES.toLong()) return null
        val body = ByteArray(bodySize.toInt())
        raf.seek(meta.dataStart)
        raf.readFully(body)

        val exifItemIds = mutableListOf<Long>()
        val locations = mutableMapOf<Long, List<Pair<Long, Long>>>()

        var pos = 4 // FullBox version + flags
        var innerBoxes = 0
        while (pos + 8 <= body.size && innerBoxes++ < MAX_CONTAINER_ITEMS) {
            var subSize = body.u32(pos, le = false)
            var subHdr = 8
            if (subSize == 1L && pos + 16 <= body.size) {
                subSize = body.u64(pos + 8, le = false)
                subHdr = 16
            } else if (subSize == 0L) {
                subSize = (body.size - pos).toLong()
            }
            if (subSize < subHdr.toLong() || subSize > (body.size - pos).toLong()) break
            val subType = body.asciiAt(pos + 4, 4)
            val subStart = pos + subHdr
            val subEnd = pos + subSize.toInt()
            when (subType) {
                "iinf" -> parseBmffIinf(body, subStart, subEnd, exifItemIds)
                "iloc" -> parseBmffIloc(body, subStart, subEnd, locations)
            }
            pos = subEnd
        }

        for (itemId in exifItemIds) {
            val extents = locations[itemId] ?: continue
            var total = 0L
            var valid = true
            for ((off, len) in extents) {
                if (off < 0L || len <= 0L || off > length || len > length - off || total + len > MAX_EXIF_BLOCK_BYTES + 4L) {
                    valid = false
                    break
                }
                total += len
            }
            if (!valid || total <= 4L) continue
            val payload = ByteArray(total.toInt())
            var dst = 0
            for ((off, len) in extents) {
                raf.seek(off)
                raf.readFully(payload, dst, len.toInt())
                dst += len.toInt()
            }
            val tiffOffset = payload.u32(0, le = false)
            val tiffStart = 4L + tiffOffset
            if (tiffStart in 4L until payload.size.toLong()) {
                val tiff = payload.copyOfRange(tiffStart.toInt(), payload.size)
                readFromTiff(ByteArraySource(tiff), allowExtendedMagic = false, directExifIfd = false)?.let { return it }
            }
        }
        return null
    }

    private fun parseBmffIinf(buf: ByteArray, start: Int, end: Int, exifItemIds: MutableList<Long>) {
        if (end - start < 6) return
        val version = buf[start].toInt() and 0xFF
        var p = start + 4
        val count = if (version == 0) {
            if (p + 2 > end) return
            buf.u16(p, le = false).toLong().also { p += 2 }
        } else {
            if (p + 4 > end) return
            buf.u32(p, le = false).also { p += 4 }
        }
        var seen = 0L
        while (seen++ < count && p + 8 <= end && seen <= MAX_CONTAINER_ITEMS) {
            val infeSize = buf.u32(p, le = false)
            if (infeSize < 12L || infeSize > (end - p).toLong()) break
            if (buf.asciiAt(p + 4, 4) == "infe") {
                val infeVer = buf[p + 8].toInt() and 0xFF
                if (infeVer == 2 || infeVer == 3) {
                    var ip = p + 12
                    val id = if (infeVer == 2) {
                        if (ip + 2 > p + infeSize.toInt()) break
                        buf.u16(ip, le = false).toLong().also { ip += 2 }
                    } else {
                        if (ip + 4 > p + infeSize.toInt()) break
                        buf.u32(ip, le = false).also { ip += 4 }
                    }
                    ip += 2 // item_protection_index
                    if (ip + 4 <= p + infeSize.toInt() && buf.asciiAt(ip, 4) == "Exif") {
                        exifItemIds += id
                    }
                }
            }
            p += infeSize.toInt()
        }
    }

    private fun parseBmffIloc(buf: ByteArray, start: Int, end: Int, out: MutableMap<Long, List<Pair<Long, Long>>>) {
        if (end - start < 8) return
        val version = buf[start].toInt() and 0xFF
        val offSize = (buf[start + 4].toInt() ushr 4) and 0x0F
        val lenSize = buf[start + 4].toInt() and 0x0F
        val baseOffSize = (buf[start + 5].toInt() ushr 4) and 0x0F
        val idxSize = if (version >= 1) buf[start + 5].toInt() and 0x0F else 0
        if (offSize > 8 || lenSize > 8 || baseOffSize > 8 || idxSize > 8) return
        if (offSize == 0 || lenSize == 0) return
        var p = start + 6
        val itemCount = if (version < 2) {
            if (p + 2 > end) return
            buf.u16(p, le = false).toLong().also { p += 2 }
        } else {
            if (p + 4 > end) return
            buf.u32(p, le = false).also { p += 4 }
        }
        var seen = 0L
        while (seen++ < itemCount && p <= end && seen <= MAX_CONTAINER_ITEMS) {
            val itemId = if (version < 2) {
                if (p + 2 > end) break
                buf.u16(p, le = false).toLong().also { p += 2 }
            } else {
                if (p + 4 > end) break
                buf.u32(p, le = false).also { p += 4 }
            }
            var constructionMethod = 0
            if (version == 1 || version == 2) {
                if (p + 2 > end) break
                constructionMethod = buf[p + 1].toInt() and 0x0F
                p += 2
            }
            if (p + 2 + baseOffSize + 2 > end) break
            p += 2 // data_reference_index
            val baseOffset = buf.readBeVar(p, baseOffSize)
            p += baseOffSize
            val extCount = buf.u16(p, le = false)
            p += 2
            val extents = mutableListOf<Pair<Long, Long>>()
            for (e in 0 until extCount) {
                if (p + idxSize + offSize + lenSize > end) return
                p += idxSize
                val extOff = buf.readBeVar(p, offSize)
                p += offSize
                val extLen = buf.readBeVar(p, lenSize)
                p += lenSize
                if (constructionMethod == 0 && extLen > 0L && baseOffset >= 0L && extOff >= 0L) {
                    extents += (baseOffset + extOff) to extLen
                }
            }
            if (extents.isNotEmpty()) out[itemId] = extents
        }
    }

    private data class BmffBox(val type: String, val dataStart: Long, val end: Long)

    private fun readBoxHeader(raf: RandomAccessFile, pos: Long, limit: Long): BmffBox? {
        if (pos + 8L > limit) return null
        val hdr = ByteArray(16)
        raf.seek(pos)
        raf.readFully(hdr, 0, 8)
        var size = hdr.u32(0, le = false)
        val type = hdr.asciiAt(4, 4)
        var hdrSize = 8L
        if (size == 1L) {
            if (pos + 16L > limit) return null
            raf.readFully(hdr, 8, 8)
            size = hdr.u64(8, le = false)
            hdrSize = 16L
        } else if (size == 0L) {
            size = limit - pos
        }
        if (size < hdrSize || size > limit - pos) return null
        return BmffBox(type, pos + hdrSize, pos + size)
    }

    private fun findBox(raf: RandomAccessFile, start: Long, end: Long, target: String): BmffBox? {
        var pos = start
        var count = 0
        while (pos + 8L <= end && count++ < MAX_CONTAINER_ITEMS) {
            val box = readBoxHeader(raf, pos, end) ?: break
            if (box.type == target) return box
            pos = box.end
        }
        return null
    }

    // -------------------------------------------------------------------------
    // TIFF reader (Classic TIFF, BigTIFF, Olympus ORF, Panasonic RW2)
    // -------------------------------------------------------------------------

    private interface ByteSource {
        val size: Long
        fun read(offset: Long, dst: ByteArray, dstOff: Int = 0, len: Int = dst.size): Boolean
    }

    private class ByteArraySource(private val data: ByteArray) : ByteSource {
        override val size: Long = data.size.toLong()
        override fun read(offset: Long, dst: ByteArray, dstOff: Int, len: Int): Boolean {
            if (offset < 0L || len < 0 || offset > size || len.toLong() > size - offset) return false
            System.arraycopy(data, offset.toInt(), dst, dstOff, len)
            return true
        }
    }

    private class RafByteSource(
        private val raf: RandomAccessFile,
        private val base: Long,
        override val size: Long,
    ) : ByteSource {
        override fun read(offset: Long, dst: ByteArray, dstOff: Int, len: Int): Boolean {
            if (offset < 0L || len < 0 || offset > size || len.toLong() > size - offset) return false
            raf.seek(base + offset)
            raf.readFully(dst, dstOff, len)
            return true
        }
    }

    private fun readFromTiff(source: ByteSource, allowExtendedMagic: Boolean, directExifIfd: Boolean): String? {
        if (source.size < 8L) return null
        val header = ByteArray(16)
        val headerLen = minOf(16L, source.size).toInt()
        if (!source.read(0L, header, 0, headerLen)) return null
        val le = when {
            header[0] == 'I'.code.toByte() && header[1] == 'I'.code.toByte() -> true
            header[0] == 'M'.code.toByte() && header[1] == 'M'.code.toByte() -> false
            else -> return null
        }
        val magic = header.u16(2, le)
        val bigTiff: Boolean
        val firstIfd: Long
        when {
            magic == 42 -> {
                bigTiff = false
                firstIfd = header.u32(4, le)
            }
            magic == 43 -> {
                if (headerLen < 16 || header.u16(4, le) != 8 || header.u16(6, le) != 0) return null
                bigTiff = true
                firstIfd = header.u64(8, le)
            }
            allowExtendedMagic && le && (magic == 0x4F52 || magic == 0x5352 || magic == 0x0055) -> {
                bigTiff = false
                firstIfd = header.u32(4, le)
            }
            else -> return null
        }
        if (directExifIfd) {
            return readLensSerialFromExifIfd(source, firstIfd, le, bigTiff)
        }
        val minOffset = if (bigTiff) 16L else 8L
        val countBytes = if (bigTiff) 8 else 2
        val entryBytes = if (bigTiff) 20 else 12
        val nextBytes = if (bigTiff) 8 else 4
        val visited = HashSet<Long>()
        var ifdOffset = firstIfd
        var chain = 0
        while (ifdOffset >= minOffset && chain++ < MAX_IFD_CHAIN && visited.add(ifdOffset)) {
            val countBuf = ByteArray(countBytes)
            if (!source.read(ifdOffset, countBuf)) break
            val countLong = if (bigTiff) countBuf.u64(0, le) else countBuf.u16(0, le).toLong()
            if (countLong < 0L || countLong > MAX_IFD_ENTRIES.toLong()) break
            val count = countLong.toInt()
            val tableSize = count * entryBytes + nextBytes
            val table = ByteArray(tableSize)
            if (!source.read(ifdOffset + countBytes, table)) break
            for (i in 0 until count) {
                val base = i * entryBytes
                val tag = table.u16(base, le)
                if (tag != TAG_EXIF_IFD_POINTER) continue
                val type = table.u16(base + 2, le)
                val numValues = if (bigTiff) table.u64(base + 4, le) else table.u32(base + 4, le)
                if (numValues != 1L) continue
                val valOff = base + (if (bigTiff) 12 else 8)
                val exifIfdOffset = when (type) {
                    TIFF_TYPE_LONG, TIFF_TYPE_IFD -> table.u32(valOff, le)
                    TIFF_TYPE_LONG8, TIFF_TYPE_IFD8 -> if (bigTiff) table.u64(valOff, le) else 0L
                    else -> 0L
                }
                if (exifIfdOffset >= minOffset && exifIfdOffset !in visited) {
                    readLensSerialFromExifIfd(source, exifIfdOffset, le, bigTiff)?.let { return it }
                }
            }
            ifdOffset = if (bigTiff) table.u64(count * entryBytes, le) else table.u32(count * entryBytes, le)
        }
        return null
    }

    private fun readLensSerialFromExifIfd(source: ByteSource, ifdOffset: Long, le: Boolean, bigTiff: Boolean): String? {
        val minOffset = if (bigTiff) 16L else 8L
        if (ifdOffset < minOffset) return null
        val countBytes = if (bigTiff) 8 else 2
        val entryBytes = if (bigTiff) 20 else 12
        val inlineLimit = if (bigTiff) 8 else 4
        val countBuf = ByteArray(countBytes)
        if (!source.read(ifdOffset, countBuf)) return null
        val countLong = if (bigTiff) countBuf.u64(0, le) else countBuf.u16(0, le).toLong()
        if (countLong <= 0L || countLong > MAX_IFD_ENTRIES.toLong()) return null
        val count = countLong.toInt()
        val entries = ByteArray(count * entryBytes)
        if (!source.read(ifdOffset + countBytes, entries)) return null
        for (i in 0 until count) {
            val base = i * entryBytes
            if (entries.u16(base, le) != TAG_ID) continue
            val type = entries.u16(base + 2, le)
            if (type != TIFF_TYPE_ASCII) return null
            val numValues = if (bigTiff) entries.u64(base + 4, le) else entries.u32(base + 4, le)
            if (numValues <= 0L || numValues > MAX_STRING_BYTES.toLong()) return null
            val byteCount = numValues.toInt()
            val valOff = base + (if (bigTiff) 12 else 8)
            val raw = ByteArray(byteCount)
            if (byteCount <= inlineLimit) {
                System.arraycopy(entries, valOff, raw, 0, byteCount)
            } else {
                val dataOffset = if (bigTiff) entries.u64(valOff, le) else entries.u32(valOff, le)
                if (!source.read(dataOffset, raw)) return null
            }
            return decodeAscii(raw)
        }
        return null
    }

    private fun decodeAscii(raw: ByteArray): String? {
        var end = raw.size
        for (i in raw.indices) {
            if (raw[i] == 0.toByte()) {
                end = i
                break
            }
        }
        if (end <= 0) return null
        return String(raw, 0, end, Charsets.UTF_8)
    }

    // -------------------------------------------------------------------------
    // Streaming JPEG / PNG writers
    // -------------------------------------------------------------------------

    private data class JpegExifLocation(
        val segLenPos: Long,
        val segEnd: Long,
        val tiffStart: Long,
        val tiffLength: Int,
    )

    private fun findJpegExifSegment(raf: RandomAccessFile, start: Long, end: Long): JpegExifLocation? {
        if (end - start < 4L) return null
        var pos = start + 2L
        var markers = 0
        val prefix = ByteArray(6)
        val lenBuf = ByteArray(2)
        while (pos < end && markers++ < MAX_CONTAINER_ITEMS) {
            raf.seek(pos)
            var b = raf.read()
            if (b != 0xFF) break
            pos++
            while (pos < end) {
                b = raf.read()
                pos++
                if (b != 0xFF) break
            }
            if (b < 0 || b == 0xFF) break
            val marker = b
            if (marker == 0xDA || marker == 0xD9 || marker == 0x00) break
            if (marker == 0x01 || marker in 0xD0..0xD8) continue
            if (pos + 2L > end) break
            val segLenPos = pos
            raf.readFully(lenBuf)
            val segLen = lenBuf.u16(0, le = false)
            if (segLen < 2 || segLenPos + segLen > end) break
            val payloadStart = segLenPos + 2L
            val payloadLen = segLen - 2
            val segEnd = segLenPos + segLen
            if (marker == 0xE1 && payloadLen >= EXIF_APP1_PREFIX.size + 8) {
                raf.readFully(prefix)
                if (prefix.contentEquals(EXIF_APP1_PREFIX)) {
                    return JpegExifLocation(
                        segLenPos = segLenPos,
                        segEnd = segEnd,
                        tiffStart = payloadStart + EXIF_APP1_PREFIX.size,
                        tiffLength = payloadLen - EXIF_APP1_PREFIX.size,
                    )
                }
            }
            pos = segEnd
        }
        return null
    }

    private data class PngExifLocation(
        val chunkStart: Long,
        val chunkEnd: Long,
        val tiffStart: Long,
        val tiffLength: Int,
    )

    private fun findPngExifChunk(raf: RandomAccessFile, length: Long): PngExifLocation? {
        var pos = 8L
        var chunks = 0
        val hdr = ByteArray(8)
        while (pos + 12L <= length && chunks++ < MAX_CONTAINER_ITEMS) {
            raf.seek(pos)
            raf.readFully(hdr)
            val chunkLen = hdr.u32(0, le = false)
            val type = hdr.asciiAt(4, 4)
            if (chunkLen > length - pos - 12L) break
            val chunkEnd = pos + 12L + chunkLen
            if (type == "IEND") break
            if (type == "eXIf" && chunkLen in 8L..MAX_EXIF_BLOCK_BYTES.toLong()) {
                return PngExifLocation(
                    chunkStart = pos,
                    chunkEnd = chunkEnd,
                    tiffStart = pos + 8L,
                    tiffLength = chunkLen.toInt(),
                )
            }
            pos = chunkEnd
        }
        return null
    }

    private fun writeToJpeg(file: File, length: Long, value: String): Boolean {
        val loc: JpegExifLocation
        val oldTiff: ByteArray
        RandomAccessFile(file, "r").use { raf ->
            loc = findJpegExifSegment(raf, 0L, length) ?: return false
            oldTiff = ByteArray(loc.tiffLength)
            raf.seek(loc.tiffStart)
            raf.readFully(oldTiff)
        }
        val newTiff = patchTiffWithLensSerial(oldTiff, value) ?: return false
        if (newTiff === oldTiff) return true
        val newSegLen = newTiff.size + 8
        if (newSegLen > 0xFFFF) return false

        val replacement = ByteArray(2 + EXIF_APP1_PREFIX.size + newTiff.size)
        replacement.putU16(0, newSegLen, le = false)
        System.arraycopy(EXIF_APP1_PREFIX, 0, replacement, 2, EXIF_APP1_PREFIX.size)
        System.arraycopy(newTiff, 0, replacement, 2 + EXIF_APP1_PREFIX.size, newTiff.size)
        rewriteFileRange(file, length, loc.segLenPos, loc.segEnd, replacement)
        return true
    }

    private fun writeToPng(file: File, length: Long, value: String): Boolean {
        val loc: PngExifLocation
        val oldTiff: ByteArray
        RandomAccessFile(file, "r").use { raf ->
            loc = findPngExifChunk(raf, length) ?: return false
            oldTiff = ByteArray(loc.tiffLength)
            raf.seek(loc.tiffStart)
            raf.readFully(oldTiff)
        }
        val newTiff = patchTiffWithLensSerial(oldTiff, value) ?: return false
        if (newTiff === oldTiff) return true
        val typeBytes = byteArrayOf('e'.code.toByte(), 'X'.code.toByte(), 'I'.code.toByte(), 'f'.code.toByte())
        val crc = CRC32().apply {
            update(typeBytes)
            update(newTiff)
        }.value
        val replacement = ByteArray(12 + newTiff.size)
        replacement.putU32(0, newTiff.size.toLong(), le = false)
        System.arraycopy(typeBytes, 0, replacement, 4, 4)
        System.arraycopy(newTiff, 0, replacement, 8, newTiff.size)
        replacement.putU32(8 + newTiff.size, crc, le = false)
        rewriteFileRange(file, length, loc.chunkStart, loc.chunkEnd, replacement)
        return true
    }

    private fun rewriteFileRange(file: File, fileLength: Long, rangeStart: Long, rangeEnd: Long, replacement: ByteArray) {
        val parent = file.absoluteFile.parentFile ?: File(".")
        val tmp = File.createTempFile(".exif-lens-sn-", ".tmp", parent)
        try {
            RandomAccessFile(file, "r").use { input ->
                FileOutputStream(tmp).use { output ->
                    val buffer = ByteArray(STREAM_BUFFER_BYTES)
                    copyRange(input, output, 0L, rangeStart, buffer)
                    output.write(replacement)
                    copyRange(input, output, rangeEnd, fileLength, buffer)
                    output.fd.sync()
                }
            }
            try {
                Files.move(tmp.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE)
            } catch (_: AtomicMoveNotSupportedException) {
                Files.move(tmp.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING)
            }
        } finally {
            if (tmp.exists()) tmp.delete()
        }
    }

    private fun copyRange(input: RandomAccessFile, output: FileOutputStream, start: Long, end: Long, buffer: ByteArray) {
        var remaining = end - start
        if (remaining <= 0L) return
        input.seek(start)
        while (remaining > 0L) {
            val chunk = minOf(remaining, buffer.size.toLong()).toInt()
            input.readFully(buffer, 0, chunk)
            output.write(buffer, 0, chunk)
            remaining -= chunk
        }
    }

    // -------------------------------------------------------------------------
    // TIFF Exif IFD patching (relocates only Exif IFD to preserve all offsets)
    // -------------------------------------------------------------------------

    internal fun patchTiffWithLensSerial(tiff: ByteArray, value: String): ByteArray? {
        if (tiff.size < 8) return null
        val le = when {
            tiff[0] == 'I'.code.toByte() && tiff[1] == 'I'.code.toByte() -> true
            tiff[0] == 'M'.code.toByte() && tiff[1] == 'M'.code.toByte() -> false
            else -> return null
        }
        if (tiff.u16(2, le) != 42) return null
        val ifd0Long = tiff.u32(4, le)
        if (ifd0Long < 8L || ifd0Long + 2L > tiff.size.toLong()) return null
        val ifd0Offset = ifd0Long.toInt()
        val ifd0Count = tiff.u16(ifd0Offset, le)
        if (ifd0Count > MAX_IFD_ENTRIES) return null
        val ifd0End = ifd0Offset + 2 + ifd0Count * 12 + 4
        if (ifd0End > tiff.size) return null

        val existing = readFromTiff(ByteArraySource(tiff), allowExtendedMagic = false, directExifIfd = false)
        if (existing == value) return tiff

        val payload = value.toByteArray(Charsets.UTF_8) + byteArrayOf(0)
        if (payload.size > MAX_STRING_BYTES) return null

        var exifPointerValuePos = -1
        var oldExifOffset = -1
        for (i in 0 until ifd0Count) {
            val entryPos = ifd0Offset + 2 + i * 12
            if (tiff.u16(entryPos, le) == TAG_EXIF_IFD_POINTER) {
                val type = tiff.u16(entryPos + 2, le)
                val count = tiff.u32(entryPos + 4, le)
                if ((type == TIFF_TYPE_LONG || type == TIFF_TYPE_IFD) && count == 1L) {
                    val off = tiff.u32(entryPos + 8, le)
                    if (off >= 8L && off + 2L <= tiff.size.toLong()) {
                        exifPointerValuePos = entryPos + 8
                        oldExifOffset = off.toInt()
                        break
                    }
                }
            }
        }

        if (exifPointerValuePos >= 0) {
            val oldExifCount = tiff.u16(oldExifOffset, le)
            if (oldExifCount > MAX_IFD_ENTRIES) return null
            val oldExifEnd = oldExifOffset + 2 + oldExifCount * 12 + 4
            if (oldExifEnd > tiff.size) return null
            val nextExifIfd = tiff.u32(oldExifOffset + 2 + oldExifCount * 12, le)

            val entries = ArrayList<Pair<Int, ByteArray>>(oldExifCount + 1)
            for (i in 0 until oldExifCount) {
                val pos = oldExifOffset + 2 + i * 12
                val tag = tiff.u16(pos, le)
                if (tag != TAG_ID) {
                    entries += tag to tiff.copyOfRange(pos, pos + 12)
                }
            }

            val newExifOffset = (tiff.size + 1) and 1.inv()
            val newExifSize = 2 + (entries.size + 1) * 12 + 4
            val outOfLine = if (payload.size <= 4) ByteArray(0) else payload
            val lensEntry = buildAsciiEntry(TAG_ID, payload, newExifOffset + newExifSize, le)
            entries += TAG_ID to lensEntry
            entries.sortBy { it.first }

            val out = ByteArray(newExifOffset + newExifSize + outOfLine.size)
            System.arraycopy(tiff, 0, out, 0, tiff.size)
            out.putU32(exifPointerValuePos, newExifOffset.toLong(), le)
            writeIfd(out, newExifOffset, entries, nextExifIfd, le)
            if (outOfLine.isNotEmpty()) {
                System.arraycopy(outOfLine, 0, out, newExifOffset + newExifSize, outOfLine.size)
            }
            return out
        }

        // IFD0 has no Exif IFD pointer yet: append a relocated IFD0 (with 0x8769) + new 1-entry Exif IFD.
        val ifd0Next = tiff.u32(ifd0Offset + 2 + ifd0Count * 12, le)
        val ifd0Entries = ArrayList<Pair<Int, ByteArray>>(ifd0Count + 1)
        for (i in 0 until ifd0Count) {
            val pos = ifd0Offset + 2 + i * 12
            val tag = tiff.u16(pos, le)
            if (tag != TAG_EXIF_IFD_POINTER) {
                ifd0Entries += tag to tiff.copyOfRange(pos, pos + 12)
            }
        }
        val newIfd0Offset = (tiff.size + 1) and 1.inv()
        val newIfd0Size = 2 + (ifd0Entries.size + 1) * 12 + 4
        val newExifOffset = newIfd0Offset + newIfd0Size
        val newExifSize = 2 + 12 + 4
        val outOfLine = if (payload.size <= 4) ByteArray(0) else payload

        val pointerEntry = ByteArray(12).apply {
            putU16(0, TAG_EXIF_IFD_POINTER, le)
            putU16(2, TIFF_TYPE_LONG, le)
            putU32(4, 1L, le)
            putU32(8, newExifOffset.toLong(), le)
        }
        ifd0Entries += TAG_EXIF_IFD_POINTER to pointerEntry
        ifd0Entries.sortBy { it.first }

        val exifEntries = listOf(TAG_ID to buildAsciiEntry(TAG_ID, payload, newExifOffset + newExifSize, le))
        val out = ByteArray(newExifOffset + newExifSize + outOfLine.size)
        System.arraycopy(tiff, 0, out, 0, tiff.size)
        out.putU32(4, newIfd0Offset.toLong(), le)
        writeIfd(out, newIfd0Offset, ifd0Entries, ifd0Next, le)
        writeIfd(out, newExifOffset, exifEntries, 0L, le)
        if (outOfLine.isNotEmpty()) {
            System.arraycopy(outOfLine, 0, out, newExifOffset + newExifSize, outOfLine.size)
        }
        return out
    }

    private fun buildAsciiEntry(tag: Int, payloadWithNul: ByteArray, dataOffset: Int, le: Boolean): ByteArray =
        ByteArray(12).apply {
            putU16(0, tag, le)
            putU16(2, TIFF_TYPE_ASCII, le)
            putU32(4, payloadWithNul.size.toLong(), le)
            if (payloadWithNul.size <= 4) {
                System.arraycopy(payloadWithNul, 0, this, 8, payloadWithNul.size)
            } else {
                putU32(8, dataOffset.toLong(), le)
            }
        }

    private fun writeIfd(out: ByteArray, offset: Int, entries: List<Pair<Int, ByteArray>>, nextIfd: Long, le: Boolean) {
        out.putU16(offset, entries.size, le)
        var pos = offset + 2
        for ((_, entryBytes) in entries) {
            System.arraycopy(entryBytes, 0, out, pos, 12)
            pos += 12
        }
        out.putU32(pos, nextIfd, le)
    }

    // -------------------------------------------------------------------------
    // Byte array helpers
    // -------------------------------------------------------------------------

    private fun ByteArray.matchesAt(offset: Int, expected: ByteArray): Boolean {
        if (offset < 0 || offset + expected.size > size) return false
        for (i in expected.indices) {
            if (this[offset + i] != expected[i]) return false
        }
        return true
    }

    private fun ByteArray.asciiAt(offset: Int, length: Int): String =
        if (offset < 0 || length < 0 || offset + length > size) "" else String(this, offset, length, Charsets.US_ASCII)

    private fun ByteArray.u16(offset: Int, le: Boolean): Int {
        val b0 = this[offset].toInt() and 0xFF
        val b1 = this[offset + 1].toInt() and 0xFF
        return if (le) (b0 or (b1 shl 8)) else ((b0 shl 8) or b1)
    }

    private fun ByteArray.u32(offset: Int, le: Boolean): Long {
        val b0 = this[offset].toLong() and 0xFFL
        val b1 = this[offset + 1].toLong() and 0xFFL
        val b2 = this[offset + 2].toLong() and 0xFFL
        val b3 = this[offset + 3].toLong() and 0xFFL
        return if (le) {
            b0 or (b1 shl 8) or (b2 shl 16) or (b3 shl 24)
        } else {
            (b0 shl 24) or (b1 shl 16) or (b2 shl 8) or b3
        }
    }

    private fun ByteArray.u64(offset: Int, le: Boolean): Long {
        val lo = u32(offset, le)
        val hi = u32(offset + 4, le)
        return if (le) (lo or (hi shl 32)) else ((lo shl 32) or hi)
    }

    private fun ByteArray.readBeVar(offset: Int, byteWidth: Int): Long {
        var value = 0L
        for (i in 0 until byteWidth) {
            value = (value shl 8) or (this[offset + i].toLong() and 0xFFL)
        }
        return value
    }

    private fun ByteArray.putU16(offset: Int, value: Int, le: Boolean) {
        if (le) {
            this[offset] = (value and 0xFF).toByte()
            this[offset + 1] = ((value ushr 8) and 0xFF).toByte()
        } else {
            this[offset] = ((value ushr 8) and 0xFF).toByte()
            this[offset + 1] = (value and 0xFF).toByte()
        }
    }

    private fun ByteArray.putU32(offset: Int, value: Long, le: Boolean) {
        if (le) {
            this[offset] = (value and 0xFFL).toByte()
            this[offset + 1] = ((value ushr 8) and 0xFFL).toByte()
            this[offset + 2] = ((value ushr 16) and 0xFFL).toByte()
            this[offset + 3] = ((value ushr 24) and 0xFFL).toByte()
        } else {
            this[offset] = ((value ushr 24) and 0xFFL).toByte()
            this[offset + 1] = ((value ushr 16) and 0xFFL).toByte()
            this[offset + 2] = ((value ushr 8) and 0xFFL).toByte()
            this[offset + 3] = (value and 0xFFL).toByte()
        }
    }
}
