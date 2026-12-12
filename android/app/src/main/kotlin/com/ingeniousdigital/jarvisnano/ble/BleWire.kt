package com.ingeniousdigital.jarvisnano.ble

import com.ingeniousdigital.jarvisnano.data.NanoException
import com.ingeniousdigital.jarvisnano.data.NanoExpressions
import com.ingeniousdigital.jarvisnano.data.glassText
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.receiveAsFlow
import kotlinx.coroutines.flow.transform

/** One authenticated ATT write per action, including the empty-caption separator. */
internal object BleWire {
    const val MAX_BYTES = 200
    fun limit(mtu: Int) = mtu.coerceIn(23, MAX_BYTES + 3) - 3

    fun message(text: String, limit: Int): ByteArray {
        val body = glassText(text, minOf(48, limit - 1).coerceAtLeast(0))
        if (body.isEmpty()) throw NanoException("The reply has no displayable text.")
        return "M$body".encodeToByteArray()
    }

    fun expression(id: String, caption: String, limit: Int): ByteArray {
        if (id !in NanoExpressions.all) throw NanoException("Choose a supported expression.")
        val header = "E$id "
        if (header.length > limit) throw NanoException("Reconnect Bluetooth to send this expression.")
        return (header + glassText(caption, minOf(32, limit - header.length))).encodeToByteArray()
    }

    fun isHello(bytes: ByteArray) = bytes.size == 1 && bytes[0] == 'H'.code.toByte()
}

/** Both the subscription descriptor and Nano's authenticated hello must arrive.
 * Notification callbacks can race the local descriptor-write callback. */
internal class BleHandshake {
    var subscribed = false
    var hello = false
    var pingPending = false
    val ready get() = subscribed && hello && !pingPending
}

/** One consumer. Reset on disconnect, including packets already handed to the collector's dispatcher. */
internal class BleInbox(capacity: Int = 512) {
    private class Packet(val session: Long, val data: ByteArray)
    private val queue = Channel<Packet>(capacity, onUndeliveredElement = { it.data.fill(0) })
    @Volatile private var active: Long? = null

    val packets: Flow<ByteArray> = queue.receiveAsFlow().transform { packet ->
        if (active == packet.session) emit(packet.data) else packet.data.fill(0)
    }

    fun reset(session: Long? = null) {
        active = null
        while (true) {
            val packet = queue.tryReceive().getOrNull() ?: break
            packet.data.fill(0)
        }
        active = session
    }

    /** Takes ownership of the notification copy, even on queue overflow. */
    fun offer(session: Long, bytes: ByteArray): Boolean {
        if (session == active && bytes.size in 1..BleWire.MAX_BYTES &&
            queue.trySend(Packet(session, bytes)).isSuccess
        ) return true
        bytes.fill(0)
        return false
    }
}
