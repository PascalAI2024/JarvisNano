package com.ingeniousdigital.jarvisnano.speech

import java.io.File
import java.io.InputStream
import java.nio.file.Files
import java.nio.file.StandardCopyOption.ATOMIC_MOVE
import java.security.MessageDigest
import java.util.zip.ZipFile

/**
 * One official offline model, from https://alphacephei.com/vosk/models/.
 * Authenticate the entire ZIP before parsing it. Only fixed, bounded entries reach disk.
 * The caller serializes reads, imports, removal and native recognition.
 */
internal class EnglishPack(private val root: File) {
    val model = root.resolve(NAME)
    private val archive = root.resolve("incoming.zip")
    private val staging = root.resolve("incoming")

    fun installed(): Boolean {
        clearStaging()
        return complete(model)
    }

    private fun complete(dir: File) = files.all { (path, size) ->
        val file = dir.resolve(path)
        file.isFile && file.length() == size.toLong()
    }

    fun remove() {
        if (!root.deleteRecursively()) throw SpeechException(SpeechError.STORAGE)
    }

    private fun clearStaging() {
        if ((archive.exists() && !archive.delete()) || !staging.deleteRecursively()) {
            throw SpeechException(SpeechError.STORAGE)
        }
    }

    fun install(open: () -> InputStream, checkActive: () -> Unit) {
        if (!root.isDirectory && !root.mkdirs()) throw SpeechException(SpeechError.STORAGE)
        clearStaging()
        if (root.usableSpace < 160L * 1024 * 1024) throw SpeechException(SpeechError.STORAGE)
        val buffer = ByteArray(64 * 1024)
        try {
            val digest = MessageDigest.getInstance("SHA-256")
            open().use { source ->
                archive.outputStream().use { output ->
                    copyExactly(source, ARCHIVE_BYTES, buffer, checkActive) { count ->
                        digest.update(buffer, 0, count)
                        output.write(buffer, 0, count)
                    }
                }
            }
            if (digest.digest().joinToString("") { "%02x".format(it) } != SHA256) {
                throw SpeechException(SpeechError.ARCHIVE)
            }
            if (complete(model)) return
            ZipFile(archive).use { zip ->
                for ((path, size) in files) {
                    checkActive()
                    val entry = zip.getEntry("$NAME/$path")
                    if (entry == null || entry.size != size.toLong()) throw SpeechException(SpeechError.ARCHIVE)
                    val file = staging.resolve(path)
                    val parent = file.parentFile!!
                    if (!parent.isDirectory && !parent.mkdirs()) throw SpeechException(SpeechError.STORAGE)
                    zip.getInputStream(entry).use { input ->
                        file.outputStream().use { output ->
                            copyExactly(input, size, buffer, checkActive) { count ->
                                output.write(buffer, 0, count)
                            }
                            output.fd.sync()
                        }
                    }
                }
            }
            checkActive()
            if (!complete(staging)) throw SpeechException(SpeechError.ARCHIVE)
            if (!model.deleteRecursively()) throw SpeechException(SpeechError.STORAGE)
            Files.move(staging.toPath(), model.toPath(), ATOMIC_MOVE)
        } finally {
            archive.delete()
            staging.deleteRecursively()
        }
    }

    private inline fun copyExactly(
        input: InputStream,
        size: Int,
        buffer: ByteArray,
        checkActive: () -> Unit,
        write: (Int) -> Unit,
    ) {
        var remaining = size
        while (remaining > 0) {
            checkActive()
            val count = input.read(buffer, 0, minOf(buffer.size, remaining))
            if (count <= 0) throw SpeechException(SpeechError.ARCHIVE)
            remaining -= count
            write(count)
        }
        checkActive()
        if (input.read() != -1) throw SpeechException(SpeechError.ARCHIVE)
    }

    private companion object {
        const val NAME = "vosk-model-small-en-us-0.15"
        const val ARCHIVE_BYTES = 41_205_931
        const val SHA256 = "30f26242c4eb449f948e42cb302dd7a686cb29a3423a8367f99ff41780942498"
        val files = mapOf(
            "am/final.mdl" to 15_962_575,
            "graph/disambig_tid.int" to 102,
            "graph/HCLr.fst" to 22_416_994,
            "graph/Gr.fst" to 24_013_795,
            "graph/phones/word_boundary.int" to 1_761,
            "conf/model.conf" to 290,
            "conf/mfcc.conf" to 131,
            "ivector/splice.conf" to 35,
            "ivector/final.dubm" to 168_048,
            "ivector/global_cmvn.stats" to 1_080,
            "ivector/final.ie" to 8_288_887,
            "ivector/online_cmvn.conf" to 95,
            "ivector/final.mat" to 44_975,
            "README" to 199,
        )
    }
}
