package com.rawlab.android.photo

import com.rawlab.android.batch.journal.BatchJournal
import java.io.File
import java.nio.file.Files
import java.nio.file.Path

internal object SettingsCacheCleaner {
    private val RAWLAB_WORKING_DIR = Regex("^rawlab-[0-9a-fA-F-]{36}$")
    private val IMPORTED_COPY_NAME = Regex("^raw-.+\\.(input|x3f)$", RegexOption.IGNORE_CASE)

    fun editedThumbnailsDirectory(cacheDir: File): File =
        File(cacheDir, "edited-photo-previews")

    fun inspectEditedThumbnailCacheBytes(editedPreviewsDir: File): Long {
        val root = canonicalDirectoryPath(editedPreviewsDir) ?: return 0L
        var total = 0L
        for (entry in editedPreviewsDir.listFiles().orEmpty()) {
            if (!isOwnedRegularFile(entry, root)) continue
            if (entry.extension.equals("preview", ignoreCase = true) ||
                entry.extension.equals("tmp", ignoreCase = true)
            ) {
                total += entry.length()
            }
        }
        return total
    }

    fun clearEditedThumbnailCache(editedPreviewsDir: File): Long {
        if (!editedPreviewsDir.isDirectory || Files.isSymbolicLink(editedPreviewsDir.toPath())) {
            return 0L
        }
        return runCatching { EditedPhotoPreviewCache.shared(editedPreviewsDir).clear() }.getOrDefault(0L)
    }

    private data class ImportedCopyCandidate(
        val file: File,
        val canonicalFile: Path,
        val canonicalParent: Path,
        val isSystemPhotoImport: Boolean,
    )

    fun inspectLocalImportedCopiesBytes(
        cacheDir: File,
        journalRoot: File? = null,
        protectedFiles: Iterable<File> = emptyList(),
        includeSystemPhotoImports: Boolean = true,
    ): Long = listCleanableImportedCopyFiles(
        cacheDir = cacheDir,
        journalRoot = journalRoot,
        protectedFiles = protectedFiles,
        includeSystemPhotoImports = includeSystemPhotoImports,
    ).sumOf { it.length() }

    fun clearLocalImportedCopies(
        cacheDir: File,
        journalRoot: File? = null,
        protectedFiles: Iterable<File> = emptyList(),
        includeSystemPhotoImports: Boolean = true,
    ): Long = clearLocalImportedCopiesInternal(
        cacheDir = cacheDir,
        journalRoot = journalRoot,
        protectedFiles = protectedFiles,
        includeSystemPhotoImports = includeSystemPhotoImports,
    )

    internal fun clearLocalImportedCopiesInternal(
        cacheDir: File,
        journalRoot: File? = null,
        protectedFiles: Iterable<File> = emptyList(),
        includeSystemPhotoImports: Boolean = true,
        afterDiskEnumeration: (() -> Unit)? = null,
        beforeDelete: ((File) -> Unit)? = null,
    ): Long {
        val candidates = scanCleanableImportedCopyCandidates(
            cacheDir = cacheDir,
            journalRoot = journalRoot,
            protectedFiles = protectedFiles,
            includeSystemPhotoImports = includeSystemPhotoImports,
            afterDiskEnumeration = afterDiskEnumeration,
        )
        var freed = 0L
        for (candidate in candidates) {
            beforeDelete?.invoke(candidate.file)
            if (!isCandidateStillCleanable(candidate, journalRoot, protectedFiles)) continue
            val len = candidate.file.length()
            if (candidate.file.delete() || !candidate.file.exists()) {
                freed += len
            }
        }
        return freed
    }

    fun inspectCameraTransferCacheBytes(cacheDir: File): Long {
        val cacheRoot = canonicalDirectoryPath(cacheDir) ?: return 0L
        var total = 0L
        for (dirName in listOf("camera-previews", "camera-media-partials")) {
            val subDir = File(cacheDir, dirName)
            val subRoot = canonicalOwnedSubdirectory(subDir, cacheRoot) ?: continue
            for (entry in subDir.listFiles().orEmpty()) {
                if (isOwnedRegularFile(entry, subRoot)) {
                    total += entry.length()
                }
            }
        }
        return total
    }

    fun clearCameraTransferCache(cacheDir: File): Long {
        val cacheRoot = canonicalDirectoryPath(cacheDir) ?: return 0L
        var freed = 0L
        for (dirName in listOf("camera-previews", "camera-media-partials")) {
            val subDir = File(cacheDir, dirName)
            val subRoot = canonicalOwnedSubdirectory(subDir, cacheRoot) ?: continue
            for (entry in subDir.listFiles().orEmpty()) {
                if (!isOwnedRegularFile(entry, subRoot)) continue
                val len = entry.length()
                if (entry.delete() || !entry.exists()) {
                    freed += len
                }
            }
        }
        return freed
    }

    internal fun listCleanableImportedCopyFiles(
        cacheDir: File,
        journalRoot: File? = null,
        protectedFiles: Iterable<File> = emptyList(),
        includeSystemPhotoImports: Boolean = true,
        afterDiskEnumeration: (() -> Unit)? = null,
    ): List<File> = scanCleanableImportedCopyCandidates(
        cacheDir = cacheDir,
        journalRoot = journalRoot,
        protectedFiles = protectedFiles,
        includeSystemPhotoImports = includeSystemPhotoImports,
        afterDiskEnumeration = afterDiskEnumeration,
    ).map { it.file }

