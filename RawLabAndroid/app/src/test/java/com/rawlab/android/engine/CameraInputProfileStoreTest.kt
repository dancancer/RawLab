package com.rawlab.android.engine

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.ByteArrayOutputStream
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.file.Files

class CameraInputProfileStoreTest {
    private fun fixtureDng(): File {
        val candidate = File("../../lutools/tests/fixtures/bayer-demosaic.dng")
        assertTrue("Expected fixture DNG at ${candidate.absolutePath}", candidate.isFile)
        return candidate
    }

    private fun buildSyntheticDcp(uniqueCameraModel: String, profileName: String): ByteArray {
        data class Entry(val tag: Int, val type: Int, val count: Int, val inlineOrData: ByteArray)
        val entries = mutableListOf<Entry>()

        if (uniqueCameraModel.isNotEmpty()) {
            val bytes = (uniqueCameraModel + "\u0000").toByteArray(Charsets.US_ASCII)
            entries += Entry(50708, 2, bytes.size, bytes)
        }
        val cm1 = ByteBuffer.allocate(9 * 8).order(ByteOrder.LITTLE_ENDIAN)
        for (i in 0 until 9) {
            val num = if (i % 4 == 0) 10000 else 0
            cm1.putInt(num)
            cm1.putInt(10000)
        }
        entries += Entry(50721, 10, 9, cm1.array())

        val illum = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putShort(21.toShort()).putShort(0).array()
        entries += Entry(50778, 3, 1, illum)

        val nameBytes = (profileName + "\u0000").toByteArray(Charsets.US_ASCII)
        entries += Entry(50936, 2, nameBytes.size, nameBytes)

        entries.sortBy { it.tag }

        val ifdOffset = 8
        val dataStart = ifdOffset + 2 + entries.size * 12 + 4
        val extra = ByteArrayOutputStream()
        val out = ByteBuffer.allocate(dataStart).order(ByteOrder.LITTLE_ENDIAN)
        out.put('I'.code.toByte())
        out.put('I'.code.toByte())
        out.putShort(0x4352.toShort())
        out.putInt(ifdOffset)
        out.putShort(entries.size.toShort())

        for (e in entries) {
            out.putShort(e.tag.toShort())
            out.putShort(e.type.toShort())
            out.putInt(e.count)
            val byteSize = when (e.type) {
                2 -> e.count
                3 -> e.count * 2
                10 -> e.count * 8
                else -> e.inlineOrData.size
            }
            if (byteSize <= 4) {
                val padded = ByteArray(4)
                System.arraycopy(e.inlineOrData, 0, padded, 0, minOf(4, e.inlineOrData.size))
                out.put(padded)
            } else {
                val offset = dataStart + extra.size()
                out.putInt(offset)
                extra.write(e.inlineOrData)
                if (extra.size() % 2 != 0) extra.write(0)
            }
        }
        out.putInt(0)
        return out.array() + extra.toByteArray()
    }

    @Test
    fun realHostJniListsDngEmbeddedProfilesAndInstallsVerifiesDcp() {
        val dng = fixtureDng()
        val embedded = DefaultCameraInputProfileNativeGateway.listDngEmbeddedProfiles(dng.absolutePath)
        assertNotNull(embedded)

        val dir = Files.createTempDirectory("dcp-store-test").toFile()
        try {
            val storeDir = File(dir, "CameraInputProfiles")
            val matchingFile = File(dir, "MatchingTest.dcp").apply {
                writeBytes(buildSyntheticDcp(uniqueCameraModel = "RawLab synthetic Bayer", profileName = "Matching Test"))
            }
            val installed = CameraInputProfileStore.installFromFile(
                sourceFile = matchingFile,
                rawFile = dng,
                directory = storeDir,
            )
            assertEquals("Matching Test", installed.settings.profileName)
            assertEquals("RawLab synthetic Bayer", installed.settings.uniqueCameraModel)
            assertTrue(installed.file.isFile)
            assertEquals(installed.file, CameraInputProfileStore.verifiedFile(installed.settings, storeDir))
            assertEquals(installed.file, CameraInputProfileStore.resolveFileIfValid(installed.settings, storeDir))

            val listed = CameraInputProfileStore.listImportedProfiles(directory = storeDir)
            assertEquals(1, listed.size)
            assertEquals(installed.settings.sha256, listed.single().sha256)
            assertEquals("Matching Test", listed.single().displayName)

            val mismatchedFile = File(dir, "WrongCamera.dcp").apply {
                writeBytes(buildSyntheticDcp(uniqueCameraModel = "Nonexistent Camera 9000", profileName = "Wrong"))
            }
            val mismatchErr = assertThrows(CameraInputProfileStoreError.Incompatible::class.java) {
                CameraInputProfileStore.installFromFile(
                    sourceFile = mismatchedFile,
                    rawFile = dng,
                    directory = storeDir,
                )
            }
            assertEquals(CameraInputProfileErrorCode.CAMERA_MODEL_MISMATCH, mismatchErr.code)

            val badExt = File(dir, "profile.cube").apply { writeBytes(matchingFile.readBytes()) }
            assertThrows(CameraInputProfileStoreError.NotDcpFile::class.java) {
                CameraInputProfileStore.installFromFile(sourceFile = badExt, rawFile = dng, directory = storeDir)
            }

            installed.file.appendBytes(byteArrayOf(0x55))
            assertThrows(CameraInputProfileStoreError.HashMismatch::class.java) {
                CameraInputProfileStore.verifiedFile(installed.settings, storeDir)
            }
            assertNull(CameraInputProfileStore.resolveFileIfValid(installed.settings, storeDir))

            assertTrue(installed.file.delete())
            assertThrows(CameraInputProfileStoreError.MissingProfile::class.java) {
                CameraInputProfileStore.verifiedFile(installed.settings, storeDir)
            }
        } finally {
            dir.deleteRecursively()
        }
    }
}
