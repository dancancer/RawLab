package com.rawlab.android.format

import java.io.InputStream

// ============================================================================
//  输入文件的种类：RAW 与普通图像（JPEG/PNG）按扩展名、MIME 与文件头判断
// ============================================================================

enum class PhotoInputKind { RAW, RASTER }

internal object PhotoFiles {
    const val SNIFF_FAST_BYTES = 64
    const val SNIFF_TIFF_DNG_MAX_BYTES = 64 * 1024

    fun isX3f(file: java.io.File): Boolean = file.inputStream().use {
        val signature = ByteArray(4)
        it.read(signature) == 4 && signature.contentEquals(byteArrayOf(70, 79, 86, 98))
    }

    fun kind(name: String, mime: String?): PhotoInputKind? {
        val raw = RawFiles.accepts(name, mime)
        val raster = RasterFiles.accepts(name, mime)
        return when {
            raw && raster -> null
            raw -> PhotoInputKind.RAW
            raster -> PhotoInputKind.RASTER
            else -> null
        }
    }

    fun accepts(name: String, mime: String?): Boolean = kind(name, mime) != null

    /**
     * MediaStore on some OEMs stamps `image/jpeg` on `.DNG`/`.PEF`/`.RW2` rows;
     * keep those rows visible in the album so import-time header sniffing can classify them accurately.
     */
    fun acceptsForAlbum(name: String, mime: String?): Boolean =
        kind(name, mime) != null || RawFiles.hasExtension(name)

    fun readPrefix(input: InputStream, maxBytes: Int): ByteArray {
        if (maxBytes <= 0) return ByteArray(0)
        val buffer = ByteArray(maxBytes)
        var length = 0
        while (length < buffer.size) {
            val count = input.read(buffer, length, buffer.size - length)
            if (count < 0) break
            if (count > 0) {
                length += count
            } else {
                val single = input.read()
                if (single < 0) break
                buffer[length++] = single.toByte()
            }
        }
        return if (length == buffer.size) buffer else buffer.copyOf(length)
    }

    fun isTiffHeader(prefix: ByteArray): Boolean = prefix.size >= 4 &&
        ((prefix[0] == 73.toByte() && prefix[1] == 73.toByte() &&
            ((prefix[2] == 42.toByte() && prefix[3] == 0.toByte()) ||
                (prefix[2] == 43.toByte() && prefix[3] == 0.toByte()))) ||
            (prefix[0] == 77.toByte() && prefix[1] == 77.toByte() &&
                ((prefix[2] == 0.toByte() && prefix[3] == 42.toByte()) ||
                    (prefix[2] == 0.toByte() && prefix[3] == 43.toByte()))))

    /**
     * Bounded TIFF IFD0 check for DNGVersion tag (0xC612 / 50706), supporting Classic TIFF (42) and BigTIFF (43)
     * in both little-endian and big-endian byte orders without allocating or reading past [prefix].
     */
    fun hasDngVersionTag(prefix: ByteArray): Boolean {
        if (!isTiffHeader(prefix) || prefix.size < 8) return false
        val littleEndian = prefix[0] == 73.toByte()
        fun u16(off: Int): Int {
            val b0 = prefix[off].toInt() and 0xFF
            val b1 = prefix[off + 1].toInt() and 0xFF
            return if (littleEndian) (b0 or (b1 shl 8)) else ((b0 shl 8) or b1)
        }
        fun u32(off: Int): Long {
            val b0 = (prefix[off].toLong() and 0xFFL)
            val b1 = (prefix[off + 1].toLong() and 0xFFL)
            val b2 = (prefix[off + 2].toLong() and 0xFFL)
            val b3 = (prefix[off + 3].toLong() and 0xFFL)
            return if (littleEndian) (b0 or (b1 shl 8) or (b2 shl 16) or (b3 shl 24))
            else ((b0 shl 24) or (b1 shl 16) or (b2 shl 8) or b3)
        }
        fun u64(off: Int): Long {
            val lo = u32(off)
            val hi = u32(off + 4)
            return if (littleEndian) (lo or (hi shl 32)) else ((lo shl 32) or hi)
        }
        val magic = u16(2)
        if (magic == 42) {
            val ifdOff = u32(4)
            if (ifdOff < 8L || ifdOff + 2L > prefix.size.toLong()) return false
            val base = ifdOff.toInt()
            val count = u16(base)
            var pos = base + 2
            for (i in 0 until count) {
                if (pos + 12 > prefix.size) return false
                if (u16(pos) == 0xC612) return true
                pos += 12
            }
            return false
        }
        if (magic == 43) {
            if (prefix.size < 16) return false
            val offsetSize = u16(4)
            if (offsetSize != 8) return false
            val ifdOff = u64(8)
            if (ifdOff < 16L || ifdOff > (prefix.size - 8).toLong()) return false
            val base = ifdOff.toInt()
            val countLong = u64(base)
            if (countLong < 0L || countLong > 4096L) return false
            val count = countLong.toInt()
            var pos = base + 8
            for (i in 0 until count) {
                if (pos + 20 > prefix.size) return false
                if (u16(pos) == 0xC612) return true
                pos += 20
            }
            return false
        }
        return false
    }

