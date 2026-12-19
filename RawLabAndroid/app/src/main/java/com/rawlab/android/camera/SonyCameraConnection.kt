package com.rawlab.android.camera

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothManager
import android.content.Context
import android.content.pm.PackageManager
import android.location.LocationManager
import android.net.ConnectivityManager
import android.net.LinkProperties
import android.net.Network
import android.net.wifi.WifiManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import java.io.Closeable
import java.net.Inet4Address
import java.net.InetAddress
import java.util.LinkedHashMap
import java.util.UUID

internal data class CameraCandidate(val id: String, val name: String)

/** 只管理 Android BLE/Wi-Fi 连接；PTP、凭据持久化、进程绑网和解绑不在此处。 */
internal class SonyCameraConnection internal constructor(
    context: Context,
    private val listener: Listener,
    private val platform: Platform,
    private val wifiStartingTimeoutMs: Long = DEFAULT_WIFI_STARTING_TIMEOUT_MS,
    wifiRequestTimeoutMs: Long = DEFAULT_WIFI_REQUEST_TIMEOUT_MS,
    wifiScanFallbackMs: Long = DEFAULT_WIFI_SCAN_FALLBACK_MS,
    manualWifiTimeoutMs: Long = DEFAULT_MANUAL_WIFI_TIMEOUT_MS,
) : Closeable {
    constructor(context: Context, listener: Listener) : this(
        context,
        listener,
        AndroidCameraPlatform(context.applicationContext),
    )

    interface Listener {
        fun onCandidates(items: List<CameraCandidate>)
        fun onStage(stage: Stage)
        /** 相机未提供 Sony BLE 自动拉起 Wi-Fi 服务，已自动切换至手动 Wi-Fi 引导。 */
        fun onManualWifiFallback() {}
        /** 上层用返回 Network 的 socketFactory 连接相机 TCP 15740。 */
        fun onConnected(network: Network, address: InetAddress, cameraId: String)
        fun onFailure(reason: Failure)
    }

    enum class Stage { SCANNING, PAIRING, BLUETOOTH, WIFI_STARTING, WIFI_CONFIRMATION, MANUAL_WIFI, NETWORK }

    enum class Failure {
        UNSUPPORTED,
        PERMISSION,
        BLUETOOTH_OFF,
        LOCATION_OFF,
        NOT_FOUND,
        PAIRING,
        BLUETOOTH,
        WIFI,
        DISCONNECTED,
    }

    internal data class BleScanEntry(
        val id: String,
        val name: String,
        val isSony: Boolean,
        val isBonded: Boolean,
        val connectGatt: (GattClientCallback) -> GattHandle?,
        val createBond: () -> Boolean,
        val bondState: () -> Int = { if (isBonded) BluetoothDevice.BOND_BONDED else BluetoothDevice.BOND_NONE },
    )

    internal enum class WifiSecurity {
        WPA2,
        WPA3,
    }

    internal data class WifiApResult(
        val ssid: String?,
        val bssid: String?,
        val timestampMicros: Long,
        val capabilities: String = "",
    )

    internal interface Handle {
        fun close()
    }

    internal interface GattHandle {
        val address: String?
        fun requestMtu(mtu: Int): Boolean
        fun discoverServices(): Boolean
        fun hasRequiredCharacteristics(): Boolean
        fun hasWifiOnCharacteristic(): Boolean
        fun sonyServiceSummary(): String = ""
        fun writePairingInit(): Boolean
        fun writeWifiOn(): Boolean
        fun readSsid(): Boolean
        fun readPassword(): Boolean
        fun disconnect()
        fun close()
    }

    internal interface GattClientCallback {
        fun onConnectionStateChange(source: GattHandle, status: Int, newState: Int)
        fun onMtuChanged(source: GattHandle, mtu: Int, status: Int)
        fun onServicesDiscovered(source: GattHandle, status: Int)
        fun onCharacteristicWrite(source: GattHandle, uuid: UUID, status: Int)
        fun onCharacteristicRead(source: GattHandle, uuid: UUID, value: ByteArray?, status: Int)
    }

    internal interface WifiNetworkCallbacks {
        fun onAvailable(network: Network, properties: LinkProperties?)
        fun onLinkPropertiesChanged(network: Network, properties: LinkProperties)
        fun onUnavailable()
        fun onLost(network: Network)
    }

    internal interface LegacyWifiCallbacks {
        fun onLegacyNetworkReady(network: Network, identity: String, properties: LinkProperties)
        fun onLost(network: Network)
    }

    internal interface Platform {
        val sdkInt: Int
        fun isMainThread(): Boolean
        fun post(action: Runnable)
        fun postDelayed(action: Runnable, delayMs: Long)
        fun removeCallbacks(action: Runnable)
        fun elapsedMicros(): Long
        fun hasPermissions(permissions: List<String>): Boolean
        fun isBluetoothPresent(): Boolean
        fun isBluetoothEnabled(): Boolean
        fun isLocationEnabled(): Boolean
        fun startBleScan(onEntry: (BleScanEntry) -> Unit, onFailed: (Int) -> Unit): Handle?
        fun registerBondReceiver(onBondChanged: (address: String, bondState: Int) -> Unit): Handle
        fun isWifiAvailable(): Boolean
        fun startWifiScan(): Boolean
        fun wifiScanResults(): List<WifiApResult>
        fun registerWifiScanReceiver(onScanResults: (updated: Boolean) -> Unit): Handle
        fun isConnectivityAvailable(): Boolean
        fun requestWifiNetwork(ssid: String, password: String, bssid: String?, callbacks: WifiNetworkCallbacks): Handle
        fun requestWifiNetwork(
            ssid: String,
            password: String,
            bssid: String?,
            security: WifiSecurity,
            callbacks: WifiNetworkCallbacks,
        ): Handle = requestWifiNetwork(ssid, password, bssid, callbacks)
        fun registerManualWifiNetwork(callbacks: LegacyWifiCallbacks): Handle
        fun defaultIpv4Gateway(properties: LinkProperties?): Inet4Address? {
            if (properties == null) return null
            val routes = properties.routes.map { route ->
                val isDefault = route.isDefaultRoute
                val prefixLen = route.destination.prefixLength
                val hasGw = if (sdkInt >= Build.VERSION_CODES.Q && Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                    route.hasGateway()
                } else {
                    route.gateway != null
                }
                Ipv4RouteCandidate(isDefault, hasGw, route.gateway as? Inet4Address, prefixLen)
            }
            val dhcp = if (sdkInt >= Build.VERSION_CODES.R && Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                properties.dhcpServerAddress
            } else null
            val links = properties.linkAddresses.mapNotNull { link ->
                val v4 = link.address as? Inet4Address ?: return@mapNotNull null
                Ipv4LinkCandidate(v4, link.prefixLength)
            }
            val dns = properties.dnsServers.mapNotNull { it as? Inet4Address }
            return resolveCameraIpv4Gateway(routes, dhcp, links, dns)
        }
    }

    internal companion object {
        const val BLE_TIMEOUT_MS = 3 * 60 * 1000L
        const val DEFAULT_WIFI_STARTING_TIMEOUT_MS = 45 * 1000L
        const val DEFAULT_WIFI_REQUEST_TIMEOUT_MS = 60 * 1000L
        const val DEFAULT_WIFI_SCAN_FALLBACK_MS = 4_000L
        const val DEFAULT_MANUAL_WIFI_TIMEOUT_MS = 15 * 1000L
    }

    private var scanHandle: Handle? = null
    private val devices = LinkedHashMap<String, BleScanEntry>()
    private val deviceNames = LinkedHashMap<String, String>()
    private var scanning = false
    private var bleScanTimeout: Runnable? = null

    private var selectedId: String? = null
    private var active = false
    @Volatile private var generation = 0L
    private var stage: Stage? = null
    private var wifiCredentialsReady = false
    private var bleTimeout: Runnable? = null

    private val bleCoordinator: SonyBleGattCoordinator = SonyBleGattCoordinator(
        platform = platform,
        bridge = object : SonyBleGattCoordinator.Bridge {
            override val active: Boolean get() = this@SonyCameraConnection.active
            override val generation: Long get() = this@SonyCameraConnection.generation
            override val stage: Stage? get() = this@SonyCameraConnection.stage
            override val wifiCredentialsReady: Boolean get() = this@SonyCameraConnection.wifiCredentialsReady
            override fun setStage(value: Stage) = this@SonyCameraConnection.setStage(value)
            override fun setSelectedId(id: String) { this@SonyCameraConnection.selectedId = id }
            override fun startBleTimeout(timeoutMs: Long) = this@SonyCameraConnection.startBleTimeout(timeoutMs)
            override fun startWifiStartingTimeout() = this@SonyCameraConnection.startBleTimeout(wifiStartingTimeoutMs)
            override fun fail(reason: Failure, detail: String?) = this@SonyCameraConnection.fail(reason, detail)
            override fun beginManualWifiFallback() {
                beginOperation()
                setStage(Stage.MANUAL_WIFI)
                if (this@SonyCameraConnection.active) listener.onManualWifiFallback()
            }
            override fun onCredentialsReady(ssid: String, password: String): Unit {
                this@SonyCameraConnection.wifiCredentialsReady = true
                wifiCoordinator.waitForAccessPoint(ssid, password)
            }
        },
    )

    private val wifiCoordinator: SonyWifiNetworkCoordinator = SonyWifiNetworkCoordinator(
        platform = platform,
        wifiRequestTimeoutMs = wifiRequestTimeoutMs,
        wifiScanFallbackMs = wifiScanFallbackMs,
        manualWifiTimeoutMs = manualWifiTimeoutMs,
        bridge = object : SonyWifiNetworkCoordinator.Bridge {
            override val active: Boolean get() = this@SonyCameraConnection.active
            override val generation: Long get() = this@SonyCameraConnection.generation
            override val stage: Stage? get() = this@SonyCameraConnection.stage
            override val selectedId: String? get() = this@SonyCameraConnection.selectedId
            override fun setSelectedId(id: String) { this@SonyCameraConnection.selectedId = id }
            override fun setStage(value: Stage) = this@SonyCameraConnection.setStage(value)
            override fun cancelBleTimeout() = this@SonyCameraConnection.cancelBleTimeout()
            override fun closeGatt(): Unit = bleCoordinator.closeGatt()
            override fun fail(reason: Failure, detail: String?) = this@SonyCameraConnection.fail(reason, detail)
            override fun onNetworkConnected(network: Network, gateway: InetAddress, cameraId: String) {
                listener.onConnected(network, gateway, cameraId)
            }
        },
    )

    fun scan() {
        platform.post { scanOnMain() }
    }

    fun connect(id: String) {
        platform.post { connectOnMain(id) }
    }

    fun prepareLegacyWifi() {
        platform.post { beginOperation(); setStage(Stage.MANUAL_WIFI) }
    }

    /** Joins the camera Wi-Fi hotspot directly using credentials scanned from its QR code. */
    fun connectWithWifiCredentials(ssid: String, password: String, modelHint: String? = null) {
        platform.post { connectWithWifiCredentialsOnMain(ssid, password, modelHint) }
    }

    /** 手动连接当前 Wi-Fi，以协议握手确认相机能力，不根据 SSID 推断机型。 */
    fun useLegacyWifi() {
        platform.post {
            beginOperation()
            if (!isSupported()) return@post fail(Failure.UNSUPPORTED)
            if (!platform.hasPermissions(cameraWifiPermissions(platform.sdkInt))) return@post fail(Failure.PERMISSION)
            if (!platform.isLocationEnabled()) return@post fail(Failure.LOCATION_OFF)
            if (!platform.isConnectivityAvailable()) return@post fail(Failure.WIFI)
            wifiCoordinator.useLegacyWifi()
        }
    }

    /** 释放当前 BLE/Wi-Fi 资源，但保留 Android 系统配对关系。 */
    override fun close() {
        val release = {
            generation++
            active = false
            releaseResources()
        }
        if (platform.isMainThread()) release() else platform.post(release)
    }

    private fun connectWithWifiCredentialsOnMain(ssid: String, password: String, modelHint: String?) {
        beginOperation()
        if (!isSupported()) return fail(Failure.UNSUPPORTED)
        if (!platform.hasPermissions(cameraWifiPermissions(platform.sdkInt))) return fail(Failure.PERMISSION)
        if (!platform.isLocationEnabled()) return fail(Failure.LOCATION_OFF)
        if (!platform.isConnectivityAvailable()) return fail(Failure.WIFI)
        if (!CameraWifiQrCode.isValidSsid(ssid) || !CameraWifiQrCode.isValidPassphrase(password)) {
            fail(Failure.WIFI, "invalid QR Wi-Fi credentials")
            return
        }
        selectedId = "qr-wifi:$ssid"
        wifiCredentialsReady = true
        CameraDiagnostics.breadcrumb(
            stage = "qrWifiConnectStart",
            message = "Connecting to camera Wi-Fi from scanned QR credentials",
            context = mapOf("knownModel" to (modelHint?.let(SonyCameraModel::fromAdvertisement)?.name ?: SonyCameraModel.UNKNOWN.name)),
        )
        setStage(Stage.WIFI_STARTING)
        if (!active) return
        startBleTimeout(wifiStartingTimeoutMs)
        wifiCoordinator.waitForAccessPoint(ssid, password)
    }

    private fun scanOnMain() {
        beginOperation()
        if (!isSupported()) return fail(Failure.UNSUPPORTED)
        if (!platform.hasPermissions(cameraBluetoothPermissions(platform.sdkInt))) return fail(Failure.PERMISSION)
        if (!platform.isBluetoothPresent()) return fail(Failure.UNSUPPORTED)
        val bluetoothEnabled = try { platform.isBluetoothEnabled() } catch (_: SecurityException) {
            fail(Failure.PERMISSION)
            return
        }
        if (!bluetoothEnabled) return fail(Failure.BLUETOOTH_OFF)
        if (platform.sdkInt < Build.VERSION_CODES.S && !platform.isLocationEnabled()) return fail(Failure.LOCATION_OFF)
        devices.clear()
        deviceNames.clear()
        scanning = true
        setStage(Stage.SCANNING)
        emitCandidates()
        if (!active) return
        val current = generation
        try {
            val handle = platform.startBleScan(
                onEntry = { entry -> platform.post { handleScanResult(current, entry) } },
                onFailed = { errorCode ->
                    platform.post {
                        if (current == generation && active && scanning) fail(Failure.BLUETOOTH, "BLE scan failed errorCode=$errorCode")
                    }
                },
            ) ?: return fail(Failure.BLUETOOTH, "BluetoothLeScanner unavailable")
            scanHandle = handle
            CameraDiagnostics.breadcrumb(stage = "bleScanStart", message = "Started BLE scan for Sony cameras")
        } catch (_: SecurityException) {
            fail(Failure.PERMISSION, "startBleScan SecurityException")
            return
        }
        bleScanTimeout = Runnable {
            if (current != generation || !active || !scanning) return@Runnable
            scanning = false
            stopBleScan()
            if (devices.isEmpty()) fail(Failure.NOT_FOUND, "BLE scan timed out with 0 candidates")
        }.also { platform.postDelayed(it, SonyBleUuids.BLE_SCAN_TIMEOUT_MS) }
    }

    private fun connectOnMain(id: String) {
        beginOperation()
        if (!isSupported()) return fail(Failure.UNSUPPORTED)
        val sdk = platform.sdkInt
        if (!platform.hasPermissions(cameraBluetoothPermissions(sdk) + cameraWifiPermissions(sdk))) return fail(Failure.PERMISSION)
        if (!platform.isBluetoothPresent()) return fail(Failure.UNSUPPORTED)
        val bluetoothEnabled = try { platform.isBluetoothEnabled() } catch (_: SecurityException) {
            fail(Failure.PERMISSION)
            return
        }
        if (!bluetoothEnabled) return fail(Failure.BLUETOOTH_OFF)
        if (!platform.isLocationEnabled()) return fail(Failure.LOCATION_OFF)
        val selected = devices.entries.firstOrNull { it.key.equals(id, ignoreCase = true) }?.value
            ?: return fail(Failure.NOT_FOUND, "selected BLE candidate missing")
        scanning = false
        stopBleScan()
        bleCoordinator.connect(selected)
    }

    private fun handleScanResult(current: Long, entry: BleScanEntry) {
        if (current != generation || !active || !scanning || !entry.isSony) return
        if (devices.putIfAbsent(entry.id, entry) == null) {
            deviceNames[entry.id] = entry.name
            sonyCameraDebugLog("BLE candidate discovered (total=${devices.size})")
            CameraDiagnostics.breadcrumb(
                stage = "bleCandidateFound",
                message = "Discovered Sony BLE candidate",
                context = mapOf(
                    "candidateCount" to devices.size.toString(),
                    "knownModel" to SonyCameraModel.fromAdvertisement(entry.name).name,
                    "bonded" to entry.isBonded.toString(),
                ),
            )
            emitCandidates()
        }
    }

    private fun emitCandidates() {
        listener.onCandidates(devices.map { CameraCandidate(it.key, deviceNames[it.key] ?: it.value.name) })
    }

    private fun stopBleScan() {
        val currentScanner = scanHandle ?: return
        scanHandle = null
        try { currentScanner.close() } catch (_: SecurityException) { }
    }

    private fun beginOperation() {
        generation++
        active = false
        releaseResources()
        active = true
    }

    private fun isSupported(): Boolean = platform.sdkInt >= Build.VERSION_CODES.Q

    private fun setStage(value: Stage) {
        if (stage == value) return
        stage = value
        sonyCameraDebugLog("Stage -> $value")
        CameraDiagnostics.breadcrumb(stage = "stageChanged", message = "Camera connection stage changed", context = mapOf("stage" to value.name))
        listener.onStage(value)
    }

    private fun startBleTimeout(timeoutMs: Long = BLE_TIMEOUT_MS) {
        cancelBleTimeout()
        val current = generation
        bleTimeout = Runnable {
            if (current != generation || !active) return@Runnable
            when (stage) {
                Stage.PAIRING -> fail(Failure.PAIRING, "BLE pairing timeout")
                Stage.BLUETOOTH -> fail(Failure.BLUETOOTH, "BLE connection timeout")
                Stage.WIFI_STARTING -> fail(Failure.WIFI, "camera Wi-Fi start timeout")
                else -> Unit
            }
        }.also { platform.postDelayed(it, timeoutMs) }
    }

    private fun cancelBleTimeout() {
        bleTimeout?.let(platform::removeCallbacks)
        bleTimeout = null
    }

    private fun fail(reason: Failure, detail: String? = null) {
        if (!active) return
        val failedStage = stage
        sonyCameraDebugLog("Connection failed reason=$reason stage=$failedStage detail=$detail")
        CameraDiagnostics.failure(
            stage = "bleWifiConnection",
            reason = reason.name,
            detail = detail,
            context = mapOf("stage" to (failedStage?.name ?: "NONE")),
        )
        active = false
        releaseResources()
        listener.onFailure(reason)
    }

    private fun releaseResources() {
        scanning = false
        bleScanTimeout?.let(platform::removeCallbacks)
        bleScanTimeout = null
        stopBleScan()
        cancelBleTimeout()
        wifiCredentialsReady = false
        selectedId = null
        stage = null
        bleCoordinator.reset()
        wifiCoordinator.reset()
    }
}

