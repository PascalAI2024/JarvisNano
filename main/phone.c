/* SPDX-License-Identifier: Apache-2.0
 * One boot, one radio, one microphone owner. No network stack or cloud
 * credentials are initialised on this path. Reboot restores the default.
 */
#include "app.h"
#include "request_timing.h"
#include "esp_system.h"
#include "jr_ble/jr_ble.h"
#include "jr_dsp/phone_audio.h"

#define PHONE_MAGIC 0x50484f4eU
static RTC_NOINIT_ATTR uint32_t s_phone_once;
static _Atomic uint32_t s_request_ms;

static uint32_t ticks_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

bool phone_consume_boot(void)
{
    const bool requested = s_phone_once == PHONE_MAGIC;
    s_phone_once = 0U;
    return requested && esp_reset_reason() == ESP_RST_SW && !image_in_probation();
}

bool phone_request(void)
{
    if (!atomic_load(&s_voice_privacy_paused) || atomic_load(&s_ota_active) ||
        image_in_probation() || !s_voice_task_running) return false;
    /* Publish under the final sleep lock. A retry must not postpone a
     * pending reboot, or receive 202 as the board is going to sleep. */
    if (!s_brain_lock || xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(100)) != pdTRUE)
        return false;
    const uint32_t now = ticks_ms();
    uint32_t empty = 0;
    const bool queued = !atomic_load(&s_ota_active) &&
        atomic_load(&s_voice_privacy_paused) &&
        atomic_compare_exchange_strong(&s_request_ms, &empty, now ? now : UINT32_MAX);
    xSemaphoreGive(s_brain_lock);
    return queued;
}

bool phone_request_pending(void)
{
    return atomic_load(&s_request_ms) != 0U;
}

/* Called by the normal voice owner only. Hold the same final admission
 * lock as sleep and OTA until reset. Refuse stale or disruptive requests. */
void phone_check_request(void)
{
    uint32_t when = atomic_load(&s_request_ms);
    if (!when) return;
    uint32_t now = ticks_ms();
    if (!phone_request_due(when, now) ||
        !atomic_compare_exchange_strong(&s_request_ms, &when, 0U)) return;
    stopwatch_snap_t watch = {0};
    device_stopwatch_snapshot(now, &watch);
    if (now - when > 2000U || watch.active || jr_timer_any_active(&s_timers) ||
        operator_mode_active(now) || s_desk_mode.mode != JR_DESK_NORMAL ||
        app_voice_turn_busy() || !atomic_load(&s_voice_privacy_paused) ||
        image_in_probation() || !s_brain_lock ||
        xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        jr_display_caption_set("FINISH TASKS FIRST");
        return;
    }
    if (atomic_load(&s_ota_active) || s_brain_surface.active ||
        jr_display_surface_is_active() || jr_display_choices_active()) {
        xSemaphoreGive(s_brain_lock);
        return;
    }
    s_phone_once = PHONE_MAGIC;
    esp_restart();
}

static void show(const char *title, const char *body, bool expression)
{
    jr_display_surface_t card = {
        .kind = expression ? JR_DISPLAY_SURFACE_EXPRESSION : JR_DISPLAY_SURFACE_NOTICE,
    };
    strlcpy(card.title, title, sizeof card.title);
    strlcpy(card.body, body, sizeof card.body);
    jr_display_surface_present(&card);
}

static bool receive_card(char *packet, size_t n)
{
    if (n < 2U) return false;
    for (size_t i = 1; i < n; ++i)
        if ((unsigned char)packet[i] < 32 || (unsigned char)packet[i] > 126) return false;
    packet[n] = 0;
    char *body = packet + 1;
    if (*packet == 'M' && n <= JR_DISPLAY_SURFACE_BODY_CAP) {
        show("PHONE  /  LOCAL", body, false);
        return true;
    }
    if (*packet == 'E') {
        char *caption = strchr(body, ' ');
        if (!caption) return false;
        *caption++ = 0;
        if (strlen(body) >= JR_DISPLAY_SURFACE_TITLE_CAP ||
            strlen(caption) >= JR_DISPLAY_EXPRESSION_CAP ||
            !jr_display_expression_valid(body)) return false;
        show(body, caption, true);
        return true;
    }
    return false;
}

static bool allowed(uint32_t session)
{
    jr_imu_t imu = {0};
    return session && session == jr_ble_session() &&
        jr_imu_read(&imu) == ESP_OK && imu.age_ms < 250U && imu.orientation &&
        strcmp(imu.orientation, "face_down") != 0;
}

/* Local mode owns the voice task, so the network loop's 10 Hz orientation
 * poll never runs. Use the same fresh samples and physical axes here. Keep
 * the separate face-down check above at full rate for recording and send. */
static void phone_orientation(uint32_t now, bool occupied)
{
    static uint32_t last_ms;
    if (now - last_ms < 100U) return;
    last_ms = now;
    jr_imu_t imu = {0};
    const bool available = jr_imu_read(&imu) == ESP_OK;
    const bool fresh = shell_imu_fresh(available, &imu);
    shell_orientation_sample(now, fresh && !occupied, available ? &imu : NULL);
}

