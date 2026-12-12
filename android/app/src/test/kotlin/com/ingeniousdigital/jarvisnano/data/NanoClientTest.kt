package com.ingeniousdigital.jarvisnano.data

import java.net.InetAddress
import kotlinx.coroutines.runBlocking
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import okhttp3.OkHttpClient
import okhttp3.Protocol
import okhttp3.Request
import okhttp3.Response
import okhttp3.ResponseBody.Companion.toResponseBody
import okio.Buffer
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class NanoClientTest {
    private val secret = "test".repeat(9)
    private val pairing = object : NanoPairing {
        override var host = "nano.local"
        private var stored = secret
        override fun token(host: String): String {
            check(this.host == host)
            return stored
        }
        override fun replace(host: String, token: String) {
            this.host = host
            stored = token
        }
        override fun clear() {
            host = ""
            stored = ""
        }
    }
    private val requests = mutableListOf<Request>()
    private val replies = ArrayDeque<Pair<Int, String>>()
    private val client = NanoClient(pairing, OkHttpClient.Builder().addInterceptor { chain ->
        val req = chain.request()
        requests.add(req)
        val (status, body) = replies.removeFirst()
        Response.Builder().request(req).protocol(Protocol.HTTP_1_1)
            .code(status).message("test").body(body.toResponseBody()).build()
    }.build())

    private fun outbox(seq: Int, surface: String = """{"active":false}""") {
        replies.add(200 to """{"v":1,"expressions":true,"next_inbox_seq":$seq,"surface":$surface}""")
    }

    private fun accept(next: Int) {
        replies.add(202 to """{"ok":true,"accepted":true,"next_inbox_seq":$next}""")
    }

    private fun envelope(): JsonObject {
        val buf = Buffer()
        requests.last().body!!.writeTo(buf)
        return Json.parseToJsonElement(buf.readUtf8()).jsonObject
    }

    private suspend fun refused(block: suspend () -> Unit): NanoException {
        try {
            block()
            error("Expected refusal")
        } catch (e: NanoException) {
            assertFalse(e.message.contains(secret))
            return e
        }
    }

    @Test fun scopedSettingsRejectUrlsAndForgetWithoutSending() = runBlocking {
        assertEquals("nano.local", nanoHost("http://NANO.local:80/"))
        assertEquals("nano.local:8080", nanoHost("nano.local:8080"))
        assertFalse(isNanoAddress(InetAddress.getByName("192.0.2.1")))
        assertTrue(isNanoAddress(InetAddress.getByAddress(byteArrayOf(10, 0, 0, 1))))
        for (value in listOf("192.0.2.1", "remote.example", "nano.local/path", "nano.local?x",
            "https://nano.local", "u@nano.local", "nano.local:0", "nano.local:65536",
            "nano.local#frag", "nano.local\\bad", "nano.local:8080:99", "localhost")) {
            refused { client.saveSettings(value, secret) }
        }
        client.saveSettings("nano.local", "")
        refused { client.saveSettings("other.local", "") }
        refused { client.saveSettings("nano.local:8080", "") }
        refused { client.saveSettings("nano.local", "$secret\nX") }
        assertEquals("nano.local", client.host)
        client.clearSettings()
        refused { client.sendMessage("Hi") }
        assertFalse(client.hasToken)
        assertTrue(requests.isEmpty())
    }

    @Test fun replacementRequiresAValidCockpitBeforeChangingThePairing() = runBlocking {
        val candidate = "test".repeat(10)
        replies.add(403 to secret)
        assertEquals(403, refused { client.saveSettings("other.local", candidate) }.status)
        replies.add(200 to "{}")
        refused { client.saveSettings("other.local", candidate) }
        assertEquals("nano.local", client.host)
        assertEquals(secret, pairing.token("nano.local"))
        replies.add(200 to """{"uptime_ms":7,"voice":{"phase":"Listening"}}""")
        client.saveSettings("other.local", candidate)
        assertEquals("other.local", client.host)
        assertEquals(candidate, pairing.token("other.local"))
        assertTrue(requests.all { it.header("X-JarvisNano-Token") == candidate })
        assertTrue(requests.all { it.url.host == "other.local" && it.url.encodedPath == "/api/cockpit" })
        refused { client.getCockpit("nano.local") }
        assertEquals(3, requests.size)
    }

    @Test fun pairingNeverSendsOldTokenOrRotatesAutomatically() = runBlocking {
        refused { client.pair("new.local", "12345") }
        replies.add(409 to secret)
        assertEquals(409, refused { client.pair("new.local", "012345") }.status)
        assertEquals("nano.local", client.host)
        assertEquals("/api/pairing/claim", requests.single().url.encodedPath)
        assertNull(requests.single().url.query)
        val other = "b".repeat(64)
        replies.add(200 to """{"ok":true,"one_time":true,"token":"$other"}""")
        client.pair("new.local", "012345", rotate = true)
        assertEquals("rotate=1", requests.last().url.query)
        requests.forEach {
            assertNull(it.header("X-JarvisNano-Token"))
            assertEquals("012345", it.header("X-JarvisNano-Pair-Code"))
            assertEquals("1", it.header("X-JarvisNano-Control"))
        }
        replies.add(200 to """{"uptime_ms":7,"voice":{"phase":"Listening","unknown":42}}""")
        assertEquals("Listening", DeviceClient(nano = client).getCockpit("new.local").voice.phase)
        assertEquals("new.local", requests.last().url.host)
        assertEquals(other, requests.last().header("X-JarvisNano-Token"))
        assertNull(requests.last().header("X-JarvisNano-Pair-Code"))
    }

    @Test fun phoneModeRequiresAnExplicitPairedQueueAcknowledgment() = runBlocking {
        replies.add(202 to """{"ok":true}""")
        refused { client.requestPhoneMode() }
        replies.add(202 to """{"ok":true,"queued":true}""")
        client.requestPhoneMode()
        assertTrue(requests.all { it.method == "POST" && it.url.encodedPath == "/api/phone/local" })
        assertTrue(requests.all { it.header("X-JarvisNano-Token") == secret })
        assertTrue(requests.all { it.header("X-JarvisNano-Control") == "1" })
        assertTrue(envelope().isEmpty())
    }

    @Test fun replyUsesStrictEnvelopeAndPanelAlphabet() = runBlocking {
        outbox(12)
        accept(13)
        client.sendMessage("Try… \n https://example.com/skip  it — now! " + "a".repeat(50), "x".repeat(50))
        assertEquals("/api/brain/outbox?after=0", requests[0].url.encodedPath + "?" + requests[0].url.query)
        assertEquals("/api/brain/inbox", requests[1].url.encodedPath)
        assertTrue(requests.all { it.header("X-JarvisNano-Token") == secret })
        assertTrue(requests.all { it.header("X-JarvisNano-Control") == "1" })
        val card = envelope()
        assertEquals(setOf("v", "type", "seq", "session", "id", "ttl_ms", "payload"), card.keys)
        assertEquals(JsonPrimitive("surface.present"), card["type"])
        assertEquals(JsonPrimitive(12), card["seq"])
        val payload = card.getValue("payload").jsonObject
        assertEquals(JsonPrimitive("notice"), payload["kind"])
        assertTrue(payload.getValue("actions").jsonArray.isEmpty())
        assertEquals(JsonPrimitive("x".repeat(24)), payload["title"])
        val body = payload.getValue("body").jsonPrimitive.content
        assertTrue(body.startsWith("Try... it - now!"))
        assertEquals(48, body.length)
    }

    @Test fun allThemesAndMoodsMatchTheWireFormat() = runBlocking {
        val moods = "hello curious thinking happy proud oops sleepy love listening scanning wink laughing alert working success party"
        val ids = listOf("", "vintage.", "clay.", "nova.", "ruby.", "vega.", "iris.").flatMap { prefix ->
            moods.split(' ').map { prefix + it }
        }
        assertEquals(ids.toSet(), NanoExpressions.all)
        refused { client.sendExpression("cyber.hello") }
        for ((index, id) in ids.withIndex()) {
            outbox(index + 1)
            accept(index + 2)
            client.sendExpression(id, if (index == 0) "" else "z".repeat(40))
            val payload = envelope().getValue("payload").jsonObject
            assertEquals(JsonPrimitive("expression"), payload["kind"])
            assertEquals(JsonPrimitive(id), payload["title"])
            assertEquals(JsonPrimitive(if (index == 0) "" else "z".repeat(32)), payload["body"])
        }
    }

    @Test fun onlyOwnLiveCardCanBeUpdatedAndConflictIsNeverReplayed() = runBlocking {
        outbox(7)
        accept(8)
        client.sendExpression("hello")
        val session = envelope().getValue("session").jsonPrimitive.content
        fun card(owner: String, id: String, kind: String) =
            """{"active":true,"session":"$owner","id":"$id","kind":"$kind"}"""
        for (surface in listOf(card("elsewhere", "expression", "expression"),
            card(session, "other", "expression"), card(session, "expression", "choice"))) {
            outbox(8, surface)
            assertEquals(409, refused { client.sendExpression("party") }.status)
        }
        replies.add(200 to """{"v":1,"expressions":true,"next_inbox_seq":8}""")
        refused { client.sendExpression("wink") }
        assertEquals(1, requests.count { it.method == "POST" })
        outbox(8, card(session, "expression", "expression"))
        replies.add(409 to secret)
        assertEquals(409, refused { client.sendExpression("party") }.status)
        assertEquals(JsonPrimitive("surface.update"), envelope()["type"])
        assertEquals(2, requests.count { it.method == "POST" })
    }

    @Test fun invalidResponsesDoNotLeakOrClaimDelivery() = runBlocking {
        for (status in listOf(302, 401, 403, 503)) {
            replies.add(status to secret)
            assertEquals(status, refused { client.getCockpit() }.status)
        }
        replies.add(200 to secret.repeat(300))
        refused { client.getCockpit() }
        outbox(7)
        accept(9)
        refused { client.sendMessage("Hello") }
        assertEquals(7, requests.size)
    }
}
