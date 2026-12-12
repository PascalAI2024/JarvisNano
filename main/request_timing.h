/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Periodic observers must not keep restarting the five-second CPU/radio boost.
 * Match complete paths only. Actions and expensive transfers still get it. */
static inline bool http_needs_boost(bool get, const char *uri)
{
    if (!get || !uri) return true;
    size_t n = strcspn(uri, "?");
    return !((n == sizeof("/api/cockpit") - 1 && !memcmp(uri, "/api/cockpit", n)) ||
             (n == sizeof("/api/device/levels") - 1 && !memcmp(uri, "/api/device/levels", n)) ||
            (n == sizeof("/api/device/health") - 1 && !memcmp(uri, "/api/device/health", n)));
}

/* Give the Wi-Fi stack time to deliver HTTP 202 before leaving for BLE.
 * Like the OTA response, allow 600 ms. Never block the voice task. */
static inline bool phone_request_due(uint32_t when_ms, uint32_t now_ms)
{
    return when_ms != 0U && (uint32_t)(now_ms - when_ms) >= 600U;
}
