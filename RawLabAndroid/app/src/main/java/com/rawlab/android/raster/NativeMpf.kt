package com.rawlab.android.raster

import java.io.File

internal object NativeMpf {
    init { System.loadLibrary("rawlab-jni") }

    fun inspectSdrJpegMpf(file: File): Int = nativeInspectSdrJpegMpf(file.path)

    private external fun nativeInspectSdrJpegMpf(path: String): Int
}
