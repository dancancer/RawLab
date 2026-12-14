package com.rawlab.android.engine

import android.content.ContentResolver
import android.content.Context
import android.net.Uri
import android.provider.OpenableColumns
import com.rawlab.android.R
import com.rawlab.android.io.replaceFileAtomically
import com.rawlab.android.settings.CameraInputProfileSettings
import com.rawlab.android.settings.CameraInputProfileSource
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.IOException
import java.io.InputStream
import java.security.MessageDigest
import java.util.UUID

data class StoredCameraInputProfileRecord(
    val sha256: String,
    val profileName: String,
    val uniqueCameraModel: String,
    val capabilities: Int,
    val importedAtEpochMs: Long,
) {
    val displayName: String
        get() {
            val trimmed = profileName.trim()
            return if (trimmed.isNotEmpty()) trimmed else "DCP (${sha256.take(8)})"
        }
}

sealed class CameraInputProfileStoreError(
    val stringResId: Int,
    val fallbackMessage: String,
    cause: Throwable? = null,
) : RuntimeException(fallbackMessage, cause) {
    class NotDcpFile : CameraInputProfileStoreError(
        R.string.camera_input_profile_error_not_dcp,
        "请选择 .dcp 格式的相机配置文件。",
    )

    class TooLarge : CameraInputProfileStoreError(
        R.string.camera_input_profile_error_too_large,
        "相机配置文件过大（上限 128 MB）。",
    )

    class MissingProfile : CameraInputProfileStoreError(
        R.string.camera_input_profile_error_missing,
        "找不到已导入的相机输入配置文件，请重新导入。",
    )

    class HashMismatch : CameraInputProfileStoreError(
        R.string.camera_input_profile_error_hash_mismatch,
        "相机输入配置文件内容已变更或校验失败，请重新导入。",
    )

    class IoFailed(cause: Throwable? = null) : CameraInputProfileStoreError(
        R.string.camera_input_profile_error_io_failed,
        "无法读取相机配置文件。",
        cause,
    )

    class Incompatible(val code: CameraInputProfileErrorCode, cause: Throwable? = null) :
        CameraInputProfileStoreError(code.stringResId, code.fallbackMessage, cause)

    fun localizedMessage(context: Context?): String =
        context?.getString(stringResId) ?: fallbackMessage
}

data class CameraInputProfileInstallResult(
    val settings: CameraInputProfileSettings,
    val info: CameraInputProfileProbeNativeResult,
    val file: File,
)

object CameraInputProfileStore {
    const val MAX_FILE_BYTES: Long = 128L * 1024L * 1024L
    private const val INDEX_FILE_NAME = "index.json"
    private val indexLock = Any()

    fun assetFile(sha256: String, directory: File): File = File(directory, "$sha256.dcp")

    fun verifiedFile(profile: CameraInputProfileSettings, directory: File): File {
        val sha = profile.sha256
        if (profile.source != CameraInputProfileSource.DCP_FILE ||
            sha == null ||
            !CameraInputProfileSettings.isValidLowerHexSha256(sha)
        ) {
            throw CameraInputProfileStoreError.MissingProfile()
        }
        val target = assetFile(sha, directory)
        if (!target.isFile || !target.canRead()) {
            throw CameraInputProfileStoreError.MissingProfile()
        }
        val size = target.length()
        if (size <= 0L || size > MAX_FILE_BYTES) {
            throw if (size > MAX_FILE_BYTES) CameraInputProfileStoreError.TooLarge()
            else CameraInputProfileStoreError.HashMismatch()
        }
        val actualSha = try {
            computeBoundedSha256(target)
        } catch (e: CameraInputProfileStoreError) {
            throw e
        } catch (e: Throwable) {
            throw CameraInputProfileStoreError.IoFailed(e)
        }
        if (actualSha != sha) {
            throw CameraInputProfileStoreError.HashMismatch()
        }
        return target
    }

    fun resolveFileIfValid(profile: CameraInputProfileSettings, directory: File): File? =
        try {
            verifiedFile(profile, directory)
        } catch (_: Throwable) {
            null
        }

    fun installFromFile(
        sourceFile: File,
        displayName: String = sourceFile.name,
        rawFile: File? = null,
        directory: File,
        gateway: CameraInputProfileNativeGateway = DefaultCameraInputProfileNativeGateway,
    ): CameraInputProfileInstallResult {
        if (!isDcpExtension(displayName)) {
            throw CameraInputProfileStoreError.NotDcpFile()
        }
        if (!sourceFile.isFile || !sourceFile.canRead()) {
            throw CameraInputProfileStoreError.IoFailed()
        }
        return try {
            FileInputStream(sourceFile).use { input ->
                installFromStream(input, rawFile, directory, gateway)
            }
        } catch (e: CameraInputProfileStoreError) {
            throw e
        } catch (e: Throwable) {
            throw CameraInputProfileStoreError.IoFailed(e)
        }
    }

