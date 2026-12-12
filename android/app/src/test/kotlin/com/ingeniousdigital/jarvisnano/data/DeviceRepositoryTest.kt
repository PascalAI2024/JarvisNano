package com.ingeniousdigital.jarvisnano.data

import com.ingeniousdigital.jarvisnano.discovery.Discovery
import kotlinx.coroutines.CoroutineStart
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.cancel
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.take
import kotlinx.coroutines.launch
import kotlinx.coroutines.test.StandardTestDispatcher
import kotlinx.coroutines.test.TestScope
import kotlinx.coroutines.test.advanceTimeBy
import kotlinx.coroutines.test.runTest
import okhttp3.OkHttpClient
import okhttp3.mockwebserver.MockResponse
import okhttp3.mockwebserver.MockWebServer
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import java.util.concurrent.TimeUnit

@OptIn(ExperimentalCoroutinesApi::class)
class DeviceRepositoryTest {

    private lateinit var server: MockWebServer
    private lateinit var client: DeviceClient
    private lateinit var discovery: FakeDiscovery
    private lateinit var repository: DeviceRepository

    private val testDispatcher = StandardTestDispatcher()
    private val testScope = TestScope(testDispatcher)

    class FakeDiscovery : Discovery {
        var result: Result<String> = Result.success("127.0.0.1")
        var callCount = 0

        override suspend fun findEspClaw(timeoutMs: Long): String {
            callCount++
            return result.getOrThrow()
        }
    }

    @Before
    fun setUp() {
        server = MockWebServer().also { it.start() }
        val http = OkHttpClient.Builder()
            .connectTimeout(500, TimeUnit.MILLISECONDS)
            .readTimeout(500, TimeUnit.MILLISECONDS)
            .build()
        client = DeviceClient(http = http)
        discovery = FakeDiscovery().apply {
            result = Result.success(host())
        }
        repository = DeviceRepository(
            client = client,
            discovery = discovery,
            scope = testScope
        )
    }

    @After
    fun tearDown() {
        server.shutdown()
        testScope.cancel()
    }

    private fun host(): String = "${server.hostName}:${server.port}"

    private fun cockpitBody(
        ip: String = "192.0.2.80",
        phase: String = "Listening",
        agentActive: Boolean = false,
    ): String = """
        {
          "uptime_ms":12000,
          "network":{"connected":true,"ip":"$ip","rssi":-54},
          "voice":{"phase":"$phase","voice_armed":true,"always_ready":true,
            "privacy_paused":false,"capturing":true,"ws_connected":true},
          "display":{"init":"ready","actual_fps":19,"flush_completions":200,"flush_errors":0},
          "touch":{"events":1,"last":{"kind":"tap","x":233,"y":233},
            "shade_open":false,"panel_touch_challenge":{}},
          "agent":{"active":$agentActive,"revision_hwm":0,"next_revision":1}
        }
    """.trimIndent()

    private suspend fun TestScope.awaitBackgroundCompletion(condition: () -> Boolean) {
        val start = System.currentTimeMillis()
        while (System.currentTimeMillis() - start < 3000L) {
            testScheduler.runCurrent()
            if (condition()) return
            java.lang.Thread.sleep(10)
        }
        testScheduler.advanceUntilIdle()
        if (!condition()) {
            println("Timeout reached. Current connection state: " + repository.connection.value + ", Request count: " + server.requestCount)
        }
    }

    @Test
    fun repositoryKeepsPrivateRouteSelectedWhenTransportIsUnavailable() {
        repository.selectBrainRoute(BrainRoute.PRIVATE_ANDROID)
        repository.updatePrivateAndroidReadiness(
            bleConnected = false,
            servicePresent = null,
            localBrainReady = false,
        )

        assertEquals(BrainRoute.PRIVATE_ANDROID, repository.brainRoute.value.selected)
        assertEquals(
            BrainRouteReadiness.UNAVAILABLE,
            repository.brainRoute.value.selectedStatus.readiness,
        )
    }

    @Test
    fun testSuccessfulDiscovery() = testScope.runTest {
        server.enqueue(
            MockResponse()
                .setResponseCode(200)
                .setHeader("Content-Type", "application/json")
                .setBody(cockpitBody())
        )

        assertEquals(ConnectionState.Disconnected, repository.connection.value)

        repository.startDiscovery()
        awaitBackgroundCompletion { server.requestCount == 1 && repository.connection.value is ConnectionState.Connected }

        assertEquals(1, discovery.callCount)
        assertTrue(repository.connection.value is ConnectionState.Connected)
        val connectedState = repository.connection.value as ConnectionState.Connected
        assertEquals(host(), connectedState.host)

        // The verification probe is the first real cockpit snapshot; do not
        // throw it away and leave the UI blank until the next poll.
        assertEquals("Listening", repository.cockpit.value?.voice?.phase)
        assertEquals("192.0.2.80", repository.cockpit.value?.network?.ip)
    }

    @Test
    fun switchingHostsWithdrawsThePreviousSnapshotBeforeProbing() = testScope.runTest {
        server.enqueue(MockResponse().setBody(cockpitBody()))
        repository.setManualHost(host())
        awaitBackgroundCompletion { repository.connection.value is ConnectionState.Connected }
        assertEquals("Listening", repository.cockpit.value?.voice?.phase)

        // Keep both hosts on the same local mock server.
        val alias = if (server.hostName == "localhost") "127.0.0.1" else "localhost"
        server.enqueue(MockResponse().setResponseCode(403))
        repository.setManualHost("$alias:${server.port}")
        assertEquals(null, repository.cockpit.value)
        awaitBackgroundCompletion { repository.connection.value is ConnectionState.Failed }
        assertEquals(null, repository.cockpit.value)
    }

