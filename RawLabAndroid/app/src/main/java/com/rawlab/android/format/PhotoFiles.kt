package com.rawlab.android.format

import android.content.ContentResolver
import android.net.Uri
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.io.RandomAccessFile

enum class PhotoInputKind { RAW, RASTER }

internal object PhotoFiles {
    const val SNIFF_FAST_BYTES = 64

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

    fun hasDngVersionTag(file: File): Boolean {
        if (!file.isFile) return false
        NativeFileDetect.detectFile(file, null, null)?.let { detected ->
            return detected.container == NativeFileDetect.CONTAINER_DNG
        }
        // Host JVM unit-test fallback only (librawlab-jni is not loaded on macOS/Linux JVM tests).
        return try {
            RandomAccessFile(file, "r").use { raf ->
                val fileLen = raf.length()
                if (fileLen < 8L) return false
                val headerRead = minOf(16L, fileLen).toInt()
                val header = ByteArray(16)
                raf.readFully(header, 0, headerRead)
                if (!isTiffHeader(header.copyOf(headerRead))) return false
                val littleEndian = header[0] == 73.toByte()
                fun u16(buf: ByteArray, off: Int): Int {
                    val b0 = buf[off].toInt() and 0xFF
                    val b1 = buf[off + 1].toInt() and 0xFF
                    return if (littleEndian) (b0 or (b1 shl 8)) else ((b0 shl 8) or b1)
                }
                fun u32(buf: ByteArray, off: Int): Long {
                    val b0 = buf[off].toLong() and 0xFFL
                    val b1 = buf[off + 1].toLong() and 0xFFL
                    val b2 = buf[off + 2].toLong() and 0xFFL
                    val b3 = buf[off + 3].toLong() and 0xFFL
                    return if (littleEndian) (b0 or (b1 shl 8) or (b2 shl 16) or (b3 shl 24))
                    else ((b0 shl 24) or (b1 shl 16) or (b2 shl 8) or b3)
                }
                fun u64(buf: ByteArray, off: Int): Long {
                    val lo = u32(buf, off)
                    val hi = u32(buf, off + 4)
                    return if (littleEndian) (lo or (hi shl 32)) else ((lo shl 32) or hi)
                }
                when (u16(header, 2)) {
                    42 -> {
                        val ifdOff = u32(header, 4)
                        if (ifdOff < 8L || ifdOff > fileLen - 2L) return false
                        raf.seek(ifdOff)
                        val countBuf = ByteArray(2)
                        raf.readFully(countBuf)
                        val count = u16(countBuf, 0)
                        if (count !in 1..4096) return false
                        val entriesBytes = count * 12
                        if (entriesBytes.toLong() + 4L > fileLen - 2L - ifdOff) return false
                        val entries = ByteArray(entriesBytes)
                        raf.readFully(entries)
                        for (i in 0 until count) {
                            if (u16(entries, i * 12) == 0xC612 && u16(entries, i * 12 + 2) == 1 && u32(entries, i * 12 + 4) == 4L) {
                                return true
                            }
                        }
                        false
                    }
                    43 -> {
                        if (headerRead < 16 || u16(header, 4) != 8 || u16(header, 6) != 0) return false
                        val ifdOff = u64(header, 8)
                        if (ifdOff < 16L || ifdOff > fileLen - 8L) return false
                        raf.seek(ifdOff)
                        val countBuf = ByteArray(8)
                        raf.readFully(countBuf)
                        val countLong = u64(countBuf, 0)
                        if (countLong !in 1L..4096L) return false
                        val count = countLong.toInt()
                        val entriesBytes = count * 20
                        if (entriesBytes.toLong() + 8L > fileLen - 8L - ifdOff) return false
                        val entries = ByteArray(entriesBytes)
                        raf.readFully(entries)
                        for (i in 0 until count) {
                            if (u16(entries, i * 20) == 0xC612 && u16(entries, i * 20 + 2) == 1 && u64(entries, i * 20 + 4) == 4L) {
                                return true
                            }
                        }
                        false
                    }
                    else -> false
                }
            }
        } catch (_: IOException) {
            false
        }
    }

    fun sniffNonTiffPrefixKind(prefix: ByteArray): PhotoInputKind? {
        if (prefix.isEmpty() || isTiffHeader(prefix)) return null
        NativeFileDetect.detectBytes(prefix, null, null)?.let { detected ->
            return detected.toPhotoInputKind()
        }
        if (prefix.startsWithBytes("FOVb".toByteArray(Charsets.US_ASCII))) return PhotoInputKind.RAW
        if (prefix.startsWithBytes("FUJIFILMCCD-RAW".toByteArray(Charsets.US_ASCII))) return PhotoInputKind.RAW
        if (isCrwHeader(prefix) || isCr3Header(prefix) || isSpecialRawTiffHeader(prefix)) return PhotoInputKind.RAW
        if (prefix.startsWithBytes(byteArrayOf(-1, -40, -1))) return PhotoInputKind.RASTER
        if (prefix.startsWithBytes(byteArrayOf(-119, 80, 78, 71, 13, 10, 26, 10))) return PhotoInputKind.RASTER
        if (isHeifHeader(prefix)) return PhotoInputKind.RASTER
        return null
    }

