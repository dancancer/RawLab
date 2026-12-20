package com.rawlab.android.photo

import java.io.File
import java.io.InputStream

internal data class MediaPhoto(val uri: String, val displayName: String, val relativePath: String, val pending: Boolean)

internal data class MediaPhotoStat(val size: Long, val modifiedAt: Long) {
    fun fingerprint(): String = "$size:$modifiedAt"
}

internal interface MediaPhotoAccess {
    fun createPending(name: String, relativePath: String, mime: String, token: String): MediaPhoto
    fun write(uri: String, source: File)
    fun publish(uri: String): MediaPhoto
    fun inspect(uri: String): MediaPhoto?
    fun open(uri: String): InputStream
    fun stat(uri: String): MediaPhotoStat?
    fun remember(uri: String, size: Long, digest: String)
    fun deletePending(uri: String)
    fun cleanupOrphans(referenced: Set<String>)
}
