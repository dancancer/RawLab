package com.rawlab.android.photo

import com.rawlab.android.io.replaceFileAtomically
import android.content.ContentUris
import android.content.ContentValues
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Matrix
import android.net.Uri
import android.os.Build
import android.provider.DocumentsContract
import android.provider.MediaStore
import android.provider.OpenableColumns
import android.util.Size
import java.io.BufferedInputStream
import java.io.ByteArrayInputStream
import java.io.File
import java.io.IOException
import java.io.SequenceInputStream
import java.util.UUID
import com.rawlab.android.R
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.PhotoFiles
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.format.PhotoReadException
import com.rawlab.android.format.RasterFiles
import com.rawlab.android.format.RawFiles
import com.rawlab.android.i18n.AppStrings
import com.rawlab.android.looks.BundledLooks
import com.rawlab.android.looks.DcpCompiler
import com.rawlab.android.looks.DcpCompilationException
import com.rawlab.android.looks.DcpFailureReason
import com.rawlab.android.looks.DcpImportChoices
import com.rawlab.android.looks.readDcpInput
import com.rawlab.android.looks.LookLibrary
import com.rawlab.android.looks.LookValidator
import com.rawlab.android.looks.ManagedLook
import com.rawlab.android.looks.LUTCompatibility
import com.rawlab.android.looks.XmpImport
import com.rawlab.android.looks.XmpImportError
import com.rawlab.android.looks.XmpImportException
import com.rawlab.android.looks.XmpImportKind
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.engine.NativeHDRBridge
import com.rawlab.android.engine.HDRProcessingException
import com.rawlab.android.settings.HDRLookSettings
import com.rawlab.android.settings.HDRCameraProfile
import com.rawlab.android.editor.PendingLookCompatibility
import com.rawlab.android.editor.PendingXmpLook
import com.rawlab.android.looks.MasterRecipe
import com.rawlab.android.looks.NativeDcpCompiler
import com.rawlab.android.looks.NativeLookValidator
import com.rawlab.android.raster.NativeHeif
import com.rawlab.android.raster.NativeTiff
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.Film
import com.rawlab.android.settings.LookChoice
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.settings.sourceDefaultSettings

internal fun defaultEditSettingsFor(file: File, inputKind: PhotoInputKind, isHDRSource: Boolean,
    cameraRaw: Boolean, x3fModeOverride: com.rawlab.android.settings.X3fMode? = null,
    x3fDefaultMode: (File) -> com.rawlab.android.settings.X3fMode = { NativeProcessor.x3fDefaultMode(it) }): EditSettings {
    val isX3f = inputKind == PhotoInputKind.RAW && file.extension.equals("x3f", ignoreCase = true)
    val defaults = sourceDefaultSettings(isHDRSource, cameraRaw, inputKind, isX3f = isX3f)
    return if (isX3f)
        defaults.copy(x3fMode = x3fModeOverride ?: x3fDefaultMode(file)) else defaults
}

data class AlbumPhoto(val uri: Uri, val name: String, val album: String,
    val width: Int = 0, val height: Int = 0, val orientation: Int = 0,
    val albumId: String = album, val relativePath: String? = null, val mimeType: String? = null, val sourceVersion: String = "") {
    val aspectRatio: Float? get() = albumAspectRatio(width, height, orientation)
    val isX3f: Boolean get() = name.substringAfterLast('.', "").equals("x3f", ignoreCase = true)
}
data class ImportedPhoto(val uri: Uri, val name: String, val file: File,
    val identity: PhotoIdentity = PhotoIdentity(uri.toString()),
    val inputKind: PhotoInputKind = PhotoInputKind.RAW,
    val validateOriginal: (() -> Unit)? = null,
    val hdrSource: HDRSourceInfo? = null,
    val sourceFingerprint: String? = null) {
    val isHDRSource get() = hdrSource != null
    val isCameraRawHDR get() = hdrSource?.isCameraRaw == true
    val isX3f get() = inputKind == PhotoInputKind.RAW &&
        (name.substringAfterLast('.', "").equals("x3f", ignoreCase = true) || file.extension.equals("x3f", ignoreCase = true))
    fun defaultEditSettings(x3fModeOverride: com.rawlab.android.settings.X3fMode? = null): EditSettings =
        defaultEditSettingsFor(file, inputKind, isHDRSource, isCameraRawHDR, x3fModeOverride)
}