    /**
     * Content-aware classification used at import/retain time when file bytes are available.
     * Resolves OEM MIME-vs-extension conflicts (e.g. `.DNG`/`.PEF`/`.RW2` tagged `image/jpeg`),
     * extensionless DNGs (via TIFF IFD0 `DNGVersion`), and transcoded JPEG previews named `.DNG`.
     */
    fun sniffContentKind(prefix: ByteArray, name: String, mime: String?): PhotoInputKind? {
        if (prefix.isEmpty()) return null
        if (prefix.startsWithBytes("FOVb".toByteArray(Charsets.US_ASCII))) return PhotoInputKind.RAW
        if (prefix.startsWithBytes("FUJIFILMCCD-RAW".toByteArray(Charsets.US_ASCII))) return PhotoInputKind.RAW
        if (isCrwHeader(prefix) || isCr3Header(prefix) || isSpecialRawTiffHeader(prefix)) return PhotoInputKind.RAW
        if (prefix.startsWithBytes(byteArrayOf(-1, -40, -1))) return PhotoInputKind.RASTER
        if (prefix.startsWithBytes(byteArrayOf(-119, 80, 78, 71, 13, 10, 26, 10))) return PhotoInputKind.RASTER
        if (isHeifHeader(prefix)) return PhotoInputKind.RASTER
        if (isTiffHeader(prefix)) {
            if (RawFiles.hasExtension(name) || RawFiles.hasMime(mime)) return PhotoInputKind.RAW
            if (!isTiffOutput(name, mime) && hasDngVersionTag(prefix)) return PhotoInputKind.RAW
            return null
        }
        return null
    }

    private fun isCrwHeader(header: ByteArray): Boolean {
        if (header.size < 14) return false
        val littleEndian = header.startsWithBytes(byteArrayOf(73, 73, 26, 0, 0, 0))
        val bigEndian = header.startsWithBytes(byteArrayOf(77, 77, 0, 0, 0, 0))
        return (littleEndian || bigEndian) &&
            (header.asciiSlice(6, 8) == "HEAPCCDR" || header.asciiSlice(8, 8) == "HEAPCCDR")
    }

    private fun isCr3Header(header: ByteArray): Boolean =
        header.size >= 12 && header.asciiSlice(4, 4) == "ftyp" && header.asciiSlice(8, 4).trim() == "crx"

    private fun isSpecialRawTiffHeader(header: ByteArray): Boolean =
        header.asciiSlice(0, 4) in setOf("IIRO", "IIRS", "IIU\u0000") || header.asciiSlice(0, 4) == "\u0000MRM"

