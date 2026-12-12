package com.ingeniousdigital.jarvisnano.ble

import com.ingeniousdigital.jarvisnano.data.NanoException
import java.security.MessageDigest
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Test

class PhoneAudioTest {
    private val decoder = PhoneAudio()
    private val transfer = PhoneTransfer()
    private val poll = byteArrayOf(80, -1, -128)
    private val end = byteArrayOf(90)
    private fun begin(count: Int) = byteArrayOf(66, count.toByte(), (count shr 8).toByte())
    private fun frame(seq: Int) = ByteArray(134).apply {
        this[0] = 65
        this[1] = seq.toByte()
        this[2] = (seq shr 8).toByte()
    }

    private fun reject(bytes: ByteArray) {
        assertThrows(NanoException::class.java) { decoder.accept(bytes) }
    }

    private fun expectNext(next: Int, token: ByteArray = poll) {
        val expected = byteArrayOf(75, token[1], token[2], next.toByte(), (next shr 8).toByte())
        assertArrayEquals(expected, transfer.receive(token))
    }

    private fun refused(bytes: ByteArray) {
        assertThrows(NanoException::class.java) { transfer.receive(bytes) }
    }

    @Test fun droppedBlocksReplayFromFirstHoleAndDuplicatesNeverOverwriteAudio() {
        val frames = List(27) { seq -> frame(seq).apply { this[3] = (seq + 1).toByte() } }
        decoder.accept(begin(frames.size))
        frames.forEach { decoder.accept(it) }
        assertNull(transfer.receive(begin(frames.size)))
        for (i in 0 until 24) if (i != 3) assertNull(transfer.receive(frames[i]))
        expectNext(3)
        expectNext(3) // First K was lost.
        assertNull(transfer.receive(frame(1))) // A different predictor must not overwrite block 1.
        for (i in 3 until 24) assertNull(transfer.receive(frames[i]))
        expectNext(24, byteArrayOf(80, 0, 1))
        assertNull(transfer.receive(frames[25]))
        assertNull(transfer.receive(frames[24]))
        assertNull(transfer.receive(frames[26]))
        expectNext(25)
        assertNull(transfer.receive(frames[25]))
        assertNull(transfer.receive(frames[26]))
        assertNull(transfer.receive(frame(26)))
        expectNext(27)
        expectNext(27)
        assertArrayEquals(decoder.accept(end), transfer.receive(end))
        refused(poll)
        refused(end)
    }

    @Test fun repeatedOpenReplacesPartialTurnAndResetClosesIt() {
        refused(poll)
        refused(frame(0))
        refused(end)
        transfer.receive(begin(30))
        transfer.receive(frame(0).apply { this[3] = 123 })
        transfer.receive(begin(2))
        expectNext(0)
        transfer.receive(frame(0))
        transfer.receive(frame(1))
        assertArrayEquals(ByteArray(1024), transfer.receive(end))
        transfer.receive(begin(2))
        transfer.receive(frame(0))
        transfer.reset()
        refused(frame(1))
        refused(poll)
    }

    @Test fun everyWindowReportsTheFullLittleEndianIndexIncludingTheShortFinalWindow() {
        transfer.receive(begin(500))
        for (i in 0 until 500) {
            assertNull(transfer.receive(frame(i)))
            if ((i + 1) % 24 == 0) expectNext(i + 1)
        }
        expectNext(500)
        assertEquals(500 * 512, transfer.receive(end)!!.size)
    }

    @Test fun malformedPacketsAndPrematureCloseEraseEvenRecoverableTurns() {
        for (bad in listOf(
            byteArrayOf(), byteArrayOf(75), poll.copyOf(2), poll.copyOf(4), begin(1),
            begin(501), frame(2), frame(65535), frame(0).copyOf(133), frame(1).copyOf(135),
            frame(0).apply { this[5] = 89 }, frame(1).apply { this[133] = 16 }, end, end.copyOf(2)
        )) {
            transfer.receive(begin(2))
            transfer.receive(frame(0))
            refused(bad)
            refused(poll)
        }
        decoder.accept(begin(2))
        reject(poll)
    }

