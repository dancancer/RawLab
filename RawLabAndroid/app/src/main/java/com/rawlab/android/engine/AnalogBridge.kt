package com.rawlab.android.engine

import android.content.Context
import android.os.Build
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Base64
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import org.json.JSONObject
import java.io.File
import java.security.KeyStore
import java.util.concurrent.Executors
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

internal object NativeAnalogBridge {
    private val loaded: Boolean = try {
        System.loadLibrary("rawlab-jni")
        true
    } catch (_: UnsatisfiedLinkError) {
        false
    }

    fun isLibraryLoaded(): Boolean = loaded

    @JvmStatic external fun nativeAvailable(): Boolean
    @JvmStatic external fun nativeCapabilities(): Int
    @JvmStatic external fun nativeSetAssetsDir(path: String)
    @JvmStatic external fun nativeCopyCatalogJson(): String?
    @JvmStatic external fun nativeCopyLicenseStatusJson(): String?
    @JvmStatic external fun nativeActivateLicense(token: String): String?
    @JvmStatic external fun nativeClearLicense(): Boolean
    @JvmStatic external fun nativeTrimMemory()
}

object AnalogBridge {
    private const val PREFS_NAME = "rawlab_analog_license"
    private const val KEY_TOKEN_ENC = "offline_token_enc"
    private const val KEY_TOKEN_IV = "offline_token_iv"
    private const val KEY_TOKEN_PLAIN = "offline_token_plain"
    private const val KEYSTORE_ALIAS = "rawlab_analog_offline_license_v1"
    private const val PACK_STAMP_NAME = ".pack-stamp"
    private val ASSET_FILES = listOf("diffusion_catalog.roptics", "film_pack_v3.rfilm")