internal fun albumAspectRatio(width: Int, height: Int, orientation: Int): Float? {
    if (width <= 0 || height <= 0) return null
    return if (orientation == 90 || orientation == 270) height.toFloat() / width else width.toFloat() / height
}

class PhotoStorage(
    private val context: Context,
    looksDirectory: File = File(context.filesDir, "looks"),
    lookValidator: LookValidator = NativeLookValidator,
    dcpCompiler: DcpCompiler = NativeDcpCompiler,
    bundledFilms: List<Film>? = null,
) : AutoCloseable {
    internal val appContext: Context get() = context
    private val resolver = context.contentResolver
    private val mediaLibrary = MediaPhotoLibrary(context)
    private val directory = File(context.cacheDir, "rawlab-${UUID.randomUUID()}").also(WorkingCopyCleanup::protect)
    internal val workingDirectory: File get() = directory
    private val systemPhotos = File(context.filesDir, "system-photos")
    private val lookLibrary = LookLibrary(looksDirectory, lookValidator, dcpCompiler)
    internal val hdrLookDirectory = File(looksDirectory, "HDR")
    internal val hdrCameraProfileDirectory = File(context.filesDir, "HDRCameraProfiles")
    internal val cameraInputProfileDirectory = File(context.filesDir, "CameraInputProfiles")
    private val films = Film.all + (bundledFilms ?: BundledLooks.load(context))
    private var lensDirectory: File? = null

    @Synchronized
    fun lensDatabase(): File {
        lensDirectory?.let { return it }
        val target = File(context.filesDir, "lensfun-db1-20261012")
        if (!target.isDirectory && !target.mkdirs()) throw IOException("Cannot create lens database directory")
        val names = context.assets.list("Lensfun")?.filter { it.endsWith(".xml") }.orEmpty()
        if (names.isEmpty()) throw IOException("Lens database is missing")
        for (name in names) {
            val temporary = File(target, "$name.tmp")
            try {
                context.assets.open("Lensfun/$name").use { input -> temporary.outputStream().use(input::copyTo) }
                java.nio.file.Files.move(temporary.toPath(), File(target, name).toPath(),
                    java.nio.file.StandardCopyOption.REPLACE_EXISTING)
            } finally { temporary.delete() }
        }
        lensDirectory = target
        return target
    }

    fun album(ownOnly: Boolean = false): List<AlbumPhoto> {
        if (ownOnly && Build.VERSION.SDK_INT < 29) return emptyList()
        val collection = MediaStore.Images.Media.EXTERNAL_CONTENT_URI
        val projection = mutableListOf(MediaStore.Images.Media._ID, MediaStore.Images.Media.DISPLAY_NAME,
            MediaStore.Images.Media.MIME_TYPE, MediaStore.Images.Media.BUCKET_DISPLAY_NAME,
            MediaStore.Images.Media.WIDTH, MediaStore.Images.Media.HEIGHT, MediaStore.Images.Media.ORIENTATION,
            MediaStore.Images.Media.BUCKET_ID)
        var selection: String? = null
        var arguments: Array<String>? = null
        if (Build.VERSION.SDK_INT >= 29) {
            projection += listOf(MediaStore.Images.Media.RELATIVE_PATH, MediaStore.Images.Media.VOLUME_NAME)
            selection = "${MediaStore.Images.Media.IS_PENDING} = 0"
            if (ownOnly) {
                selection += " AND ${MediaStore.Images.Media.OWNER_PACKAGE_NAME} = ?"
                arguments = arrayOf(context.packageName)
            }
        }
        projection += listOf(MediaStore.Images.Media.DATE_MODIFIED, MediaStore.Images.Media.SIZE)
        if (Build.VERSION.SDK_INT >= 30) projection += MediaStore.Images.Media.GENERATION_MODIFIED
        val result = mutableListOf<AlbumPhoto>()
        resolver.query(collection, projection.toTypedArray(), selection, arguments, "${MediaStore.Images.Media.DATE_ADDED} DESC")?.use { cursor ->
            while (cursor.moveToNext()) {
                val name = cursor.getString(1) ?: "RAW"
                if (PhotoFiles.acceptsForAlbum(name, cursor.getString(2))) {
                    val path = if (Build.VERSION.SDK_INT >= 29) cursor.getString(8) else null
                    val volume = if (Build.VERSION.SDK_INT >= 29) cursor.getString(9) else null
                    val uri = mediaLibrary.canonicalIfKnown(volume, cursor.getLong(0))
                        ?: ContentUris.withAppendedId(collection, cursor.getLong(0))
                    result += AlbumPhoto(uri, name, cursor.getString(3) ?: "RAW",
                        cursor.getInt(4), cursor.getInt(5), cursor.getInt(6),
                        path?.let { "$volume:$it" } ?: cursor.getString(7).orEmpty(), path, cursor.getString(2),
                        listOf(MediaStore.Images.Media.DATE_MODIFIED, MediaStore.Images.Media.SIZE,
                            if (Build.VERSION.SDK_INT >= 30) MediaStore.Images.Media.GENERATION_MODIFIED else MediaStore.Images.Media._ID)
                            .joinToString(":") { cursor.getLong(cursor.getColumnIndexOrThrow(it)).toString() })
                }
            }
        }
        return result
    }

    fun thumbnail(uri: Uri, size: Int = 256, orientation: Int = 0): Bitmap? {
        val system = try {
            if (Build.VERSION.SDK_INT >= 29) resolver.loadThumbnail(uri, Size(size, size), null)
            else {
                @Suppress("DEPRECATION")
                val bitmap = MediaStore.Images.Thumbnails.getThumbnail(resolver, ContentUris.parseId(uri), MediaStore.Images.Thumbnails.MINI_KIND, null)
                // Android 10 起系统负责缩略图方向，旧接口需要单独旋转。
                if (bitmap == null || orientation == 0) bitmap else {
                    val matrix = Matrix().apply { postRotate(orientation.toFloat()) }
                    Bitmap.createBitmap(bitmap, 0, 0, bitmap.width, bitmap.height, matrix, true).also {
                        if (it !== bitmap) bitmap.recycle()
                    }
                }
            }
        } catch (_: Exception) { null }
        return system ?: embeddedRawThumbnail(uri, size, orientation)
    }

    private fun embeddedRawThumbnail(uri: Uri, size: Int, orientation: Int): Bitmap? = try {
        val source = runCatching { knownCameraSource(uri) }.getOrNull() ?: uri
        val localFile = source.takeIf { it.scheme == "file" }?.path?.let(::File)?.takeIf(File::isFile)
        if (localFile != null) {
            val header = localFile.inputStream().use { PhotoFiles.readPrefix(it, 32) }
            val isTiffRaster = PhotoFiles.isTiffHeader(header) &&
                !RawFiles.hasExtension(localFile.name) &&
                !PhotoFiles.hasDngVersionTag(localFile)
            val rasterThumbnail = when {
                isTiffRaster -> NativeTiff.decodeThumbnail(localFile, size)
                RasterFiles.isHeifDeclaration(localFile.name) || PhotoFiles.isHeifHeader(header) ->
                    NativeHeif.decodeThumbnail(localFile, size)
                else -> null
            }
            rasterThumbnail ?: NativeProcessor.extractEmbeddedThumbnail(localFile, size, orientation)
        } else if (isLikelyTiffRasterSource(source)) {
            withTemporaryCopy(source, ".tif") { temporary ->
                if (PhotoFiles.hasDngVersionTag(temporary)) {
                    NativeProcessor.extractEmbeddedThumbnail(temporary, size, orientation)
                } else {
                    NativeTiff.decodeThumbnail(temporary, size)
                }
            }
        } else if (isLikelyX3fSource(source)) {
            withTemporaryCopy(source, ".x3f") { NativeProcessor.extractEmbeddedThumbnail(it, size, orientation) }
        } else if (isLikelyHeifSource(source)) {
            withTemporaryCopy(source, ".heic") { NativeHeif.decodeThumbnail(it, size) }
        } else {
            null
        }
    } catch (_: Exception) {
        null
    }

    private fun <T> withTemporaryCopy(source: Uri, suffix: String, block: (File) -> T?): T? {
        directory.mkdirs()
        val temporary = File.createTempFile("thumb-", suffix, directory)
        try {
            val expectedBytes = WorkingCopy.declaredBytes(resolver, source)
            return resolver.openInputStream(source)?.use { input ->
                WorkingCopy.copyTo(
                    destination = temporary,
                    input = input,
                    expectedBytes = expectedBytes,
                    spaceDirectory = directory,
                    maxBytes = SystemPhotoStore.MAX_BYTES,
                )
                block(temporary)
            }
        } finally {
            temporary.delete()
        }
    }

    private fun sourceName(source: Uri): String? = runCatching {
        resolver.query(source, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use {
            if (it.moveToFirst()) it.getString(0) else null
        }
    }.getOrNull() ?: source.lastPathSegment?.substringAfterLast('/')

    private fun isLikelyHeifSource(source: Uri): Boolean =
        RasterFiles.isHeifDeclaration(sourceName(source).orEmpty(), runCatching { resolver.getType(source) }.getOrNull())

    private fun isLikelyTiffRasterSource(source: Uri): Boolean {
        val name = sourceName(source)
        if (name != null && RawFiles.hasExtension(name)) return false
        val mime = runCatching { resolver.getType(source) }.getOrNull()
        if (mime != null && RawFiles.hasMime(mime)) return false
        return PhotoFiles.isTiffOutput(name.orEmpty(), mime) ||
            mime?.equals("image/x-tiff", ignoreCase = true) == true
    }

    private fun isLikelyX3fSource(source: Uri): Boolean {
        val name = sourceName(source)
        if (name != null && name.substringAfterLast('.', "").equals("x3f", ignoreCase = true)) return true
        val mime = runCatching { resolver.getType(source) }.getOrNull()
        if (mime != null && mime.contains("x3f", ignoreCase = true)) return true
        if (name == null || !name.contains('.')) {
            val header = ByteArray(4)
            val read = runCatching {
                resolver.openInputStream(source)?.use { input ->
                    var offset = 0
                    while (offset < 4) {
                        val n = input.read(header, offset, 4 - offset)
                        if (n <= 0) break
                        offset += n
                    }
                    offset
                } ?: 0
            }.getOrDefault(0)
            if (read == 4 && header[0] == 'F'.code.toByte() && header[1] == 'O'.code.toByte() &&
                header[2] == 'V'.code.toByte() && header[3] == 'b'.code.toByte()
            ) {
                return true
            }
        }
        return false
    }

    fun retainSystemPhoto(uri: Uri): Uri {
        knownCameraSource(uri)?.let { return it }
        runCatching {
            resolver.takePersistableUriPermission(uri, android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        val name = runCatching { resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null) }.getOrNull()?.use {
            if (it.moveToFirst()) it.getString(0) else null
        } ?: uri.lastPathSegment?.substringAfterLast('/') ?: "RAW"
        val mime = resolver.getType(uri)
        val expectedSize = runCatching {
            resolver.openAssetFileDescriptor(uri, "r")?.use { descriptor ->
                descriptor.declaredLength.takeIf { it >= 0L }
            }
        }.getOrNull() ?: -1L
        val input = resolver.openInputStream(uri) ?: throw PhotoReadException(AppStrings.text(R.string.message_unable_to_read_file))
        val temporary = File(context.cacheDir, "system-photo-imports")
        val file = try { input.use {
            SystemPhotoStore.retain(systemPhotos, it, name, mime, temporaryDirectory = temporary, expectedBytes = expectedSize)
        } }
        catch (_: UnsupportedSystemPhoto) { throw PhotoReadException(AppStrings.text(R.string.system_open_unsupported_photo)) }
        catch (_: ChangedSystemPhoto) { throw PhotoReadException(AppStrings.text(R.string.collection_source_changed)) }
        catch (_: SystemPhotoTooLarge) { throw PhotoReadException(AppStrings.text(R.string.system_open_photo_too_large)) }
        catch (_: SystemPhotoStorageFull) { throw PhotoReadException(AppStrings.text(R.string.system_open_storage_full)) }
        return Uri.fromFile(file)
    }

    internal fun isRetainedSystemPhoto(uri: Uri): Boolean {
        if (uri.scheme != "file") return false
        val file = uri.path?.let(::File) ?: return false
        return runCatching {
            file.isFile && file.parentFile?.canonicalFile == systemPhotos.canonicalFile &&
                file.nameWithoutExtension.matches(Regex("[0-9a-fA-F]{64}"))
        }.getOrDefault(false)
    }

    fun preflightImportSpace(uris: Iterable<Uri>) {
        var totalBytes = 0L
        for (uri in uris) {
            val source = knownCameraSource(uri) ?: uri
            val bytes = WorkingCopy.declaredBytes(resolver, source)
            if (bytes > 0L) {
                totalBytes = if (Long.MAX_VALUE - totalBytes < bytes) Long.MAX_VALUE else totalBytes + bytes
            }
        }
        WorkingCopy.requireTotalSpace(directory, totalBytes)
    }

    fun import(uri: Uri): ImportedPhoto {
        val source = knownCameraSource(uri) ?: uri
        runCatching {
            resolver.takePersistableUriPermission(source, android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        val retained = source.takeIf { it.scheme == "file" }?.path?.let(::File)?.takeIf {
            it.parentFile?.canonicalFile == systemPhotos.canonicalFile
        }
        try { retained?.let(SystemPhotoStore::validate) }
        catch (_: ChangedSystemPhoto) { throw PhotoReadException(AppStrings.text(R.string.collection_source_changed)) }
        val name = retained?.let(SystemPhotoStore::originalName) ?: runCatching { resolver.query(source, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null) }.getOrNull()?.use {
            if (it.moveToFirst()) it.getString(0) else null
        } ?: source.lastPathSegment?.substringAfterLast('/') ?: "RAW"
        val candidateName = retained?.name ?: name
        val mime = resolver.getType(source)
        val original = OriginalPhotoSource.snapshot(resolver, source)
        val validate = original.validate
        val expectedBytes = WorkingCopy.declaredBytes(resolver, source)
        val stream = resolver.openInputStream(source) ?: throw IOException("Cannot open input")
        return stream.use { rawInput ->
            val buffered = BufferedInputStream(rawInput, PhotoFiles.SNIFF_FAST_BYTES)
            val prefix = PhotoFiles.readPrefix(buffered, PhotoFiles.SNIFF_FAST_BYTES)
            val precheckedKind = if (PhotoFiles.isTiffHeader(prefix)) {
                null
            } else {
                PhotoFiles.sniffNonTiffPrefixKind(prefix)
                    ?: PhotoFiles.kind(candidateName, mime)
                    ?: throw PhotoReadException(AppStrings.text(R.string.system_open_unsupported_photo))
            }
            val replay = SequenceInputStream(ByteArrayInputStream(prefix), buffered)
            WorkingCopy.importAndPrepare(directory, replay, candidateName, expectedBytes = expectedBytes) { file ->
                validate()
                val inputKind = precheckedKind
                    ?: PhotoFiles.classifyFile(file, candidateName, mime)
                    ?: throw PhotoReadException(AppStrings.text(R.string.system_open_unsupported_photo))
                val hdrSource = when (inputKind) {
                    PhotoInputKind.RASTER -> if (HDRSourceInfo.mayContainGainMap(name, mime) || HDRSourceInfo.mayContainGainMap(file))
                        NativeHDRBridge.probe(file) else null
                    PhotoInputKind.RAW -> NativeHDRBridge.probeCameraRaw(file)
                }
                ImportedPhoto(source, name, file, PhotoIdentity(source.toString()), inputKind, validate, hdrSource, original.fingerprint)
            }
        }
    }

    private fun knownCameraSource(uri: Uri): Uri? = try { mediaLibrary.resolveKnown(uri) }
        catch (_: MediaPhotoChanged) { throw PhotoReadException(AppStrings.text(R.string.collection_source_changed)) }

    fun looks(): List<LookChoice> = films.map { LookChoice(it.id, it.name, managed = false) } + lookLibrary.list().map {
        LookChoice(it.id, it.name, managed = true, available = it.available, appearanceUnverified = it.appearanceUnverified, compatibilityMode = it.compatibilityMode)
    }
    fun lookEntries() = com.rawlab.android.looks.LookLibraryEntries.load(lookLibrary,
        films.map { LookChoice(it.id, it.name, managed = false) })
    fun deleteUnreadableLook(entry: com.rawlab.android.looks.UnreadableLook) =
        com.rawlab.android.looks.LookLibraryEntries.removeUnreadable(lookLibrary, entry,
            films.map { LookChoice(it.id, it.name, managed = false) })

    fun builtinLookIDs(): Map<String, String> = films.mapNotNull { film -> film.fileName?.let { it to film.id } }.toMap()

    internal fun lookSourceName(uri: Uri): String = runCatching { resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null) }.getOrNull()?.use {
            if (it.moveToFirst()) it.getString(0) else null
        } ?: uri.lastPathSegment?.substringAfterLast('/') ?: "Look"

    @Synchronized
    internal fun importHDRLook(uri: Uri): HDRLookSettings {
        val originalName = lookSourceName(uri)
        return (resolver.openInputStream(uri) ?: throw HDRProcessingException(1, 18, 10)).use { installHDRLook(it, originalName) }
    }

    @Synchronized
    internal fun importHDRCameraProfile(uri: Uri): HDRCameraProfile {
        val name = lookSourceName(uri)
        if (name.substringAfterLast('.', "").lowercase() !in setOf("dcp", "rlook"))
            throw HDRProcessingException(1, 21, 11)
        val size = runCatching {
            resolver.query(uri, arrayOf(OpenableColumns.SIZE), null, null, null)?.use {
                if (it.moveToFirst() && !it.isNull(0)) it.getLong(0).takeIf { value -> value >= 0 } else null
            }
        }.getOrNull()
        checkHDRCameraProfileSize(size)
        val directory = hdrCameraProfileDirectory
        if (!directory.isDirectory && !directory.mkdirs()) throw HDRProcessingException(1, 21, 11)
        val staging = File.createTempFile("import-", ".profile", directory)
        try {
            val input = resolver.openInputStream(uri) ?: throw HDRProcessingException(1, 21, 11)
            input.use { source -> staging.outputStream().use { copyHDRCameraProfileSource(source, it) } }
            val profile = HDRCameraProfile(NativeHDRBridge.probeCameraProfile(staging), name.substringBeforeLast('.'))
            replaceFileAtomically(staging, profile.asset(directory))
            return profile
        } finally { staging.delete() }
    }

    @Synchronized
    internal fun installHDRSilver(): HDRLookSettings =
        context.assets.open("BundledLooks/HDR/HDR Silver.cube").use { installHDRLook(it, "HDR Silver.cube") }

    internal fun hdrSilverMaster(): com.rawlab.android.adjustments.AdjustmentPayload =
        context.assets.open("BundledLooks/HDR/HDR Silver Master.json").bufferedReader().use {
            com.rawlab.android.adjustments.AdjustmentPayload.decode(it.readText())
        }

    private fun installHDRLook(input: java.io.InputStream, originalName: String): HDRLookSettings {
        if (!originalName.endsWith(".cube", ignoreCase = true)) throw HDRProcessingException(1, 18, 10)
        if (!hdrLookDirectory.isDirectory && !hdrLookDirectory.mkdirs()) throw HDRProcessingException(1, 18, 10)
        val temporary = File.createTempFile("import-", ".cube", hdrLookDirectory)
        try {
            temporary.outputStream().use { output ->
                val buffer = ByteArray(65536)
                var size = 0L
                while (true) {
                    val count = input.read(buffer)
                    if (count < 0) break
                    size += count
                    if (size > HDRLookSettings.maximumBytes) throw HDRProcessingException(1, 18, 10)
                    output.write(buffer, 0, count)
                }
            }
            val look = HDRLookSettings(NativeHDRBridge.probeLook(temporary), originalName.dropLast(5), 1f)
            val target = requireNotNull(look.asset(hdrLookDirectory))
            try {
                java.nio.file.Files.move(temporary.toPath(), target.toPath())
            } catch (error: IOException) {
                if (!look.assetIsAvailable(hdrLookDirectory)) throw error
            }
            return look
        } finally { temporary.delete() }
    }

    private fun openStream(uri: Uri): java.io.InputStream? =
        resolver?.openInputStream(uri)
            ?: uri.takeIf { it.scheme == "file" }?.path?.let(::File)?.takeIf(File::isFile)?.inputStream()

    fun importLook(uri: Uri, compatibility: LUTCompatibility? = null, dcp: DcpImportChoices? = null): ManagedLook {
        val name = lookSourceName(uri)
        try {
            if (name.endsWith(".xmp", ignoreCase = true)) {
                val stream = openStream(uri) ?: throw IOException("Cannot open look")
                val xmlBytes = stream.use { XmpImport.readBoundedBytes(it) }
                if (compatibility == null) {
                    val inspection = XmpImport.inspectBytes(xmlBytes, name)
                    if (inspection.report.kind == XmpImportKind.ENHANCED_PROFILE) {
                        val conversion = XmpImport.convertEnhancedProfileBytes(xmlBytes, name)
                        throw PendingXmpLookException(PendingXmpLook.EnhancedProfile(name, conversion))
                    }
                    if (inspection.report.presetPayload != null) {
                        throw PendingXmpLookException(PendingXmpLook.ParametricRouting(name, inspection))
                    }
                    throw XmpImportException(XmpImportError.NothingMappable)
                }
                val conversion = XmpImport.convertEnhancedProfileBytes(xmlBytes, name)
                return lookLibrary.importEnhancedProfileXmp(conversion, name, confirmed = true)
            }
            val curve = dcp?.toneCurve?.let { curveUri ->
                val input = openStream(curveUri) ?: throw IOException("Cannot open tone curve")
                input.use { readDcpInput(it, 1024 * 1024) }.also {
                    if (it.isEmpty()) throw DcpCompilationException(DcpFailureReason.INVALID_TONE_CURVE)
                }
            }
            val stream = openStream(uri) ?: throw IOException("Cannot open look")
            return stream.use { lookLibrary.importLook(it, name, compatibility, curve, dcp?.omitAutomaticBlack == true) }
        } catch (pending: PendingXmpLookException) {
            throw pending
        } catch (error: Exception) {
            throw IOException("${name}: ${error.message ?: error.javaClass.simpleName}", error)
        }
    }

    fun inspectLookCompatibility(uri: Uri): PendingLookCompatibility? {
        val name = lookSourceName(uri)
        val suffix = name.substringAfterLast('.', "").lowercase()
        if (suffix !in listOf("cube", "vlt")) return null
        directory.mkdirs()
        val temporary = File.createTempFile("lut-compatibility-", ".$suffix", directory)
        try {
            (resolver.openInputStream(uri) ?: throw IOException("Cannot open look")).use { input ->
                temporary.outputStream().use { output ->
                    val buffer = ByteArray(65536); var total = 0L
                    while (true) {
                        val count = input.read(buffer)
                        if (count < 0) break
                        total += count
                        if (total > 256L * 1024 * 1024) throw IOException("LUT exceeds size limit")
                        output.write(buffer, 0, count)
                    }
                }
            }
            return LUTCompatibility.parse(NativeProcessor.inspectLutCompatibility(temporary))?.let { PendingLookCompatibility(uri, name, it) }
        } finally { temporary.delete() }
    }

    fun renameLook(id: String, name: String): ManagedLook = lookLibrary.rename(id, name)

    fun deleteLook(id: String) = lookLibrary.remove(id)

    fun filmPath(id: String): File? {
        val film = films.firstOrNull { it.id == id }
        if (film == null) return lookLibrary.fileFor(id)
            ?: throw IllegalArgumentException("Unknown look: ${id}")
        val name = film.fileName ?: return null
        val destination = File(directory, name)
        if (!destination.exists()) {
            directory.mkdirs()
            try {
                context.assets.open("films/${name}").use { input -> destination.outputStream().use { input.copyTo(it) } }
            } catch (error: Throwable) { destination.delete(); throw error }
        }
        return destination
    }
    fun lookPath(settings: EditSettings): File? {
        val fileName = when {
            settings.recipeID != null -> {
                val recipe = MasterRecipe.load(context).first { it.id == settings.recipeID }
                recipe.lutFileNameForVersion(settings.masterRecipeSettingsVersion) ?: return null
            }
            settings.film.startsWith("recipe-lut:") -> {
                val id = settings.film.removePrefix("recipe-lut:")
                val recipe = MasterRecipe.load(context).first { it.id == id }
                recipe.legacyLutFileNameResolved()
                    ?: throw IllegalArgumentException("Recipe has no legacy LUT: $id")
            }
            else -> return filmPath(settings.film)
        }
        val destination = File(directory, fileName)
        if (!destination.exists()) {
            directory.mkdirs()
            try {
                context.assets.open("MasterRecipes/$fileName").use { input -> destination.outputStream().use { input.copyTo(it) } }
            } catch (error: Throwable) { destination.delete(); throw error }
        }
        return destination
    }

    fun requiresLutFile(settings: EditSettings): Boolean =
        if (settings.recipeID != null) settings.requiresLutFile(MasterRecipe.load(context))
        else settings.requiresLutFile

    fun temporaryOutput(format: ExportFormat): File {
        directory.mkdirs()
        return File.createTempFile("export-", format.suffix, directory)
    }

    fun saveDocument(file: File, destination: Uri, original: Uri) {
        require(destination != original) { "Cannot overwrite source photo" }
        try {
            val stream = resolver.openOutputStream(destination, "wt") ?: throw IOException("Cannot open destination")
            stream.use { output -> file.inputStream().use { it.copyTo(output) } }
        } catch (error: Throwable) {
            deleteIncompleteDocument(destination, original, written = true)
            throw error
        }
    }

    internal fun deleteIncompleteDocument(destination: Uri, original: Uri? = null, written: Boolean = false) {
        if (destination == original) return
        if (destination.scheme == "file") {
            val target = destination.path?.let(::File) ?: return
            val source = original?.takeIf { it.scheme == "file" }?.path?.let(::File)
            if (source != null && runCatching { target.canonicalPath == source.canonicalPath }.getOrDefault(false)) return
            if (written || (target.exists() && target.length() == 0L)) target.delete()
            return
        }
        if (DocumentsContract.isDocumentUri(context, destination)) {
            if (runCatching { DocumentsContract.deleteDocument(resolver, destination) }.getOrDefault(false)) return
        }
        runCatching { resolver.delete(destination, null, null) }
    }

    fun saveAlbum(file: File, format: ExportFormat, outputName: String? = null, onCreated: (Uri) -> Unit = {}): Uri {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) {
            throw IllegalStateException("Saving to album requires Android 10 or later")
        }
        return saveAlbumToMediaStore(ResolverAlbumMediaStore(resolver), file, format, outputName, onCreated = onCreated)
    }

    override fun close() { directory.deleteRecursively() }
}

internal class PendingXmpLookException(val pending: PendingXmpLook) : Exception()