    @Test fun matchesFirmwareEncoderPredictorsForTwoCompleteBlocks() {
        // Captured from jr_phone_encode, starting at step 0 and carrying the
        // index across frames. Input sample s in 0..255 for each block was
        // ((317*s + 41*s*s + seed) & 65535) - 32768, seeds 41598 then 53107.
        // Digest uses every predicted int16 value emitted by C, including PCM[0].
        val first =
            "4100007e220077777767112232344343ffdf000000001010111222f2cf0001101111" +
                "f10f10101011f10c010111f10a011121af101111f11a01129f1021f11911119f1112" +
                "8f11118f11128f11228f11f228218f12f210210f12f210220f211f211f12f211f221" +
                "f211f221f221f212f3211e222f222ff222f2222ef222f3222ee222e2222ee202"
        val second =
            "410100734f57808000080008f19f0008000010101011212223f4df000001011111f2" +
                "8f01101011f10c01011111bf011111f21b1021f11a1021f11a11219f0112f11911f2" +
                "0812f11811f21821f118120f11228f12f210f210220f21f210f211220f221f211f12" +
                "1f221f221f221f222f311fe221f321f2222ef222e2222fe222f3222ee2322f03"
        assertNull(decoder.accept(begin(2)))
        assertNull(decoder.accept(first.hexToByteArray()))
        assertNull(decoder.accept(second.hexToByteArray()))
        val pcm = decoder.accept(end)!!
        assertEquals(1024, pcm.size)
        assertEquals(
            "4ec8de8a9bba1deb95982c2cb3315486503e3dda9307bb16287c8daf55628635",
            MessageDigest.getInstance("SHA-256").digest(pcm).toHexString()
        )
        reject(end)
        decoder.reset()
        assertEquals(126, pcm.first().toInt())
    }

    @Test fun boundsAndLittleEndianSequenceNumbersAreChecked() {
        for (n in listOf(0, 1, 501, 65535)) reject(begin(n))
        assertNull(decoder.accept(begin(500)))
        for (i in 0 until 500) assertNull(decoder.accept(frame(i)))
        assertArrayEquals(ByteArray(500 * 512), decoder.accept(end))
    }

    @Test fun lostDuplicateOrExcessFramesAbortTheEntireTurn() {
        reject(end)
        reject(frame(0))
        for (bad in listOf(begin(2), frame(0), frame(2), end, byteArrayOf(), byteArrayOf(88))) {
            decoder.accept(begin(2))
            decoder.accept(frame(0))
            reject(bad)
            reject(frame(1))
        }
        decoder.accept(begin(2))
        decoder.accept(frame(0))
        decoder.accept(frame(1))
        reject(frame(2))
        reject(end)
    }

    @Test fun malformedHeadersAndInvalidNibblesAreRejectedAndReset() {
        reject(begin(2).copyOf(2))
        reject(begin(2).copyOf(4))
        for (bad in listOf(frame(0).copyOf(133), frame(0).copyOf(135),
            frame(0).apply { this[5] = 89 }, frame(0).apply { this[133] = 16 })) {
            decoder.accept(begin(2))
            reject(bad)
        }
        decoder.accept(begin(2))
        decoder.accept(frame(0))
        decoder.accept(frame(1))
        reject(end.copyOf(2))
        decoder.accept(begin(2))
        decoder.reset()
        reject(frame(0))
    }

    @Test fun signedPredictorsSaturateAtBothLimits() {
        decoder.accept(begin(2))
        decoder.accept(frame(0).apply { this[4] = -128; this[5] = 88; this[6] = 127 })
        decoder.accept(frame(1).apply { this[3] = -1; this[4] = 127; this[5] = 88; this[6] = -9 })
        val pcm = decoder.accept(end)!!
        assertArrayEquals(byteArrayOf(0, -128, 0, -128, -4, 111), pcm.copyOfRange(0, 6))
        assertArrayEquals(byteArrayOf(-1, 127, -1, 127, 3, -112), pcm.copyOfRange(512, 518))
    }
}
