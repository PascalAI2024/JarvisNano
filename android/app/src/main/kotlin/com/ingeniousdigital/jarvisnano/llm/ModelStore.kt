package com.ingeniousdigital.jarvisnano.llm

import java.io.DataInputStream
import java.io.DataOutputStream
import java.io.EOFException
import java.io.File
import java.io.InputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.file.Files
import java.nio.file.StandardCopyOption.ATOMIC_MOVE
import java.nio.file.StandardCopyOption.REPLACE_EXISTING
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.runInterruptible

internal data class ModelSource(val name: String?, val size: Long?, val open: () -> InputStream)

internal data class InstalledModel(val info: ModelInfo, val file: File, val cache: File)

/**
 * All calls run under PhoneLlm's lock. A provider controls only the displayed label.
 * Publish one small manifest atomically after the copy, then retire the old weights.
 */
internal class ModelStore(
    private val root: File,
    private val caches: File,
    private val available: () -> Long = { root.usableSpace },
) {
    private val active = root.resolve("active")
    private val pending = root.resolve("pending")

    fun current(): InstalledModel? {
        val model = if (active.isFile) {
            DataInputStream(active.inputStream()).use {
                val id = it.readUTF()
                val info = ModelInfo(it.readUTF(), it.readLong())
                val file = root.resolve(id)
                if (!id.matches(Regex("weights-[0-9]+[.]litertlm")) ||
                    info.bytes !in MIN_SIZE..MAX_SIZE || !file.isFile || file.length() != info.bytes
                ) throw LlmException(LlmError.INVALID_MODEL)
                InstalledModel(info, file, caches.resolve(id))
            }
        } else null
        // Recover abandoned staging files after process death.
        discardOthers(model?.file)
        return model
    }

    fun remove() {
        Files.deleteIfExists(active.toPath())
        if (!discardOthers(null)) throw LlmException(LlmError.STORAGE)
    }

    private fun discardOthers(keep: File?): Boolean {
        pending.delete()
        val stale = root.listFiles().orEmpty().filter { it.name.startsWith("weights-") && it != keep }
        val oldCaches = caches.listFiles().orEmpty().filter { it.name != keep?.name }
        return (stale + oldCaches).map { it.deleteRecursively() }.all { it }
    }

    suspend fun install(
        source: ModelSource,
        onProgress: (Long, Long?) -> Unit,
        beforePublish: () -> Unit,
    ): ModelInfo {
        val name = source.name ?: "model.litertlm"
        if (!name.endsWith(".litertlm", ignoreCase = true) ||
            (source.size != null && source.size !in MIN_SIZE..MAX_SIZE)
        ) throw LlmException(LlmError.INVALID_MODEL)
        val label = name.dropLast(9).take(100).filter {
            it.isLetterOrDigit() || it in " ._-()+"
        }.trim().ifBlank { "model" } + ".litertlm"
        if (!root.isDirectory && !root.mkdirs()) throw LlmException(LlmError.STORAGE)
        // Clean a previous interrupted copy even if the app imports before querying status.
        current()
        if (available() < (source.size ?: MIN_SIZE) + RESERVE) throw LlmException(LlmError.STORAGE)
        val file = File.createTempFile("weights-", ".litertlm", root)
        var committed = false
        try {
            val context = currentCoroutineContext()
            val size = runInterruptible {
                copy(source, file, onProgress) { context.ensureActive() }
            }
            val info = ModelInfo(label, size)
            pending.outputStream().use { raw ->
                val manifest = DataOutputStream(raw)
                manifest.writeUTF(file.name)
                manifest.writeUTF(info.name)
                manifest.writeLong(info.bytes)
                raw.fd.sync()
            }
            context.ensureActive()
            beforePublish()
            Files.move(pending.toPath(), active.toPath(), ATOMIC_MOVE, REPLACE_EXISTING)
            committed = true
            discardOthers(file)
            return info
        } finally {
            if (!committed) file.delete()
            pending.delete()
        }
    }

    private fun copy(
        source: ModelSource,
        file: File,
        progress: (Long, Long?) -> Unit,
        checkActive: () -> Unit,
    ): Long {
        var total = 0L
        val expected = source.size
        progress(0L, expected)
        DataInputStream(source.open()).use { input ->
            // LiteRT-LM v1 has a 32-byte prefix, followed by a little-endian FlatBuffer.
            val prefix = ByteArray(32)
            try {
                input.readFully(prefix)
            } catch (_: EOFException) {
                throw LlmException(LlmError.INVALID_MODEL)
            }
            val header = ByteBuffer.wrap(prefix).order(ByteOrder.LITTLE_ENDIAN)
            val headerEnd = header.getLong(24)
            if (!prefix.copyOf(8).contentEquals("LITERTLM".toByteArray()) ||
                header.getInt(8) != 1 || headerEnd !in 33L until (expected ?: MAX_SIZE)
            ) throw LlmException(LlmError.INVALID_MODEL)

            file.outputStream().use { output ->
                output.write(prefix)
                total = prefix.size.toLong()
                val block = ByteArray(256 * 1024)
                var next = STEP
                while (true) {
                    checkActive()
                    val count = input.read(block)
                    if (count < 0) break
                    total += count
                    if (count == 0 || total > (expected ?: MAX_SIZE)) {
                        throw LlmException(LlmError.INVALID_MODEL)
                    }
                    output.write(block, 0, count)
                    if (total >= next) {
                        if (available() < RESERVE) throw LlmException(LlmError.STORAGE)
                        progress(total, expected)
                        next = total + STEP
                    }
                }
                if (total < MIN_SIZE || headerEnd >= total || expected != null && total != expected) {
                    throw LlmException(LlmError.INVALID_MODEL)
                }
                output.fd.sync()
            }
        }
        progress(total, expected)
        return total
    }

    private companion object {
        const val MIN_SIZE = 16L * 1024
        const val MAX_SIZE = 8L * 1024 * 1024 * 1024
        const val RESERVE = 128L * 1024 * 1024
        const val STEP = 4L * 1024 * 1024
    }
}
