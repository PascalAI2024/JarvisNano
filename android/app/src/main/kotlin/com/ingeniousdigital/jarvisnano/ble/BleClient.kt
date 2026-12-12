package com.ingeniousdigital.jarvisnano.ble

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.BluetoothStatusCodes
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.ParcelUuid
import com.ingeniousdigital.jarvisnano.data.NanoException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull

/**
 * User-started GATT central. Android handles the peripheral's passkey request.
 * All link state and Android operations live on the main looper. Each callback
 * is tied to its original scanner or GATT object, even after a rapid reconnect.
 */
@SuppressLint("MissingPermission")
@Suppress("DEPRECATION", "OVERRIDE_DEPRECATION")
class BleClient(context: Context) {
    data class State(
        val label: String = "Bluetooth disconnected",
        val active: Boolean = false,
        val ready: Boolean = false,
        val session: Long = 0,
        val payloadLimit: Int = 0
    )

    private val app = context.applicationContext
    private val manager = app.getSystemService(BluetoothManager::class.java)
    private val main = Handler(Looper.getMainLooper())
    private val status = MutableStateFlow(State())
    val state: StateFlow<State> = status.asStateFlow()
    private val inbox = BleInbox()
    val packets: Flow<ByteArray> = inbox.packets

    private enum class Step { IDLE, SCAN, CONNECT, MTU, DISCOVER, SUBSCRIBE, AUTH, READY }
    private var step = Step.IDLE
    private var scan: ScanCallback? = null
    private var gatt: BluetoothGatt? = null
    private var control: BluetoothGattCharacteristic? = null
    private var events: BluetoothGattCharacteristic? = null
    private var handshake = BleHandshake()
    private var limit = BleWire.limit(23)
    private val writes = Mutex()
    private var pending: CompletableDeferred<Unit>? = null
    private val deadline = Runnable {
        stop(when (step) {
            Step.SCAN -> "No Nano found. Enable Bluetooth on Nano and try again."
            Step.SUBSCRIBE, Step.AUTH -> "Pairing timed out. Confirm the passkey on Android."
            else -> "Bluetooth connection timed out."
        })
    }
    private val retry = Runnable {
        protect {
            when (step) {
                Step.SUBSCRIBE -> subscribe()
                Step.AUTH -> ping()
                else -> Unit
            }
        }
    }

    private fun protect(block: () -> Unit) {
        try {
            block()
        } catch (_: SecurityException) {
            stop("Allow Bluetooth access in Android Settings.")
        } catch (_: RuntimeException) {
            stop("Bluetooth unavailable. Check the connection and try again.")
        }
    }

    private fun update(next: Step, label: String) {
        step = next
        status.value = State(label, true, next == Step.READY, status.value.session, limit)
    }

    fun startScan() {
        if (Looper.myLooper() != main.looper) {
            main.post { startScan() }
            return
        }
        if (step != Step.IDLE) return
        protect {
            val adapter = manager?.adapter
            if (adapter == null || !adapter.isEnabled) return@protect stop("Turn on Bluetooth to connect.")
            val scanner = adapter.bluetoothLeScanner ?: return@protect stop("Bluetooth scanning is unavailable.")
            status.value = State("Looking for Nano…", true, session = status.value.session + 1)
            step = Step.SCAN
            val uuid = ParcelUuid(BleConstants.SERVICE_UUID)
            val callback = object : ScanCallback() {
                override fun onScanResult(callbackType: Int, result: ScanResult) {
                    if (!result.isConnectable || uuid !in result.scanRecord?.serviceUuids.orEmpty()) return
                    main.post {
                        if (scan === this && step == Step.SCAN) protect { connect(result.device) }
                    }
                }

                override fun onScanFailed(errorCode: Int) {
                    main.post { if (scan === this) stop("Bluetooth scan failed ($errorCode). Try again.") }
                }
            }
            scan = callback
            val filter = ScanFilter.Builder().setServiceUuid(uuid).build()
            val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
            scanner.startScan(listOf(filter), settings, callback)
            main.postDelayed(deadline, 12_000)
        }
    }

    fun disconnect() {
        if (Looper.myLooper() == main.looper) stop() else main.post { stop() }
    }

    private fun stopScan() {
        val callback = scan ?: return
        scan = null
        runCatching { manager?.adapter?.bluetoothLeScanner?.stopScan(callback) }
    }

