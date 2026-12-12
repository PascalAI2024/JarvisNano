package com.ingeniousdigital.jarvisnano.llm

import java.io.ByteArrayInputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder.LITTLE_ENDIAN
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.awaitCancellation
import kotlinx.coroutines.cancelAndJoin
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.flow
import kotlinx.coroutines.flow.flowOf
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeout
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class PhoneLlmTest {
    @get:Rule val temporary = TemporaryFolder()
    private val root by lazy { temporary.newFolder() }
    private val caches by lazy { temporary.newFolder() }
    private val store by lazy { ModelStore(root, caches) { 10L shl 30 } }

    private fun modelBytes(): ByteArray = ByteBuffer.allocate(32 * 1024).order(LITTLE_ENDIAN)
        .put("LITERTLM".toByteArray()).putInt(1).putLong(24, 512L).array()

    private fun document(
        bytes: ByteArray = modelBytes(),
        name: String? = "test.litertlm",
        size: Long? = bytes.size.toLong(),
    ) = ModelSource(name, size) { ByteArrayInputStream(bytes) }

    private suspend fun install(source: ModelSource = document()) =
        store.install(source, { _, _ -> }, {})

    private class FakeEngine(
        val send: (String, Int) -> Flow<String> = { _, _ -> flowOf(" hi", " there ") },
    ) : TextEngine {
        var closes = 0
        override fun generate(prompt: String, maxTokens: Int) = send(prompt, maxTokens)
        override fun close() { closes++ }
    }

    private fun phone(open: (LlmBackend) -> TextEngine) =
        PhoneLlm({ store }, { _, backend -> open(backend) }, { error("unexpected URI") })

    private suspend fun fails(code: LlmError, block: suspend () -> Unit) {
        val failure = runCatching { block() }.exceptionOrNull() as LlmException
        assertEquals(code, failure.code)
        assertEquals(code.description, failure.message)
        assertNull(failure.cause)
    }

    @Test fun importUsesPrivateNamesAndReplacesCacheOnlyAfterPublication() = runBlocking {
        val progress = mutableListOf<Pair<Long, Long?>>()
        val info = store.install(document(name = "../../a\nb.LITERTLM", size = null), { done, total ->
            progress.add(done to total)
        }, {})
        assertEquals(listOf(0L to null, 32768L to null), progress)
        assertEquals("....ab.litertlm", info.name)
        val first = store.current()!!
        assertEquals(root, first.file.parentFile)
        assertTrue(first.cache.mkdirs())
        first.cache.resolve("compiled").writeText("cached")
        val replacement = store.install(document(name = null), { _, _ -> }, {
            assertTrue(first.file.exists())
            assertTrue(first.cache.exists())
        })
        assertFalse(first.file.exists())
        assertFalse(first.cache.exists())
        assertEquals(replacement, ModelStore(root, caches).current()?.info)
        root.resolve("weights-123.litertlm").writeText("partial")
        root.resolve("pending").writeText("stale")
        store.current()
        assertEquals(2, root.listFiles()!!.size)
    }

    @Test fun corruptTruncatedOversizeAndInterruptedCopiesPreserveExistingModel() = runBlocking {
        install()
        val previous = store.current()
        for (source in listOf(
            document(name = "model.bin"),
            document(size = (8L shl 30) + 1),
            document(size = 32769),
            document(size = 32767),
            document(ByteArray(12), size = null),
            document(ByteArray(32768)),
            document(modelBytes().apply { this[8] = 2 }),
            document(modelBytes().apply { this[26] = 1 }, size = null),
        )) {
            fails(LlmError.INVALID_MODEL) { install(source) }
        }
        fails(LlmError.STORAGE) {
            ModelStore(root, caches) { 128L shl 20 }.install(document(), { _, _ -> }, {})
        }
        val failure = runCatching {
            store.install(document(), { done, _ -> if (done > 0) throw CancellationException() }, {
                error("must never publish a cancelled import")
            })
        }.exceptionOrNull()
        assertTrue(failure is CancellationException)
        assertEquals(2, root.listFiles()!!.size)
        assertEquals(previous, store.current())
    }

    @Test fun loadIsExplicitAndIdempotentAndSwitchDoesNotFallback() = runBlocking {
        val cpu = FakeEngine()
        var opens = 0
        val llm = phone {
            opens++
            if (it == LlmBackend.GPU) error("sensitive native details")
            cpu
        }
        fails(LlmError.NOT_READY) { llm.load() }
        install()
        fails(LlmError.NOT_READY) { llm.reply("Hi") }
        llm.load()
        llm.load()
        assertEquals(1, opens)
        assertEquals("hi there", llm.reply("Hi"))
        fails(LlmError.GPU) { llm.load(LlmBackend.GPU) }
        assertEquals(1, cpu.closes)
        assertFalse(llm.isReady)
        assertEquals(2, opens)
        llm.deleteModel()
        assertNull(llm.modelInfo())
    }

    @Test fun limitsUseUtf8BytesAndBoundOutputAndHideNativeFailures() = runBlocking {
        install()
        val llm = phone {
            FakeEngine { prompt, limit ->
                when (prompt) {
                    "long" -> flowOf("x".repeat(32_769))
                    "blank" -> flowOf(" ")
                    "error" -> error("provider path")
                    else -> flowOf(limit.toString())
                }
            }
        }
        llm.load()
        val exact = "é".repeat(PhoneLlm.MAX_PROMPT_BYTES / 2)
        assertEquals("512", llm.reply(exact, 512))
        for (invalid in listOf("", " ", "a\u0000b", exact + "x")) {
            fails(LlmError.INVALID_INPUT) { llm.reply(invalid) }
        }
        for (limit in listOf(0, 513)) fails(LlmError.INVALID_INPUT) { llm.reply("Hi", limit) }
        for (invalid in listOf("long", "blank", "error")) {
            fails(LlmError.INFERENCE) { llm.reply(invalid) }
        }
        assertEquals("1", llm.reply("hi", 1))
    }

    @Test fun cancellationReleasesTheSingleDecodeSlotAndUnloadClosesOnce() = runBlocking {
        install()
        val started = CompletableDeferred<Unit>()
        val stopped = CompletableDeferred<Unit>()
        val engine = FakeEngine { prompt, _ ->
            if (prompt == "hold") flow {
                try {
                    started.complete(Unit)
                    awaitCancellation()
                } finally {
                    stopped.complete(Unit)
                }
            } else flowOf("ready")
        }
        val llm = phone { engine }
        llm.load()
        withTimeout(5_000) {
            val pending = launch { llm.reply("hold") }
            started.await()
            fails(LlmError.BUSY) { llm.reply("another") }
            pending.cancelAndJoin()
            stopped.await()
            assertEquals("ready", llm.reply("again"))
            llm.unload()
            llm.unload()
            assertEquals(1, engine.closes)
            assertNull(llm.backend)
        }
    }
}