static void privacy(bool muted)
{
    jr_power_t bat = {.percent = 0xff};
    jr_power_read(&bat);
    jr_display_set_hud_env(bat.percent, bat.charging, muted, 0, 0);
    atomic_store(&s_voice_privacy_paused, muted);
    jr_audio_set_microphone_enabled(!muted);
}

static bool transmit(uint32_t session, const uint8_t *bytes, size_t length)
{
    for (int attempt = 0; attempt < 25 && session == jr_ble_session(); ++attempt) {
        esp_err_t result = jr_ble_send_for(session, bytes, length);
        if (result == ESP_OK) return true;
        if (result != ESP_ERR_NO_MEM) return false;
        vTaskDelay(1);
    }
    return false;
}

/* The ATT notify queue cannot confirm delivery to the Android decoder.
 * Ask for the first missing block every 24 frames. Re-poll on a lost
 * response, resend only the unconfirmed suffix, never the whole recording.
 * Session + per-window token prevent a stale reply moving the cursor. */
static bool send_clip(uint32_t session, const uint8_t *packets,
                      uint16_t count, uint8_t *skills)
{
    static uint16_t sequence;
    const uint32_t start = ticks_ms();
    uint16_t next = 0;
    unsigned stalls = 0;
    const uint8_t begin[] = {'B', (uint8_t)count, (uint8_t)(count >> 8)};
    if (!transmit(session, begin, sizeof begin)) return false;
    while (next < count) {
        const uint16_t end = next + 24 < count ? next + 24 : count;
        const uint16_t token = ++sequence;
        const uint8_t poll[] = {'P', (uint8_t)token, (uint8_t)(token >> 8)};
        for (uint16_t i = next; i < end; ++i) {
            if (ticks_ms() - start >= 18000U || !allowed(session) ||
                !transmit(session, packets + i * JR_PHONE_PACKET, JR_PHONE_PACKET))
                return false;
            if ((i & 3) == 3) vTaskDelay(1);
        }
        bool confirmed = false;
        for (int retry = 0; !confirmed && retry < 3; ++retry) {
            if (!allowed(session) || !transmit(session, poll, sizeof poll)) return false;
            const uint32_t sent = ticks_ms();
            while (ticks_ms() - sent < 700U) {
                if (!allowed(session) || ticks_ms() - start >= 18000U) return false;
                uint8_t ack[JR_BLE_PACKET_MAX];
                size_t n = jr_ble_receive_for(session, ack, sizeof ack);
                if (n == 2 && ack[0] == 'R') {
                    *skills = 0;
                    return false;
                }
                if (n == 5 && ack[0] == 'K' && ack[1] == poll[1] && ack[2] == poll[2]) {
                    uint16_t cursor = (uint16_t)ack[3] | ((uint16_t)ack[4] << 8);
                    if (cursor < next || cursor > end) return false;
                    stalls = cursor == next ? stalls + 1 : 0;
                    if (stalls >= 3) return false;
                    next = cursor;
                    confirmed = true;
                    break;
                }
                vTaskDelay(1);
            }
        }
        if (!confirmed) return false;
    }
    return allowed(session) && transmit(session, (const uint8_t *)"Z", 1);
}

/* Only BOOT held on the hardware can reach here. Keep at most 8 seconds
 * in PSRAM. Capture first and send after release so a slow connection
 * cannot stall the codec or extend the recording. No audio after a flip. */
static bool record(uint32_t session, uint8_t *skills)
{
    if (jr_ble_mtu() < JR_PHONE_PACKET + 3 || !allowed(session)) return false;
    const size_t bytes = JR_PHONE_MAX_FRAMES * JR_PHONE_PACKET;
    uint8_t *packets = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!packets) return false;
    uint8_t index = 0;
    uint16_t count = 0;
    int16_t pcm[2 * JR_PHONE_SAMPLES];
    bool ok = true;
    const uint32_t start = ticks_ms();
    show("listening", "RELEASE TO SEND", true);
    privacy(false);
    while (gpio_get_level(GPIO_NUM_0) == 0 && count + 2 <= JR_PHONE_MAX_FRAMES &&
           ticks_ms() - start < 8000U) {
        if (!allowed(session) ||
            jr_audio_source_read(&s_app.mic, pcm, 2 * JR_PHONE_SAMPLES) != 2 * JR_PHONE_SAMPLES) {
            ok = false;
            break;
        }
        for (int i = 0; i < 2; ++i, ++count)
            index = jr_phone_encode(pcm + i * JR_PHONE_SAMPLES, count, index,
                                     packets + count * JR_PHONE_PACKET);
    }
    privacy(true);
    memset(pcm, 0, sizeof pcm);
    if (ok && count >= 12 && allowed(session)) {
        show("scanning", "SENDING TO PHONE", true);
        ok = send_clip(session, packets, count, skills);
    } else ok = false;
    memset(packets, 0, bytes);
    free(packets);
    return ok;
}

