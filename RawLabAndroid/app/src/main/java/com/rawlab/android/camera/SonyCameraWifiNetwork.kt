package com.rawlab.android.camera

import android.annotation.SuppressLint
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.net.ConnectivityManager
import android.net.LinkProperties
import android.net.MacAddress
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.net.wifi.WifiInfo
import android.net.wifi.WifiManager
import android.net.wifi.WifiNetworkSpecifier
import android.os.Build
import android.os.Handler
import android.os.SystemClock
import java.net.Inet4Address
import java.net.InetAddress
import java.util.LinkedHashMap
import java.util.Locale

private val SAE_CAPABILITY_REGEX = Regex("(^|[^A-Z0-9])SAE([^A-Z0-9]|$)")
private val PSK_CAPABILITY_REGEX = Regex("(^|[^A-Z0-9])PSK([^A-Z0-9]|$)")

internal fun advertisesWpa3Sae(capabilities: String?): Boolean {
    val upper = capabilities.orEmpty().uppercase(Locale.ROOT)
    return SAE_CAPABILITY_REGEX.containsMatchIn(upper)
}

internal fun selectWifiSecurity(capabilities: String?): SonyCameraConnection.WifiSecurity {
    val upper = capabilities.orEmpty().uppercase(Locale.ROOT)
    val hasSae = SAE_CAPABILITY_REGEX.containsMatchIn(upper)
    val hasPsk = PSK_CAPABILITY_REGEX.containsMatchIn(upper)
    return if (hasSae && !hasPsk) {
        SonyCameraConnection.WifiSecurity.WPA3
    } else {
        SonyCameraConnection.WifiSecurity.WPA2
    }
}

internal data class Ipv4RouteCandidate(
    val isDefaultRoute: Boolean,
    val hasGateway: Boolean,
    val gateway: Inet4Address?,
    val destinationPrefixLength: Int,
)

internal data class Ipv4LinkCandidate(
    val address: Inet4Address,
    val prefixLength: Int,
)

internal fun resolveCameraIpv4Gateway(
    routes: List<Ipv4RouteCandidate>,
    dhcpServerAddress: Inet4Address?,
    linkAddresses: List<Ipv4LinkCandidate>,
    dnsServers: List<Inet4Address>,
): Inet4Address? {
    val ownInts = linkAddresses.mapTo(HashSet()) { ipv4ToInt(it.address) }
    routes.asSequence()
        .filter { it.isDefaultRoute }
        .mapNotNull { it.gateway }
        .firstOrNull { isUsableIpv4Gateway(it, ownInts, requirePrivate = false) }
        ?.let { return it }

    dhcpServerAddress
        ?.takeIf { isUsableIpv4Gateway(it, ownInts, requirePrivate = false) }
        ?.let { return it }

    routes.asSequence()
        .filter { !it.isDefaultRoute && (it.hasGateway || it.gateway != null) }
        .sortedBy { it.destinationPrefixLength }
        .mapNotNull { it.gateway }
        .firstOrNull { isUsableIpv4Gateway(it, ownInts, requirePrivate = true) }
        ?.let { return it }

    dnsServers.asSequence()
        .firstOrNull { dns ->
            isUsableIpv4Gateway(dns, ownInts, requirePrivate = true) &&
                linkAddresses.any { link -> sameIpv4Subnet(dns, link.address, link.prefixLength) }
        }
        ?.let { return it }

    for (link in linkAddresses) {
        if (!link.address.isSiteLocalAddress || link.prefixLength !in 16..30) continue
        val ownInt = ipv4ToInt(link.address)
        val mask = (-1L shl (32 - link.prefixLength)).toInt()
        val firstHostInt = (ownInt and mask) or 1
        if (firstHostInt != ownInt && firstHostInt !in ownInts) {
            return intToIpv4(firstHostInt)
        }
    }
    return null
}

private fun isUsableIpv4Gateway(
    candidate: Inet4Address?,
    ownInts: Set<Int>,
    requirePrivate: Boolean,
): Boolean {
    candidate ?: return false
    if (candidate.isAnyLocalAddress || candidate.isLoopbackAddress || candidate.isMulticastAddress) return false
    if (ipv4ToInt(candidate) in ownInts) return false
    if (requirePrivate) {
        val host = candidate.hostAddress ?: return false
        return SonySessionNative.nativeSshIsPermittedHostIpv4(host, allowLoopback = false)
    }
    return true
}

