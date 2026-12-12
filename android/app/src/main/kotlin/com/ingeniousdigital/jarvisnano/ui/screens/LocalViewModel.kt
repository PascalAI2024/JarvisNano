package com.ingeniousdigital.jarvisnano.ui.screens

import android.app.Application
import android.net.Uri
import androidx.compose.runtime.*
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.ingeniousdigital.jarvisnano.App
import com.ingeniousdigital.jarvisnano.ble.PhoneTransfer
import com.ingeniousdigital.jarvisnano.data.NanoException
import com.ingeniousdigital.jarvisnano.llm.*
import com.ingeniousdigital.jarvisnano.speech.*
import kotlinx.coroutines.*
import kotlinx.coroutines.flow.*

/** Activity-scoped. Never persist turns, PCM, or a request to listen across process death. */
class LocalViewModel(app: Application) : AndroidViewModel(app) {
    private val llm = App.get().phoneLlm
    private val speech = SpeechPack(app)
    private val nano = App.get().nanoClient
    val link = App.get().bleClient
    private var task: Job? = null
    private var remoteSession: Long? = null
    var progress by mutableStateOf<Float?>(null)
        private set
    var operation by mutableStateOf("")
        private set
    var model by mutableStateOf<ModelInfo?>(null)
        private set
    var selected by mutableStateOf(llm.backend ?: LlmBackend.CPU)
    var ready by mutableStateOf(llm.isReady)
        private set
    var speechReady by mutableStateOf(false)
        private set
    var readAloud by mutableStateOf(false)
    var issue by mutableStateOf<String?>(null)
    var info by mutableStateOf<String?>(null)
    var input by mutableStateOf("")
    var shortcut by mutableStateOf("Give me one original idea for a 10 minute break in under 45 characters.")
    var question by mutableStateOf("")
        private set
    var answer by mutableStateOf("")
        private set
    var elapsed by mutableLongStateOf(0L)
        private set
    var serving by mutableStateOf(false)
        private set
    val busy get() = operation.isNotEmpty()
    val paired get() = nano.hasToken
    private val clips = PhoneTransfer()

    private var expiry: Job? = null
    private fun clearClip() {
        expiry?.cancel()
        expiry = null
        clips.reset()
    }

    init {
        run("Checking storage") {
            model = llm.modelInfo()
            speechReady = speech.installed()
        }
        viewModelScope.launch {
            link.state.map { if (it.ready) it.session else null }.distinctUntilChanged().collect {
                clearClip()
                if (remoteSession != null && remoteSession != it) task?.cancel()
                serving = false
            }
        }
        viewModelScope.launch {
            link.packets.collect { bytes ->
                try {
                    if (!serving || !link.state.value.ready) return@collect
                    when (bytes.firstOrNull()?.toInt()?.toChar()) {
                        'Q' -> if (bytes.size == 1) respond(shortcut)
                        'B', 'A', 'P', 'Z' -> if (speechReady) {
                            val kind = bytes[0].toInt().toChar()
                            if (kind == 'B') {
                                clearClip()
                                expiry = viewModelScope.launch {
                                    delay(20_000)
                                    clips.reset()
                                    issue = "Audio transfer timed out. Hold BOOT to try again."
                                }
                            }
                            clips.receive(bytes)?.let {
                                if (kind == 'P') {
                                    link.write(it)
                                } else {
                                    clearClip()
                                    respond("", it)
                                }
                            }
                        }
                    }
                } catch (e: NanoException) {
                    clearClip()
                    issue = e.message
                } finally {
                    bytes.fill(0)
                }
            }
        }
    }

    fun clear() {
        answer = ""
        question = ""
        input = ""
        elapsed = 0
        issue = null
        info = null
    }

    fun install(uri: Uri) = run("Copying model") {
        model = llm.importModel(uri) { done, size ->
            progress = size?.takeIf { it > 0 }?.let { (done.toFloat() / it).coerceIn(0f, 1f) }
        }
        clear()
    }
    fun delete() = run("Removing model") {
        llm.deleteModel()
        model = null
        clear()
    }
    fun toggle() = run(if (ready) "Unloading" else "Loading on " + selected.name) {
        if (llm.isReady) llm.unload() else llm.load(selected)
    }
    fun installSpeech(uri: Uri) = run("Checking speech pack") {
        speech.importPack(uri)
        speechReady = speech.installed()
    }
    fun removeSpeech() = run("Removing speech pack") {
        speech.remove()
        speechReady = false
    }
    fun stop() { task?.cancel() }

    fun send() = run("Sending preview") {
        val state = link.state.value
        if (state.active) link.sendMessage(answer)
        else nano.sendMessage(answer, "Local AI")
        info = "Preview sent"
    }
    fun switchRadio() = run("Requesting local mode") {
        nano.requestPhoneMode()
        info = "Requested. When Nano shows Pair, tap Connect."
    }
    fun serve() = run("Updating link") {
        val state = link.state.value
        val next = !serving
        val flags = if (!next) 0 else if (speechReady && state.payloadLimit >= 134) 3 else 1
        link.write(byteArrayOf('R'.code.toByte(), flags.toByte()))
        clearClip()
        serving = next && state.session == link.state.value.session && link.state.value.ready
    }

    fun ask() = run("Thinking") { generate(input.trim()) }

    private suspend fun respond(prompt: String, clip: ByteArray? = null) {
        if (busy || !ready || !serving) {
            clip?.fill(0)
            if (serving && link.state.value.ready) link.sendExpression("working", "PHONE BUSY")
            return
        }
        val session = link.state.value.session
        remoteSession = session
        run(if (clip == null) "Thinking" else "Transcribing") {
            try {
                val text = if (clip == null) prompt else try {
                    speech.transcribe(clip)
                } finally {
                    clip.fill(0)
                }
                operation = "Thinking"
                generate(text)
                if (serving && link.state.value.session == session && link.state.value.ready) {
                    link.sendMessage(answer)
                }
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                if (serving && link.state.value.session == session && link.state.value.ready) {
                    link.sendExpression("oops", "CHECK PHONE")
                }
                throw e
            }
            if (readAloud) play()
        }
    }

    private suspend fun generate(prompt: String) {
        question = prompt
        answer = ""
        elapsed = 0
        val start = android.os.SystemClock.elapsedRealtime()
        val prefix = "Answer in plain text. Start with the direct answer in 48 characters or fewer.\n"
        val request = if (remoteSession != null && (prefix + prompt).toByteArray().size <= PhoneLlm.MAX_PROMPT_BYTES)
            prefix + prompt else prompt
        llm.generate(request, if (remoteSession == null) 256 else 96).collect { answer += it }
        answer = answer.replace(Regex("\\*\\*([^*\\n]+)\\*\\*"), "$1")
        elapsed = android.os.SystemClock.elapsedRealtime() - start
    }

    fun listen() = run("Reading aloud") { play() }

    private suspend fun play() {
        operation = "Reading aloud"
        speak(getApplication(), answer)
    }

    private fun run(label: String, block: suspend () -> Unit) {
        if (busy) return
        issue = null
        info = null
        operation = label
        task = viewModelScope.launch {
            try {
                block()
            } catch (cancel: CancellationException) {
                info = "Stopped"
                throw cancel
            } catch (e: Exception) {
                issue = when (e) {
                    is LlmException, is NanoException, is SpeechException -> e.message
                    else -> "Operation interrupted. Please try again."
                }
            } finally {
                ready = llm.isReady
                progress = null
                operation = ""
                remoteSession = null
            }
        }
    }

    override fun onCleared() {
        clearClip()
        link.disconnect()
        super.onCleared()
    }
}
