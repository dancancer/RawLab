package com.rawlab.android.format

import androidx.exifinterface.media.ExifInterface
import org.junit.Assert.*
import org.junit.Test
import java.util.Locale

class ExportMetadataTest {
    private class InMemorySharedPreferences : android.content.SharedPreferences {
        private val data = linkedMapOf<String, Any?>()
        override fun getAll(): MutableMap<String, *> = data.toMutableMap()
        override fun getString(key: String?, defValue: String?): String? = data[key] as? String ?: defValue
        override fun getStringSet(key: String?, defValues: MutableSet<String>?): MutableSet<String>? = defValues
        override fun getInt(key: String?, defValue: Int): Int = data[key] as? Int ?: defValue
        override fun getLong(key: String?, defValue: Long): Long = data[key] as? Long ?: defValue
        override fun getFloat(key: String?, defValue: Float): Float = data[key] as? Float ?: defValue
        override fun getBoolean(key: String?, defValue: Boolean): Boolean = data[key] as? Boolean ?: defValue
        override fun contains(key: String?): Boolean = data.containsKey(key)
        override fun edit(): android.content.SharedPreferences.Editor = object : android.content.SharedPreferences.Editor {
            private val pending = linkedMapOf<String, Any?>()
            private var cleared = false
            override fun putString(key: String?, value: String?) = apply { if (key != null) pending[key] = value }
            override fun putStringSet(key: String?, values: MutableSet<String>?) = apply { if (key != null) pending[key] = values }
            override fun putInt(key: String?, value: Int) = apply { if (key != null) pending[key] = value }
            override fun putLong(key: String?, value: Long) = apply { if (key != null) pending[key] = value }
            override fun putFloat(key: String?, value: Float) = apply { if (key != null) pending[key] = value }
            override fun putBoolean(key: String?, value: Boolean) = apply { if (key != null) pending[key] = value }
            override fun remove(key: String?) = apply { if (key != null) pending[key] = null }
            override fun clear() = apply { cleared = true }
            override fun commit(): Boolean { apply(); return true }
            override fun apply() {
                if (cleared) data.clear()
                for ((k, v) in pending) {
                    if (v == null) data.remove(k) else data[k] = v
                }
            }
        }
        override fun registerOnSharedPreferenceChangeListener(listener: android.content.SharedPreferences.OnSharedPreferenceChangeListener?) = Unit
        override fun unregisterOnSharedPreferenceChangeListener(listener: android.content.SharedPreferences.OnSharedPreferenceChangeListener?) = Unit
    }

    @Test fun exportPrivacyDefaultsOffAndPreferenceStorePersists() {
        val defaultTags = ExportMetadata.tagsForExport()
        assertTrue(ExifInterface.TAG_MAKE in defaultTags)
        assertTrue(ExifInterface.TAG_LENS_MODEL in defaultTags)
        assertFalse(ExifInterface.TAG_GPS_LATITUDE in defaultTags)
        assertFalse(ExifInterface.TAG_GPS_LONGITUDE in defaultTags)
        assertFalse(ExifInterface.TAG_BODY_SERIAL_NUMBER in defaultTags)
        assertFalse(ExifInterface.TAG_LENS_SERIAL_NUMBER in defaultTags)
        assertFalse(ExifInterface.TAG_CAMERA_OWNER_NAME in defaultTags)

        val gpsOnly = ExportMetadata.tagsForExport(includeLocation = true, includeSerialNumbers = false)
        assertTrue(ExifInterface.TAG_GPS_LATITUDE in gpsOnly)
        assertFalse(ExifInterface.TAG_BODY_SERIAL_NUMBER in gpsOnly)
        assertFalse(ExifInterface.TAG_CAMERA_OWNER_NAME in gpsOnly)

        val serialsOnly = ExportMetadata.tagsForExport(includeLocation = false, includeSerialNumbers = true)
        assertFalse(ExifInterface.TAG_GPS_LATITUDE in serialsOnly)
        assertTrue(ExifInterface.TAG_BODY_SERIAL_NUMBER in serialsOnly)
        assertTrue(ExifInterface.TAG_LENS_SERIAL_NUMBER in serialsOnly)
        assertTrue(ExifInterface.TAG_CAMERA_OWNER_NAME in serialsOnly)

        val prefs = InMemorySharedPreferences()
        val store = ExportPrivacyPreferenceStore(prefs)
        assertEquals(ExportPrivacyPreferences(includeLocation = false, includeSerialNumbers = false), store.read())
        store.write(ExportPrivacyPreferences(includeLocation = true, includeSerialNumbers = false))
        assertEquals(ExportPrivacyPreferences(includeLocation = true, includeSerialNumbers = false), store.read())
        store.write(ExportPrivacyPreferences(includeLocation = false, includeSerialNumbers = true))
        assertEquals(ExportPrivacyPreferences(includeLocation = false, includeSerialNumbers = true), store.read())
    }
    @Test fun apertureUsesOneDecimalRegardlessOfLocale() {
        val previous = Locale.getDefault()
        try {
            Locale.setDefault(Locale.GERMANY)
            assertEquals("5.6", ExportMetadata.aperture(5.63))
            assertEquals("8.0", ExportMetadata.aperture(8.0))
        } finally { Locale.setDefault(previous) }
    }