    @Test
    fun unpairedCollectorWakesOnSelectionAndSharesTheManualProbe() = testScope.runTest {
        val phases = mutableListOf<String>()
        val job = launch(start = CoroutineStart.UNDISPATCHED) {
            repository.observeCockpit().collect { phases += it.voice.phase }
        }
        // Select a device between polling ticks. The manual probe is the first sample.
        testScheduler.advanceTimeBy(37_500)
        assertEquals(0, server.requestCount)
        server.enqueue(MockResponse().setBody(cockpitBody(phase = "Listening")))
        server.enqueue(MockResponse().setBody(cockpitBody(phase = "Speaking")))
        repository.setManualHost(host())
        awaitBackgroundCompletion { phases.isNotEmpty() }
        assertEquals(listOf("Listening"), phases)
        testScheduler.advanceTimeBy(DeviceRepository.POLL_INTERVAL_MS)
        assertEquals(1, server.requestCount)
        awaitBackgroundCompletion { phases.size == 2 }
        assertEquals(listOf("Listening", "Speaking"), phases)
        assertEquals(2, server.requestCount)

        job.cancel()
        testScheduler.advanceTimeBy(60_000)
        assertEquals(2, server.requestCount)

        // A fresh foreground collector must refresh immediately, even with cached data.
        server.enqueue(MockResponse().setBody(cockpitBody(phase = "Idle")))
        val resume = launch { phases += repository.observeCockpit().first().voice.phase }
        awaitBackgroundCompletion { resume.isCompleted }
        assertEquals("Idle", phases.last())
        assertEquals(3, server.requestCount)
    }

    @Test
    fun testPollingStateTransitions() = testScope.runTest {
        server.enqueue(
            MockResponse()
                .setResponseCode(200)
                .setHeader("Content-Type", "application/json")
                .setBody(cockpitBody())
        )
        repository.startDiscovery()
        awaitBackgroundCompletion { server.requestCount == 1 && repository.connection.value is ConnectionState.Connected }
        assertTrue(repository.connection.value is ConnectionState.Connected)

        server.enqueue(
            MockResponse()
                .setResponseCode(200)
                .setHeader("Content-Type", "application/json")
                .setBody(cockpitBody(phase = "Speaking"))
        )
        server.enqueue(
            MockResponse()
                .setResponseCode(500)
                .setBody("Internal Server Error")
        )

        val collectedCockpits = mutableListOf<DeviceCockpit>()
        val job = launch {
            repository.observeCockpit().take(2).collect {
                collectedCockpits.add(it)
            }
        }

        awaitBackgroundCompletion { server.requestCount == 2 }
        assertEquals(1, collectedCockpits.size)
        assertEquals("Speaking", collectedCockpits.single().voice.phase)
        assertTrue(repository.connection.value is ConnectionState.Connected)

        testScheduler.advanceTimeBy(DeviceRepository.POLL_INTERVAL_MS)
        awaitBackgroundCompletion { server.requestCount == 3 && repository.connection.value is ConnectionState.Failed }

        assertTrue(repository.connection.value is ConnectionState.Failed)

        job.cancel()
    }

    @Test
    fun testRecoveryBehavior() = testScope.runTest {
        // 1. Initial successful discovery (verification probe needs 200 OK)
        server.enqueue(
            MockResponse()
                .setResponseCode(200)
                .setHeader("Content-Type", "application/json")
                .setBody(cockpitBody())
        )
        repository.startDiscovery()
        awaitBackgroundCompletion { server.requestCount == 1 && repository.connection.value is ConnectionState.Connected }
        assertTrue(repository.connection.value is ConnectionState.Connected)
        assertEquals(1, discovery.callCount)

        // 2. Poll 1 fails
        server.enqueue(
            MockResponse()
                .setResponseCode(500)
                .setBody("Timeout or Connection Failure")
        )
        // 3. Poll 2 fails
        server.enqueue(
            MockResponse()
                .setResponseCode(500)
                .setBody("Timeout or Connection Failure")
        )
        // 4. Poll 3 fails (Triggers Rediscovery)
        server.enqueue(
            MockResponse()
                .setResponseCode(500)
                .setBody("Timeout or Connection Failure")
        )
        // 5. Rediscovery verification probe succeeds (200 OK)
        server.enqueue(
            MockResponse()
                .setResponseCode(200)
                .setHeader("Content-Type", "application/json")
                .setBody(cockpitBody())
        )

        // Start observing cockpit telemetry
        val job = launch {
            repository.observeCockpit().collect {}
        }

        // Poll 1 (Immediate)
        awaitBackgroundCompletion { server.requestCount == 2 && repository.connection.value is ConnectionState.Failed }
        assertTrue(repository.connection.value is ConnectionState.Failed)

        // Advance to Poll 2
        testScheduler.advanceTimeBy(DeviceRepository.POLL_INTERVAL_MS)
        awaitBackgroundCompletion { server.requestCount == 3 }
        assertTrue(repository.connection.value is ConnectionState.Failed)

        // Advance to Poll 3. This fails and triggers startDiscovery()
        testScheduler.advanceTimeBy(DeviceRepository.POLL_INTERVAL_MS)
        
        // Wait for discovery and its verification probe to complete (Request count should reach 5)
        awaitBackgroundCompletion { server.requestCount == 5 && repository.connection.value is ConnectionState.Connected }

        // Discovery call count should now be 2
        assertEquals(2, discovery.callCount)
        // State should have recovered back to Connected
        assertTrue(repository.connection.value is ConnectionState.Connected)
        val connectedState = repository.connection.value as ConnectionState.Connected
        assertEquals(host(), connectedState.host)

        job.cancel()
    }
}