    private fun isHeifHeader(header: ByteArray): Boolean =
        header.size >= 12 && header.asciiSlice(4, 4) == "ftyp" &&
            header.asciiSlice(8, header.size - 8).chunked(4).any { it in setOf("heic", "heix", "hevc", "hevx", "mif1") }

    private fun ByteArray.startsWithBytes(prefix: ByteArray): Boolean =
        size >= prefix.size && prefix.indices.all { this[it] == prefix[it] }

    private fun ByteArray.asciiSlice(offset: Int, length: Int): String =
        if (offset < 0 || length < 0 || offset + length > size) "" else String(this, offset, length, Charsets.US_ASCII)

    fun isTiffOutput(name: String, mime: String? = null): Boolean {
        val ext = name.substringAfterLast('.', "").lowercase()
        return ext == "tif" || ext == "tiff" || mime?.equals("image/tiff", ignoreCase = true) == true
    }

    fun exportFormatFor(name: String, mime: String? = null): ExportFormat? {
        val ext = name.substringAfterLast('.', "").lowercase()
        return when {
            ext == "tif" || ext == "tiff" || mime?.equals("image/tiff", ignoreCase = true) == true -> ExportFormat.TIFF
            ext == "png" || mime?.equals("image/png", ignoreCase = true) == true -> ExportFormat.PNG
            ext == "dng" || mime?.equals("image/x-adobe-dng", ignoreCase = true) == true -> ExportFormat.DNG
            ext == "jpg" || ext == "jpeg" || mime?.equals("image/jpeg", ignoreCase = true) == true -> ExportFormat.JPEG
            else -> null
        }
    }

    fun mimeTypeForExtension(extension: String): String? = when (extension.lowercase()) {
        "tif", "tiff" -> "image/tiff"
        "jpg", "jpeg" -> "image/jpeg"
        "png" -> "image/png"
        "dng" -> "image/x-adobe-dng"
        else -> null
    }
}

internal object RasterFiles {
    private val extensions = setOf("jpg", "jpeg", "png", "heic", "heif")
    private val mimes = setOf("image/jpeg", "image/png", "image/heic", "image/heif", "image/heif-sequence")

    fun hasExtension(name: String): Boolean = name.substringAfterLast('.', "").lowercase() in extensions
    fun hasMime(mime: String?): Boolean = mime?.lowercase() in mimes
    fun accepts(name: String, mime: String?): Boolean = hasExtension(name) || hasMime(mime)
}

object RawFiles {
    private val extensions = setOf("dng", "arw", "arq", "srf", "sr2", "cr2", "cr3", "crw", "nef", "nrw", "raf", "orf", "rw2", "pef", "srw", "3fr", "fff", "iiq", "rwl", "mos", "mrw", "raw", "kdc", "dcr", "erf", "x3f")
    private val mimes = setOf(
        "image/x-adobe-dng", "image/dng",
        "image/x-sony-arw", "image/x-sony-srf", "image/x-sony-sr2",
        "image/x-canon-cr2", "image/x-canon-cr3", "image/x-canon-crw",
        "image/x-nikon-nef", "image/x-nikon-nrw",
        "image/x-fuji-raf", "image/x-fuji-raw",
        "image/x-panasonic-rw2", "image/x-panasonic-raw", "image/x-panasonic-rw",
        "image/x-olympus-orf",
        "image/x-pentax-pef", "image/x-pentax-raw",
        "image/x-samsung-srw", "image/x-hasselblad-3fr", "image/x-sigma-x3f",
        "image/x-kodak-dcr", "image/x-kodak-kdc", "image/x-minolta-mrw",
        "image/x-epson-erf", "image/x-leica-rwl",
        "image/x-dcraw", "image/x-raw", "image/raw",
    )
    fun hasExtension(name: String): Boolean = name.substringAfterLast('.', "").lowercase() in extensions
    fun hasMime(mime: String?): Boolean = mime?.lowercase() in mimes
    fun accepts(name: String, mime: String?) = hasExtension(name) || hasMime(mime)
}
