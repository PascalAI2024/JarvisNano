package com.ingeniousdigital.jarvisnano.ble

import com.ingeniousdigital.jarvisnano.data.NanoException
import com.ingeniousdigital.jarvisnano.data.NanoExpressions
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeout
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test

class BleWireTest {
    @Test fun messageFitsExactlyOneWriteEvenAtTheMinimumMtu() {
        assertEquals(20, BleWire.limit(23))
        assertEquals(125, BleWire.limit(128))
        assertEquals(200, BleWire.limit(247))
        assertEquals(200, BleWire.limit(517))
        assertEquals("Mhello - Nano!", BleWire.message("hello — Nano! 👋", 20).decodeToString())
        assertEquals("M" + "x".repeat(19), BleWire.message("x".repeat(90), 20).decodeToString())
        assertEquals("M" + "x".repeat(48), BleWire.message("x".repeat(90), 200).decodeToString())
        assertThrows(NanoException::class.java) { BleWire.message("👋", 20) }
    }

    @Test fun everyExpressionKeepsItsIdAndSeparatorAtEveryMtu() {
        assertEquals(112, NanoExpressions.all.size)
        for (id in NanoExpressions.all) {
            val header = "E$id "
            assertEquals(header, BleWire.expression(id, "", 20).decodeToString())
            for (limit in listOf(20, 31, 48, 200)) {
                val packet = BleWire.expression(id, "x".repeat(60), limit)
                assertEquals(header + "x".repeat(minOf(32, limit - header.length)), packet.decodeToString())
            }
        }
        assertThrows(NanoException::class.java) { BleWire.expression("hello", "hi", 6) }
        assertThrows(NanoException::class.java) { BleWire.expression("hello alert", "hi", 20) }
        assertThrows(NanoException::class.java) { BleWire.expression("cyber.hello", "", 20) }
    }

    @Test fun helloAndSubscriptionCanArriveInEitherOrder() {
        assertTrue(BleWire.isHello("H".encodeToByteArray()))
        assertFalse(BleWire.isHello("Hello".encodeToByteArray()))
        assertFalse(BleWire.isHello(byteArrayOf()))
        val early = BleHandshake()
        early.hello = true
        assertFalse(early.ready)
        early.subscribed = true
        assertTrue(early.ready)
        val late = BleHandshake()
        late.subscribed = true
        assertFalse(late.ready)
        late.pingPending = true
        late.hello = true
        assertFalse(late.ready)
        late.pingPending = false
        assertTrue(late.ready)
    }

    @Test fun queueIsBoundedAndOldTurnsCannotCrossAReconnect() = runBlocking {
        val inbox = BleInbox(capacity = 2)
        assertFalse(inbox.offer(0, byteArrayOf(1)))
        inbox.reset(1)
        assertFalse(inbox.offer(1, byteArrayOf()))
        assertFalse(inbox.offer(1, ByteArray(201)))
        val queued = byteArrayOf(1, 11)
        val tail = byteArrayOf(2)
        val overflow = byteArrayOf(3)
        assertTrue(inbox.offer(1, queued))
        assertTrue(inbox.offer(1, tail))
        assertFalse(inbox.offer(1, overflow))
        assertArrayEquals(byteArrayOf(0), overflow)
        inbox.reset()
        assertArrayEquals(byteArrayOf(0, 0), queued)
        assertArrayEquals(byteArrayOf(0), tail)
        assertFalse(inbox.offer(1, byteArrayOf(4)))
        inbox.reset(2)
        assertFalse(inbox.offer(1, byteArrayOf(5)))
        assertTrue(inbox.offer(2, byteArrayOf(6)))
        assertTrue(inbox.offer(2, byteArrayOf(7)))
        assertArrayEquals(byteArrayOf(6), withTimeout(1_000) { inbox.packets.first() })
        assertArrayEquals(byteArrayOf(7), withTimeout(1_000) { inbox.packets.first() })
    }
}
