package com.rawlab.android.engine

import android.content.Context
import android.os.Build
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import org.json.JSONObject
import java.io.File
import java.util.concurrent.Executors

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
    @JvmStatic external fun nativeTrimMemory()
}

object AnalogBridge {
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

    fun initializeAsync(context: Context) {
        appContext = context.applicationContext
        startupExecutor.execute { ensureInitializedLocked() }
    }

    /**
     * Waits for asynchronous asset extraction to finish before native rendering or export
     * executes on a background worker thread.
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
            loadCatalogLocked()?.let { mutableCatalogFlow.value = it }
            initializedOnce = true
        }
    }

    private fun loadCatalogLocked(): AnalogCatalog? = synchronized(catalogLock) {
        cachedCatalog?.let { return it }
        val json = try { NativeAnalogBridge.nativeCopyCatalogJson() } catch (_: UnsatisfiedLinkError) { null }
            ?: return null
        parseCatalog(json)?.also { cachedCatalog = it }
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

    fun trimMemory() {
        if (!isAvailable()) return
        try { NativeAnalogBridge.nativeTrimMemory() } catch (_: UnsatisfiedLinkError) {}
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
}