    private val lock = Any()
    private val catalogLock = Any()
    private val startupExecutor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "rawlab-analog-init").apply { isDaemon = true }
    }

    @Volatile private var appContext: Context? = null
    @Volatile private var initializedOnce = false
    private var cachedCatalog: AnalogCatalog? = null

    private val mutableCatalogFlow = MutableStateFlow<AnalogCatalog?>(null)
    val catalogFlow: StateFlow<AnalogCatalog?> = mutableCatalogFlow.asStateFlow()

    private val mutableLicenseFlow = MutableStateFlow(AnalogLicenseStatus.UNLICENSED)
    val licenseFlow: StateFlow<AnalogLicenseStatus> = mutableLicenseFlow.asStateFlow()

    fun initializeAsync(context: Context) {
        appContext = context.applicationContext
        startupExecutor.execute { ensureInitializedLocked() }
    }

    /**
     * Waits for asynchronous asset extraction and persisted offline license restoration
     * to finish before native rendering or export executes on a background worker thread.
     * Fast-paths to a single volatile read once initialization has completed.
     */
    fun awaitReady() {
        if (initializedOnce) return
        if (appContext == null) return
        ensureInitializedLocked()
    }

    internal fun isInitializedForTest(): Boolean = initializedOnce

    private fun ensureInitializedLocked() {
        if (initializedOnce) return
        synchronized(lock) {
            if (initializedOnce) return
            val ctx = appContext ?: return
            if (!NativeAnalogBridge.isLibraryLoaded()) {
                initializedOnce = true
                return
            }
            val available = try { NativeAnalogBridge.nativeAvailable() } catch (_: UnsatisfiedLinkError) { false }
            if (!available) {
                initializedOnce = true
                return
            }

            extractBundledAssets(ctx)?.let { dir ->
                try { NativeAnalogBridge.nativeSetAssetsDir(dir.absolutePath) } catch (_: UnsatisfiedLinkError) {}
            }
            val token = readPersistedToken(ctx)
            if (!token.isNullOrBlank()) {
                try { NativeAnalogBridge.nativeActivateLicense(token) } catch (_: UnsatisfiedLinkError) {}
            }
            loadCatalogLocked()?.let { mutableCatalogFlow.value = it }
            mutableLicenseFlow.value = queryLicenseStatusNative()
            initializedOnce = true
        }
    }

    private fun loadCatalogLocked(): AnalogCatalog? = synchronized(catalogLock) {
        cachedCatalog?.let { return it }
        val json = try { NativeAnalogBridge.nativeCopyCatalogJson() } catch (_: UnsatisfiedLinkError) { null }
            ?: return null
        parseCatalog(json)?.also { cachedCatalog = it }
    }

    private fun queryLicenseStatusNative(): AnalogLicenseStatus {
        val json = try { NativeAnalogBridge.nativeCopyLicenseStatusJson() } catch (_: UnsatisfiedLinkError) { null }
            ?: return AnalogLicenseStatus.UNLICENSED
        return parseLicenseStatus(json)
    }

    fun isAvailable(): Boolean {
        if (!NativeAnalogBridge.isLibraryLoaded()) return false
        return try {
            NativeAnalogBridge.nativeAvailable()
        } catch (_: UnsatisfiedLinkError) {
            false
        }
    }

    fun catalog(): AnalogCatalog? {
        if (!isAvailable()) return null
        ensureInitializedLocked()
        return loadCatalogLocked()?.also { mutableCatalogFlow.value = it }
    }

    fun licenseStatus(): AnalogLicenseStatus {
        if (!isAvailable()) return AnalogLicenseStatus.UNLICENSED
        ensureInitializedLocked()
        synchronized(lock) {
            return queryLicenseStatusNative().also { mutableLicenseFlow.value = it }
        }
    }

    fun activateLicense(rawToken: String): Pair<Boolean, AnalogLicenseStatus> {
        val token = rawToken.trim()
        if (token.isEmpty()) {
            return false to AnalogLicenseStatus.UNLICENSED.copy(reason = "empty_token")
        }
        if (!isAvailable()) {
            return false to AnalogLicenseStatus.UNLICENSED.copy(reason = "unavailable")
        }
        ensureInitializedLocked()
        synchronized(lock) {
            val statusJson = try { NativeAnalogBridge.nativeActivateLicense(token) } catch (_: UnsatisfiedLinkError) { null }
            val status = statusJson?.let(::parseLicenseStatus) ?: AnalogLicenseStatus.UNLICENSED.copy(reason = "invalid_token")
            if (status.licensed) {
                appContext?.let { writePersistedToken(it, token) }
                mutableLicenseFlow.value = status
                return true to status
            }
            return false to status
        }
    }

    fun clearLicense() {
        ensureInitializedLocked()
        synchronized(lock) {
            appContext?.let(::clearPersistedToken)
            if (isAvailable()) {
                try { NativeAnalogBridge.nativeClearLicense() } catch (_: UnsatisfiedLinkError) {}
            }
            mutableLicenseFlow.value = AnalogLicenseStatus.UNLICENSED
        }
    }

    fun trimMemory() {
        if (!isAvailable()) return
        try { NativeAnalogBridge.nativeTrimMemory() } catch (_: UnsatisfiedLinkError) {}
    }

    fun requiresProLicenseForExport(
        diffusion: OpticalDiffusionSettings,
        film: FilmEmulsionSettings,
        catalog: AnalogCatalog?,
        status: AnalogLicenseStatus,
    ): Boolean {
        if (status.licensed) return false
        if (diffusion.enabled) {
            val item = catalog?.findDiffusion(diffusion.family, diffusion.preset)
            if (item == null || !item.isFree) return true
        }
        if (film.enabled) {
            if (film.usesProAdvanced) return true
            val item = catalog?.findStock(film.stock)
            if (item == null || !item.isFree) return true
        }
        return false
    }

    private fun assetUncompressedLength(context: Context, name: String): Long = try {
        context.assets.openFd("AnalogAssets/$name").use { it.length }
    } catch (_: Exception) {
        -1L
    }

    private fun buildApkAssetStamp(context: Context, sizes: Map<String, Long>): String {
        val pkgPart = try {
            @Suppress("DEPRECATION")
            val info = context.packageManager.getPackageInfo(context.packageName, 0)
            val versionCode = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
                info.longVersionCode
            } else {
                @Suppress("DEPRECATION")
                info.versionCode.toLong()
            }
            "$versionCode:${info.lastUpdateTime}"
        } catch (_: Exception) {
            "unknown"
        }
        val sizePart = ASSET_FILES.joinToString(",") { name -> "$name=${sizes[name] ?: -1L}" }
        return "$pkgPart|$sizePart"
    }

    private fun extractBundledAssets(context: Context): File? {
        return try {
            val bundled = context.assets.list("AnalogAssets")?.toSet() ?: return null
            if (!ASSET_FILES.all { it in bundled }) return null
            val targetDir = File(context.filesDir, "AnalogAssets").apply { mkdirs() }
            val assetSizes = ASSET_FILES.associateWith { name -> assetUncompressedLength(context, name) }
            val expectedStamp = buildApkAssetStamp(context, assetSizes)
            val stampFile = File(targetDir, PACK_STAMP_NAME)
            val stampMatches = try {
                stampFile.isFile && stampFile.readText(Charsets.UTF_8).trim() == expectedStamp
            } catch (_: Exception) {
                false
            }
            val allFilesValid = stampMatches && ASSET_FILES.all { name ->
                val dst = File(targetDir, name)
                val expectedSize = assetSizes[name] ?: -1L
                dst.isFile && dst.length() > 0L && (expectedSize <= 0L || dst.length() == expectedSize)
            }
            if (allFilesValid) {
                return targetDir
            }
            for (name in ASSET_FILES) {
                val dst = File(targetDir, name)
                val tmp = File(targetDir, ".$name.tmp")
                context.assets.open("AnalogAssets/$name").use { input ->
                    tmp.outputStream().use { output -> input.copyTo(output) }
                }
                if (!tmp.renameTo(dst)) {
                    tmp.copyTo(dst, overwrite = true)
                    tmp.delete()
                }
            }
            val stampTmp = File(targetDir, ".$PACK_STAMP_NAME.tmp")
            stampTmp.writeText(expectedStamp, Charsets.UTF_8)
            if (!stampTmp.renameTo(stampFile)) {
                stampTmp.copyTo(stampFile, overwrite = true)
                stampTmp.delete()
            }
            targetDir
        } catch (_: Exception) {
            null
        }
    }

    private fun getOrCreateKeystoreKey(): SecretKey? = try {
        val ks = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
        (ks.getKey(KEYSTORE_ALIAS, null) as? SecretKey) ?: run {
            val gen = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore")
            gen.init(
                KeyGenParameterSpec.Builder(
                    KEYSTORE_ALIAS,
                    KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT,
                )
                    .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                    .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                    .setKeySize(256)
                    .build(),
            )
            gen.generateKey()
        }
    } catch (_: Exception) {
        null
    }

    private fun readPersistedToken(context: Context): String? = try {
        val prefs = context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        val enc = prefs.getString(KEY_TOKEN_ENC, null)
        val iv = prefs.getString(KEY_TOKEN_IV, null)
        if (!enc.isNullOrEmpty() && !iv.isNullOrEmpty()) {
            val key = getOrCreateKeystoreKey()
            if (key != null) {
                val cipher = Cipher.getInstance("AES/GCM/NoPadding")
                cipher.init(Cipher.DECRYPT_MODE, key, GCMParameterSpec(128, Base64.decode(iv, Base64.NO_WRAP)))
                String(cipher.doFinal(Base64.decode(enc, Base64.NO_WRAP)), Charsets.UTF_8).trim()
            } else {
                prefs.getString(KEY_TOKEN_PLAIN, null)?.trim()
            }
        } else {
            prefs.getString(KEY_TOKEN_PLAIN, null)?.trim()
        }
    } catch (_: Exception) {
        null
    }

    private fun writePersistedToken(context: Context, token: String) {
        try {
            val prefs = context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
            val key = getOrCreateKeystoreKey()
            if (key != null) {
                val cipher = Cipher.getInstance("AES/GCM/NoPadding")
                cipher.init(Cipher.ENCRYPT_MODE, key)
                val encrypted = cipher.doFinal(token.toByteArray(Charsets.UTF_8))
                prefs.edit()
                    .putString(KEY_TOKEN_ENC, Base64.encodeToString(encrypted, Base64.NO_WRAP))
                    .putString(KEY_TOKEN_IV, Base64.encodeToString(cipher.iv, Base64.NO_WRAP))
                    .remove(KEY_TOKEN_PLAIN)
                    .apply()
            } else {
                prefs.edit()
                    .putString(KEY_TOKEN_PLAIN, token)
                    .remove(KEY_TOKEN_ENC)
                    .remove(KEY_TOKEN_IV)
                    .apply()
            }
        } catch (_: Exception) {
        }
    }

    private fun clearPersistedToken(context: Context) {
        try {
            context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE).edit().clear().apply()
        } catch (_: Exception) {
        }
    }

    private fun parseCatalog(json: String): AnalogCatalog? = try {
        val root = JSONObject(json)
        val diffList = buildList {
            val arr = root.optJSONArray("diffusion")
            if (arr != null) {
                for (i in 0 until arr.length()) {
                    val o = arr.getJSONObject(i)
                    add(
                        AnalogDiffusionCatalogItem(
                            family = o.optString("family", ""),
                            preset = o.optString("preset", ""),
                            scales = o.optInt("scales", 0),
                            tier = o.optString("tier", "pro"),
                        ),
                    )
                }
            }
        }
        val stockList = buildList {
            val arr = root.optJSONArray("stocks")
            if (arr != null) {
                for (i in 0 until arr.length()) {
                    val o = arr.getJSONObject(i)
                    add(
                        AnalogStockCatalogItem(
                            name = o.optString("name", ""),
                            system = o.optString("system", ""),
                            defaultPrint = o.optString("default_print", "auto"),
                            monochrome = o.optBoolean("monochrome", false),
                            reversal = o.optBoolean("reversal", false),
                            nativeIso = o.optDouble("native_iso", 400.0),
                            grainFactor = o.optDouble("grain_factor", 1.0),
                            tier = o.optString("tier", "pro"),
                        ),
                    )
                }
            }
        }
        val prints = buildList {
            val arr = root.optJSONArray("prints")
            if (arr != null) for (i in 0 until arr.length()) add(arr.optString(i, "")).also {}
        }.filter { it.isNotEmpty() }
        val formats = buildList {
            val arr = root.optJSONArray("formats")
            if (arr != null) for (i in 0 until arr.length()) add(arr.optString(i, ""))
        }.filter { it.isNotEmpty() }
        AnalogCatalog(diffList, stockList, prints, formats)
    } catch (_: Exception) {
        null
    }

    private fun parseLicenseStatus(json: String): AnalogLicenseStatus = try {
        val o = JSONObject(json)
        AnalogLicenseStatus(
            licensed = o.optBoolean("licensed", false),
            edition = o.optString("edition", "free"),
            uid = if (o.has("uid") && !o.isNull("uid")) o.optString("uid") else null,
            maxMajor = if (o.has("max_major") && !o.isNull("max_major")) o.optInt("max_major") else null,
            issuedAt = if (o.has("issued_at") && !o.isNull("issued_at")) o.optLong("issued_at") else null,
            expiresAt = if (o.has("expires_at") && !o.isNull("expires_at")) o.optLong("expires_at") else null,
            reason = o.optString("reason", ""),
        )
    } catch (_: Exception) {
        AnalogLicenseStatus.UNLICENSED
    }
}
