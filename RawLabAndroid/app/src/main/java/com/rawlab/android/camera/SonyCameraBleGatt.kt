package com.rawlab.android.camera

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.BluetoothStatusCodes
import android.bluetooth.le.BluetoothLeScanner
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanRecord
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.os.Build
import android.util.Log
import com.rawlab.android.BuildConfig
import com.rawlab.android.camera.protocol.SonyWifiCredentials
import java.util.LinkedHashMap
import java.util.Locale
import java.util.UUID

internal object SonyBleUuids {
    const val SONY_MANUFACTURER_ID = 0x012d
    const val SONY_CAMERA_LABEL = "Sony camera"
    const val BLE_MTU = 158
    const val BLE_SCAN_TIMEOUT_MS = 25 * 1000L
    const val MAX_GATT_CONNECT_ATTEMPTS = 3
    const val GATT_RETRY_BASE_DELAY_MS = 400L

    val SSID_READ_BACKOFF_MS = longArrayOf(
        500L, 500L, 1_000L, 1_500L, 2_000L, 2_500L,
        3_000L, 3_000L, 3_000L, 3_000L, 3_000L, 3_000L,
    )
    val MAX_SSID_READ_ATTEMPTS = SSID_READ_BACKOFF_MS.size

    fun ssidReadDelayMs(completedAttempts: Int): Long =
        SSID_READ_BACKOFF_MS[completedAttempts.coerceIn(0, SSID_READ_BACKOFF_MS.lastIndex)]

    val CONTROL_SERVICE: UUID = UUID.fromString("8000cc00-cc00-ffff-ffff-ffffffffffff")
    val PAIRING_SERVICE: UUID = UUID.fromString("8000ee00-ee00-ffff-ffff-ffffffffffff")

    private fun sonyCharacteristic(suffix: String): UUID =
        UUID.fromString("0000${suffix.lowercase()}-0000-1000-8000-00805f9b34fb")

    val SSID_CHARACTERISTIC: UUID = sonyCharacteristic("cc06")
    val PASSWORD_CHARACTERISTIC: UUID = sonyCharacteristic("cc07")
    val WIFI_ON_CHARACTERISTIC: UUID = sonyCharacteristic("cc08")
    val PAIRING_INIT_CHARACTERISTIC: UUID = sonyCharacteristic("ee01")

    fun shortUuid(uuid: UUID): String = uuid.toString().substring(4, 8)
}

private val SONY_CAMERA_BLE_NAME_PREFIXES = listOf("ILCE-", "ILME-", "ZV-", "DSC-", "SLT-", "NEX-")

internal fun isSonyCameraBleName(name: String?): Boolean {
    val trimmed = name?.trim()?.takeIf { it.isNotEmpty() } ?: return false
    if (SonyCameraModel.fromAdvertisement(trimmed) != SonyCameraModel.UNKNOWN) return true
    val upper = trimmed.uppercase(Locale.ROOT)
    return SONY_CAMERA_BLE_NAME_PREFIXES.any { prefix -> upper.startsWith(prefix) }
}

internal fun sonyCameraDebugLog(message: String) {
    if (BuildConfig.DEBUG) {
        runCatching { Log.d("RawLabCamera", message) }
    }
}

@SuppressLint("MissingPermission")
internal class AndroidGattHandle(private val source: BluetoothGatt) : SonyCameraConnection.GattHandle {
    override val address: String? get() = source.device.address
    override fun requestMtu(mtu: Int): Boolean = source.requestMtu(mtu)
    override fun discoverServices(): Boolean = source.discoverServices()

    private fun characteristic(serviceUuid: UUID, characteristicUuid: UUID): BluetoothGattCharacteristic? =
        source.getService(serviceUuid)?.getCharacteristic(characteristicUuid)

    override fun hasRequiredCharacteristics(): Boolean {
        val command = characteristic(SonyBleUuids.CONTROL_SERVICE, SonyBleUuids.WIFI_ON_CHARACTERISTIC)
        val ssid = characteristic(SonyBleUuids.CONTROL_SERVICE, SonyBleUuids.SSID_CHARACTERISTIC)
        val password = characteristic(SonyBleUuids.CONTROL_SERVICE, SonyBleUuids.PASSWORD_CHARACTERISTIC)
        val pairing = characteristic(SonyBleUuids.PAIRING_SERVICE, SonyBleUuids.PAIRING_INIT_CHARACTERISTIC)
        return command != null && ssid != null && password != null && pairing != null &&
            command.properties and BluetoothGattCharacteristic.PROPERTY_WRITE != 0 &&
            pairing.properties and BluetoothGattCharacteristic.PROPERTY_WRITE != 0 &&
            ssid.properties and BluetoothGattCharacteristic.PROPERTY_READ != 0 &&
            password.properties and BluetoothGattCharacteristic.PROPERTY_READ != 0
    }

