/* SPDX-License-Identifier: Apache-2.0 */
#include "app.h"
#include "request_timing.h"

#include "esp_private/panic_internal.h"
#include "esp_system.h"
#include "jr_ble/jr_ble.h"

#define SECURITY_ROOM_MAGIC 0x53454331U
#define SECURITY_WIFI_MAGIC 0x53454333U
#define SECURITY_ROOM_IDLE_MS 120000U

static RTC_NOINIT_ATTR uint32_t s_demo_once;
static _Atomic uint32_t s_demo_request_ms;
static volatile bool s_security_boot;

/* IDF can otherwise persist radio, DHCP, or HTTP buffers on a panic. Keep
 * normal crash diagnostics, but never write a core dump from a demo boot. */
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
void __real_esp_core_dump_write(panic_info_t *info);
void __wrap_esp_core_dump_write(panic_info_t *info)
{
    if (!s_security_boot) __real_esp_core_dump_write(info);
}
#endif

static uint32_t demo_now(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

bool security_demo_request_pending(void)
{
    return atomic_load(&s_demo_request_ms) != 0U;
}

bool security_demo_request(void)
{
    if (!s_voice_task_running || atomic_load(&s_ota_active) || image_in_probation()) return false;
    portENTER_CRITICAL(&s_timer_mux);
    const bool timer = s_timer_snap.count || s_timer_snap.ringing;
    portEXIT_CRITICAL(&s_timer_mux);
    if (timer) return false;
    const uint32_t now = demo_now();
    stopwatch_snap_t watch = {0};
    device_stopwatch_snapshot(now, &watch);
    if (watch.active || !s_brain_lock ||
        xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    uint32_t expected = 0;
    const bool queued = !phone_request_pending() && !atomic_load(&s_ota_active) &&
        atomic_compare_exchange_strong(&s_demo_request_ms, &expected, now ? now : UINT32_MAX);
    xSemaphoreGive(s_brain_lock);
    return queued;
}

void security_demo_check_request(void)
{
    uint32_t when = atomic_load(&s_demo_request_ms);
    if (!when) return;
    const uint32_t now = demo_now();
    if (!phone_request_due(when, now) ||
        !atomic_compare_exchange_strong(&s_demo_request_ms, &when, 0U)) return;
    stopwatch_snap_t watch = {0};
    device_stopwatch_snapshot(now, &watch);
    if (now - when > 2000U || watch.active || jr_timer_any_active(&s_timers) || jr_timer_any_ringing(&s_timers) ||
        operator_mode_active(now) || s_desk_mode.mode != JR_DESK_NORMAL || app_voice_turn_busy() ||
        image_in_probation() || !s_brain_lock ||
        xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        jr_display_caption_set("FINISH TASKS FIRST");
        return;
    }
    if (atomic_load(&s_ota_active) || s_brain_surface.active ||
        jr_display_surface_is_active() || jr_display_choices_active()) {
        xSemaphoreGive(s_brain_lock);
        jr_display_caption_set("FINISH TASKS FIRST");
        return;
    }
    s_demo_once = SECURITY_ROOM_MAGIC;
    esp_restart();
}

static void room_show(jr_display_security_room_phase_t phase, jr_security_room_view_t view)
{
    const uint16_t counts[JR_DISPLAY_SECURITY_ROOM_CATEGORIES] = {
        view.count[JR_SECURITY_PHONE], view.count[JR_SECURITY_APPLE], view.count[JR_SECURITY_EARBUD],
        view.count[JR_SECURITY_WATCH], view.count[JR_SECURITY_OTHER],
    };
    _Static_assert(JR_SECURITY_ROOM_CAP <= 127, "room display stores seven bits per category");
    jr_display_security_room_set(phase, counts, view.limited);
}

jr_input_direction_t security_demo_input(const jr_input_t *input, bool *touched,
                                         bool allow_next)
{
    *touched = false;
    const uint32_t now = demo_now();
    jr_input_direction_t direction = JR_INPUT_DIRECTION_NONE;
    jr_input_event_t event;
    while (jr_input_poll(input, &event)) {
        if ((event.flags & JR_INPUT_FLAG_SYNTHETIC) || (int32_t)(now - event.emitted_ms) > 500) continue;
        *touched = true;
        if (event.kind != JR_INPUT_SWIPE) continue;
        if (event.direction == JR_INPUT_DIRECTION_DOWN) return JR_INPUT_DIRECTION_DOWN;
        if (allow_next && event.direction == JR_INPUT_DIRECTION_LEFT) direction = JR_INPUT_DIRECTION_LEFT;
    }
    return direction;
}

void security_demo_boot(void)
{
    const uint32_t requested = s_demo_once;
    s_demo_once = 0;
    if ((requested != SECURITY_ROOM_MAGIC && requested != SECURITY_WIFI_MAGIC) ||
        esp_reset_reason() != ESP_RST_SW || image_in_probation()) return;

    /* No normal board bring-up, codec, NVS, mirror, voice task, network or
     * remote routes. The input adapter initializes only the touch device. */
    s_security_boot = true;
    esp_log_level_set("*", ESP_LOG_NONE);
    if (requested == SECURITY_WIFI_MAGIC) {
        const jr_display_security_wifi_t starting = {.phase = JR_DISPLAY_SECURITY_WIFI_STARTING};
        jr_display_security_wifi_set(&starting);
    } else {
        room_show(JR_DISPLAY_SECURITY_ROOM_STARTING, (jr_security_room_view_t){0});
    }
    jr_display_set_render_fps(12U);
    jr_display_t display;
    if (jr_display_start(&display) != ESP_OK) esp_restart();
    const jr_input_t input = jr_hal_input();
    for (int i = 0; i < 100 && !jr_display_is_ready(); ++i) vTaskDelay(pdMS_TO_TICKS(50));
    if (!jr_display_is_ready() || !input.poll) esp_restart();
    if (requested == SECURITY_WIFI_MAGIC) {
        security_demo_wifi_run(&input);
        esp_restart();
    }

    const bool scan_started = jr_ble_room_start() == ESP_OK;
    const uint32_t start = demo_now();
    uint32_t last_touch = start;
    jr_input_direction_t direction;
    for (;;) {
        bool touched;
        direction = security_demo_input(&input, &touched, true);
        const uint32_t now = demo_now();
        if (touched) last_touch = now;
        if (direction != JR_INPUT_DIRECTION_NONE || now - last_touch >= SECURITY_ROOM_IDLE_MS) break;
        jr_security_room_view_t view = {0};
        const bool live = scan_started && jr_ble_room_view(&view);
        room_show(live ? JR_DISPLAY_SECURITY_ROOM_LIVE :
                  (!scan_started || now - start >= 5000U) ? JR_DISPLAY_SECURITY_ROOM_ERROR :
                  JR_DISPLAY_SECURITY_ROOM_STARTING, view);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (scan_started) jr_ble_room_stop();
    if (direction == JR_INPUT_DIRECTION_LEFT) {
        room_show(JR_DISPLAY_SECURITY_ROOM_SWITCHING, (jr_security_room_view_t){0});
        vTaskDelay(pdMS_TO_TICKS(600));
        s_demo_once = SECURITY_WIFI_MAGIC;
    } else {
        room_show(JR_DISPLAY_SECURITY_ROOM_OFF, (jr_security_room_view_t){0});
    }
    esp_restart();
}