private fun sameIpv4Subnet(a: Inet4Address, b: Inet4Address, prefixLength: Int): Boolean {
    if (prefixLength <= 0) return true
    if (prefixLength >= 32) return ipv4ToInt(a) == ipv4ToInt(b)
    val mask = (-1L shl (32 - prefixLength)).toInt()
    return (ipv4ToInt(a) and mask) == (ipv4ToInt(b) and mask)
}

private fun ipv4ToInt(address: Inet4Address): Int {
    val bytes = address.address
    return ((bytes[0].toInt() and 0xFF) shl 24) or
        ((bytes[1].toInt() and 0xFF) shl 16) or
        ((bytes[2].toInt() and 0xFF) shl 8) or
        (bytes[3].toInt() and 0xFF)
}

private fun intToIpv4(value: Int): Inet4Address {
    val bytes = byteArrayOf(
        ((value ushr 24) and 0xFF).toByte(),
        ((value ushr 16) and 0xFF).toByte(),
        ((value ushr 8) and 0xFF).toByte(),
        (value and 0xFF).toByte(),
    )
    return InetAddress.getByAddress(bytes) as Inet4Address
}

@SuppressLint("MissingPermission")
internal class AndroidWifiClient(
    private val appContext: Context,
    private val main: Handler,
    private val connectivity: ConnectivityManager?,
    private val wifi: WifiManager?,
    private val gatewayResolver: (LinkProperties?) -> Inet4Address?,
) {
    fun isWifiAvailable(): Boolean = wifi != null
    fun isConnectivityAvailable(): Boolean = connectivity != null

    @Suppress("DEPRECATION")
    fun startWifiScan(): Boolean = wifi?.startScan() == true

    @Suppress("DEPRECATION")
    fun wifiScanResults(): List<SonyCameraConnection.WifiApResult> =
        wifi?.scanResults.orEmpty().map {
            SonyCameraConnection.WifiApResult(it.SSID, it.BSSID, it.timestamp, it.capabilities.orEmpty())
        }

    fun registerWifiScanReceiver(onScanResults: (updated: Boolean) -> Unit): SonyCameraConnection.Handle {
        val receiver = object : BroadcastReceiver() {
            override fun onReceive(context: Context, intent: Intent) {
                if (intent.action == WifiManager.SCAN_RESULTS_AVAILABLE_ACTION) {
                    onScanResults(intent.getBooleanExtra(WifiManager.EXTRA_RESULTS_UPDATED, true))
                }
            }
        }
        val filter = IntentFilter(WifiManager.SCAN_RESULTS_AVAILABLE_ACTION)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            appContext.registerReceiver(receiver, filter, Context.RECEIVER_EXPORTED)
        } else {
            @Suppress("DEPRECATION")
            appContext.registerReceiver(receiver, filter)
        }
        return object : SonyCameraConnection.Handle {
            override fun close() { appContext.unregisterReceiver(receiver) }
        }
    }

    fun requestWifiNetwork(
        ssid: String,
        password: String,
        bssid: String?,
        security: SonyCameraConnection.WifiSecurity,
        callbacks: SonyCameraConnection.WifiNetworkCallbacks,
    ): SonyCameraConnection.Handle {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) {
            throw UnsupportedOperationException("WifiNetworkSpecifier requires Android 10+")
        }
        val manager = checkNotNull(connectivity)
        val specifier = WifiNetworkSpecifier.Builder()
            .setSsid(ssid)
            .apply {
                if (!bssid.isNullOrBlank()) setBssid(MacAddress.fromString(bssid))
                when (security) {
                    SonyCameraConnection.WifiSecurity.WPA3 -> setWpa3Passphrase(password)
                    SonyCameraConnection.WifiSecurity.WPA2 -> setWpa2Passphrase(password)
                }
            }
            .build()
        val request = NetworkRequest.Builder()
            .addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
            .removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
            .setNetworkSpecifier(specifier)
            .build()
        val callback = object : ConnectivityManager.NetworkCallback() {
            override fun onAvailable(network: Network) = callbacks.onAvailable(network, manager.getLinkProperties(network))
            override fun onLinkPropertiesChanged(network: Network, properties: LinkProperties) =
                callbacks.onLinkPropertiesChanged(network, properties)
            override fun onUnavailable() = callbacks.onUnavailable()
            override fun onLost(network: Network) = callbacks.onLost(network)
        }
        manager.requestNetwork(request, callback)
        return object : SonyCameraConnection.Handle {
            override fun close() { manager.unregisterNetworkCallback(callback) }
        }
    }

    fun registerManualWifiNetwork(
        callbacks: SonyCameraConnection.LegacyWifiCallbacks,
    ): SonyCameraConnection.Handle {
        val manager = checkNotNull(connectivity)
        val selector = ManualWifiSelector()
        val networkStates = LinkedHashMap<String, Pair<Network, LinkProperties>>()
        var evalRunnable: Runnable? = null
        var closed = false

        fun cancelPendingEval() {
            evalRunnable?.let(main::removeCallbacks)
            evalRunnable = null
        }

        fun evaluate() {
            if (closed) return
            cancelPendingEval()
            val nowMs = SystemClock.elapsedRealtime()
            val selected = selector.pollSelected(nowMs)
            if (selected != null) {
                val (observation, identity) = selected
                val pair = networkStates[observation.networkKey] ?: return
                callbacks.onLegacyNetworkReady(pair.first, identity, pair.second)
                return
            }
            val delayMs = selector.nextEvaluationDelayMs(nowMs) ?: return
            val runnable = Runnable { evaluate() }
            evalRunnable = runnable
            main.postDelayed(runnable, delayMs)
        }

        val callback = createManualWifiCallback(
            isClosed = { closed },
            onInspect = { key, network, properties, observation ->
                networkStates[key] = network to properties
                selector.update(observation, nowMs = SystemClock.elapsedRealtime())
                evaluate()
            },
            onNetworkLost = { network ->
                val key = network.toString()
                networkStates.remove(key)
                selector.remove(key)
                callbacks.onLost(network)
                evaluate()
            },
        )
        manager.registerNetworkCallback(
            NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
                .removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET).build(),
            callback,
        )
        return object : SonyCameraConnection.Handle {
            override fun close() {
                main.post {
                    closed = true
                    cancelPendingEval()
                    networkStates.clear()
                }
                manager.unregisterNetworkCallback(callback)
            }
        }
    }

    private fun createManualWifiCallback(
        isClosed: () -> Boolean,
        onInspect: (String, Network, LinkProperties, ManualWifiObservation) -> Unit,
        onNetworkLost: (Network) -> Unit,
    ): ConnectivityManager.NetworkCallback {
        class ManualWifiCallback : ConnectivityManager.NetworkCallback {
            constructor() : super()
            @androidx.annotation.RequiresApi(Build.VERSION_CODES.S)
            constructor(flags: Int) : super(flags)

            private val capabilitiesByNetwork = mutableMapOf<Network, NetworkCapabilities>()
            private val propertiesByNetwork = mutableMapOf<Network, LinkProperties>()

            @Suppress("DEPRECATION")
            private fun inspect(network: Network) {
                if (Build.VERSION.SDK_INT < 29 || isClosed()) return
                val capabilities = capabilitiesByNetwork[network] ?: return
                val properties = propertiesByNetwork[network] ?: return
                if (!capabilities.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)) return
                val info = capabilities.transportInfo as? WifiInfo
                var ssid = info?.ssid
                var bssid = info?.bssid
                // 旧系统没有位置回调标志；仅当回调无 SSID/BSSID 且为 Android 11 及以下时参考连接信息。
                if (ssid.isNullOrBlank() && bssid.isNullOrBlank() && Build.VERSION.SDK_INT < Build.VERSION_CODES.S) {
                    val legacy = wifi?.connectionInfo
                    ssid = legacy?.ssid
                    bssid = legacy?.bssid
                }
                val gateway = gatewayResolver(properties)
                val validated = capabilities.hasCapability(NetworkCapabilities.NET_CAPABILITY_VALIDATED)
                val key = network.toString()
                sonyCameraDebugLog(
                    "ManualWifiCallback.inspect key=$key validated=$validated " +
                        "hasGateway=${gateway != null} strictId=${SonyCameraModel.networkIdentity(ssid, bssid) != null}",
                )
                onInspect(key, network, properties, ManualWifiObservation(key, ssid, bssid, gateway, validated))
            }

            override fun onCapabilitiesChanged(network: Network, capabilities: NetworkCapabilities) {
                main.post { capabilitiesByNetwork[network] = capabilities; inspect(network) }
            }

            override fun onLinkPropertiesChanged(network: Network, properties: LinkProperties) {
                main.post { propertiesByNetwork[network] = properties; inspect(network) }
            }

            override fun onLost(network: Network) {
                main.post {
                    capabilitiesByNetwork.remove(network)
                    propertiesByNetwork.remove(network)
                    onNetworkLost(network)
                }
            }
        }
        return if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            ManualWifiCallback(ConnectivityManager.NetworkCallback.FLAG_INCLUDE_LOCATION_INFO)
        } else {
            ManualWifiCallback()
        }
    }
}