    override fun hasWifiOnCharacteristic(): Boolean =
        characteristic(SonyBleUuids.CONTROL_SERVICE, SonyBleUuids.WIFI_ON_CHARACTERISTIC) != null

    private fun propertiesLabel(properties: Int): String = buildString {
        if (properties and BluetoothGattCharacteristic.PROPERTY_READ != 0) append('R')
        if (properties and BluetoothGattCharacteristic.PROPERTY_WRITE != 0) append('W')
        if (properties and BluetoothGattCharacteristic.PROPERTY_WRITE_NO_RESPONSE != 0) append('w')
        if (properties and BluetoothGattCharacteristic.PROPERTY_NOTIFY != 0) append('N')
        if (properties and BluetoothGattCharacteristic.PROPERTY_INDICATE != 0) append('I')
    }

    override fun sonyServiceSummary(): String {
        val sonyServices = source.services.orEmpty().filter {
            it.uuid.toString().lowercase(Locale.ROOT).startsWith("8000")
        }
        if (sonyServices.isEmpty()) return "none"
        return sonyServices.joinToString(",") { service ->
            val prefix = service.uuid.toString().substring(0, 8).lowercase(Locale.ROOT)
            val chars = service.characteristics.orEmpty().joinToString(",") { item ->
                val flags = propertiesLabel(item.properties)
                if (flags.isEmpty()) SonyBleUuids.shortUuid(item.uuid) else "${SonyBleUuids.shortUuid(item.uuid)}($flags)"
            }
            "$prefix:[$chars]"
        }
    }

    @Suppress("DEPRECATION")
    private fun writeDefault(item: BluetoothGattCharacteristic, value: ByteArray): Boolean {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            return source.writeCharacteristic(
                item,
                value,
                BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT,
            ) == BluetoothStatusCodes.SUCCESS
        }
        item.writeType = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
        item.value = value
        return source.writeCharacteristic(item)
    }

    override fun writePairingInit(): Boolean {
        val pairing = characteristic(SonyBleUuids.PAIRING_SERVICE, SonyBleUuids.PAIRING_INIT_CHARACTERISTIC) ?: return false
        return writeDefault(pairing, byteArrayOf(6, 8, 1, 0, 0, 0, 0))
    }

    override fun writeWifiOn(): Boolean {
        val command = characteristic(SonyBleUuids.CONTROL_SERVICE, SonyBleUuids.WIFI_ON_CHARACTERISTIC) ?: return false
        return writeDefault(command, byteArrayOf(1))
    }

    override fun readSsid(): Boolean {
        val c = characteristic(SonyBleUuids.CONTROL_SERVICE, SonyBleUuids.SSID_CHARACTERISTIC) ?: return false
        return source.readCharacteristic(c)
    }

    override fun readPassword(): Boolean {
        val c = characteristic(SonyBleUuids.CONTROL_SERVICE, SonyBleUuids.PASSWORD_CHARACTERISTIC) ?: return false
        return source.readCharacteristic(c)
    }

    override fun disconnect() = source.disconnect()
    override fun close() = source.close()
}