    fun importFromUri(
        resolver: ContentResolver,
        uri: Uri,
        rawFile: File? = null,
        directory: File,
        gateway: CameraInputProfileNativeGateway = DefaultCameraInputProfileNativeGateway,
    ): CameraInputProfileInstallResult {
        val displayName = resolveDisplayName(resolver, uri)
        if (!isDcpExtension(displayName)) {
            throw CameraInputProfileStoreError.NotDcpFile()
        }
        val stream = try {
            resolver.openInputStream(uri)
        } catch (e: Throwable) {
            throw CameraInputProfileStoreError.IoFailed(e)
        } ?: throw CameraInputProfileStoreError.IoFailed()
        return try {
            stream.use { input ->
                installFromStream(input, rawFile, directory, gateway)
            }
        } catch (e: CameraInputProfileStoreError) {
            throw e
        } catch (e: Throwable) {
            throw CameraInputProfileStoreError.IoFailed(e)
        }
    }

    fun listImportedProfiles(
        matchingCameraModel: String? = null,
        directory: File,
    ): List<StoredCameraInputProfileRecord> = synchronized(indexLock) {
        val records = readIndexLocked(directory)
        val normalizedWant = matchingCameraModel?.trim()?.lowercase().orEmpty()
        records.filter { record ->
            if (!CameraInputProfileSettings.isValidLowerHexSha256(record.sha256)) return@filter false
            val file = assetFile(record.sha256, directory)
            if (!file.isFile || !file.canRead()) return@filter false
            if (normalizedWant.isEmpty()) return@filter true
            val have = record.uniqueCameraModel.trim().lowercase()
            have.isEmpty() || have == normalizedWant
        }.sortedByDescending { it.importedAtEpochMs }
    }

    private fun installFromStream(
        input: InputStream,
        rawFile: File?,
        directory: File,
        gateway: CameraInputProfileNativeGateway,
    ): CameraInputProfileInstallResult {
        if (!directory.isDirectory && !directory.mkdirs()) {
            throw CameraInputProfileStoreError.IoFailed()
        }
        val staging = File(directory, ".import-${UUID.randomUUID()}.dcp")
        try {
            val streamSha = writeBoundedAndHash(input, staging)
            val info = try {
                gateway.probe(staging.absolutePath, rawFile?.absolutePath)
            } catch (e: CameraInputProfileNativeException) {
                val mapped = CameraInputProfileErrorCode.fromCode(e.errorCode)
                if (e.status == NativeProcessingException.IO_ERROR) {
                    throw CameraInputProfileStoreError.IoFailed(e)
                }
                throw CameraInputProfileStoreError.Incompatible(mapped, e)
            } catch (e: Throwable) {
                throw CameraInputProfileStoreError.IoFailed(e)
            }

            if (rawFile != null && !info.matchesRaw) {
                val rawCode = if (info.parsedRawErrorCode == CameraInputProfileErrorCode.OK) {
                    CameraInputProfileErrorCode.CAMERA_MODEL_MISMATCH
                } else {
                    info.parsedRawErrorCode
                }
                throw CameraInputProfileStoreError.Incompatible(rawCode)
            }

            val sha = info.sha256.lowercase()
            if (!CameraInputProfileSettings.isValidLowerHexSha256(sha) || sha != streamSha) {
                throw CameraInputProfileStoreError.HashMismatch()
            }

            val finalFile = assetFile(sha, directory)
            try {
                replaceFileAtomically(staging, finalFile)
            } catch (e: Throwable) {
                throw CameraInputProfileStoreError.IoFailed(e)
            }

            val record = StoredCameraInputProfileRecord(
                sha256 = sha,
                profileName = info.profileName,
                uniqueCameraModel = info.uniqueCameraModel,
                capabilities = info.flags,
                importedAtEpochMs = System.currentTimeMillis(),
            )
            synchronized(indexLock) {
                upsertIndexLocked(directory, record)
            }

            val settings = CameraInputProfileSettings(
                source = CameraInputProfileSource.DCP_FILE,
                sha256 = sha,
                dngProfileIndex = null,
                profileName = info.profileName.trim().takeIf { it.isNotEmpty() },
                uniqueCameraModel = info.uniqueCameraModel.trim().takeIf { it.isNotEmpty() },
                hueSatMap = true,
                lookTable = true,
                toneCurve = false,
            )
            return CameraInputProfileInstallResult(settings = settings, info = info, file = finalFile)
        } finally {
            if (staging.exists()) {
                staging.delete()
            }
        }
    }

