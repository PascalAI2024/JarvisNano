package com.ingeniousdigital.jarvisnano.llm

import android.content.ContentResolver
import android.content.Context
import android.net.Uri
import android.provider.OpenableColumns
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.buffer
import kotlinx.coroutines.flow.catch
import kotlinx.coroutines.flow.flow
import kotlinx.coroutines.flow.flowOn
import kotlinx.coroutines.runInterruptible
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext

/** Share one instance between the phone UI and local server. Explicit load only, no network fallback. */
class PhoneLlm internal constructor(
    storage: () -> ModelStore,
    private val open: (InstalledModel, LlmBackend) -> TextEngine,
    private val source: (Uri) -> ModelSource,
) : LocalLlm {
    private constructor(app: Context, resolver: ContentResolver) : this(
        storage = {
            ModelStore(app.noBackupFilesDir.resolve("phone-llm"), app.cacheDir.resolve("phone-llm"))
        },
        open = ::LiteRtEngine,
        source = { resolver.document(it) },
    )

    constructor(context: Context) : this(context.applicationContext, context.applicationContext.contentResolver)

    private val store by lazy(storage)
    private val lock = Mutex()
    private var engine: TextEngine? = null

    @Volatile
    override var backend: LlmBackend? = null
        private set
    override val isReady: Boolean get() = backend != null

    suspend fun modelInfo(): ModelInfo? = exclusive(LlmError.STORAGE) { store.current()?.info }

    /** Use ACTION_OPEN_DOCUMENT. Progress runs on IO. No lasting provider permission is needed. */
    suspend fun importModel(
        uri: Uri,
        onProgress: (Long, Long?) -> Unit = { _, _ -> },
    ): ModelInfo = exclusive(LlmError.IMPORT) {
        val document = runInterruptible { source(uri) }
        store.install(document, onProgress, ::release)
    }

    suspend fun load(backend: LlmBackend = LlmBackend.CPU) =
        exclusive(if (backend == LlmBackend.GPU) LlmError.GPU else LlmError.LOAD) {
            if (this.backend == backend) return@exclusive
            val model = store.current() ?: throw LlmException(LlmError.NOT_READY)
            release()
            currentCoroutineContext().ensureActive()
            // JNI initialization is blocking. If cancelled while inside it, retire the engine
            // immediately on return instead of publishing an unexpected ready state.
            val next = open(model, backend)
            try {
                currentCoroutineContext().ensureActive()
                engine = next
                this.backend = backend
            } finally {
                if (engine !== next) next.close()
            }
        }

    suspend fun unload() = withContext(NonCancellable) {
        exclusive(LlmError.LOAD) { release() }
    }

    suspend fun deleteModel() = exclusive(LlmError.STORAGE) {
        release()
        store.remove()
    }

    private fun release() {
        backend = null
        val previous = engine
        engine = null
        previous?.close()
    }

    /** A second caller must never build up an unbounded queue of stale phone/LAN prompts. */
    override fun generate(prompt: String, maxTokens: Int): Flow<String> = flow {
        if (prompt.length > MAX_PROMPT_BYTES || prompt.isBlank() || '\u0000' in prompt ||
            prompt.toByteArray().size > MAX_PROMPT_BYTES || maxTokens !in 1..MAX_OUTPUT_TOKENS
        ) throw LlmException(LlmError.INVALID_INPUT)
        if (!lock.tryLock()) throw LlmException(LlmError.BUSY)
        try {
            val current = engine ?: throw LlmException(LlmError.NOT_READY)
            var remaining = MAX_REPLY_CHARS
            var answered = false
            current.generate(prompt, maxTokens).collect { text ->
                if (text.length > remaining) throw LlmException(LlmError.INFERENCE)
                remaining -= text.length
                if (text.isNotBlank()) answered = true
                if (text.isNotEmpty()) emit(text)
            }
            if (!answered) throw LlmException(LlmError.INFERENCE)
        } finally {
            lock.unlock()
        }
    }.catch { throw safeError(it, LlmError.INFERENCE) }.flowOn(Dispatchers.IO).buffer(0)

    private suspend fun <T> exclusive(error: LlmError, operation: suspend () -> T): T =
        withContext(Dispatchers.IO) {
            lock.withLock {
                try {
                    operation()
                } catch (failure: Throwable) {
                    currentCoroutineContext().ensureActive()
                    throw safeError(failure, error)
                }
            }
        }

    companion object {
        // Reserve 512 output tokens and 128 tokens of template overhead in a 2,048-token window.
        const val MAX_PROMPT_BYTES = 1_408
        const val MAX_OUTPUT_TOKENS = 512
        private const val MAX_REPLY_CHARS = 32_768
    }
}

private fun safeError(failure: Throwable, fallback: LlmError): Throwable = when (failure) {
    is CancellationException, is LlmException -> failure
    is LinkageError -> LlmException(LlmError.UNSUPPORTED)
    is Exception -> LlmException(fallback)
    else -> failure
}

private fun ContentResolver.document(uri: Uri): ModelSource {
    if (uri.scheme != ContentResolver.SCHEME_CONTENT) throw LlmException(LlmError.INVALID_MODEL)
    val columns = arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE)
    var name: String? = null
    var size: Long? = null
    query(uri, columns, null, null, null)?.use { cursor ->
        if (cursor.moveToFirst()) {
            val label = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
            val length = cursor.getColumnIndex(OpenableColumns.SIZE)
            if (label >= 0) name = cursor.getString(label)
            if (length >= 0 && !cursor.isNull(length)) size = cursor.getLong(length).takeIf { it >= 0L }
        }
    }
    return ModelSource(name, size) { openInputStream(uri) ?: throw LlmException(LlmError.IMPORT) }
}
