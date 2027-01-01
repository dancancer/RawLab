package com.rawlab.android.photo

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.os.Build
import android.os.Process
import com.rawlab.android.BuildConfig
import com.rawlab.android.editor.render.EditorRenderer
import com.rawlab.android.editor.render.RenderCancellation
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.format.PhotoFiles
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.settings.*
import kotlinx.coroutines.channels.BufferOverflow
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asSharedFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.suspendCancellableCoroutine
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.nio.file.Path
import java.security.MessageDigest
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import kotlin.coroutines.resume
import kotlin.coroutines.resumeWithException

internal class EditedPhotoPreviews(context: Context) : AutoCloseable {
    private val context = context.applicationContext
    private val editDirectory = File(context.filesDir, "edits")
    private val store by lazy { EditStore(editDirectory) }
    private val storageDelegate = lazy { PhotoStorage(this.context) }
    private val storage by storageDelegate
    private val rendererDelegate = lazy { EditorRenderer(storage, { id, isX3f -> store.readState(id, isX3f) }, BuildConfig.DEBUG) }
    private val renderer by rendererDelegate
    private val cache = EditedPhotoPreviewCache.shared(File(context.cacheDir, "edited-photo-previews"))
    private val requests = ConcurrentHashMap.newKeySet<RenderCancellation>()
    private val closed = AtomicBoolean(false)
    private val executor = Executors.newSingleThreadExecutor { action ->
        Thread({ Process.setThreadPriority(Process.THREAD_PRIORITY_BACKGROUND); action.run() }, "rawlab-photo-previews")
    }

    suspend fun states(photos: List<AlbumPhoto>): Map<String, Boolean> = work { cancellation ->
        val records = store.readStates(photos.map { PhotoIdentity(it.uri.toString()) })
        buildMap(photos.size) {
            for (photo in photos) {
                cancellation.check()
                when (val result = records[PhotoIdentity(photo.uri.toString())]) {
                    is PhotoEditReadResult.Usable -> {
                        val input = PhotoFiles.classifyUri(context.contentResolver, photo.uri, photo.name, photo.mimeType)
                            ?: PhotoFiles.kind(photo.name, photo.mimeType)
                            ?: PhotoInputKind.RAW
                        val isX3f = input == PhotoInputKind.RAW && photo.isX3f
                        put(photo.uri.toString(), EditedPhotoPreviewKey.isEdited(result.state.settings, input, isX3f))
                    }
                    is PhotoEditReadResult.Unusable, null -> Unit
                }
            }
        }
    }

    suspend fun image(photo: AlbumPhoto): Bitmap = work { cancellation ->
        val identity = PhotoIdentity(photo.uri.toString())
        val input = PhotoFiles.classifyUri(context.contentResolver, photo.uri, photo.name, photo.mimeType)
            ?: PhotoFiles.kind(photo.name, photo.mimeType)
            ?: PhotoInputKind.RAW
        val isX3f = input == PhotoInputKind.RAW && photo.isX3f
        val record = store.readState(identity, isX3f)
        val settings = record.settings ?: throw AdjustmentOperationExpiredException()
        val stamp = OriginalPhotoSource.fingerprint(context.contentResolver, photo.uri)
        val resources = resources(settings)
        val key = key(identity, stamp, settings, resources)
        requireCurrent(record, photo.uri, stamp, resources, isX3f)
        runCatching { cache.read(key)?.let { BitmapFactory.decodeByteArray(it, 0, it.size) } }.getOrNull()?.let {
            cancellation.check(); requireCurrent(record, photo.uri, stamp, resources, isX3f)
            return@work it
        }
        cancellation.check()
        val activeDirectory = beginActiveWorkingDirectory(storage.workingDirectory)
        var imported: ImportedPhoto? = null
        try {
            imported = storage.import(photo.uri)
            cancellation.check()
            val result = renderer.perform(thumbnailPreviewWork(imported, settings), cancellation) as WorkResult.Preview
            cancellation.check()
            requireCurrent(record, photo.uri, stamp, resources, isX3f)
            if (!result.inputProfileDegraded) {
                val bytes = encode(result.pair.result)
                runCatching { cache.write(key, bytes) }
            }
            result.pair.result
        } finally {
            if (rendererDelegate.isInitialized()) renderer.releaseDecodedRaster()
            imported?.file?.delete()
            endActiveWorkingDirectory(activeDirectory)
        }
    }

