package com.ingeniousdigital.jarvisnano.llm

import com.google.ai.edge.litertlm.Backend
import com.google.ai.edge.litertlm.Content
import com.google.ai.edge.litertlm.ConversationConfig
import com.google.ai.edge.litertlm.Engine
import com.google.ai.edge.litertlm.EngineConfig
import com.google.ai.edge.litertlm.LogSeverity
import com.google.ai.edge.litertlm.Message
import com.google.ai.edge.litertlm.MessageCallback
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.flow

internal interface TextEngine : AutoCloseable {
    fun generate(prompt: String, maxTokens: Int): Flow<String>
}

internal class LiteRtEngine(model: InstalledModel, backend: LlmBackend) : TextEngine {
    private val engine: Engine

    init {
        val cache = model.cache.resolve(backend.name)
        if (!cache.isDirectory && !cache.mkdirs()) throw LlmException(LlmError.STORAGE)
        Engine.setNativeMinLogSeverity(LogSeverity.ERROR)
        engine = Engine(
            EngineConfig(
                modelPath = model.file.absolutePath,
                backend = when (backend) {
                    LlmBackend.CPU -> Backend.CPU()
                    LlmBackend.GPU -> Backend.GPU()
                },
                maxNumTokens = 2048,
                cacheDir = cache.absolutePath,
            ),
        )
        engine.initialize()
    }

    override fun generate(prompt: String, maxTokens: Int): Flow<String> = flow {
        val config = ConversationConfig(automaticToolCalling = false, maxOutputToken = maxTokens)
        engine.createConversation(config).use { conversation ->
            // Use the callback overload. The SDK's Flow wrapper in 0.16.1 calls an absent
            // SendChannel.close default bridge on some coroutines versions and hangs at EOS.
            val messages = Channel<Message>(maxTokens * 2 + 16)
            try {
                currentCoroutineContext().ensureActive()
                conversation.sendMessageAsync(prompt, object : MessageCallback {
                    override fun onMessage(message: Message) {
                        if (messages.trySend(message).isFailure) {
                            messages.close(LlmException(LlmError.INFERENCE))
                        }
                    }

                    override fun onDone() { messages.close(null) }
                    override fun onError(throwable: Throwable) { messages.close(throwable) }
                })
                for (message in messages) {
                    for (content in message.contents.contents) {
                        if (content is Content.Text) emit(content.text)
                    }
                }
            } catch (failure: Throwable) {
                // Cancelling a collector alone does not cancel a native request.
                conversation.cancelProcess()
                throw failure
            } finally {
                messages.cancel()
            }
        }
    }

    override fun close() = engine.close()
}