internal class SonyWifiNetworkCoordinator(
    private val platform: SonyCameraConnection.Platform,
    private val wifiRequestTimeoutMs: Long,
    private val wifiScanFallbackMs: Long,
    private val manualWifiTimeoutMs: Long,
    private val bridge: Bridge,
) {
    internal interface Bridge {
        val active: Boolean
        val generation: Long
        val stage: SonyCameraConnection.Stage?
        val selectedId: String?
        fun setSelectedId(id: String)
        fun setStage(value: SonyCameraConnection.Stage)
        fun cancelBleTimeout()
        fun closeGatt()
        fun fail(reason: SonyCameraConnection.Failure, detail: String? = null)
        fun onNetworkConnected(network: Network, gateway: InetAddress, cameraId: String)
    }

    private companion object {
        const val WIFI_FRESHNESS_US = 2_000_000L
    }

    private var scanStartedMicros = 0L
    private var pendingSSID: String? = null
    private var pendingPassword: String? = null
    private var activeWifiCapabilities = ""
    private var activeWifiSecurity = SonyCameraConnection.WifiSecurity.WPA2
    private var retriedWpa3 = false
    private var networkHandle: SonyCameraConnection.Handle? = null
    private var cameraNetwork: Network? = null
    private var cameraAddress: InetAddress? = null
    private var wifiReceiverHandle: SonyCameraConnection.Handle? = null
    private var wifiScanTimeout: Runnable? = null
    private var wifiRequestTimeout: Runnable? = null

    fun useLegacyWifi() {
        val current = bridge.generation
        lateinit var handle: SonyCameraConnection.Handle
        val callbacks = object : SonyCameraConnection.LegacyWifiCallbacks {
            override fun onLegacyNetworkReady(network: Network, identity: String, properties: LinkProperties) {
                platform.post {
                    if (!isCurrentNetwork(current, handle) || cameraNetwork != null) return@post
                    bridge.setSelectedId(identity)
                    inspectNetwork(network, properties, handle)
                }
            }

            override fun onLost(network: Network) {
                platform.post {
                    if (isCurrentNetwork(current, handle) && network == cameraNetwork) {
                        bridge.fail(SonyCameraConnection.Failure.DISCONNECTED)
                    }
                }
            }
        }
        bridge.setStage(SonyCameraConnection.Stage.MANUAL_WIFI)
        try {
            handle = platform.registerManualWifiNetwork(callbacks)
            networkHandle = handle
            sonyCameraDebugLog("Manual Wi-Fi registered")
            CameraDiagnostics.breadcrumb(stage = "manualWifiStart", message = "Listening for manually connected camera Wi-Fi")
        } catch (_: SecurityException) {
            bridge.fail(SonyCameraConnection.Failure.PERMISSION, "registerManualWifiNetwork SecurityException")
            return
        }
        if (bridge.active && bridge.stage == SonyCameraConnection.Stage.MANUAL_WIFI &&
            cameraNetwork == null && networkHandle === handle
        ) {
            val timeoutGeneration = bridge.generation
            wifiRequestTimeout = Runnable {
                if (timeoutGeneration == bridge.generation && bridge.active &&
                    bridge.stage == SonyCameraConnection.Stage.MANUAL_WIFI && cameraNetwork == null
                ) {
                    sonyCameraDebugLog("Manual Wi-Fi timed out waiting for camera network")
                    bridge.fail(SonyCameraConnection.Failure.WIFI, "manual Wi-Fi timeout")
                }
            }.also { platform.postDelayed(it, manualWifiTimeoutMs) }
        }
    }

    fun waitForAccessPoint(name: String, password: String) {
        if (!bridge.active) return
        pendingPassword = password
        bridge.cancelBleTimeout()
        bridge.closeGatt()
        scanStartedMicros = platform.elapsedMicros()
        pendingSSID = name
        val wifiAvailable = platform.isWifiAvailable()
        sonyCameraDebugLog("Waiting for AP broadcast (wifiAvailable=$wifiAvailable)")
        if (!wifiAvailable) {
            requestWiFi(name, password, bssid = null)
            return
        }
        findFreshAccessPoint()
        if (!bridge.active || pendingSSID == null) return
        if (!registerWifiReceiver() || !bridge.active) return
        val scanStarted = try { platform.startWifiScan() } catch (_: SecurityException) {
            bridge.fail(SonyCameraConnection.Failure.PERMISSION)
            return
        }
        sonyCameraDebugLog("startWifiScan returned $scanStarted")
        findFreshAccessPoint()
        if (!bridge.active || pendingSSID == null) return
        if (!scanStarted) {
            fallbackToSsidOnlyWifi()
            return
        }
        val current = bridge.generation
        wifiScanTimeout = Runnable {
            if (current == bridge.generation && bridge.active && pendingSSID != null) {
                fallbackToSsidOnlyWifi()
            }
        }.also { platform.postDelayed(it, wifiScanFallbackMs) }
    }

    fun reset() {
        cancelWifiScanTimeout()
        cancelWifiRequestTimeout()
        unregisterWifiReceiver()
        pendingSSID = null
        pendingPassword = null
        activeWifiCapabilities = ""
        activeWifiSecurity = SonyCameraConnection.WifiSecurity.WPA2
        retriedWpa3 = false
        cameraNetwork = null
        cameraAddress = null
        val handle = networkHandle
        networkHandle = null
        if (handle != null) {
            try { handle.close() } catch (_: Exception) { }
        }
    }

    private fun fallbackToSsidOnlyWifi() {
        val ssid = pendingSSID ?: return
        val password = pendingPassword ?: return bridge.fail(SonyCameraConnection.Failure.WIFI)
        val cachedCaps = findMatchingApCapabilities(ssid)
        val security = selectWifiSecurity(cachedCaps)
        sonyCameraDebugLog("Wi-Fi scan unavailable/timed out; requesting WifiNetworkSpecifier by SSID only security=$security")
        requestWiFi(ssid, password, bssid = null, security = security, capabilities = cachedCaps)
    }

    private fun findMatchingApCapabilities(ssid: String): String {
        val results = try { platform.wifiScanResults() } catch (_: SecurityException) { return "" }
        return results.asSequence().filter { it.ssid == ssid && it.capabilities.isNotBlank() }
            .maxByOrNull { it.timestampMicros }?.capabilities.orEmpty()
    }

    private fun findFreshAccessPoint() {
        val name = pendingSSID ?: return
        if (!bridge.active || bridge.generation <= 0L || !platform.isWifiAvailable()) return
        val results = try { platform.wifiScanResults() } catch (_: SecurityException) {
            bridge.fail(SonyCameraConnection.Failure.PERMISSION)
            return
        }
        for (result in results) {
            val bssid = result.bssid ?: continue
            if (result.ssid == name && result.timestampMicros >= scanStartedMicros - WIFI_FRESHNESS_US) {
                if (bridge.selectedId.isNullOrBlank()) {
                    SonyCameraModel.networkIdentity(name, bssid)?.let(bridge::setSelectedId)
                }
                val security = selectWifiSecurity(result.capabilities)
                sonyCameraDebugLog("Found fresh cached AP; requesting WifiNetworkSpecifier (withBssid=true, security=$security)")
                requestWiFi(
                    name = name,
                    password = pendingPassword ?: return bridge.fail(SonyCameraConnection.Failure.WIFI),
                    bssid = bssid,
                    security = security,
                    capabilities = result.capabilities,
                )
                return
            }
        }
    }

    private fun requestWiFi(
        name: String,
        password: String,
        bssid: String?,
        security: SonyCameraConnection.WifiSecurity = SonyCameraConnection.WifiSecurity.WPA2,
        capabilities: String = "",
        isRetry: Boolean = false,
    ) {
        if (platform.sdkInt < Build.VERSION_CODES.Q) return bridge.fail(SonyCameraConnection.Failure.UNSUPPORTED)
        unregisterWifiReceiver()
        pendingSSID = null
        pendingPassword = null
        cancelWifiScanTimeout()
        activeWifiCapabilities = capabilities
        activeWifiSecurity = security
        if (!isRetry) retriedWpa3 = false
        if (!platform.isConnectivityAvailable()) return bridge.fail(SonyCameraConnection.Failure.WIFI)
        val current = bridge.generation
        lateinit var handle: SonyCameraConnection.Handle
        val callbacks = createWifiCallbacks(current, name, password, bssid) { handle }
        bridge.setStage(SonyCameraConnection.Stage.WIFI_CONFIRMATION)
        if (!bridge.active) return
        sonyCameraDebugLog("Requesting WifiNetworkSpecifier (withBssid=${!bssid.isNullOrBlank()}, security=$security)")
        CameraDiagnostics.breadcrumb(
            stage = "wifiRequest",
            message = "Requesting camera Wi-Fi network",
            context = mapOf("withBssid" to (!bssid.isNullOrBlank()).toString(), "security" to security.name, "isRetry" to isRetry.toString()),
        )
        try {
            handle = platform.requestWifiNetwork(name, password, bssid, security, callbacks)
            networkHandle = handle
        } catch (_: SecurityException) {
            bridge.fail(SonyCameraConnection.Failure.PERMISSION, "requestWifiNetwork SecurityException")
            return
        } catch (_: IllegalArgumentException) {
            bridge.fail(SonyCameraConnection.Failure.WIFI, "requestWifiNetwork IllegalArgumentException")
            return
        }
        scheduleWifiRequestTimeout(handle)
    }

    private fun createWifiCallbacks(
        current: Long,
        name: String,
        password: String,
        bssid: String?,
        handleRef: () -> SonyCameraConnection.Handle,
    ) = object : SonyCameraConnection.WifiNetworkCallbacks {
        override fun onAvailable(network: Network, properties: LinkProperties?) {
            platform.post {
                val handle = handleRef()
                if (!isCurrentNetwork(current, handle)) return@post
                sonyCameraDebugLog("WifiNetworkCallbacks.onAvailable hasProps=${properties != null}")
                inspectNetwork(network, properties, handle)
            }
        }

        override fun onLinkPropertiesChanged(network: Network, properties: LinkProperties) {
            platform.post {
                val handle = handleRef()
                if (!isCurrentNetwork(current, handle)) return@post
                sonyCameraDebugLog("WifiNetworkCallbacks.onLinkPropertiesChanged")
                inspectNetwork(network, properties, handle)
            }
        }

        override fun onUnavailable() {
            platform.post {
                val handle = handleRef()
                if (isCurrentNetwork(current, handle)) handleWifiUnavailable(name, password, bssid, handle)
            }
        }

        override fun onLost(network: Network) {
            platform.post {
                if (isCurrentNetwork(current, handleRef())) {
                    sonyCameraDebugLog("WifiNetworkCallbacks.onLost")
                    bridge.fail(SonyCameraConnection.Failure.DISCONNECTED, "camera Wi-Fi network lost")
                }
            }
        }
    }

    private fun handleWifiUnavailable(name: String, password: String, bssid: String?, handle: SonyCameraConnection.Handle) {
        val latestCaps = activeWifiCapabilities.ifBlank { findMatchingApCapabilities(name) }
        val shouldRetryWpa3 = activeWifiSecurity == SonyCameraConnection.WifiSecurity.WPA2 &&
            !retriedWpa3 && (latestCaps.isBlank() || advertisesWpa3Sae(latestCaps))
        if (shouldRetryWpa3) {
            sonyCameraDebugLog("WifiNetworkCallbacks.onUnavailable under WPA2 (capsBlank=${latestCaps.isBlank()}); retrying with WPA3")
            CameraDiagnostics.breadcrumb(
                stage = "wifiRetryWpa3",
                message = "Camera Wi-Fi unavailable under WPA2; retrying with WPA3",
                level = "warn",
                context = mapOf("capsBlank" to latestCaps.isBlank().toString()),
            )
            retriedWpa3 = true
            networkHandle = null
            cancelWifiRequestTimeout()
            runCatching { handle.close() }
            requestWiFi(name, password, bssid, SonyCameraConnection.WifiSecurity.WPA3, latestCaps, isRetry = true)
            return
        }
        sonyCameraDebugLog("WifiNetworkCallbacks.onUnavailable")
        bridge.fail(SonyCameraConnection.Failure.WIFI, "WifiNetworkSpecifier onUnavailable security=$activeWifiSecurity retriedWpa3=$retriedWpa3")
    }

    private fun scheduleWifiRequestTimeout(handle: SonyCameraConnection.Handle) {
        if (bridge.active && bridge.stage == SonyCameraConnection.Stage.WIFI_CONFIRMATION &&
            cameraNetwork == null && networkHandle === handle
        ) {
            val timeoutGeneration = bridge.generation
            wifiRequestTimeout = Runnable {
                if (timeoutGeneration == bridge.generation && bridge.active &&
                    bridge.stage == SonyCameraConnection.Stage.WIFI_CONFIRMATION && cameraNetwork == null
                ) {
                    sonyCameraDebugLog("WifiNetworkSpecifier request timed out")
                    bridge.fail(SonyCameraConnection.Failure.WIFI, "WifiNetworkSpecifier request timed out")
                }
            }.also { platform.postDelayed(it, wifiRequestTimeoutMs) }
        }
    }

    private fun isCurrentNetwork(current: Long, handle: SonyCameraConnection.Handle): Boolean =
        bridge.active && current == bridge.generation && networkHandle === handle

    private fun inspectNetwork(network: Network, properties: LinkProperties?, handle: SonyCameraConnection.Handle) {
        if (networkHandle !== handle || cameraNetwork != null) return
        val gateway = platform.defaultIpv4Gateway(properties)
        sonyCameraDebugLog("inspectNetwork hasGateway=${gateway != null}")
        CameraDiagnostics.breadcrumb(
            stage = "networkInspect",
            message = "Inspected camera Wi-Fi network properties",
            context = mapOf("hasGateway" to (gateway != null).toString(), "stage" to (bridge.stage?.name ?: "NONE")),
        )
        gateway ?: return
        cameraNetwork = network
        cameraAddress = gateway
        bridge.cancelBleTimeout()
        cancelWifiRequestTimeout()
        val cameraId = bridge.selectedId ?: return
        bridge.setStage(SonyCameraConnection.Stage.NETWORK)
        if (!bridge.active) return
        bridge.onNetworkConnected(network, gateway, cameraId)
    }

    private fun registerWifiReceiver(): Boolean {
        if (wifiReceiverHandle != null) return true
        val expectedGeneration = bridge.generation
        return try {
            wifiReceiverHandle = platform.registerWifiScanReceiver { updated ->
                if (expectedGeneration != bridge.generation || !bridge.active || pendingSSID == null) return@registerWifiScanReceiver
                sonyCameraDebugLog("Wi-Fi scan broadcast updated=$updated")
                findFreshAccessPoint()
                if (bridge.active && pendingSSID != null && (!updated || bridge.selectedId?.startsWith("qr-wifi:") == true)) {
                    fallbackToSsidOnlyWifi()
                }
            }
            true
        } catch (_: Exception) {
            bridge.fail(SonyCameraConnection.Failure.WIFI)
            false
        }
    }

    private fun unregisterWifiReceiver() {
        val handle = wifiReceiverHandle ?: return
        wifiReceiverHandle = null
        try { handle.close() } catch (_: Exception) { }
    }

    private fun cancelWifiScanTimeout() {
        wifiScanTimeout?.let(platform::removeCallbacks)
        wifiScanTimeout = null
    }

    private fun cancelWifiRequestTimeout() {
        wifiRequestTimeout?.let(platform::removeCallbacks)
        wifiRequestTimeout = null
    }
}