@SuppressLint("MissingPermission")
internal class AndroidBleClient(
    private val appContext: Context,
    private val bluetoothManager: BluetoothManager?,
) {
    fun isBluetoothPresent(): Boolean = bluetoothManager?.adapter != null
    fun isBluetoothEnabled(): Boolean = bluetoothManager?.adapter?.isEnabled == true

    fun startBleScan(
        onEntry: (SonyCameraConnection.BleScanEntry) -> Unit,
        onFailed: (Int) -> Unit,
    ): SonyCameraConnection.Handle? {
        val scanner: BluetoothLeScanner = bluetoothManager?.adapter?.bluetoothLeScanner ?: return null
        val callback = object : ScanCallback() {
            override fun onScanResult(callbackType: Int, result: ScanResult) {
                toBleEntry(result)?.let(onEntry)
            }
            override fun onBatchScanResults(results: MutableList<ScanResult>) {
                results.forEach { toBleEntry(it)?.let(onEntry) }
            }
            override fun onScanFailed(errorCode: Int) {
                sonyCameraDebugLog("BLE scan failed errorCode=$errorCode")
                onFailed(errorCode)
            }
        }
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        scanner.startScan(null, settings, callback)
        sonyCameraDebugLog("BLE scan started (LOW_LATENCY)")
        connectedSonyEntries().forEach(onEntry)
        return object : SonyCameraConnection.Handle {
            override fun close() { scanner.stopScan(callback) }
        }
    }

    private fun connectedSonyEntries(): List<SonyCameraConnection.BleScanEntry> {
        val manager = bluetoothManager ?: return emptyList()
        val connected = LinkedHashMap<String, BluetoothDevice>()
        for (profile in intArrayOf(BluetoothProfile.GATT, BluetoothProfile.GATT_SERVER)) {
            val devices = try { manager.getConnectedDevices(profile) } catch (_: SecurityException) { emptyList() }
            devices.forEach { device -> connected.putIfAbsent(device.address.uppercase(Locale.ROOT), device) }
        }
        val matched = connected.values.mapNotNull { device ->
            val name = try { device.name } catch (_: SecurityException) { null }
            val uuids = try { device.uuids?.map { it.uuid }.orEmpty() } catch (_: SecurityException) { emptyList() }
            val isSony = SonyBleUuids.CONTROL_SERVICE in uuids ||
                SonyBleUuids.PAIRING_SERVICE in uuids ||
                isSonyCameraBleName(name)
            if (!isSony) return@mapNotNull null
            val bonded = try { device.bondState == BluetoothDevice.BOND_BONDED } catch (_: SecurityException) { false }
            SonyCameraConnection.BleScanEntry(
                id = device.address,
                name = name?.takeIf { it.isNotBlank() } ?: SonyBleUuids.SONY_CAMERA_LABEL,
                isSony = true,
                isBonded = bonded,
                connectGatt = { cb -> connectAndroidGatt(device, cb) },
                createBond = { device.createBond() },
                bondState = { device.bondState },
            )
        }
        sonyCameraDebugLog("Connected GATT devices checked total=${connected.size} matchedSony=${matched.size}")
        return matched
    }

    private fun toBleEntry(result: ScanResult): SonyCameraConnection.BleScanEntry? {
        val record: ScanRecord = result.scanRecord ?: return null
        val services = record.serviceUuids.orEmpty().map { it.uuid }
        val isSony = record.getManufacturerSpecificData(SonyBleUuids.SONY_MANUFACTURER_ID) != null ||
            SonyBleUuids.CONTROL_SERVICE in services || SonyBleUuids.PAIRING_SERVICE in services
        if (!isSony) return null
        val device = result.device
        val name = record.deviceName?.takeIf { it.isNotBlank() } ?: SonyBleUuids.SONY_CAMERA_LABEL
        return SonyCameraConnection.BleScanEntry(
            id = device.address,
            name = name,
            isSony = true,
            isBonded = device.bondState == BluetoothDevice.BOND_BONDED,
            connectGatt = { cb -> connectAndroidGatt(device, cb) },
            createBond = { device.createBond() },
            bondState = { device.bondState },
        )
    }

    private fun connectAndroidGatt(
        device: BluetoothDevice,
        callback: SonyCameraConnection.GattClientCallback,
    ): SonyCameraConnection.GattHandle? {
        lateinit var handle: AndroidGattHandle
        val androidCallback = object : BluetoothGattCallback() {
            override fun onConnectionStateChange(source: BluetoothGatt, status: Int, newState: Int) {
                callback.onConnectionStateChange(handle, status, newState)
            }
            override fun onMtuChanged(source: BluetoothGatt, mtu: Int, status: Int) {
                callback.onMtuChanged(handle, mtu, status)
            }
            override fun onServicesDiscovered(source: BluetoothGatt, status: Int) {
                callback.onServicesDiscovered(handle, status)
            }
            override fun onCharacteristicWrite(source: BluetoothGatt, item: BluetoothGattCharacteristic, status: Int) {
                callback.onCharacteristicWrite(handle, item.uuid, status)
            }
            override fun onCharacteristicRead(source: BluetoothGatt, item: BluetoothGattCharacteristic, value: ByteArray, status: Int) {
                callback.onCharacteristicRead(handle, item.uuid, value, status)
            }
            @Suppress("DEPRECATION")
            override fun onCharacteristicRead(source: BluetoothGatt, item: BluetoothGattCharacteristic, status: Int) {
                callback.onCharacteristicRead(handle, item.uuid, item.value, status)
            }
        }
        val rawGatt = device.connectGatt(appContext, false, androidCallback, BluetoothDevice.TRANSPORT_LE) ?: return null
        handle = AndroidGattHandle(rawGatt)
        return handle
    }

    fun registerBondReceiver(onBondChanged: (address: String, bondState: Int) -> Unit): SonyCameraConnection.Handle {
        val receiver = object : BroadcastReceiver() {
            @Suppress("DEPRECATION")
            override fun onReceive(context: Context, intent: Intent) {
                val device = intent.getParcelableExtra<BluetoothDevice>(BluetoothDevice.EXTRA_DEVICE) ?: return
                val bondState = intent.getIntExtra(BluetoothDevice.EXTRA_BOND_STATE, BluetoothDevice.BOND_NONE)
                val prevBondState = intent.getIntExtra(BluetoothDevice.EXTRA_PREVIOUS_BOND_STATE, BluetoothDevice.BOND_NONE)
                if (bondState == BluetoothDevice.BOND_NONE && prevBondState == BluetoothDevice.BOND_NONE) return
                onBondChanged(device.address, bondState)
            }
        }
        val filter = IntentFilter(BluetoothDevice.ACTION_BOND_STATE_CHANGED)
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
}

internal class SonyBleGattCoordinator(
    private val platform: SonyCameraConnection.Platform,
    private val bridge: Bridge,
) {
    internal interface Bridge {
        val active: Boolean
        val generation: Long
        val stage: SonyCameraConnection.Stage?
        val wifiCredentialsReady: Boolean
        fun setStage(value: SonyCameraConnection.Stage)
        fun setSelectedId(id: String)
        fun startBleTimeout(timeoutMs: Long = SonyCameraConnection.BLE_TIMEOUT_MS)
        fun startWifiStartingTimeout()
        fun fail(reason: SonyCameraConnection.Failure, detail: String? = null)
        fun beginManualWifiFallback()
        fun onCredentialsReady(ssid: String, password: String)
    }

    private var gatt: SonyCameraConnection.GattHandle? = null
    private var selectedDevice: SonyCameraConnection.BleScanEntry? = null
    private var readAttempts = 0
    private var gattConnectAttempts = 0
    private var gattConnected = false
    private var deviceBonded = false
    private var gattServicesDiscovered = false
    private var negotiatedMtu = 0
    private var usingPreBondGatt = false
    private var retriedPostBondGatt = false
    private var pendingSsid: String? = null
    private var bondReceiverHandle: SonyCameraConnection.Handle? = null
    private var ssidReadRunnable: Runnable? = null
    private var gattRetryRunnable: Runnable? = null

    private val gattCallback = object : SonyCameraConnection.GattClientCallback {
        override fun onConnectionStateChange(source: SonyCameraConnection.GattHandle, status: Int, newState: Int) {
            platform.post { handleConnectionStateChange(source, status, newState) }
        }
        override fun onMtuChanged(source: SonyCameraConnection.GattHandle, mtu: Int, status: Int) {
            platform.post { handleMtuChanged(source, mtu, status) }
        }
        override fun onServicesDiscovered(source: SonyCameraConnection.GattHandle, status: Int) {
            platform.post { handleServicesDiscovered(source, status) }
        }
        override fun onCharacteristicWrite(source: SonyCameraConnection.GattHandle, uuid: UUID, status: Int) {
            platform.post { handleCharacteristicWrite(source, uuid, status) }
        }
        override fun onCharacteristicRead(source: SonyCameraConnection.GattHandle, uuid: UUID, value: ByteArray?, status: Int) {
            val copy = value?.clone()
            platform.post { handleCharacteristicRead(source, uuid, copy, status) }
        }
    }

    fun connect(selected: SonyCameraConnection.BleScanEntry) {
        selectedDevice = selected
        bridge.setSelectedId(selected.id)
        val liveBondState = try {
            selected.bondState()
        } catch (_: SecurityException) {
            bridge.fail(SonyCameraConnection.Failure.PERMISSION, "bondState SecurityException")
            return
        }
        deviceBonded = liveBondState == BluetoothDevice.BOND_BONDED
        CameraDiagnostics.breadcrumb(
            stage = "bleConnectStart",
            message = "Connecting to selected Sony camera over BLE GATT",
            context = mapOf("bonded" to deviceBonded.toString(), "knownModel" to SonyCameraModel.fromAdvertisement(selected.name).name),
        )
        // Always probe GATT services before initiating OS bonding so cameras without
        // Sony BLE Wi-Fi handoff services (e.g. ZV-E10) fall back to MANUAL_WIFI
        // instead of failing at createBond().
        bridge.setStage(SonyCameraConnection.Stage.BLUETOOTH)
        if (!bridge.active) return
        // Register the bond receiver before opening GATT so SMP pairing initiated
        // during connect / MTU / discovery is not missed.
        if (!deviceBonded && !registerBondReceiver()) return
        bridge.startBleTimeout(SonyCameraConnection.BLE_TIMEOUT_MS)
        openGatt()
    }

    fun closeGatt() {
        ssidReadRunnable?.let(platform::removeCallbacks)
        ssidReadRunnable = null
        val oldGatt = gatt
        gatt = null
        if (oldGatt != null) {
            try { oldGatt.disconnect() } catch (_: SecurityException) { }
            try { oldGatt.close() } catch (_: SecurityException) { }
        }
    }

    fun reset() {
        gattRetryRunnable?.let(platform::removeCallbacks)
        gattRetryRunnable = null
        unregisterBondReceiver()
        gattConnectAttempts = 0
        gattConnected = false
        deviceBonded = false
        gattServicesDiscovered = false
        negotiatedMtu = 0
        usingPreBondGatt = false
        retriedPostBondGatt = false
        pendingSsid = null
        selectedDevice = null
        closeGatt()
    }

    private fun handleConnectionStateChange(source: SonyCameraConnection.GattHandle, status: Int, newState: Int) {
        if (!isCurrentGatt(source)) return
        sonyCameraDebugLog("GATT onConnectionStateChange status=$status newState=$newState stage=${bridge.stage} attempt=$gattConnectAttempts")
        CameraDiagnostics.breadcrumb(
            stage = "gattConnectionState",
            message = "BLE GATT connection state changed",
            level = if (status == BluetoothGatt.GATT_SUCCESS) "info" else "warn",
            context = mapOf(
                "gattStatus" to status.toString(), "newState" to newState.toString(),
                "stage" to (bridge.stage?.name ?: "NONE"), "attempt" to gattConnectAttempts.toString(), "bonded" to deviceBonded.toString(),
            ),
        )
        if (status == BluetoothGatt.GATT_SUCCESS && newState == BluetoothProfile.STATE_CONNECTED) {
            gattConnected = true
            negotiatedMtu = 0
            gattServicesDiscovered = false
            val requested = try { source.requestMtu(SonyBleUuids.BLE_MTU) } catch (_: SecurityException) {
                bridge.fail(SonyCameraConnection.Failure.PERMISSION, "requestMtu SecurityException")
                return
            }
            if (!requested) {
                val discovered = try { source.discoverServices() } catch (_: SecurityException) {
                    bridge.fail(SonyCameraConnection.Failure.PERMISSION, "discoverServices SecurityException")
                    return
                }
                if (!discovered) bridge.fail(SonyCameraConnection.Failure.BLUETOOTH, "requestMtu and discoverServices returned false")
            }
        } else if (newState == BluetoothProfile.STATE_DISCONNECTED || status != BluetoothGatt.GATT_SUCCESS) {
            val wasConnected = gattConnected
            gattConnected = false
            gattServicesDiscovered = false
            val stage = bridge.stage
            if (stage == SonyCameraConnection.Stage.PAIRING) {
                closeGatt()
            } else if (stage == SonyCameraConnection.Stage.BLUETOOTH && !wasConnected &&
                status != BluetoothGatt.GATT_SUCCESS && gattConnectAttempts < SonyBleUuids.MAX_GATT_CONNECT_ATTEMPTS
            ) {
                val current = bridge.generation
                val delayMs = SonyBleUuids.GATT_RETRY_BASE_DELAY_MS * gattConnectAttempts
                sonyCameraDebugLog("BLE GATT connect failed status=$status attempt=$gattConnectAttempts; retrying in ${delayMs}ms")
                closeGatt()
                gattRetryRunnable?.let(platform::removeCallbacks)
                gattRetryRunnable = Runnable {
                    gattRetryRunnable = null
                    if (current == bridge.generation && bridge.active && bridge.stage == SonyCameraConnection.Stage.BLUETOOTH) openGatt()
                }.also { platform.postDelayed(it, delayMs) }
            } else if (stage == SonyCameraConnection.Stage.BLUETOOTH ||
                (stage == SonyCameraConnection.Stage.WIFI_STARTING && !bridge.wifiCredentialsReady)
            ) {
                bridge.fail(SonyCameraConnection.Failure.BLUETOOTH, "gatt disconnect status=$status newState=$newState attempt=$gattConnectAttempts")
            }
        }
    }

    private fun handleMtuChanged(source: SonyCameraConnection.GattHandle, mtu: Int, status: Int) {
        if (!isCurrentGatt(source)) return
        sonyCameraDebugLog("GATT onMtuChanged mtu=$mtu status=$status")
        negotiatedMtu = if (status == BluetoothGatt.GATT_SUCCESS) mtu else 0
        CameraDiagnostics.breadcrumb(
            stage = "gattMtuChanged",
            message = "BLE GATT MTU negotiated",
            level = if (status == BluetoothGatt.GATT_SUCCESS && mtu >= 67) "info" else "warn",
            context = mapOf("mtu" to mtu.toString(), "gattStatus" to status.toString()),
        )
        val discovered = try { source.discoverServices() } catch (_: SecurityException) {
            bridge.fail(SonyCameraConnection.Failure.PERMISSION, "discoverServices SecurityException")
            return
        }
        if (!discovered) bridge.fail(SonyCameraConnection.Failure.BLUETOOTH, "discoverServices returned false")
    }

    private fun handleServicesDiscovered(source: SonyCameraConnection.GattHandle, status: Int) {
        if (!isCurrentGatt(source)) return
        val hasRequired = if (status == BluetoothGatt.GATT_SUCCESS) source.hasRequiredCharacteristics() else false
        val hasWifiOn = if (status == BluetoothGatt.GATT_SUCCESS) source.hasWifiOnCharacteristic() else false
        val sonyServices = if (status == BluetoothGatt.GATT_SUCCESS) source.sonyServiceSummary() else ""
        sonyCameraDebugLog("GATT onServicesDiscovered status=$status hasRequired=$hasRequired hasWifiOn=$hasWifiOn mtu=$negotiatedMtu services=$sonyServices")
        CameraDiagnostics.breadcrumb(
            stage = "gattServicesDiscovered",
            message = "BLE GATT services discovered",
            level = if (status == BluetoothGatt.GATT_SUCCESS) "info" else "warn",
            context = buildMap {
                put("gattStatus", status.toString()); put("hasRequired", hasRequired.toString())
                put("hasWifiOn", hasWifiOn.toString()); put("mtu", negotiatedMtu.toString()); put("bonded", deviceBonded.toString())
                if (sonyServices.isNotBlank()) put("sonyServices", sonyServices)
            },
        )
        if (status != BluetoothGatt.GATT_SUCCESS) {
            bridge.fail(SonyCameraConnection.Failure.BLUETOOTH, "discoverServices status=$status")
            return
        }
        if (!hasRequired) {
            CameraDiagnostics.breadcrumb(
                stage = "bleManualWifiFallback",
                message = "Camera lacks Sony BLE Wi-Fi handoff characteristics; switching to manual Wi-Fi",
                level = "warn",
                context = buildMap {
                    put("hasWifiOn", hasWifiOn.toString()); put("mtu", negotiatedMtu.toString())
                    if (sonyServices.isNotBlank()) put("sonyServices", sonyServices)
                },
            )
            bridge.beginManualWifiFallback()
            return
        }
        gattServicesDiscovered = true
        if (!deviceBonded) { startBonding(); return }
        unregisterBondReceiver()
        proceedAfterBondedAndDiscovered(source)
    }

    private fun handleCharacteristicWrite(source: SonyCameraConnection.GattHandle, uuid: UUID, status: Int) {
        if (!isCurrentGatt(source)) return
        sonyCameraDebugLog("GATT onCharacteristicWrite uuid=${SonyBleUuids.shortUuid(uuid)} status=$status")
        CameraDiagnostics.breadcrumb(
            stage = "gattWrite",
            message = "BLE characteristic write completed",
            level = if (status == BluetoothGatt.GATT_SUCCESS) "info" else "warn",
            context = mapOf("uuid" to SonyBleUuids.shortUuid(uuid), "gattStatus" to status.toString()),
        )
        when (uuid) {
            SonyBleUuids.PAIRING_INIT_CHARACTERISTIC -> {
                if (status != BluetoothGatt.GATT_SUCCESS) {
                    if (usingPreBondGatt && !retriedPostBondGatt) {
                        retriedPostBondGatt = true; usingPreBondGatt = false
                        CameraDiagnostics.breadcrumb(
                            stage = "gattPostBondRetry",
                            message = "ee01 write failed on pre-bond GATT handle; reopening GATT",
                            level = "warn",
                            context = mapOf("gattStatus" to status.toString()),
                        )
                        closeGatt(); gattConnectAttempts = 0; openGatt()
                    } else {
                        bridge.fail(SonyCameraConnection.Failure.PAIRING, "ee01 write status=$status")
                    }
                } else {
                    usingPreBondGatt = false
                    activateWifi(source)
                }
            }
            SonyBleUuids.WIFI_ON_CHARACTERISTIC -> {
                if (status != BluetoothGatt.GATT_SUCCESS) bridge.fail(SonyCameraConnection.Failure.WIFI, "cc08 write status=$status")
                else { readAttempts = 0; scheduleSSIDRead(source) }
            }
        }
    }

    private fun openGatt() {
        val device = selectedDevice ?: return bridge.fail(SonyCameraConnection.Failure.BLUETOOTH, "missing selected device for GATT")
        bridge.setStage(SonyCameraConnection.Stage.BLUETOOTH)
        if (!bridge.active) return
        gattConnectAttempts++; gattConnected = false; gattServicesDiscovered = false; negotiatedMtu = 0; usingPreBondGatt = false
        sonyCameraDebugLog("Opening GATT (attempt=$gattConnectAttempts)")
        CameraDiagnostics.breadcrumb(
            stage = "gattOpen",
            message = "Opening BLE GATT connection",
            context = mapOf("attempt" to gattConnectAttempts.toString(), "bonded" to deviceBonded.toString()),
        )
        try {
            gatt = device.connectGatt(gattCallback)
            if (gatt == null) bridge.fail(SonyCameraConnection.Failure.BLUETOOTH, "connectGatt returned null")
        } catch (_: SecurityException) {
            bridge.fail(SonyCameraConnection.Failure.PERMISSION, "connectGatt SecurityException")
        }
    }

    private fun startBonding() {
        val selected = selectedDevice ?: return bridge.fail(SonyCameraConnection.Failure.PAIRING, "missing selected device for bonding")
        val liveBondState = try { selected.bondState() } catch (_: SecurityException) {
            bridge.fail(SonyCameraConnection.Failure.PERMISSION, "bondState SecurityException")
            return
        }
        if (liveBondState == BluetoothDevice.BOND_BONDED) {
            deviceBonded = true; usingPreBondGatt = true; unregisterBondReceiver()
            val currentGatt = gatt
            if (currentGatt != null && gattConnected && gattServicesDiscovered) proceedAfterBondedAndDiscovered(currentGatt)
            else { closeGatt(); gattConnectAttempts = 0; openGatt() }
            return
        }
        bridge.setStage(SonyCameraConnection.Stage.PAIRING)
        if (!bridge.active) return
        bridge.startBleTimeout(SonyCameraConnection.BLE_TIMEOUT_MS)
        if (!registerBondReceiver() || !bridge.active) return
        if (liveBondState == BluetoothDevice.BOND_BONDING) {
            CameraDiagnostics.breadcrumb(
                stage = "bleBondStart",
                message = "Waiting for in-progress Bluetooth bond after verifying Sony BLE services",
                context = mapOf("mtu" to negotiatedMtu.toString(), "bondState" to "BOND_BONDING"),
            )
            return
        }
        CameraDiagnostics.breadcrumb(
            stage = "bleBondStart",
            message = "Initiating Bluetooth bond after verifying Sony BLE services",
            context = mapOf("mtu" to negotiatedMtu.toString()),
        )
        try {
            if (!selected.createBond()) bridge.fail(SonyCameraConnection.Failure.PAIRING, "createBond returned false")
        } catch (_: SecurityException) {
            bridge.fail(SonyCameraConnection.Failure.PERMISSION, "createBond SecurityException")
        }
    }

    private fun proceedAfterBondedAndDiscovered(source: SonyCameraConnection.GattHandle) {
        if (negotiatedMtu < 67) return bridge.fail(SonyCameraConnection.Failure.BLUETOOTH, "negotiated MTU too small: $negotiatedMtu")
        val wrote = try { source.writePairingInit() } catch (_: SecurityException) {
            bridge.fail(SonyCameraConnection.Failure.PERMISSION, "writePairingInit SecurityException")
            return
        }
        if (!wrote) bridge.fail(SonyCameraConnection.Failure.BLUETOOTH, "writePairingInit returned false")
    }

    private fun isCurrentGatt(source: SonyCameraConnection.GattHandle): Boolean {
        if (!bridge.active || source !== gatt) return false
        val selectedAddress = selectedDevice?.id ?: return false
        val sourceAddress = try { source.address } catch (_: SecurityException) { return false }
        return selectedAddress == sourceAddress
    }

    private fun activateWifi(source: SonyCameraConnection.GattHandle) {
        if (!source.hasWifiOnCharacteristic()) return bridge.fail(SonyCameraConnection.Failure.WIFI)
        bridge.setStage(SonyCameraConnection.Stage.WIFI_STARTING)
        if (!bridge.active) return
        bridge.startWifiStartingTimeout()
        val wrote = try { source.writeWifiOn() } catch (_: SecurityException) {
            bridge.fail(SonyCameraConnection.Failure.PERMISSION)
            return
        }
        if (!wrote) bridge.fail(SonyCameraConnection.Failure.WIFI)
    }

    private fun scheduleSSIDRead(source: SonyCameraConnection.GattHandle) {
        ssidReadRunnable?.let(platform::removeCallbacks)
        val current = bridge.generation
        val delayMs = SonyBleUuids.ssidReadDelayMs(readAttempts)
        ssidReadRunnable = Runnable {
            ssidReadRunnable = null
            if (current != bridge.generation || !isCurrentGatt(source)) return@Runnable
            readAttempts++
            val read = try { source.readSsid() } catch (_: SecurityException) {
                bridge.fail(SonyCameraConnection.Failure.PERMISSION)
                return@Runnable
            }
            if (!read) bridge.fail(SonyCameraConnection.Failure.WIFI)
        }.also { platform.postDelayed(it, delayMs) }
    }

    private fun handleCharacteristicRead(source: SonyCameraConnection.GattHandle, key: UUID, value: ByteArray?, status: Int) {
        if (!isCurrentGatt(source)) return
        sonyCameraDebugLog("GATT onCharacteristicRead uuid=${SonyBleUuids.shortUuid(key)} status=$status bytes=${value?.size ?: 0}")
        CameraDiagnostics.breadcrumb(
            stage = "gattRead",
            message = "BLE characteristic read completed",
            level = if (status == BluetoothGatt.GATT_SUCCESS) "info" else "warn",
            context = mapOf(
                "uuid" to SonyBleUuids.shortUuid(key), "gattStatus" to status.toString(),
                "bytes" to (value?.size ?: 0).toString(), "attempt" to readAttempts.toString(),
            ),
        )
        if (status != BluetoothGatt.GATT_SUCCESS) {
            if (key == SonyBleUuids.SSID_CHARACTERISTIC && status == 157 && readAttempts < SonyBleUuids.MAX_SSID_READ_ATTEMPTS) {
                scheduleSSIDRead(source)
            } else {
                bridge.fail(SonyCameraConnection.Failure.WIFI, "gatt read uuid=${SonyBleUuids.shortUuid(key)} status=$status attempt=$readAttempts")
            }
            return
        }
        try {
            when (key) {
                SonyBleUuids.SSID_CHARACTERISTIC -> {
                    pendingSsid = SonyWifiCredentials.decode(value, false)
                    val read = try { source.readPassword() } catch (_: SecurityException) {
                        bridge.fail(SonyCameraConnection.Failure.PERMISSION)
                        return
                    }
                    if (!read) bridge.fail(SonyCameraConnection.Failure.WIFI)
                }
                SonyBleUuids.PASSWORD_CHARACTERISTIC -> {
                    val ssid = pendingSsid ?: return bridge.fail(SonyCameraConnection.Failure.WIFI)
                    bridge.onCredentialsReady(ssid, SonyWifiCredentials.decode(value, true))
                }
            }
        } catch (_: IllegalArgumentException) {
            bridge.fail(SonyCameraConnection.Failure.WIFI)
        }
    }

    private fun registerBondReceiver(): Boolean {
        if (bondReceiverHandle != null) return true
        val expectedGeneration = bridge.generation
        return try {
            bondReceiverHandle = platform.registerBondReceiver { deviceAddress, bondState ->
                handleBondChanged(expectedGeneration, deviceAddress, bondState)
            }
            true
        } catch (_: Exception) {
            bridge.fail(SonyCameraConnection.Failure.PAIRING, "registerBondReceiver failed")
            false
        }
    }

    private fun handleBondChanged(expectedGeneration: Long, deviceAddress: String, bondState: Int) {
        if (!bridge.active || expectedGeneration != bridge.generation) return
        if (selectedDevice?.id != deviceAddress) return
        when (bondState) {
            BluetoothDevice.BOND_BONDED -> {
                deviceBonded = true
                unregisterBondReceiver()
                val currentGatt = gatt
                val reuseGatt = currentGatt != null && gattConnected && gattServicesDiscovered && negotiatedMtu >= 67
                CameraDiagnostics.breadcrumb(
                    stage = "bleBondState",
                    message = "Bluetooth bond established",
                    context = mapOf("bondState" to "BOND_BONDED", "reuseGatt" to reuseGatt.toString()),
                )
                if (bridge.stage != SonyCameraConnection.Stage.PAIRING) {
                    usingPreBondGatt = true
                    return
                }
                bridge.setStage(SonyCameraConnection.Stage.BLUETOOTH)
                if (!bridge.active) return
                if (reuseGatt) {
                    usingPreBondGatt = true
                    proceedAfterBondedAndDiscovered(currentGatt!!)
                } else {
                    closeGatt(); gattConnectAttempts = 0; openGatt()
                }
            }
            BluetoothDevice.BOND_BONDING -> CameraDiagnostics.breadcrumb(
                stage = "bleBondState",
                message = "Bluetooth bonding in progress",
                context = mapOf("bondState" to "BOND_BONDING"),
            )
            BluetoothDevice.BOND_NONE -> {
                CameraDiagnostics.breadcrumb(
                    stage = "bleBondState",
                    message = "Bluetooth bond ended in BOND_NONE",
                    level = "warn",
                    context = mapOf("bondState" to "BOND_NONE"),
                )
                bridge.fail(SonyCameraConnection.Failure.PAIRING, "bond state transitioned to BOND_NONE")
            }
        }
    }

    private fun unregisterBondReceiver() {
        val handle = bondReceiverHandle ?: return
        bondReceiverHandle = null
        try { handle.close() } catch (_: Exception) { }
    }
}