static void home(uint32_t session, int32_t key, uint8_t skills)
{
    if (key >= 0 && !session) {
        char code[16];
        snprintf(code, sizeof code, "%06ld", (long)key);
        show("BLUETOOTH PIN", code, false);
    } else if (!session) {
        show("scanning", "PAIR IN LOCAL AI", true);
    } else if (skills & 2) {
        show("hello", "HOLD BOOT TO TALK", true);
    } else if (skills & 1) {
        show("hello", "TAP FOR SHORTCUT", true);
    } else {
        show("hello", "PHONE CONNECTED", true);
    }
}

void phone_run(void)
{
    for (int i = 0; i < 100 && !jr_display_is_ready(); ++i)
        vTaskDelay(pdMS_TO_TICKS(50));
    if (!jr_display_is_ready()) esp_restart();
    jr_display_boot_ignition_set(false, 3U, 100U);
    show("scanning", "BLUETOOTH", true);
    const bool audio = jr_audio_init() == ESP_OK;
    s_app.mic = jr_audio_source();
    privacy(true);
    if (jr_ble_start() != ESP_OK) {
        show("BLUETOOTH", "Unavailable. Restarting", false);
        vTaskDelay(pdMS_TO_TICKS(2000));
        esp_restart();
    }

    uint32_t session = 0, touched = ticks_ms(), held = 0, card_until = 0;
    uint8_t skills = 0;
    int32_t key = -2;
    bool released = false, touching = false;
    for (;;) {
        uint32_t now = ticks_ms();
        uint32_t live = jr_ble_session();
        int32_t pin = jr_ble_passkey();
        if (live != session || pin != key) {
            if (live != session) {
                skills = 0;
                released = false;
                held = 0;
                if (live) transmit(live, (const uint8_t *)"H", 1);
                touched = now;
            }
            session = live;
            key = pin;
            card_until = 0;
            home(session, key, skills);
        }
        if (card_until && (int32_t)(now - card_until) >= 0) {
            card_until = 0;
            home(session, key, skills);
        }
        if (session) {
            uint8_t packet[JR_BLE_PACKET_MAX + 1];
            size_t n = jr_ble_receive_for(session, packet, JR_BLE_PACKET_MAX);
            if (n == 1 && packet[0] == '?') {
                transmit(session, (const uint8_t *)"H", 1);
            } else if (n == 2 && packet[0] == 'R' && packet[1] <= 3) {
                skills = packet[1] & ((audio && jr_ble_mtu() >= JR_PHONE_PACKET + 3) ? 3 : 1);
                if (skills == 2) skills = 0;
                home(session, key, skills);
                card_until = 0;
            } else if (n && receive_card((char *)packet, n)) {
                card_until = now + (packet[0] == 'E' ? 6500U : 20000U);
                touched = now;
            }
        }
        bool ask = false, voice = false;
        jr_input_event_t input;
        while (jr_input_poll(&s_app.input, &input)) {
            if (input.flags & JR_INPUT_FLAG_SYNTHETIC) continue;
            if (input.kind == JR_INPUT_PRESS_UP) touching = false;
            if ((int32_t)(now - input.emitted_ms) > 500) continue;
            if (input.kind == JR_INPUT_PRESS_DOWN) touching = true;
            if (input.kind == JR_INPUT_SWIPE && input.direction == JR_INPUT_DIRECTION_DOWN)
                esp_restart();
            if (input.kind == JR_INPUT_TAP) {
                touched = now;
                if (card_until) {
                    card_until = 0;
                    home(session, key, skills);
                } else ask = session && (skills & 1);
            }
        }
        const bool boot_down = gpio_get_level(GPIO_NUM_0) == 0;
        phone_orientation(now, touching || boot_down);
        if (!boot_down) {
            released = true;
            held = 0;
        } else if (released) {
            if (!held) held = now;
            if (now - held >= 350U && session && (skills & 2)) {
                released = false;
                held = 0;
                voice = true;
            }
        }
        if (ask || voice) {
            bool sent = voice ? record(session, &skills) : transmit(session, (const uint8_t *)"Q", 1);
            touched = ticks_ms();
            show(sent ? "thinking" : "oops", sent ? "LOCAL AI" : "TRY AGAIN", true);
            card_until = touched + (sent ? 45000U : 2500U);
        }
        /* A lost phone never strands the owner without the Wi-Fi dashboard.
         * A connected phone may stay paired. Dim after 45 s without a turn. */
        if (!session && now - touched > 120000U && !ask && !voice) esp_restart();
        static bool dimmed;
        bool dim = !ask && !voice && key < 0 && (now - touched > 45000U);
        if (dim != dimmed) {
            dimmed = dim;
            jr_display_set_brightness(dim ? 12 : s_brightness_cap);
            jr_display_set_render_fps(dim ? 2 : 12);
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