    private fun scanCleanableImportedCopyCandidates(
        cacheDir: File,
        journalRoot: File?,
        protectedFiles: Iterable<File>,
        includeSystemPhotoImports: Boolean,
        afterDiskEnumeration: (() -> Unit)? = null,
    ): List<ImportedCopyCandidate> {
        val cacheRoot = canonicalDirectoryPath(cacheDir) ?: return emptyList()
        val discovered = ArrayList<ImportedCopyCandidate>()

        // Step 1: Enumerate disk files FIRST so any concurrent import/retain started before or during listFiles()
        // is guaranteed to be visible in the live registries read in Step 2 (eliminating snapshot-then-listFiles TOCTOU).
        for (child in cacheDir.listFiles().orEmpty()) {
            if (!RAWLAB_WORKING_DIR.matches(child.name)) continue
            val subRoot = canonicalOwnedSubdirectory(child, cacheRoot) ?: continue
            for (file in child.listFiles().orEmpty()) {
                if (!IMPORTED_COPY_NAME.matches(file.name)) continue
                val canonical = canonicalRegularFile(file, subRoot) ?: continue
                discovered += ImportedCopyCandidate(file, canonical, subRoot, isSystemPhotoImport = false)
            }
        }

        if (includeSystemPhotoImports) {
            val importsDir = File(cacheDir, "system-photo-imports")
            val subRoot = canonicalOwnedSubdirectory(importsDir, cacheRoot)
            if (subRoot != null) {
                for (file in importsDir.listFiles().orEmpty()) {
                    if (!file.name.startsWith("raw-")) continue
                    val canonical = canonicalRegularFile(file, subRoot) ?: continue
                    discovered += ImportedCopyCandidate(file, canonical, subRoot, isSystemPhotoImport = true)
                }
            }
        }

        afterDiskEnumeration?.invoke()
        if (discovered.isEmpty()) return emptyList()

        // Step 2: Read live active/protected registries AFTER disk enumeration.
        val protectedPaths = resolveProtectedPaths(journalRoot, protectedFiles) ?: return emptyList()
        val activePreviewDirs = EditedPhotoPreviews.activeWorkingDirectories()
        val retainingSystemPhoto = SystemPhotoStore.isRetaining()

        return discovered.filter { candidate ->
            !(candidate.isSystemPhotoImport && retainingSystemPhoto) &&
                candidate.canonicalParent !in activePreviewDirs &&
                !WorkingCopy.isActive(candidate.canonicalFile, candidate.canonicalParent) &&
                candidate.canonicalFile !in protectedPaths
        }
    }

    private fun isCandidateStillCleanable(
        candidate: ImportedCopyCandidate,
        journalRoot: File?,
        protectedFiles: Iterable<File>,
    ): Boolean {
        if (candidate.isSystemPhotoImport && SystemPhotoStore.isRetaining()) return false
        if (candidate.canonicalParent in EditedPhotoPreviews.activeWorkingDirectories()) return false
        if (WorkingCopy.isActive(candidate.canonicalFile, candidate.canonicalParent)) return false
        val protectedPaths = resolveProtectedPaths(journalRoot, protectedFiles) ?: return false
        return candidate.canonicalFile !in protectedPaths
    }

    private fun resolveProtectedPaths(
        journalRoot: File?,
        protectedFiles: Iterable<File>,
    ): Set<Path>? {
        val result = HashSet<Path>()
        for (file in protectedFiles) {
            val canonical = runCatching { file.canonicalFile.toPath() }.getOrNull() ?: return null
            result.add(canonical)
        }
        if (journalRoot != null) {
            val journalPaths = synchronized(BatchJournal.rootLock) {
                try {
                    if (!journalRoot.exists()) emptyList()
                    else {
                        val journal = BatchJournal(journalRoot)
                        val snapshots = journalRoot.listFiles()?.filter { it.extension == "properties" }
                            ?: return@synchronized null
                        val collected = ArrayList<Path>()
                        for (snapshot in snapshots) {
                            val job = journal.load(snapshot.nameWithoutExtension) ?: return@synchronized null
                            collected.add(job.source.sourceFile.canonicalFile.toPath())
                            job.source.lookFile?.let { collected.add(it.canonicalFile.toPath()) }
                            for (row in job.rows) {
                                collected.add(row.target.sourceFile.canonicalFile.toPath())
                                row.target.frozen?.lookFile?.let { collected.add(it.canonicalFile.toPath()) }
                            }
                        }
                        collected
                    }
                } catch (_: Exception) {
                    null
                }
            } ?: return null
            result.addAll(journalPaths)
        }
        return result
    }

    private fun canonicalDirectoryPath(dir: File): Path? = try {
        if (!dir.exists() || !dir.isDirectory || Files.isSymbolicLink(dir.toPath())) null
        else dir.canonicalFile.toPath()
    } catch (_: Exception) {
        null
    }

    private fun canonicalOwnedSubdirectory(subDir: File, expectedParent: Path): Path? = try {
        if (!subDir.exists() || !subDir.isDirectory || Files.isSymbolicLink(subDir.toPath())) null
        else subDir.canonicalFile.toPath().takeIf { it.parent == expectedParent }
    } catch (_: Exception) {
        null
    }

    private fun canonicalRegularFile(file: File, expectedParent: Path): Path? = try {
        if (!file.isFile || Files.isSymbolicLink(file.toPath())) null
        else file.canonicalFile.toPath().takeIf { it.parent == expectedParent }
    } catch (_: Exception) {
        null
    }

    private fun isOwnedRegularFile(file: File, expectedParent: Path): Boolean =
        canonicalRegularFile(file, expectedParent) != null
}