    private fun stop(reason: String = "Bluetooth disconnected") {
        main.removeCallbacks(deadline)
        main.removeCallbacks(retry)
        stopScan()
        val old = gatt
        gatt = null
        events = null
        control = null
        handshake = BleHandshake()
        limit = BleWire.limit(23)
        step = Step.IDLE
        inbox.reset()
        status.value = State(label = reason, session = status.value.session)
        val interrupted = pending
        pending = null
        interrupted?.completeExceptionally(NanoException(reason))
        runCatching { old?.disconnect() }
        runCatching { old?.close() }
    }

    private fun connect(device: BluetoothDevice) {
        stopScan()
        main.removeCallbacks(deadline)
        update(Step.CONNECT, "Connecting to Nano…")
        main.postDelayed(deadline, 60_000)
        gatt = device.connectGatt(app, false, callbacks, BluetoothDevice.TRANSPORT_LE)
        if (gatt == null) stop("Bluetooth connection could not start.")
    }

    private fun discover(g: BluetoothGatt) {
        update(Step.DISCOVER, "Enter Nano’s passkey in the Android pairing dialog.")
        if (!g.discoverServices()) stop("Could not discover Nano services.")
    }

    private fun enable(g: BluetoothGatt) {
        val service = g.getService(BleConstants.SERVICE_UUID)
        val rx = service?.getCharacteristic(BleConstants.CHAR_STATE)
        val tx = service?.getCharacteristic(BleConstants.CHAR_CONTROL)
        if (rx == null || tx == null ||
            rx.properties and BluetoothGattCharacteristic.PROPERTY_NOTIFY == 0 ||
            tx.properties and BluetoothGattCharacteristic.PROPERTY_WRITE == 0 ||
            !g.setCharacteristicNotification(rx, true)
        ) return stop("This device does not support the Nano Bluetooth service.")
        events = rx
        control = tx
        update(Step.SUBSCRIBE, "Enter Nano’s passkey in the Android pairing dialog.")
        subscribe()
    }

    private fun subscribe() {
        val g = gatt ?: return
        val descriptor = events?.getDescriptor(BleConstants.CCCD_UUID)
            ?: return stop("Nano notifications unavailable.")
        val value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
        val started = if (Build.VERSION.SDK_INT >= 33) {
            g.writeDescriptor(descriptor, value) == BluetoothStatusCodes.SUCCESS
        } else {
            descriptor.value = value
            g.writeDescriptor(descriptor)
        }
        if (!started) stop("Could not subscribe to Nano notifications.")
    }

    private fun writeControl(bytes: ByteArray): Boolean {
        val g = gatt ?: return false
        val c = control ?: return false
        val type = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
        return if (Build.VERSION.SDK_INT >= 33) {
            g.writeCharacteristic(c, bytes, type) == BluetoothStatusCodes.SUCCESS
        } else {
            c.writeType = type
            c.value = bytes
            g.writeCharacteristic(c)
        }
    }

    private fun checkHandshake() {
        if (step != Step.AUTH || handshake.pingPending) return
        main.removeCallbacks(retry)
        if (!handshake.ready) {
            // The peripheral can finish authentication before Android enables callbacks.
            main.postDelayed(retry, 1_500)
            return
        }
        main.removeCallbacks(deadline)
        inbox.reset(status.value.session)
        update(Step.READY, "Bluetooth connected")
    }

    private fun ping() {
        handshake.pingPending = true
        if (!writeControl(byteArrayOf('?'.code.toByte()))) stop("Could not verify Nano pairing.")
    }

    private fun event(g: BluetoothGatt, action: () -> Unit) {
        main.post { if (gatt === g) protect(action) }
    }

    private fun notification(g: BluetoothGatt, c: BluetoothGattCharacteristic, bytes: ByteArray) {
        if (c.uuid != BleConstants.CHAR_STATE) return
        val data = bytes.copyOf()
        event(g) {
            if (c !== events) return@event
            if (BleWire.isHello(data)) {
                handshake.hello = true
                checkHandshake()
            } else if (step == Step.READY && !inbox.offer(status.value.session, data)) {
                // A gap in an audio stream invalidates the in-progress turn.
                stop("Nano data stream interrupted. Reconnect Bluetooth.")
            }
        }
    }

    private fun requiresPairing(code: Int) =
        code == BluetoothGatt.GATT_INSUFFICIENT_AUTHENTICATION ||
            code == BluetoothGatt.GATT_INSUFFICIENT_ENCRYPTION

