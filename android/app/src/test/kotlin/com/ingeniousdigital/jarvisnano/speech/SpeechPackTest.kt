package com.ingeniousdigital.jarvisnano.speech

import java.io.ByteArrayInputStream
import java.io.InputStream
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class SpeechPackTest {
    @get:Rule val temporary = TemporaryFolder()

    @Test fun pcmMustContainWholeSamplesAndFitEightSeconds() {
        checkRecording(ByteArray(2))
        checkRecording(ByteArray(256_000))
        for (invalid in listOf(0, 1, 31_999, 256_002)) {
            val failure = assertThrows(SpeechException::class.java) { checkRecording(ByteArray(invalid)) }
            assertEquals(SpeechError.AUDIO, failure.code)
        }
    }

    @Test fun combinesAllEndpointsWithoutPartialGuesses() {
        assertEquals(
            "how are you",
            transcript(listOf("""{"text":" how "}""", """{"partial":"why"}""", """{"text":"are you "}""")),
        )
        val failure = assertThrows(SpeechException::class.java) { transcript(listOf("""{"text":""}""")) }
        assertEquals(SpeechError.EMPTY, failure.code)
    }

    @Test fun truncatedAndWrongDigestArchivesCannotReplaceAnExistingDirectory() {
        val root = temporary.newFolder()
        val pack = EnglishPack(root)
        assertTrue(pack.model.mkdir())
        val sentinel = pack.model.resolve("previous").apply { writeText("intact") }
        for (size in listOf(100, 41_205_931, 41_205_932)) {
            val failure = assertThrows(SpeechException::class.java) {
                pack.install({ ZeroStream(size) }, {})
            }
            assertEquals(SpeechError.ARCHIVE, failure.code)
            assertEquals("intact", sentinel.readText())
            assertEquals(listOf(pack.model), root.listFiles()!!.toList())
        }
        assertFalse(pack.installed())
        pack.remove()
        assertFalse(root.exists())
    }

    @Test fun interruptedImportAndOrphanedStagingAreCleanedUp() {
        val root = temporary.newFolder()
        val pack = EnglishPack(root)
        assertThrows(CancellationException::class.java) {
            pack.install({ ByteArrayInputStream(byteArrayOf(1)) }, { throw CancellationException() })
        }
        assertTrue(root.listFiles()!!.isEmpty())
        root.resolve("incoming.zip").writeText("partial")
        root.resolve("incoming").mkdir()
        assertFalse(pack.installed())
        assertTrue(root.listFiles()!!.isEmpty())
    }

    @Test fun compilerAndProviderFailuresNeverLeakPrivateStrings() = runBlocking {
        val result = runCatching {
            protect(SpeechError.DECODE) { error("private-path") }
        }.exceptionOrNull() as SpeechException
        assertNull(result.cause)
        assertEquals(SpeechError.DECODE.description, result.message)
    }

    // Exercise the exact published length without allocating a whole model.
    private class ZeroStream(var remaining: Int) : InputStream() {
        override fun read() = if (remaining-- > 0) 0 else -1
        override fun read(bytes: ByteArray, off: Int, len: Int): Int {
            if (remaining <= 0) return -1
            val count = minOf(remaining, len)
            bytes.fill(0, off, off + count)
            remaining -= count
            return count
        }
    }
}