    /**
     * Content-aware classification used at import/retain/preview/batch-resume time when file bytes are available.
     * Routes through core `sony2fuji_detect_file_kind` via JNI on Android devices (with a JVM fallback for host unit tests).
     */
    fun classifyFile(file: File, name: String, mime: String?): PhotoInputKind? {
        if (!file.isFile) return null
        NativeFileDetect.detectFile(file, name, mime)?.let { detected ->
            return detected.toPhotoInputKind()
        }
        val prefix = try {
            file.inputStream().use { readPrefix(it, SNIFF_FAST_BYTES) }
        } catch (_: IOException) {
            return null
        }
        if (isTiffHeader(prefix)) {
            if (isCr2Header(prefix) || RawFiles.hasExtension(name) || RawFiles.hasMime(mime) || hasDngVersionTag(file)) {
                return PhotoInputKind.RAW
            }
            if (isTiffOutput(name, mime)) {
                return PhotoInputKind.RASTER
            }
            return null
        }
        return sniffNonTiffPrefixKind(prefix) ?: kind(name, mime)
    }

    /**
     * Content-aware classification for a `file://` or `content://` URI (e.g. gallery edited previews).
     * Routes through core `lutools` via `NativeFileDetect.detectBytes` on the 64-byte prefix and,
     * for ambiguous/truncated TIFFs (`UNKNOWN/TIFF`), inspects the `ParcelFileDescriptor` natively via `pread`.
     */
    fun classifyUri(resolver: ContentResolver, uri: Uri, name: String, mime: String?): PhotoInputKind? {
        if (uri.scheme == "file") {
            val file = uri.path?.let(::File)
            if (file != null && file.isFile) {
                return classifyFile(file, name, mime)
            }
        }
        val prefix = try {
            resolver.openInputStream(uri)?.use { readPrefix(it, SNIFF_FAST_BYTES) }
        } catch (_: Exception) {
            null
        } ?: return kind(name, mime)
        NativeFileDetect.detectBytes(prefix, name, mime)?.let { detected ->
            if (detected.kind != NativeFileDetect.KIND_UNKNOWN) {
                return detected.toPhotoInputKind()
            }
            if (detected.container == NativeFileDetect.CONTAINER_TIFF) {
                val fdDetected = try {
                    resolver.openFileDescriptor(uri, "r")?.use { pfd ->
                        NativeFileDetect.detectFd(pfd.fd, name, mime)
                    }
                } catch (_: Exception) {
                    null
                }
                return fdDetected?.toPhotoInputKind()
            }
            return null
        }
        if (isTiffHeader(prefix)) {
            if (isCr2Header(prefix) || RawFiles.hasExtension(name) || RawFiles.hasMime(mime)) {
                return PhotoInputKind.RAW
            }
            if (isTiffOutput(name, mime)) {
                return PhotoInputKind.RASTER
            }
            return null
        }
        return sniffNonTiffPrefixKind(prefix) ?: kind(name, mime)
    }

    private fun isCr2Header(header: ByteArray): Boolean =
        header.size >= 11 &&
            header[0] == 73.toByte() && header[1] == 73.toByte() &&
            header[2] == 42.toByte() && header[3] == 0.toByte() &&
            header[8] == 'C'.code.toByte() && header[9] == 'R'.code.toByte() && header[10] == 2.toByte()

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
            header.asciiSlice(8, header.size - 8).chunked(4).any { it in setOf("heic", "heix", "hevc", "hevx", "mif1", "msf1") }

    private fun ByteArray.startsWithBytes(prefix: ByteArray): Boolean =
        size >= prefix.size && prefix.indices.all { this[it] == prefix[it] }

    private fun ByteArray.asciiSlice(offset: Int, length: Int): String =
        if (offset < 0 || length < 0 || offset + length > size) "" else String(this, offset, length, Charsets.US_ASCII)

    fun isTiffOutput(name: String, mime: String? = null): Boolean = RasterFiles.isTiffDeclaration(name, mime)

    fun exportFormatFor(name: String, mime: String? = null): ExportFormat? {
        val ext = name.substringAfterLast('.', "").lowercase()
        return when {
            isTiffOutput(name, mime) -> ExportFormat.TIFF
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
    private val extensions = setOf("jpg", "jpeg", "png", "tif", "tiff", "heic", "heif", "hif")
    private val mimes = setOf("image/jpeg", "image/png", "image/tiff", "image/x-tiff", "image/heic", "image/heif", "image/heif-sequence")

    fun hasExtension(name: String): Boolean = name.substringAfterLast('.', "").lowercase() in extensions
    fun hasMime(mime: String?): Boolean = mime?.lowercase() in mimes
    fun accepts(name: String, mime: String?): Boolean = hasExtension(name) || hasMime(mime)
    fun isTiffDeclaration(name: String, mime: String? = null): Boolean {
        val ext = name.substringAfterLast('.', "").lowercase()
        return ext == "tif" || ext == "tiff" ||
            mime?.equals("image/tiff", ignoreCase = true) == true ||
            mime?.equals("image/x-tiff", ignoreCase = true) == true
    }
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