    private val callbacks = object : BluetoothGattCallback() {
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) = event(g) {
            if (status != BluetoothGatt.GATT_SUCCESS || newState == BluetoothProfile.STATE_DISCONNECTED) {
                stop("Bluetooth disconnected. Reconnect to Nano.")
            } else if (step == Step.CONNECT && newState == BluetoothProfile.STATE_CONNECTED) {
                update(Step.MTU, "Enter Nano’s passkey in the Android pairing dialog.")
                if (!g.requestMtu(247)) discover(g)
            }
        }

        override fun onMtuChanged(g: BluetoothGatt, mtu: Int, status: Int) = event(g) {
            if (status == BluetoothGatt.GATT_SUCCESS) {
                limit = BleWire.limit(mtu)
                this@BleClient.status.value = state.value.copy(payloadLimit = limit)
            }
            if (step == Step.MTU) discover(g)
        }

        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) = event(g) {
            if (step != Step.DISCOVER) return@event
            if (status == BluetoothGatt.GATT_SUCCESS) enable(g) else stop("Nano service discovery failed.")
        }

        override fun onDescriptorWrite(g: BluetoothGatt, d: BluetoothGattDescriptor, status: Int) = event(g) {
            if (step != Step.SUBSCRIBE || d.uuid != BleConstants.CCCD_UUID || d.characteristic !== events) return@event
            when {
                requiresPairing(status) -> main.postDelayed(retry, 1_500)
                status != BluetoothGatt.GATT_SUCCESS -> stop("Nano notifications could not be enabled.")
                else -> {
                    handshake.subscribed = true
                    update(Step.AUTH, "Waiting for Nano to confirm pairing…")
                    checkHandshake()
                }
            }
        }

        override fun onCharacteristicWrite(g: BluetoothGatt, c: BluetoothGattCharacteristic, status: Int) = event(g) {
            if (c !== control) return@event
            if (step == Step.AUTH && handshake.pingPending) {
                handshake.pingPending = false
                if (status != BluetoothGatt.GATT_SUCCESS && !requiresPairing(status)) {
                    stop("Nano could not verify this Bluetooth connection.")
                } else checkHandshake()
                return@event
            }
            if (requiresPairing(status)) return@event stop("Bluetooth pairing expired. Reconnect to Nano.")
            val completion = pending ?: return@event
            pending = null
            if (status == BluetoothGatt.GATT_SUCCESS) completion.complete(Unit)
            else completion.completeExceptionally(NanoException("Nano rejected the Bluetooth request."))
        }

        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic, value: ByteArray) =
            notification(g, c, value)

        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic) {
            c.value?.let { notification(g, c, it) }
        }

        override fun onServiceChanged(g: BluetoothGatt) = event(g) { stop("Nano services changed. Reconnect Bluetooth.") }
    }

    suspend fun sendMessage(text: String) = send { BleWire.message(text, it) }

    suspend fun sendExpression(id: String, caption: String = "") = send { BleWire.expression(id, caption, it) }

    suspend fun write(bytes: ByteArray) {
        if (bytes.isEmpty() || bytes.size > BleWire.MAX_BYTES) throw NanoException("Invalid Bluetooth packet size.")
        val snapshot = bytes.copyOf()
        send { snapshot }
    }

    private suspend fun send(encode: (Int) -> ByteArray) {
        val link = state.value
        if (!link.ready) throw NanoException("Connect Bluetooth to Nano first.")
        writes.withLock {
            withContext(Dispatchers.Main.immediate) {
                if (step != Step.READY || state.value.session != link.session) {
                    throw NanoException("Bluetooth connection changed. Try again.")
                }
                val bytes = encode(limit)
                if (bytes.size > limit) throw NanoException("Packet exceeds this Bluetooth connection’s limit.")
                val done = CompletableDeferred<Unit>()
                pending = done
                protect {
                    if (!writeControl(bytes)) stop("Could not send to Nano over Bluetooth.")
                }
                // No write IDs in Android callbacks. A cancelled sender still owns the
                // slot until the acknowledgement arrives or this link is torn down.
                withContext(NonCancellable) {
                    if (withTimeoutOrNull(6_000) { done.await() } == null) {
                        if (pending === done) stop("Bluetooth write timed out. Reconnect to Nano.")
                        throw NanoException("Nano did not confirm the Bluetooth request.")
                    }
                }
            }
        }
    }
}
