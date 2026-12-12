package com.ingeniousdigital.jarvisnano.data

import android.content.Context
import java.io.IOException
import java.net.InetAddress
import java.net.Proxy
import java.net.UnknownHostException
import java.util.UUID
import java.util.concurrent.TimeUnit
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.put
import okhttp3.Dns
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.RequestBody.Companion.toRequestBody

/** Only local, displayable errors cross this boundary, never response text or request headers. */
class NanoException(override val message: String, val status: Int = 0) : IOException(message)

object NanoExpressions {
    val themes = listOf("Cyber", "Vintage", "Clay", "Nova", "Ruby", "Vega", "Iris")
    val moods = listOf(
        "hello", "curious", "thinking", "happy", "proud", "oops", "sleepy", "love",
        "listening", "scanning", "wink", "laughing", "alert", "working", "success", "party"
    )

    // Firmware keeps Cyber's original unqualified names.
    fun id(theme: String, mood: String) = if (theme == "Cyber") mood else theme.lowercase() + "." + mood
    internal val all = themes.flatMap { theme -> moods.map { id(theme, it) } }.toSet()
}

private val unsafeText = Regex("[^A-Za-z0-9_.:/?!+,'()&% -]+")
private val links = Regex("https?://\\S*|<script\\b[^>]*>", RegexOption.IGNORE_CASE)
private val whitespace = Regex(" +")

/** Match jarvisctl's glyph set. Limits exclude the terminating byte on the device. */
internal fun glassText(text: String, limit: Int) = text
    .replace(Regex("[—–·•]"), "-").replace(Regex("[‘’“”]"), "'").replace("…", "...")
    .replace(links, "").replace(unsafeText, " ").replace(whitespace, " ")
    .trim().take(limit).trimEnd()

private fun checkedToken(value: String): String {
    if (value.length !in 32..64 || value.any { it !in '!'..'~' }) {
        throw NanoException("Enter the 32–64 character Nano pairing token.")
    }
    return value
}

private val localDns = object : Dns {
    override fun lookup(hostname: String): List<InetAddress> =
        Dns.SYSTEM.lookup(hostname).filter(::isNanoAddress).ifEmpty { throw UnknownHostException() }
}

