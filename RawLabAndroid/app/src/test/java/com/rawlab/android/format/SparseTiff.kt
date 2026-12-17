package com.rawlab.android.format

import java.io.File
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * 稀疏的小端 TIFF，用来模拟大 RAW 的元数据布局而不真的占用磁盘：IFD0 带 Make、Model、可选的 SubIFD 指针
 * 和 Exif IFD 指针；Exif IFD 带曝光时间 1/250、光圈 5.6、ISO 100、拍摄时间 2026:12:18 10:20:30 +08:00。
 * 这些都在 ifd0Offset 开始的一小段里，其余部分用 setLength 撑出稀疏的零。
 */
internal object SparseTiff {
    const val CAPTURE_TIME = "2026:12:18 10:20:30"
    const val CAPTURE_OFFSET = "+08:00"

    fun write(file: File, length: Long, ifd0Offset: Long, nextIfdOffset: Long, subIfdOffset: Long = 0) {
        val block = ByteBuffer.allocate(256).order(ByteOrder.LITTLE_ENDIAN)
        val base = ifd0Offset.toInt()
        val make = "TestMake\u0000".toByteArray(Charsets.US_ASCII)
        val model = "Test Model\u0000".toByteArray(Charsets.US_ASCII)
        val time = "$CAPTURE_TIME\u0000".toByteArray(Charsets.US_ASCII)
        val offset = "$CAPTURE_OFFSET\u0000".toByteArray(Charsets.US_ASCII)
        val ifd0Entries = if (subIfdOffset > 0) 4 else 3
        val exifEntries = 5
        val exifIfd = base + 2 + ifd0Entries * 12 + 4
        val exifData = exifIfd + 2 + exifEntries * 12 + 4
        val makeAt = exifData + 16
        val modelAt = makeAt + make.size
        val timeAt = modelAt + model.size
        val offsetAt = timeAt + time.size
        fun entry(tag: Int, type: Int, count: Int, value: Int) {
            block.putShort(tag.toShort()).putShort(type.toShort()).putInt(count).putInt(value)
        }
        block.putShort(ifd0Entries.toShort())
        entry(0x010F, 2, make.size, makeAt)
        entry(0x0110, 2, model.size, modelAt)
        if (subIfdOffset > 0) entry(0x014A, 4, 1, subIfdOffset.toInt())
        entry(0x8769, 4, 1, exifIfd)
        block.putInt(nextIfdOffset.toInt())
        block.putShort(exifEntries.toShort())
        entry(0x829A, 5, 1, exifData)
        entry(0x829D, 5, 1, exifData + 8)
        entry(0x8827, 3, 1, 100)
        entry(0x9003, 2, time.size, timeAt)
        entry(0x9011, 2, offset.size, offsetAt)
        block.putInt(0)
        block.putInt(1).putInt(250).putInt(56).putInt(10)
        block.put(make).put(model).put(time).put(offset)
        RandomAccessFile(file, "rw").use { out ->
            out.setLength(length)
            out.write(ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN)
                .put('I'.code.toByte()).put('I'.code.toByte()).putShort(42).putInt(base).array())
            out.seek(ifd0Offset)
            out.write(block.array(), 0, block.position())
        }
    }

    /**
     * DNG 式布局：IFD0 是 256×171、方向 6 的小预览图（带 Make、Model），SubIFD 指针指向 6000×4000 的主图。
     * ExifInterface 整读后按尺寸把主图换到前面；读到上限就停时跳过这一步，尺寸和方向就成了预览图的。
     */
    fun writeDngLayout(file: File, length: Long, mainImageIfdOffset: Long) {
        val block = ByteBuffer.allocate(256).order(ByteOrder.LITTLE_ENDIAN)
        val make = "TestMake\u0000".toByteArray(Charsets.US_ASCII)
        val model = "Test Model\u0000".toByteArray(Charsets.US_ASCII)
        val entries = 7
        val makeAt = 8 + 2 + entries * 12 + 4
        val modelAt = makeAt + make.size
        fun entry(target: ByteBuffer, tag: Int, type: Int, count: Int, value: Int) {
            target.putShort(tag.toShort()).putShort(type.toShort()).putInt(count).putInt(value)
        }
        block.putShort(entries.toShort())
        entry(block, 0x00FE, 4, 1, 1)
        entry(block, 0x0100, 3, 1, 256)
        entry(block, 0x0101, 3, 1, 171)
        entry(block, 0x010F, 2, make.size, makeAt)
        entry(block, 0x0110, 2, model.size, modelAt)
        entry(block, 0x0112, 3, 1, 6)
        entry(block, 0x014A, 4, 1, mainImageIfdOffset.toInt())
        block.putInt(0)
        block.put(make).put(model)
        val main = ByteBuffer.allocate(2 + 3 * 12 + 4).order(ByteOrder.LITTLE_ENDIAN)
        main.putShort(3)
        entry(main, 0x00FE, 4, 1, 0)
        entry(main, 0x0100, 4, 1, 6000)
        entry(main, 0x0101, 4, 1, 4000)
        main.putInt(0)
        RandomAccessFile(file, "rw").use { out ->
            out.setLength(length)
            out.write(ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN)
                .put('I'.code.toByte()).put('I'.code.toByte()).putShort(42).putInt(8).array())
            out.write(block.array(), 0, block.position())
            out.seek(mainImageIfdOffset)
            out.write(main.array())
        }
    }

    /**
     * 拍摄标签都在开头，下一个 IFD 却在“当前 Java 堆上限 + 16 MiB”处，像 #923 的大 RAW 一样：直接用
     * ExifInterface(file) 读会把到那里为止的字节全缓存进堆而 OutOfMemoryError，经有上限的入口读则只丢掉
     * 那个 IFD。ExifInterface 按有符号 32 位读下一个 IFD 的偏移，测试 JVM 的堆必须小于 2 GiB（Gradle 默认 512 MiB）。
     */
    fun writeWithNextIfdBeyondHeap(file: File) {
        val beyond = Runtime.getRuntime().maxMemory() + (16L shl 20)
        check(beyond < Int.MAX_VALUE) { "Test JVM heap ${Runtime.getRuntime().maxMemory() shr 20} MiB is too large for a TIFF offset" }
        write(file, length = beyond + 4096, ifd0Offset = 8, nextIfdOffset = beyond)
    }
}
