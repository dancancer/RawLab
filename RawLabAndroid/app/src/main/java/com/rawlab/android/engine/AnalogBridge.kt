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

internal interface AnalogNativeOps {
    fun isLibraryLoaded(): Boolean
    fun available(): Boolean
    fun setAssetsDir(path: String)
    fun copyCatalogJson(): String?
    fun trimMemory()
}

private object DefaultAnalogNativeOps : AnalogNativeOps {
    override fun isLibraryLoaded(): Boolean = NativeAnalogBridge.isLibraryLoaded()
    override fun available(): Boolean = try {
        NativeAnalogBridge.nativeAvailable()
    } catch (_: UnsatisfiedLinkError) {
        false
    }

    override fun setAssetsDir(path: String) {
        try {
            NativeAnalogBridge.nativeSetAssetsDir(path)
        } catch (_: UnsatisfiedLinkError) {}
    }

    override fun copyCatalogJson(): String? = try {
        NativeAnalogBridge.nativeCopyCatalogJson()
    } catch (_: UnsatisfiedLinkError) {
        null
    }

    override fun trimMemory() {
        try {
            NativeAnalogBridge.nativeTrimMemory()
        } catch (_: UnsatisfiedLinkError) {}
    }
}

internal sealed interface AnalogAssetExtractResult {
    data class Ready(val dir: File) : AnalogAssetExtractResult
    object Missing : AnalogAssetExtractResult
    object Failed : AnalogAssetExtractResult
}

object AnalogBridge {
    private const val PACK_STAMP_NAME = ".pack-stamp"
    private val ASSET_FILES = listOf("diffusion_catalog.roptics", "film_pack_v4.rfilm")

    private val lock = Any()
    private val catalogLock = Any()
    private val startupExecutor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "rawlab-analog-init").apply { isDaemon = true }
    }

    @Volatile internal var nativeOps: AnalogNativeOps = DefaultAnalogNativeOps
    @Volatile internal var assetExtractor: (Context) -> AnalogAssetExtractResult = ::extractBundledAssets
    @Volatile private var appContext: Context? = null
    @Volatile private var initializedOnce = false
    private var cachedCatalog: AnalogCatalog? = null

    private val mutableAvailableFlow = MutableStateFlow(false)
    val availableFlow: StateFlow<Boolean> = mutableAvailableFlow.asStateFlow()

    private val mutableCatalogFlow = MutableStateFlow<AnalogCatalog?>(null)
    val catalogFlow: StateFlow<AnalogCatalog?> = mutableCatalogFlow.asStateFlow()

    fun initializeAsync(context: Context) {
        appContext = context.applicationContext ?: context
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

    internal fun resetForTest(
        context: Context? = null,
        ops: AnalogNativeOps = DefaultAnalogNativeOps,
        extractor: (Context) -> AnalogAssetExtractResult = ::extractBundledAssets,
    ) {
        synchronized(lock) {
            synchronized(catalogLock) {
                cachedCatalog = null
            }
            mutableAvailableFlow.value = false
            mutableCatalogFlow.value = null
            initializedOnce = false
            appContext = context
            nativeOps = ops
            assetExtractor = extractor
        }
    }

    private fun ensureInitializedLocked() {
        if (initializedOnce) return
        synchronized(lock) {
            if (initializedOnce) return
            val ctx = appContext ?: return
            if (!nativeOps.isLibraryLoaded()) {
                mutableAvailableFlow.value = false
                initializedOnce = true
                return
            }

            when (val extracted = assetExtractor(ctx)) {
                is AnalogAssetExtractResult.Failed -> return
                is AnalogAssetExtractResult.Missing -> {
                    mutableAvailableFlow.value = false
                    initializedOnce = true
                    return
                }
                is AnalogAssetExtractResult.Ready -> {
                    nativeOps.setAssetsDir(extracted.dir.absolutePath)
                }
            }

            val avail = nativeOps.available()
            mutableAvailableFlow.value = avail
            if (avail) {
                loadCatalogLocked()?.let { mutableCatalogFlow.value = it }
            }
            initializedOnce = true
        }
    }

    private fun loadCatalogLocked(): AnalogCatalog? = synchronized(catalogLock) {
        cachedCatalog?.let { return it }
        val json = nativeOps.copyCatalogJson() ?: return null
        parseCatalog(json)?.also { cachedCatalog = it }
    }

    fun isAvailable(): Boolean {
        if (!nativeOps.isLibraryLoaded()) return false
        return nativeOps.available()
    }

    fun catalog(): AnalogCatalog? {
        ensureInitializedLocked()
        val avail = isAvailable()
        mutableAvailableFlow.value = avail
        if (!avail) return null
        return loadCatalogLocked()?.also { mutableCatalogFlow.value = it }
    }

    fun trimMemory() {
        if (!isAvailable()) return
        nativeOps.trimMemory()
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

    private fun extractBundledAssets(context: Context): AnalogAssetExtractResult {
        return try {
            val bundled = context.assets.list("AnalogAssets")?.toSet() ?: return AnalogAssetExtractResult.Missing
            if (!ASSET_FILES.all { it in bundled }) return AnalogAssetExtractResult.Missing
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
                return AnalogAssetExtractResult.Ready(targetDir)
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
            AnalogAssetExtractResult.Ready(targetDir)
        } catch (_: Exception) {
            AnalogAssetExtractResult.Failed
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
                    val stockName = o.optString("name", "")
                    val rawDisplay = o.optString("display_name", "")
                    add(
                        AnalogStockCatalogItem(
                            name = stockName,
                            displayName = rawDisplay.ifEmpty { stockName },
                            system = o.optString("system", ""),
                            defaultPrint = o.optString("default_print", "auto"),
                            monochrome = o.optBoolean("monochrome", false),
                            reversal = o.optBoolean("reversal", false),
                            unbackedHalation = o.optBoolean("unbacked_halation", false),
                            halationDefaultAmount = o.optDouble("halation_default_amount", 0.65),
                            halationDefaultAmber = o.optDouble("halation_default_amber", 0.26),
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