    @Test fun shutterUsesExactReciprocalWithoutChangingOtherExposures() {
        for (denominator in listOf(25, 60, 200, 8000)) {
            assertEquals("1/$denominator", ExportMetadata.shutter(1.0 / denominator))
        }
        assertEquals("0.3", ExportMetadata.shutter(.3))
        assertEquals("2.5", ExportMetadata.shutter(2.5))
        assertEquals("1.0", ExportMetadata.shutter(1.0))
    }

    @Test fun missingOrInvalidExposureIsNotInvented() {
        for (value in listOf(0.0, -1.0, Double.NaN, Double.POSITIVE_INFINITY)) {
            assertNull(ExportMetadata.aperture(value))
            assertNull(ExportMetadata.shutter(value))
        }
    }

    @Test fun exportFormatTiffAndWideGamutContracts() {
        assertEquals(listOf(ExportFormat.JPEG, ExportFormat.PNG, ExportFormat.TIFF, ExportFormat.DNG), ExportFormat.available(hdrEditing = false))
        assertEquals(listOf(ExportFormat.JPEG, ExportFormat.HDR_JPEG, ExportFormat.PNG, ExportFormat.DNG), ExportFormat.available(hdrEditing = true))
        assertEquals(ExportFormat.TIFF, ExportFormat.fromPersisted("tif"))
        assertEquals(ExportFormat.TIFF, ExportFormat.fromPersisted("TIFF"))
        assertEquals(ExportFormat.TIFF, ExportFormat.fromNativeValue(5))
        assertTrue(ExportFormat.TIFF.supportsTiffCompression)
        assertTrue(ExportFormat.TIFF.supportsExportColorSpace)
        assertTrue(ExportFormat.JPEG.supportsExportColorSpace)
        assertTrue(ExportFormat.PNG.supportsExportColorSpace)
        assertFalse(ExportFormat.DNG.supportsExportColorSpace)

        assertEquals(TiffCompression.DEFLATE, TiffCompression.fromWireValue("zip"))
        assertEquals(TiffCompression.LZW, TiffCompression.fromWireValue("lzw"))
        assertEquals(ExportColorSpace.DISPLAY_P3, ExportColorSpace.fromWireValue("display_p3"))
        assertEquals(ExportColorSpace.ADOBE_RGB, ExportColorSpace.fromWireValue("adobe_rgb"))
        assertEquals(ExportColorSpace.PROPHOTO_RGB, ExportColorSpace.fromWireValue("prophoto_rgb"))
        assertEquals("1", ExportColorSpace.SRGB.exifColorSpaceTag)
        assertEquals("65535", ExportColorSpace.DISPLAY_P3.exifColorSpaceTag)
        assertEquals("65535", ExportColorSpace.ADOBE_RGB.exifColorSpaceTag)
        assertEquals("65535", ExportColorSpace.PROPHOTO_RGB.exifColorSpaceTag)

        assertTrue(PhotoFiles.isTiffOutput("export.tif"))
        assertTrue(PhotoFiles.isTiffOutput("export.TIFF"))
        assertFalse(PhotoFiles.isTiffOutput("export.jpg"))
        assertEquals(ExportFormat.TIFF, PhotoFiles.exportFormatFor("photo.tif", null))
        assertEquals(ExportFormat.TIFF, PhotoFiles.exportFormatFor("photo", "image/tiff"))
        assertEquals("image/tiff", PhotoFiles.mimeTypeForExtension("tif"))
        assertEquals("image/tiff", PhotoFiles.mimeTypeForExtension("tiff"))
    }

    @Test fun preserveSkipsTiffFilesWithoutRewritingBytes() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-tiff-meta").toFile()
        try {
            val input = java.io.File(dir, "in.jpg").apply { writeBytes(byteArrayOf(1, 2, 3)) }
            val output = java.io.File(dir, "out.tif").apply { writeBytes(byteArrayOf(0x49, 0x49, 0x2A, 0x00, 99)) }
            ExportMetadata.preserve(input, output, exportColorSpace = ExportColorSpace.DISPLAY_P3)
            assertArrayEquals(byteArrayOf(0x49, 0x49, 0x2A, 0x00, 99), output.readBytes())
        } finally {
            dir.deleteRecursively()
        }
    }
}