    private fun isDcpExtension(name: String?): Boolean {
        val trimmed = name?.trim().orEmpty()
        return trimmed.endsWith(".dcp", ignoreCase = true)
    }

    private fun resolveDisplayName(resolver: ContentResolver, uri: Uri): String? {
        runCatching {
            resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { cursor ->
                if (cursor.moveToFirst()) {
                    val idx = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
                    if (idx >= 0) {
                        val name = cursor.getString(idx)
                        if (!name.isNullOrBlank()) return name
                    }
                }
            }
        }
        return uri.lastPathSegment?.substringAfterLast('/')
    }

    private fun writeBoundedAndHash(input: InputStream, destination: File): String {
        val digest = MessageDigest.getInstance("SHA-256")
        val buffer = ByteArray(64 * 1024)
        var total = 0L
        FileOutputStream(destination).use { out ->
            while (true) {
                val read = input.read(buffer)
                if (read <= 0) break
                total += read
                if (total > MAX_FILE_BYTES) {
                    throw CameraInputProfileStoreError.TooLarge()
                }
                digest.update(buffer, 0, read)
                out.write(buffer, 0, read)
            }
            out.fd.sync()
        }
        if (total == 0L) {
            throw CameraInputProfileStoreError.Incompatible(CameraInputProfileErrorCode.MALFORMED)
        }
        return digest.digest().joinToString("") { "%02x".format(it) }
    }

    private fun computeBoundedSha256(file: File): String {
        val digest = MessageDigest.getInstance("SHA-256")
        val buffer = ByteArray(64 * 1024)
        var total = 0L
        FileInputStream(file).use { input ->
            while (true) {
                val read = input.read(buffer)
                if (read <= 0) break
                total += read
                if (total > MAX_FILE_BYTES) {
                    throw CameraInputProfileStoreError.TooLarge()
                }
                digest.update(buffer, 0, read)
            }
        }
        if (total == 0L) throw CameraInputProfileStoreError.HashMismatch()
        return digest.digest().joinToString("") { "%02x".format(it) }
    }

    private fun readIndexLocked(directory: File): MutableList<StoredCameraInputProfileRecord> {
        val indexFile = File(directory, INDEX_FILE_NAME)
        if (!indexFile.isFile) return mutableListOf()
        val text = runCatching { indexFile.readText(Charsets.UTF_8) }.getOrNull() ?: return mutableListOf()
        val arr = runCatching { JSONArray(text) }.getOrNull() ?: return mutableListOf()
        val out = ArrayList<StoredCameraInputProfileRecord>(arr.length())
        for (i in 0 until arr.length()) {
            val obj = arr.optJSONObject(i) ?: continue
            val sha = obj.optString("sha256", "")
            if (!CameraInputProfileSettings.isValidLowerHexSha256(sha)) continue
            out.add(
                StoredCameraInputProfileRecord(
                    sha256 = sha,
                    profileName = obj.optString("profileName", ""),
                    uniqueCameraModel = obj.optString("uniqueCameraModel", ""),
                    capabilities = obj.optInt("capabilities", 0),
                    importedAtEpochMs = obj.optLong("importedAtEpochMs", 0L),
                )
            )
        }
        return out
    }

    private fun upsertIndexLocked(directory: File, record: StoredCameraInputProfileRecord) {
        val existing = readIndexLocked(directory)
        existing.removeAll { it.sha256 == record.sha256 }
        existing.add(record)
        val arr = JSONArray()
        for (item in existing) {
            arr.put(
                JSONObject()
                    .put("sha256", item.sha256)
                    .put("profileName", item.profileName)
                    .put("uniqueCameraModel", item.uniqueCameraModel)
                    .put("capabilities", item.capabilities)
                    .put("importedAtEpochMs", item.importedAtEpochMs)
            )
        }
        val tmp = File(directory, ".index-${UUID.randomUUID()}.json")
        try {
            tmp.writeText(arr.toString(), Charsets.UTF_8)
            replaceFileAtomically(tmp, File(directory, INDEX_FILE_NAME))
        } catch (e: IOException) {
            tmp.delete()
            throw CameraInputProfileStoreError.IoFailed(e)
        }
    }
}