class NanoClient internal constructor(
    private val pairing: NanoPairing,
    client: OkHttpClient = OkHttpClient()
) {
    constructor(context: Context) : this(AndroidNanoPairing(context.applicationContext))

    private val http = client.newBuilder()
        .proxy(Proxy.NO_PROXY).dns(localDns)
        .followRedirects(false).followSslRedirects(false).retryOnConnectionFailure(false)
        .connectTimeout(4, TimeUnit.SECONDS).callTimeout(10, TimeUnit.SECONDS).build()
    private val json = Json { ignoreUnknownKeys = true }
    private val lock = Mutex()
    private val session = "android-" + UUID.randomUUID().toString().take(24)
    val host: String get() = pairing.host
    val hasToken: Boolean get() = host.isNotEmpty()

    private suspend fun <T> serialized(block: suspend () -> T): T = withContext(Dispatchers.IO) {
        lock.withLock {
            try {
                block()
            } catch (e: CancellationException) {
                throw e
            } catch (e: NanoException) {
                throw e
            } catch (_: IOException) {
                throw NanoException("Can't reach Nano. Check the address and Wi-Fi connection.")
            } catch (_: Exception) {
                throw NanoException("Could not use this pairing. Check Settings and try again.")
            }
        }
    }

    suspend fun saveSettings(host: String, token: String) = serialized {
        val target = nanoHost(host)
        if (token.isBlank() && this.host == target) return@serialized
        val candidate = checkedToken(token.trim())
        // Never overwrite a working key with an unverified paste.
        cockpit(target, candidate)
        pairing.replace(target, candidate)
    }

    suspend fun clearSettings() = serialized { pairing.clear() }

    /** A physical six-digit claim never carries the previous pairing credential.
     * Rotation requires a separate, explicitly confirmed call. */
    suspend fun pair(host: String, code: String, rotate: Boolean = false) = serialized {
        val target = nanoHost(host)
        if (!Regex("[0-9]{6}").matches(code)) throw NanoException("Enter the six digits on Nano.")
        val suffix = if (rotate) "?rotate=1" else ""
        val claim = request(target, "/api/pairing/claim$suffix", code = code)
        if (claim["ok"] != JsonPrimitive(true) || claim["one_time"] != JsonPrimitive(true)) invalid()
        val token = (claim["token"] as? JsonPrimitive)?.takeIf { it.isString }?.content ?: invalid()
        pairing.replace(target, checkedToken(token))
    }

    suspend fun getCockpit(): DeviceCockpit = getCockpit(host)

    internal suspend fun getCockpit(target: String): DeviceCockpit = serialized { cockpit(target) }

    private suspend fun cockpit(target: String, candidate: String? = null): DeviceCockpit {
        val snapshot = request(target, "/api/cockpit", candidate = candidate)
        if ("uptime_ms" !in snapshot || "voice" !in snapshot) invalid()
        return json.decodeFromJsonElement(DeviceCockpit.serializer(), snapshot)
    }

    suspend fun requestPhoneMode() {
        val target = host
        serialized {
            val ack = request(target, "/api/phone/local", payload = buildJsonObject {})
            if (ack["ok"] != JsonPrimitive(true) || ack["queued"] != JsonPrimitive(true)) invalid()
        }
    }

    suspend fun sendMessage(text: String, title: String = "Jarvis Nano") {
        val body = glassText(text, 48)
        if (body.isEmpty()) throw NanoException("The reply has no displayable text.")
        send("notice", glassText(title, 24).ifEmpty { "Jarvis Nano" }, body, 15000)
    }

    suspend fun sendExpression(id: String, caption: String = "") {
        if (id !in NanoExpressions.all) throw NanoException("Choose a supported expression.")
        send("expression", id, glassText(caption, 32), 6000)
    }

    private suspend fun send(kind: String, title: String, body: String, ttl: Int) {
        val target = host
        serialized {
            val state = request(target, "/api/brain/outbox?after=0")
            if (state["v"] != JsonPrimitive(1)) invalid()
            if (kind == "expression" && state["expressions"] != JsonPrimitive(true)) {
                throw NanoException("Update Nano firmware to use expressions.")
            }
            val seq = (state["next_inbox_seq"] as? JsonPrimitive)
                ?.takeUnless { it.isString }?.intOrNull?.takeIf { it > 0 } ?: invalid()
            val surface = state["surface"] as? JsonObject ?: invalid()
            val update = when (surface["active"]) {
                JsonPrimitive(false) -> false
                JsonPrimitive(true) -> {
                    if (surface["session"] != JsonPrimitive(session) ||
                        surface["kind"] != JsonPrimitive(kind) || surface["id"] != JsonPrimitive(kind)
                    ) throw NanoException("Nano is showing another card. Try again when it closes.", 409)
                    true
                }
                else -> invalid()
            }
            val envelope = buildJsonObject {
                put("v", 1)
                put("type", if (update) "surface.update" else "surface.present")
                put("seq", seq)
                put("session", session)
                put("id", kind)
                put("ttl_ms", ttl)
                put("payload", buildJsonObject {
                    put("kind", kind)
                    put("title", title)
                    put("body", body)
                    put("actions", JsonArray(emptyList()))
                })
            }
            // A conflicting writer may have opened a decision. Never replay a stale POST.
            val ack = request(target, "/api/brain/inbox", payload = envelope)
            if (ack["ok"] != JsonPrimitive(true) || ack["accepted"] != JsonPrimitive(true) ||
                ack["next_inbox_seq"] != JsonPrimitive(seq.toLong() + 1)) invalid()
        }
    }

    private suspend fun request(
        target: String, path: String, code: String? = null, payload: JsonObject? = null,
        candidate: String? = null
    ): JsonObject {
        if (target.isEmpty() || (code == null && candidate == null && target != host)) {
            throw NanoException("Pair this Nano in Settings first.")
        }
        val builder = Request.Builder().url("http://${nanoHost(target)}$path")
            .header("X-JarvisNano-Control", "1")
        if (code != null) {
            builder.header("X-JarvisNano-Pair-Code", code).post(ByteArray(0).toRequestBody())
        } else {
            builder.header("X-JarvisNano-Token", candidate ?: checkedToken(pairing.token(target)))
            if (payload != null) {
                builder.post(payload.toString().toRequestBody("application/json".toMediaType()))
            }
        }
        currentCoroutineContext().ensureActive()
        return http.newCall(builder.build()).execute().use { response ->
            val status = response.code
            if (status != (if (payload != null) 202 else 200)) {
                val message = when (status) {
                    401, 403 -> if (code != null) "Check the code and pairing window on Nano."
                        else "Nano refused the pairing. Check Settings."
                    409 -> if (code != null) "Nano already has a pairing key."
                        else "Nano is busy or the card changed. Try again."
                    423, 503 -> "Nano is busy. Try again in a moment."
                    else -> "Nano did not accept the request (HTTP $status)."
                }
                throw NanoException(message, status)
            }
            val source = response.body?.source() ?: invalid()
            if (source.request(8193L)) invalid()
            try {
                json.parseToJsonElement(source.readUtf8()).jsonObject
            } catch (_: IllegalArgumentException) {
                invalid()
            }
        }
    }

    private fun invalid(): Nothing = throw NanoException("Unexpected response from Nano.")
}
