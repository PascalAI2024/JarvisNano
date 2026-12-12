package com.ingeniousdigital.jarvisnano.llm

import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.fold

enum class LlmBackend { CPU, GPU }

data class ModelInfo(val name: String, val bytes: Long)

/** Fixed messages are safe to show. Never forward provider errors, native logs, paths or prompts. */
enum class LlmError(val description: String) {
    INVALID_INPUT("Enter a short text prompt (up to 1,408 UTF-8 bytes) and request 1–512 tokens."),
    NOT_READY("Import and load a local model first."),
    BUSY("The phone is processing another request. Try again when it finishes."),
    INVALID_MODEL("Choose a complete .litertlm language model up to 8 GiB."),
    STORAGE("Check free space on the phone. Keep room for a private copy and its cache."),
    IMPORT("Could not read the model. Save it on the phone and choose it again."),
    LOAD("Could not load this model. Try a smaller, compatible .litertlm file."),
    GPU("GPU loading failed. Try CPU or choose a smaller model."),
    INFERENCE("The local model could not answer. Try a shorter prompt or reload on CPU."),
    UNSUPPORTED("Local inference requires a supported 64-bit Android runtime."),
}

class LlmException(val code: LlmError) : Exception(code.description)

/** Each collection starts an independent text-only conversation. Cancel the collector to stop. */
interface LocalLlm {
    val isReady: Boolean
    val backend: LlmBackend?

    fun generate(prompt: String, maxTokens: Int = 256): Flow<String>

    suspend fun reply(prompt: String, maxTokens: Int = 256): String =
        generate(prompt, maxTokens).fold(StringBuilder()) { answer, text ->
            answer.append(text)
        }.toString().trim()
}
