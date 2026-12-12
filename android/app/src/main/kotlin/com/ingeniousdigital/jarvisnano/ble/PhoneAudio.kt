package com.ingeniousdigital.jarvisnano.ble

import com.ingeniousdigital.jarvisnano.data.NanoException

/** Strict B/A/Z decoder. Missing or duplicated frames invalidate the turn. */
class PhoneAudio {
    private val decoder = PhoneDecoder(recover = false)
    fun reset() = decoder.reset()
    fun accept(packet: ByteArray): ByteArray? = decoder.receive(packet)
}

/**
 * A new B replaces a partial turn. Return a five-byte K on every P, a
 * complete PCM turn on Z, and null otherwise. The caller owns both arrays.
 * Only the contiguous prefix is decoded. Nano replays from the first hole
 * at each window boundary, so no reorder buffer or token history is needed.
 */
class PhoneTransfer {
    private val decoder = PhoneDecoder(recover = true)
    fun reset() = decoder.reset()
    fun receive(packet: ByteArray): ByteArray? = decoder.receive(packet)
}

/** Single-consumer jr_dsp/phone_audio.h decoder for 16 kHz mono PCM16LE. */
private class PhoneDecoder(private val recover: Boolean) {
    private var pcm: ByteArray? = null
    private var next = 0

    fun reset() {
        pcm?.fill(0)
        pcm = null
        next = 0
    }

    private fun reject(): Nothing {
        reset()
        throw NanoException("Incomplete Bluetooth recording. Please try again.")
    }

    fun receive(packet: ByteArray): ByteArray? {
        if (packet.isEmpty()) reject()
        when (packet[0].toInt().toChar()) {
            'B' -> {
                if (recover) reset()
                if (pcm != null || packet.size != 3) reject()
                val count = packet.le16(1)
                if (count !in 2..500) reject()
                pcm = ByteArray(count * FRAME_BYTES)
            }
            'A' -> {
                val buffer = pcm ?: reject()
                if (packet.size != 134 || packet.le16(1) >= buffer.size / FRAME_BYTES ||
                    packet.u8(5) !in steps.indices || packet.u8(133) > 15
                ) reject()
                if (packet.le16(1) != next) {
                    if (recover) return null
                    reject()
                }
                decode(packet, buffer, next * FRAME_BYTES)
                next++
            }
            'P' -> {
                if (!recover || pcm == null || packet.size != 3) reject()
                return byteArrayOf('K'.code.toByte(), packet[1], packet[2], next.toByte(), (next shr 8).toByte())
            }
            'Z' -> {
                val buffer = pcm ?: reject()
                if (packet.size != 1 || next * FRAME_BYTES != buffer.size) reject()
                pcm = null
                next = 0
                return buffer
            }
            else -> reject()
        }
        return null
    }

    private fun decode(packet: ByteArray, buffer: ByteArray, start: Int) {
        // Each block carries its first sample and step index. The remaining
        // 255 samples use the low nibble first, with one unused high nibble.
        var value = packet.le16(3).toShort().toInt()
        var index = packet.u8(5)
        buffer[start] = packet[3]
        buffer[start + 1] = packet[4]
        var dest = start + 2
        for (i in 0 until 255) {
            val code = (packet.u8(6 + i / 2) shr (4 * (i and 1))) and 15
            val step = steps[index]
            // Match the encoder's integer rounding for each bit independently.
            var delta = step shr 3
            if (code and 4 != 0) delta += step
            if (code and 2 != 0) delta += step shr 1
            if (code and 1 != 0) delta += step shr 2
            value = (if (code and 8 != 0) value - delta else value + delta).coerceIn(-32768, 32767)
            index = (index + adjust[code and 7]).coerceIn(0, steps.lastIndex)
            buffer[dest++] = value.toByte()
            buffer[dest++] = (value shr 8).toByte()
        }
    }

    private fun ByteArray.u8(at: Int) = get(at).toInt() and 255
    private fun ByteArray.le16(at: Int) = u8(at) or (u8(at + 1) shl 8)

    private companion object {
        const val FRAME_BYTES = 256 * 2
        val adjust = intArrayOf(-1, -1, -1, -1, 2, 4, 6, 8)
        val steps = intArrayOf(
            7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
            50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
            253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
            1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024,
            3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493,
            10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
            27086, 29794, 32767
        )
    }
}
