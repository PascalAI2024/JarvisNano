package com.ingeniousdigital.jarvisnano.ui.nav

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class CockpitPollingTest {
    @Test
    fun onlyVisibleWifiConsumersRequestTelemetry() {
        for (route in listOf("cockpit", "settings")) {
            assertTrue(needsCockpitPolling(route, bluetoothActive = false))
            assertFalse(needsCockpitPolling(route, bluetoothActive = true))
        }
        for (route in listOf(null, "chat", "studio", "about")) {
            assertFalse(needsCockpitPolling(route, bluetoothActive = false))
            assertFalse(needsCockpitPolling(route, bluetoothActive = true))
        }
    }
}