@SuppressLint("MissingPermission")
private class AndroidCameraPlatform(private val appContext: Context) : SonyCameraConnection.Platform {
    private val main = Handler(Looper.getMainLooper())
    private val location = appContext.getSystemService(LocationManager::class.java)
    private val ble = AndroidBleClient(appContext, appContext.getSystemService(BluetoothManager::class.java))
    private val wifi = AndroidWifiClient(
        appContext = appContext,
        main = main,
        connectivity = appContext.getSystemService(ConnectivityManager::class.java),
        wifi = appContext.getSystemService(WifiManager::class.java),
        gatewayResolver = ::defaultIpv4Gateway,
    )

    override val sdkInt: Int get() = Build.VERSION.SDK_INT
    override fun isMainThread(): Boolean = Looper.myLooper() == Looper.getMainLooper()
    override fun post(action: Runnable) { main.post(action) }
    override fun postDelayed(action: Runnable, delayMs: Long) { main.postDelayed(action, delayMs) }
    override fun removeCallbacks(action: Runnable) { main.removeCallbacks(action) }
    override fun elapsedMicros(): Long = SystemClock.elapsedRealtimeNanos() / 1_000L
    override fun hasPermissions(permissions: List<String>): Boolean =
        permissions.all { appContext.checkSelfPermission(it) == PackageManager.PERMISSION_GRANTED }
    override fun isBluetoothPresent(): Boolean = ble.isBluetoothPresent()
    override fun isBluetoothEnabled(): Boolean = ble.isBluetoothEnabled()
    override fun isLocationEnabled(): Boolean =
        Build.VERSION.SDK_INT >= Build.VERSION_CODES.P && location?.isLocationEnabled == true
    override fun startBleScan(onEntry: (SonyCameraConnection.BleScanEntry) -> Unit, onFailed: (Int) -> Unit) =
        ble.startBleScan(onEntry, onFailed)
    override fun registerBondReceiver(onBondChanged: (String, Int) -> Unit) = ble.registerBondReceiver(onBondChanged)
    override fun isWifiAvailable(): Boolean = wifi.isWifiAvailable()
    override fun startWifiScan(): Boolean = wifi.startWifiScan()
    override fun wifiScanResults(): List<SonyCameraConnection.WifiApResult> = wifi.wifiScanResults()
    override fun registerWifiScanReceiver(onScanResults: (Boolean) -> Unit) = wifi.registerWifiScanReceiver(onScanResults)
    override fun isConnectivityAvailable(): Boolean = wifi.isConnectivityAvailable()
    override fun requestWifiNetwork(
        ssid: String,
        password: String,
        bssid: String?,
        callbacks: SonyCameraConnection.WifiNetworkCallbacks,
    ) = requestWifiNetwork(ssid, password, bssid, SonyCameraConnection.WifiSecurity.WPA2, callbacks)
    override fun requestWifiNetwork(
        ssid: String,
        password: String,
        bssid: String?,
        security: SonyCameraConnection.WifiSecurity,
        callbacks: SonyCameraConnection.WifiNetworkCallbacks,
    ) = wifi.requestWifiNetwork(ssid, password, bssid, security, callbacks)
    override fun registerManualWifiNetwork(callbacks: SonyCameraConnection.LegacyWifiCallbacks) =
        wifi.registerManualWifiNetwork(callbacks)
}
