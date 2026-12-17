package com.rawlab.android.batch.ui

import androidx.exifinterface.media.ExifInterface
import com.rawlab.android.format.SparseTiff
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test
import java.io.File

class BatchThumbnailSourceTest {
    // JVM 上造不出 Bitmap，这里用读到的相机品牌代替缩略图，验证大 RAW 能读、转换在读取入口里执行。
    @Test fun largeRawWhoseLaterIfdLiesBeyondTheHeapIsStillReadForItsThumbnail() {
        val file = File.createTempFile("rawlab-batch-thumbnail", ".pef")
        try {
            SparseTiff.writeWithNextIfdBeyondHeap(file)
            assertEquals("TestMake", readSourceThumbnail(file) { it.getAttribute(ExifInterface.TAG_MAKE) })
        } finally { file.delete() }
    }

    @Test fun unreadableSourceHasNoThumbnail() {
        assertNull(readSourceThumbnail(File(System.getProperty("java.io.tmpdir"), "rawlab-missing-${System.nanoTime()}.pef")) { "converted" })
    }
}
