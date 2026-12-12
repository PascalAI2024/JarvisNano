package com.ingeniousdigital.jarvisnano.speech

import android.content.Context
import android.speech.tts.TextToSpeech
import android.speech.tts.UtteranceProgressListener
import java.util.Locale
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull

private val speaker = Mutex()

/** Optional user-requested playback through an installed English voice marked offline by Android. */
suspend fun speak(context: Context, text: String): Unit = withContext(Dispatchers.Main.immediate) {
    val reply = text.trim().take(480).dropLastWhile { it.isHighSurrogate() }
    if (reply.isBlank()) throw SpeechException(SpeechError.EMPTY)
    if (!speaker.tryLock()) throw SpeechException(SpeechError.BUSY)
    try {
        protect(SpeechError.VOICE) {
            val ready = CompletableDeferred<Int>()
            val done = CompletableDeferred<Boolean>()
            val tts = TextToSpeech(context.applicationContext) { ready.complete(it) }
            try {
                if (withTimeoutOrNull(5_000) { ready.await() } != TextToSpeech.SUCCESS) {
                    throw SpeechException(SpeechError.VOICE)
                }
                val voice = tts.voices.orEmpty().filter {
                    !it.isNetworkConnectionRequired && it.locale.language == Locale.ENGLISH.language &&
                        TextToSpeech.Engine.KEY_FEATURE_NOT_INSTALLED !in it.features.orEmpty()
                }.maxByOrNull { if (it.locale == Locale.getDefault()) Int.MAX_VALUE else it.quality }
                    ?: throw SpeechException(SpeechError.VOICE)
                if (tts.setVoice(voice) != TextToSpeech.SUCCESS || tts.voice?.name != voice.name) {
                    throw SpeechException(SpeechError.VOICE)
                }
                tts.setOnUtteranceProgressListener(object : UtteranceProgressListener() {
                    override fun onStart(utteranceId: String?) = Unit
                    override fun onDone(utteranceId: String?) { done.complete(true) }
                    @Deprecated("Called by legacy TTS engines")
                    override fun onError(utteranceId: String?) { done.complete(false) }
                    override fun onError(utteranceId: String?, errorCode: Int) { done.complete(false) }
                    override fun onStop(utteranceId: String?, interrupted: Boolean) { done.complete(false) }
                })
                currentCoroutineContext().ensureActive()
                if (tts.speak(reply, TextToSpeech.QUEUE_FLUSH, null, "nano") != TextToSpeech.SUCCESS ||
                    withTimeoutOrNull(40_000) { done.await() } != true
                ) throw SpeechException(SpeechError.VOICE)
            } finally {
                try {
                    tts.stop()
                } finally {
                    tts.shutdown()
                }
            }
        }
    } finally {
        speaker.unlock()
    }
}
