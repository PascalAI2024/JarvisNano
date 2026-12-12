package com.ingeniousdigital.jarvisnano.speech

import android.content.ContentResolver
import android.content.Context
import android.net.Uri
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.runInterruptible
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import org.vosk.LibVosk
import org.vosk.LogLevel
import org.vosk.Model
import org.vosk.Recognizer

enum class SpeechError(val description: String) {
    ARCHIVE("Choose the original vosk-model-small-en-us-0.15.zip from the Vosk models page."),
    STORAGE("Check phone storage. Import needs 160 MiB of free space."),
    MISSING("Import the English speech pack first."),
    AUDIO("Send up to eight seconds of 16 kHz mono PCM from Nano."),
    BUSY("The phone is still processing speech."),
    EMPTY("No speech detected. Try a shorter phrase near Nano."),
    DECODE("Could not transcribe the Nano recording on this phone."),
    VOICE("Check that an offline English voice is installed on the phone."),
}

class SpeechException(val code: SpeechError) : Exception(code.description)

/** Local recognition of bounded Nano recordings. Never opens the phone microphone. */
class SpeechPack(context: Context) {
    private val app = context.applicationContext
    private val pack by lazy { EnglishPack(app.noBackupFilesDir.resolve("speech")) }

    suspend fun installed(): Boolean = manage(SpeechError.STORAGE) { pack.installed() }

    suspend fun importPack(uri: Uri) = manage(SpeechError.ARCHIVE) {
        if (uri.scheme != ContentResolver.SCHEME_CONTENT) throw SpeechException(SpeechError.ARCHIVE)
        val job = currentCoroutineContext()
        runInterruptible {
            pack.install({
                app.contentResolver.openInputStream(uri) ?: throw SpeechException(SpeechError.ARCHIVE)
            }, job::ensureActive)
        }
    }

    suspend fun remove() = manage(SpeechError.STORAGE) { pack.remove() }

    suspend fun transcribe(pcm: ByteArray): String = withContext(Dispatchers.IO) {
        checkRecording(pcm)
        if (!lock.tryLock()) throw SpeechException(SpeechError.BUSY)
        try {
            protect(SpeechError.DECODE) {
                if (!pack.installed()) throw SpeechException(SpeechError.MISSING)
                withTimeoutOrNull(20_000L) {
                    decode(pack.model.absolutePath, pcm)
                } ?: throw SpeechException(SpeechError.DECODE)
            }
        } finally {
            lock.unlock()
        }
    }

    private suspend fun <T> manage(error: SpeechError, action: suspend () -> T): T =
        withContext(Dispatchers.IO) {
            lock.withLock { protect(error, action) }
        }

    private companion object {
        // The files are shared even if a new Activity creates another SpeechPack.
        val lock = Mutex()
    }
}

internal fun checkRecording(pcm: ByteArray) {
    if (pcm.size !in 2..8 * 16_000 * 2 || pcm.size % 2 != 0) throw SpeechException(SpeechError.AUDIO)
}

internal suspend fun decode(path: String, pcm: ByteArray): String {
    val job = currentCoroutineContext()
    job.ensureActive()
    LibVosk.setLogLevel(LogLevel.WARNINGS)
    // Per-recording lifetime keeps the phone's RAM available to the LLM between turns.
    Model(path).use { model ->
        job.ensureActive()
        Recognizer(model, 16_000f).use { recognizer ->
            val segments = mutableListOf<String>()
            val block = ByteArray(3_200) // 100 ms of 16-bit mono, little-endian PCM
            try {
                for (offset in pcm.indices step block.size) {
                    job.ensureActive()
                    val count = minOf(pcm.size - offset, block.size)
                    pcm.copyInto(block, 0, offset, offset + count)
                    if (recognizer.acceptWaveForm(block, count)) segments.add(recognizer.result)
                }
                job.ensureActive()
                segments.add(recognizer.finalResult)
                return transcript(segments)
            } finally {
                block.fill(0)
            }
        }
    }
}

internal fun transcript(segments: List<String>): String {
    val text = segments.map {
        Json.parseToJsonElement(it).jsonObject["text"]?.jsonPrimitive
            ?.takeIf { part -> part.isString }?.content?.trim().orEmpty()
    }.filter { it.isNotEmpty() }.joinToString(" ")
    if (text.isBlank()) throw SpeechException(SpeechError.EMPTY)
    if (text.length > 1024) throw SpeechException(SpeechError.DECODE)
    return text
}

internal suspend fun <T> protect(error: SpeechError, action: suspend () -> T): T {
    try {
        return action()
    } catch (failure: CancellationException) {
        throw failure
    } catch (failure: SpeechException) {
        throw failure
    } catch (_: LinkageError) {
        throw SpeechException(error)
    } catch (_: Exception) {
        currentCoroutineContext().ensureActive()
        throw SpeechException(error)
    }
}