    suspend fun accept(photo: ImportedPhoto, renderedSettings: EditSettings, image: Bitmap) = work { cancellation ->
        val isX3f = photo.isX3f
        val record = store.readState(photo.identity, isX3f)
        val saved = record.settings ?: return@work
        if (renderedSettings.normalizedWhiteBalance(photo.inputKind) != saved.normalizedWhiteBalance(photo.inputKind)) return@work
        if (!EditedPhotoPreviewKey.isEdited(saved, photo.inputKind, isX3f)) return@work
        photo.validateOriginal?.invoke()
        val stamp = OriginalPhotoSource.fingerprint(context.contentResolver, photo.uri)
        val resources = resources(saved)
        cancellation.check()
        requireCurrent(record, photo.uri, stamp, resources, isX3f)
        val bytes = encode(image)
        requireCurrent(record, photo.uri, stamp, resources, isX3f)
        cache.write(key(photo.identity, stamp, saved, resources), bytes)
        completed.tryEmit(photo.identity)
    }

    private fun EditSettings.normalizedWhiteBalance(inputKind: PhotoInputKind): EditSettings {
        val synchronized = synchronizeHDR().canonicalZeros()
        if (synchronized.isHDREditing || synchronized.customWb) return synchronized
        if (inputKind == PhotoInputKind.RASTER && !synchronized.isLegacyMasterRecipe) return synchronized
        return synchronized.copy(temperature = 6500f, tint = if (!synchronized.isLegacyMasterRecipe) 0f else synchronized.tint)
    }
    private fun resources(settings: EditSettings): String {
        val files = mutableListOf<File>()
        if (settings.isHDREditing) {
            val hdr = requireNotNull(settings.hdr)
            if (!hdr.lookSettings.assetIsAvailable(storage.hdrLookDirectory)) throw IOException("HDR look is unavailable")
            hdr.lookSettings.asset(storage.hdrLookDirectory)?.let(files::add)
            hdr.cameraDevelopment?.cameraProfile?.let { files += it.asset(storage.hdrCameraProfileDirectory) }
        } else {
            storage.lookPath(settings)?.let(files::add)
            if (settings.processing.supportsRawFrontEndV4) {
                val ip = settings.inputProfile
                if (ip != null && ip.source == com.rawlab.android.settings.CameraInputProfileSource.DCP_FILE) {
                    com.rawlab.android.engine.CameraInputProfileStore
                        .resolveFileIfValid(ip, storage.cameraInputProfileDirectory)
                        ?.let(files::add)
                }
            }
        }
        return files.joinToString(":") { file ->
            file.inputStream().use { input ->
                val digest = MessageDigest.getInstance("SHA-256")
                val buffer = ByteArray(64 * 1024)
                while (true) { val count = input.read(buffer); if (count < 0) break; digest.update(buffer, 0, count) }
                digest.digest().joinToString("") { "%02x".format(it) }
            }
        }
    }
    private fun key(identity: PhotoIdentity, stamp: String, settings: EditSettings, resources: String) =
        EditedPhotoPreviewKey.create("${identity.value.length}:${identity.value}$stamp", settings, resources, rendererVersion = BuildConfig.VERSION_CODE)
    private fun requireCurrent(record: PhotoEditState, uri: android.net.Uri, stamp: String, resources: String, isX3f: Boolean) {
        if (!record.sameAs(store.readState(record.identity, isX3f)) || OriginalPhotoSource.fingerprint(context.contentResolver, uri) != stamp ||
            resources(record.settings ?: throw AdjustmentOperationExpiredException()) != resources) throw AdjustmentOperationExpiredException()
    }
    private fun encode(image: Bitmap): ByteArray {
        val readable = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && image.config == Bitmap.Config.HARDWARE) {
            image.copy(Bitmap.Config.ARGB_8888, false)
        } else {
            image
        }
        val scale = minOf(1f, EditedPhotoPreviewKey.EDGE.toFloat() / maxOf(readable.width, readable.height))
        val small = if (scale < 1) Bitmap.createScaledBitmap(readable, (readable.width * scale).toInt().coerceAtLeast(1),
            (readable.height * scale).toInt().coerceAtLeast(1), true) else readable
        try {
            return ByteArrayOutputStream().use { output ->
                check(small.compress(Bitmap.CompressFormat.JPEG, 88, output)); output.toByteArray()
            }
        } finally {
            if (small !== readable) small.recycle()
            if (readable !== image) readable.recycle()
        }
    }
    private suspend fun <T> work(action: (RenderCancellation) -> T): T = suspendCancellableCoroutine { continuation ->
        val cancellation = RenderCancellation()
        synchronized(this) {
        if (closed.get()) { continuation.cancel(); return@suspendCancellableCoroutine }
        requests += cancellation
        continuation.invokeOnCancellation { cancellation.cancel() }
        try {
            executor.execute {
                try {
                    cancellation.check()
                    val value = action(cancellation)
                    if (continuation.isActive) continuation.resume(value)
                } catch (error: Throwable) { if (continuation.isActive) continuation.resumeWithException(error) }
                finally { requests -= cancellation }
            }
        } catch (error: Throwable) {
            requests -= cancellation
            if (continuation.isActive) continuation.resumeWithException(error)
        }
        }
    }
    @Synchronized override fun close() {
        if (!closed.compareAndSet(false, true)) return
        requests.forEach(RenderCancellation::cancel)
        executor.execute {
            try {
                if (rendererDelegate.isInitialized()) renderer.close()
                if (storageDelegate.isInitialized()) storage.close()
            } finally { executor.shutdown() }
        }
    }
    companion object {
        internal fun thumbnailPreviewWork(photo: ImportedPhoto, settings: EditSettings): Work.Preview =
            Work.Preview(photo, settings, false, NativeProcessor.AUTO,
                edge = EditedPhotoPreviewKey.EDGE, includeNeutral = false, preferHardwareBuffer = false)

        private val completed = MutableSharedFlow<PhotoIdentity>(extraBufferCapacity = 64, onBufferOverflow = BufferOverflow.DROP_OLDEST)
        val ready = completed.asSharedFlow()
        private val busyOwners = mutableSetOf<String>()
        private val busy = MutableStateFlow(false)
        val foregroundBusy = busy.asStateFlow()
        private val activeDirectories = ConcurrentHashMap<Path, AtomicInteger>()

        internal fun beginActiveWorkingDirectory(directory: File): Path? {
            val canonical = runCatching {
                directory.mkdirs()
                directory.canonicalFile.toPath()
            }.getOrNull() ?: return null
            activeDirectories.compute(canonical) { _, existing ->
                (existing ?: AtomicInteger(0)).also { it.incrementAndGet() }
            }
            return canonical
        }

        internal fun endActiveWorkingDirectory(path: Path?) {
            if (path == null) return
            activeDirectories.computeIfPresent(path) { _, count ->
                if (count.decrementAndGet() <= 0) null else count
            }
        }

        internal fun activeWorkingDirectories(): Set<Path> =
            activeDirectories.keys.toSet()

        @Synchronized fun setForegroundBusy(owner: String, value: Boolean) {
            if (value) busyOwners += owner else busyOwners -= owner
            busy.value = busyOwners.isNotEmpty()
        }
    }
}
