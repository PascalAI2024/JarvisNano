/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * CST9217 -> jr_input adapter.
 *
 * The board factory installs the GPIO ISR and stores its binary semaphore in
 * esp_lcd_touch_config_t::user_data. This worker is the sole touch-driver
 * owner: it waits on that semaphore while idle, polls only while a gesture is
 * active, debounces release flicker, and sends discrete events to a bounded
 * queue consumed by the app task.
 */
#include "jr_hal/hal.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "esp_board_manager.h"
#include "esp_board_manager_defs.h"
#include "esp_lcd_touch.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

/* 16, not 8: PRESS_DOWN and PRESS_UP roughly TRIPLE the events per contact,
 * and the overflow policy drops the OLDEST — which is the classified TAP or
 * SWIPE, the one event that carries meaning. Cheap insurance against evicting
 * intent in favour of a lifecycle marker. */
#define TOUCH_EVENT_QUEUE_LEN      16
/* Measured peak 2,132 B; 5120 leaves 2,988 B margin. Was 8192. */
#define TOUCH_TASK_STACK_BYTES      5120
#define TOUCH_TASK_PRIORITY         3
#define TOUCH_ACTIVE_POLL_MS        40
#define TOUCH_FALLBACK_POLL_MS      80
#define TOUCH_MIRROR_X          1   /* 1.75C: CST9217 is rotated 180 deg vs CO5300 (X & Y inverted) */
#define TOUCH_MIRROR_Y          1   /* 1.75C: controller Y is inverted vs the panel */
#define TOUCH_RETRY_INITIAL_MS      500
#define TOUCH_RETRY_MAX_MS          30000
#define TOUCH_PRESS_CONFIRM_SAMPLES 2
#define TOUCH_RELEASE_SAMPLES       2
#define TOUCH_LONG_PRESS_MS         850
/* THE THREE SLOPS MUST AGREE. Tap, hold and swipe are three readings of one
 * drift figure, and every gap between them is a defect with a date on it:
 *
 *   tap < swipe    The classifier tries swipe FIRST and falls back to tap, so
 *                  a drift in the gap produces NO EVENT AT ALL. At 30 vs 42
 *                  that band was 12 px wide and it swallowed gestures in
 *                  silence — the "no gesture attempt ends in silent nothing"
 *                  failure in PLAN.md wave 3 (W3).
 *   hold > swipe   The 850 ms timer below fires LONG_PRESS mid-hold and sets
 *                  action_sent, so the release classifier never runs. Any
 *                  drift that is "still a hold" but would have been a swipe
 *                  turns a slow slide into a hold. At 48 vs 42 a finger on
 *                  the volume rail — start (47,101), 42 px in 870 ms —
 *                  MUTED the device (device log, 2026-09-05).
 *
 * Keep all three equal; if the swipe threshold moves, the others move with
 * it. scripts/gesture-doctor.py check_thresholds() fails on either gap. */
#define TOUCH_TAP_SLOP_PX           42
#define TOUCH_HOLD_SLOP_PX          42
#define TOUCH_SWIPE_MIN_TRAVEL_PX   42
#define TOUCH_TOP_EDGE_MAX_Y        72
#define TOUCH_SHADE_MIN_TRAVEL_PX   70
#define TOUCH_SHADE_DOMINANCE_PCT   135

typedef enum {
    INPUT_NOT_STARTED = 0,
    INPUT_STARTING,
    INPUT_RUNNING,
} input_start_state_t;

typedef struct {
    QueueHandle_t queue;
    TaskHandle_t task;
    input_start_state_t start_state;
    uint32_t dropped_events;
} touch_input_ctx_t;

static const char *TAG = "jr_hal_touch";
static touch_input_ctx_t s_input;
static portMUX_TYPE s_input_lock = portMUX_INITIALIZER_UNLOCKED;

typedef uint16_t (*touch_rotation_probe_t)(void);
static _Atomic(touch_rotation_probe_t) s_rotation_probe;
static _Atomic bool s_touch_active;

bool jr_hal_touch_active(void)
{
    return atomic_load(&s_touch_active);
}

void jr_hal_touch_set_rotation_probe(uint16_t (*probe)(void))
{
    atomic_store(&s_rotation_probe, probe);
}

enum { TOUCH_LAST_PIXEL = 465, TOUCH_QUARTER = 16384 };
typedef struct {
    uint16_t angle;
    int32_t cos_q15, sin_q15;
} touch_rotation_t;

/* Quarter wave, round(32768 * sin(i * pi / 128)). Interpolate once per
 * contact to keep the IRQ-driven worker integer-only, including on a turn. */
static int32_t touch_sin_q15(uint16_t angle)
{
    static const uint16_t wave[65] = {
            0,   804,  1608,  2411,  3212,  4011,  4808,  5602,
         6393,  7180,  7962,  8740,  9512, 10279, 11039, 11793,
        12540, 13279, 14010, 14733, 15447, 16151, 16846, 17531,
        18205, 18868, 19520, 20160, 20788, 21403, 22006, 22595,
        23170, 23732, 24279, 24812, 25330, 25833, 26320, 26791,
        27246, 27684, 28106, 28511, 28899, 29269, 29622, 29957,
        30274, 30572, 30853, 31114, 31357, 31581, 31786, 31972,
        32138, 32286, 32413, 32522, 32610, 32679, 32729, 32758,
        32768,
    };
    int phase = angle & (TOUCH_QUARTER - 1);
    if (angle & TOUCH_QUARTER) phase = TOUCH_QUARTER - phase;
    const int i = phase >> 8;
    const int frac = phase & 255;
    int32_t value = wave[i];
    if (frac) value += ((wave[i + 1] - value) * frac + 128) >> 8;
    return angle & 0x8000 ? -value : value;
}

static touch_rotation_t touch_latch_rotation(void)
{
    touch_rotation_probe_t probe = atomic_load(&s_rotation_probe);
    touch_rotation_t r = { .angle = probe ? probe() : 0 };
    if (r.angle & (TOUCH_QUARTER - 1)) {
        r.sin_q15 = touch_sin_q15(r.angle);
        r.cos_q15 = touch_sin_q15((uint16_t)(r.angle + TOUCH_QUARTER));
    }
    return r;
}

static uint16_t touch_pixel(int32_t offset_q16)
{
    /* Restore the half-pixel centre (232.5) and round to nearest. */
    const int32_t q16 = offset_q16 + ((TOUCH_LAST_PIXEL + 1) << 15);
    if (q16 <= 0) return 0;
    const int32_t px = q16 >> 16;
    return px > TOUCH_LAST_PIXEL ? TOUCH_LAST_PIXEL : (uint16_t)px;
}

/* Undo the clockwise panel rotation after the driver's fixed board mirrors.
 * Their 466 - raw formula can yield 466 for raw zero. Bound before inversion. */
static void touch_logical_point(const touch_rotation_t *r, uint16_t *x, uint16_t *y)
{
    const uint16_t last = TOUCH_LAST_PIXEL;
    const uint16_t px = *x > last ? last : *x;
    const uint16_t py = *y > last ? last : *y;
    switch (r->angle) {
    case 0:                 *x = px;        *y = py;        return;
    case TOUCH_QUARTER:     *x = py;        *y = last - px; return;
    case 2 * TOUCH_QUARTER: *x = last - px; *y = last - py; return;
    case 3 * TOUCH_QUARTER: *x = last - py; *y = px;        return;
    }
    /* Twice the centred coordinates times Q15 coefficients give Q16 pixels. */
    const int32_t dx = 2 * px - last, dy = 2 * py - last;
    *x = touch_pixel(dx * r->cos_q15 + dy * r->sin_q15);
    *y = touch_pixel(dy * r->cos_q15 - dx * r->sin_q15);
}

static uint16_t touch_abs_delta(int16_t value)
{
    return (uint16_t)(value < 0 ? -value : value);
}

static void touch_emit(touch_input_ctx_t *ctx, jr_input_kind_t kind,
                       uint16_t start_x, uint16_t start_y,
                       uint16_t end_x, uint16_t end_y,
                       uint32_t duration_ms,
                       jr_input_direction_t direction, uint8_t flags)
{
    jr_input_event_t event = {
        .kind = kind,
        .x = end_x,
        .y = end_y,
        .start_x = start_x,
        .start_y = start_y,
        .end_x = end_x,
        .end_y = end_y,
        .delta_x = (int16_t)end_x - (int16_t)start_x,
        .delta_y = (int16_t)end_y - (int16_t)start_y,
        .duration_ms = duration_ms,
        .emitted_ms = (uint32_t)(esp_timer_get_time() / 1000),
        .direction = direction,
        .flags = flags,
    };

    if (xQueueSend(ctx->queue, &event, 0) == pdTRUE) {
        return;
    }

    /* Prefer the latest physical intent if the app has stopped draining the
     * queue. There is one producer and one consumer, so dropping one oldest
     * event and retrying is deterministic and remains strictly bounded. */
    jr_input_event_t discarded;
    (void)xQueueReceive(ctx->queue, &discarded, 0);
    if (xQueueSend(ctx->queue, &event, 0) != pdTRUE) {
        ESP_LOGE(TAG, "input queue remained full after dropping oldest event");
    }

    ctx->dropped_events++;
    if (ctx->dropped_events == 1 || (ctx->dropped_events % 16U) == 0U) {
        ESP_LOGW(TAG, "input queue overflow; dropped=%" PRIu32,
                 ctx->dropped_events);
    }
}

static bool touch_moved_beyond_tap_slop(uint16_t start_x, uint16_t start_y,
                                        uint16_t end_x, uint16_t end_y)
{
    int16_t delta_x = (int16_t)end_x - (int16_t)start_x;
    int16_t delta_y = (int16_t)end_y - (int16_t)start_y;
    return touch_abs_delta(delta_x) > TOUCH_TAP_SLOP_PX ||
           touch_abs_delta(delta_y) > TOUCH_TAP_SLOP_PX;
}

static bool touch_moved_beyond_hold_slop(uint16_t start_x, uint16_t start_y,
                                         uint16_t end_x, uint16_t end_y)
{
    int16_t delta_x = (int16_t)end_x - (int16_t)start_x;
    int16_t delta_y = (int16_t)end_y - (int16_t)start_y;
    return touch_abs_delta(delta_x) > TOUCH_HOLD_SLOP_PX ||
           touch_abs_delta(delta_y) > TOUCH_HOLD_SLOP_PX;
}


static bool touch_classify_swipe(uint16_t start_x, uint16_t start_y,
                                 uint16_t end_x, uint16_t end_y,
                                 jr_input_direction_t *direction,
                                 uint8_t *flags)
{
    int16_t delta_x = (int16_t)end_x - (int16_t)start_x;
    int16_t delta_y = (int16_t)end_y - (int16_t)start_y;
    uint16_t abs_x = touch_abs_delta(delta_x);
    uint16_t abs_y = touch_abs_delta(delta_y);

    *direction = JR_INPUT_DIRECTION_NONE;
    *flags = 0;

    /* The system shade gets a deliberately generous, high-confidence gate:
     * it must begin at the top edge, travel down at least 70 px, and be much
     * more vertical than horizontal. This rule wins over the general swipe
     * classifier so the shell has a stable gesture contract. */
    if (start_y < TOUCH_TOP_EDGE_MAX_Y &&
        delta_y >= TOUCH_SHADE_MIN_TRAVEL_PX &&
        (uint32_t)abs_y * 100U >=
            (uint32_t)abs_x * TOUCH_SHADE_DOMINANCE_PCT) {
        *direction = JR_INPUT_DIRECTION_DOWN;
        *flags = JR_INPUT_FLAG_TOP_EDGE;
        return true;
    }

    if (abs_x < TOUCH_SWIPE_MIN_TRAVEL_PX &&
        abs_y < TOUCH_SWIPE_MIN_TRAVEL_PX) {
        return false;
    }

    /* Larger axis wins, no dominance gate. The old 125% dominance rule sent
     * any flick with natural drift (dx 80 / dy 70) to NOWHERE — the owner
     * read that silence as "swipes don't work" (2026-08-27). Every real
     * swipe now classifies; a 45-degree stroke goes to its larger axis, and
     * every downstream action is benign, so a misread costs a glance, not a
     * state. The shade keeps its own high-confidence gate above. */
    if (abs_x >= abs_y) {
        *direction = delta_x < 0 ? JR_INPUT_DIRECTION_LEFT
                                 : JR_INPUT_DIRECTION_RIGHT;
    } else {
        *direction = delta_y < 0 ? JR_INPUT_DIRECTION_UP
                                 : JR_INPUT_DIRECTION_DOWN;
    }
    return true;
}

static esp_lcd_touch_handle_t touch_resolve_board_handle(void)
{
    void *board_handle = NULL;
    if (esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_LCD_TOUCH,
                                            &board_handle) != ESP_OK ||
        board_handle == NULL) {
        return NULL;
    }

    /* Both board-manager handle shapes put esp_lcd_touch_handle_t first:
     *
     *   dev_lcd_touch_handles_t      (generic type=lcd_touch, sub_type=i2c)
     *   dev_lcd_touch_i2c_handles_t  (legacy type=lcd_touch_i2c)
     *
     * Deliberately avoid including either wrapper header so this adapter stays
     * compatible while generated board metadata migrates to the generic type. */
    return *(esp_lcd_touch_handle_t *)board_handle;
}

static esp_lcd_touch_handle_t touch_acquire_with_retry(void)
{
    uint32_t retry_ms = TOUCH_RETRY_INITIAL_MS;
    uint32_t attempts = 0;

    for (;;) {
        esp_lcd_touch_handle_t touch = touch_resolve_board_handle();
        if (touch != NULL) {
            if (attempts > 0) {
                ESP_LOGI(TAG, "touch recovered after %" PRIu32 " retries",
                         attempts);
            }
            return touch;
        }

        attempts++;
        esp_err_t err = esp_board_manager_init_device_by_name(
            ESP_BOARD_DEVICE_NAME_LCD_TOUCH);
        if (err == ESP_OK) {
            touch = touch_resolve_board_handle();
            if (touch != NULL) {
                ESP_LOGI(TAG, "touch initialized on retry %" PRIu32, attempts);
                return touch;
            }
        }

        /* Touch failure must not take voice or networking down. Retry forever
         * with a capped backoff; log sparsely once the hardware is clearly
         * absent so a detached panel does not become a serial-log generator. */
        if (attempts <= 4U || (attempts % 16U) == 0U) {
            ESP_LOGW(TAG,
                     "touch unavailable (attempt=%" PRIu32 ", err=%s); retry in %" PRIu32 " ms",
                     attempts, esp_err_to_name(err), retry_ms);
        }
        vTaskDelay(pdMS_TO_TICKS(retry_ms));
        retry_ms = (retry_ms < TOUCH_RETRY_MAX_MS / 2U)
                       ? retry_ms * 2U
                       : TOUCH_RETRY_MAX_MS;
    }
}

static bool touch_read_point(esp_lcd_touch_handle_t touch,
                             uint16_t *x, uint16_t *y)
{
    esp_err_t err = esp_lcd_touch_read_data(touch);
    if (err != ESP_OK) {
        return false;
    }

    esp_lcd_touch_point_data_t point = {0};
    uint8_t point_count = 0;
    err = esp_lcd_touch_get_data(touch, &point, &point_count, 1);
    if (err != ESP_OK || point_count == 0) {
        return false;
    }

    *x = point.x;
    *y = point.y;
    return true;
}

/* ---- board probe: raw report capture (GET /api/diag/board?watch=touch) --
 *
 * Armed from another task, executed only here, so the extra read can never
 * collide with the driver's own read of the same bus. The sequence repeats
 * esp_lcd_touch_cst9217.c cst9217_read_reg(): select 0xD000, wait, read.
 * 15 bytes = 5 header + 2 fingers x 5 (the driver reads 10 and keeps one). */
#define TOUCH_PROBE_REG_HI       0xD0
#define TOUCH_PROBE_REG_LO       0x00
#define TOUCH_PROBE_ACK          0xAB
#define TOUCH_PROBE_WATCH_MAX_MS 4000U

static portMUX_TYPE s_probe_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_probe_armed;
static jr_probe_touch_t s_probe_res;

static void touch_probe_step(esp_lcd_touch_handle_t touch)
{
    if (!s_probe_armed) {
        return;
    }
    uint8_t reg_lo = TOUCH_PROBE_REG_LO;
    uint8_t raw[JR_PROBE_TOUCH_RAW_LEN] = {0};
    if (esp_lcd_panel_io_tx_param(touch->io, TOUCH_PROBE_REG_HI, &reg_lo, 1) != ESP_OK) {
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(2));
    if (esp_lcd_panel_io_rx_param(touch->io, -1, raw, sizeof raw) != ESP_OK) {
        return;
    }
    const uint8_t count = raw[5] & 0x7F;
    portENTER_CRITICAL(&s_probe_lock);
    s_probe_res.reads++;
    if (raw[6] == TOUCH_PROBE_ACK && count > s_probe_res.max_fingers) {
        s_probe_res.max_fingers = count;
        s_probe_res.seen = true;
        memcpy(s_probe_res.raw, raw, sizeof raw);
        s_probe_res.ack = raw[6];
    }
    portEXIT_CRITICAL(&s_probe_lock);
}

void jr_hal_touch_probe(uint32_t watch_ms, jr_probe_touch_t *out)
{
    memset(out, 0, sizeof(*out));
    if (watch_ms == 0) {
        out->ok = true;
        return;
    }
    if (s_input.start_state != INPUT_RUNNING) {
        out->why = "touch worker not running";
        return;
    }
    if (watch_ms > TOUCH_PROBE_WATCH_MAX_MS) {
        watch_ms = TOUCH_PROBE_WATCH_MAX_MS;
    }
    bool busy = false;
    portENTER_CRITICAL(&s_probe_lock);
    if (s_probe_armed) {
        busy = true;
    } else {
        memset(&s_probe_res, 0, sizeof s_probe_res);
        s_probe_armed = true;
    }
    portEXIT_CRITICAL(&s_probe_lock);
    if (busy) {
        out->why = "another touch probe is running";
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(watch_ms));
    portENTER_CRITICAL(&s_probe_lock);
    s_probe_armed = false;
    *out = s_probe_res;
    portEXIT_CRITICAL(&s_probe_lock);
    out->ok = true;
    out->watched = true;
    out->watch_ms = watch_ms;
}

static void touch_worker(void *arg)
{
    touch_input_ctx_t *ctx = (touch_input_ctx_t *)arg;
    esp_lcd_touch_handle_t touch = touch_acquire_with_retry();
    /* THE PANEL'S X AND Y BOTH RUN THE OTHER WAY (180 deg vs CO5300).
     * Y was measured on the 1.75C on 2026-09-02 (dy inverted). X was proven on
     * 2026-11-24 when tapping the right-side ALLOW pill (x=237..396) reported
     * x=132 (exact mirror 466-334=132), hitting the left-side DENY pill.
     * esp_lcd_touch mirrors both axes in software before any classifier sees a point. */
    if (TOUCH_MIRROR_X) {
        esp_err_t mxerr = esp_lcd_touch_set_mirror_x(touch, true);
        ESP_LOGI(TAG, "touch: mirror_x %s", mxerr == ESP_OK ? "on" : esp_err_to_name(mxerr));
    }
    if (TOUCH_MIRROR_Y) {
        esp_err_t merr = esp_lcd_touch_set_mirror_y(touch, true);
        ESP_LOGI(TAG, "touch: mirror_y %s", merr == ESP_OK ? "on" : esp_err_to_name(merr));
    }
    SemaphoreHandle_t irq_sem = (SemaphoreHandle_t)touch->config.user_data;

    if (irq_sem != NULL) {
        ESP_LOGI(TAG, "touch ready; IRQ-driven input enabled");
    } else {
        /* The board setup should always provide this. Timed polling is a
         * fail-soft compatibility path, not the normal hardware mode. */
        ESP_LOGW(TAG, "touch IRQ semaphore missing; using timed fallback");
    }

    bool gesture_active = false;
    touch_rotation_t gesture_rotation = {0};
    bool gesture_confirmed = false;
    bool action_sent = false;
    bool moved_beyond_tap = false;
    unsigned press_samples = 0;
    bool moved_beyond_hold = false;
    unsigned release_samples = 0;
    TickType_t press_tick = 0;
    TickType_t last_touch_tick = 0;
    uint16_t first_x = 0;
    uint16_t first_y = 0;
    uint16_t last_x = 0;
    uint16_t last_y = 0;
    bool bezel_eligible = false;
    bool bezel_scrubbing = false;
    uint16_t bezel_ax = 0;
    uint16_t bezel_ay = 0;

    for (;;) {
        if (!gesture_active) {
            if (irq_sem != NULL) {
                (void)xSemaphoreTake(irq_sem, portMAX_DELAY);
            } else {
                vTaskDelay(pdMS_TO_TICKS(TOUCH_FALLBACK_POLL_MS));
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(TOUCH_ACTIVE_POLL_MS));
        }

        uint16_t x = last_x;
        uint16_t y = last_y;
        bool touching = touch_read_point(touch, &x, &y);
        if (touching) {
            /* Keep a single coordinate system through confirmation, motion
             * and release debounce, even if the panel turns mid-swipe. */
            if (!gesture_active) {
                atomic_store(&s_touch_active, true);
                gesture_rotation = touch_latch_rotation();
            }
            touch_logical_point(&gesture_rotation, &x, &y);
        }
        touch_probe_step(touch);

        if (touching) {
            TickType_t touch_tick = xTaskGetTickCount();
            release_samples = 0;
            if (!gesture_active) {
                gesture_active = true;
                gesture_confirmed = false;
                action_sent = false;
                moved_beyond_tap = false;
                press_samples = 0;
                moved_beyond_hold = false;
                press_tick = touch_tick;
                first_x = x;
                first_y = y;
                const int32_t bdx0 = (int32_t)x - 232;
                const int32_t bdy0 = (int32_t)y - 232;
                bezel_eligible = (bdx0 * bdx0 + bdy0 * bdy0) >= (172 * 172);
                bezel_scrubbing = false;
                bezel_ax = x;
                bezel_ay = y;
            }

            last_x = x;
            last_y = y;
            last_touch_tick = touch_tick;
            if (!moved_beyond_tap) {
                moved_beyond_tap = touch_moved_beyond_tap_slop(
                    first_x, first_y, last_x, last_y);
            }
            if (!moved_beyond_hold) {
                moved_beyond_hold = touch_moved_beyond_hold_slop(
                    first_x, first_y, last_x, last_y);
            }
            if (press_samples < TOUCH_PRESS_CONFIRM_SAMPLES) {
                press_samples++;
                gesture_confirmed =
                    press_samples >= TOUCH_PRESS_CONFIRM_SAMPLES;
                if (gesture_confirmed) {
                    /* Contact established. Emitted once per press, before any
                     * classification, so a hold-to-commit ring can start
                     * filling from the moment the finger lands. */
                    touch_emit(ctx, JR_INPUT_PRESS_DOWN,
                               first_x, first_y, last_x, last_y, 0U,
                               JR_INPUT_DIRECTION_NONE, 0);
                }
            }

            /* Glass 3.0 Circular Perimeter Bezel Scrub: finger starts in the
             * outer rim (r >= 172), stays in the rim track (r >= 158), and
             * glides tangentially. Emits CW (RIGHT) / CCW (LEFT) detents every
             * ~12 deg without interfering with inward horizontal/vertical swipes. */
            if (gesture_confirmed && bezel_eligible && (!action_sent || bezel_scrubbing)) {
                const int32_t dx = (int32_t)last_x - 232;
                const int32_t dy = (int32_t)last_y - 232;
                const int32_t r2 = dx * dx + dy * dy;
                if (r2 < (158 * 158)) {
                    if (!bezel_scrubbing) {
                        bezel_eligible = false;
                    }
                } else {
                    const int32_t ax = (int32_t)bezel_ax - 232;
                    const int32_t ay = (int32_t)bezel_ay - 232;
                    const int32_t cross = ax * dy - ay * dx;
                    const int32_t dot = ax * dx + ay * dy;
                    const int32_t ac = cross < 0 ? -cross : cross;
                    const int32_t thresh = bezel_scrubbing ? 21 : 18;
                    if (dot > 0 && ac * 100 >= dot * thresh) {
                        bezel_scrubbing = true;
                        action_sent = true;
                        bezel_ax = last_x;
                        bezel_ay = last_y;
                        touch_emit(ctx, JR_INPUT_BEZEL_SCRUB,
                                   first_x, first_y, last_x, last_y, 0U,
                                   cross > 0 ? JR_INPUT_DIRECTION_RIGHT
                                             : JR_INPUT_DIRECTION_LEFT,
                                   0);
                    }
                }
            }

            if (gesture_confirmed && !action_sent &&
                !moved_beyond_hold &&
                (touch_tick - press_tick) >=
                    pdMS_TO_TICKS(TOUCH_LONG_PRESS_MS)) {
                uint32_t duration_ms = (uint32_t)(
                    (touch_tick - press_tick) * portTICK_PERIOD_MS);
                touch_emit(ctx, JR_INPUT_LONG_PRESS,
                           first_x, first_y, last_x, last_y, duration_ms,
                           JR_INPUT_DIRECTION_NONE, 0);
                action_sent = true;
                ESP_LOGI(TAG,
                         "long press end=%u,%u start=%u,%u duration=%" PRIu32 "ms",
                         (unsigned)last_x, (unsigned)last_y,
                         (unsigned)first_x, (unsigned)first_y, duration_ms);
            }
            continue;
        }

        if (!gesture_active) {
            continue;
        }

        /* The CST9217 can sleep immediately on release and reject the idle I2C
         * read. A failed read is therefore release evidence, but two adjacent
         * samples are required so one transient bus failure cannot synthesize
         * a gesture edge. */
        release_samples++;
        if (release_samples < TOUCH_RELEASE_SAMPLES) {
            continue;
        }

        if (gesture_confirmed && !action_sent) {
            uint32_t duration_ms = (uint32_t)(
                (last_touch_tick - press_tick) * portTICK_PERIOD_MS);
            jr_input_direction_t direction = JR_INPUT_DIRECTION_NONE;
            uint8_t flags = 0;

            if (duration_ms >= TOUCH_LONG_PRESS_MS &&
                !moved_beyond_hold) {
                touch_emit(ctx, JR_INPUT_LONG_PRESS,
                           first_x, first_y, last_x, last_y, duration_ms,
                           JR_INPUT_DIRECTION_NONE, 0);
                action_sent = true;
                ESP_LOGI(TAG,
                         "long press release end=%u,%u start=%u,%u duration=%" PRIu32 "ms",
                         (unsigned)last_x, (unsigned)last_y,
                         (unsigned)first_x, (unsigned)first_y, duration_ms);
            } else if (touch_classify_swipe(first_x, first_y, last_x, last_y,
                                            &direction, &flags)) {
                touch_emit(ctx, JR_INPUT_SWIPE,
                           first_x, first_y, last_x, last_y, duration_ms,
                           direction, flags);
                action_sent = true;
                ESP_LOGI(TAG,
                         "swipe dir=%u start=%u,%u end=%u,%u delta=%d,%d duration=%" PRIu32 "ms flags=0x%02x",
                         (unsigned)direction,
                         (unsigned)first_x, (unsigned)first_y,
                         (unsigned)last_x, (unsigned)last_y,
                         (int)((int16_t)last_x - (int16_t)first_x),
                         (int)((int16_t)last_y - (int16_t)first_y),
                         duration_ms, (unsigned)flags);
            } else if (!moved_beyond_tap) {
                touch_emit(ctx, JR_INPUT_TAP,
                           first_x, first_y, last_x, last_y, duration_ms,
                           JR_INPUT_DIRECTION_NONE, 0);
                action_sent = true;
                ESP_LOGI(TAG,
                         "tap end=%u,%u start=%u,%u duration=%" PRIu32 "ms",
                         (unsigned)last_x, (unsigned)last_y,
                         (unsigned)first_x, (unsigned)first_y, duration_ms);
            } else {
                ESP_LOGD(TAG,
                         "gesture ignored: drag was not a directional swipe");
            }
        }

        if (gesture_confirmed) {
            /* Release, reported for EVERY confirmed contact and after any
             * terminal event above. This is what distinguishes an abandoned
             * hold from a completed one — the long-press fires once mid-hold
             * and then suppresses the release report, so without this a
             * consumer could see a hold start and never learn it ended. */
            touch_emit(ctx, JR_INPUT_PRESS_UP,
                       first_x, first_y, last_x, last_y,
                       (uint32_t)((last_touch_tick - press_tick) *
                                  portTICK_PERIOD_MS),
                       JR_INPUT_DIRECTION_NONE, 0);
        }

        gesture_active = false;
        atomic_store(&s_touch_active, false);
        gesture_confirmed = false;
        action_sent = false;
        moved_beyond_tap = false;
        press_samples = 0;
        release_samples = 0;
    }
}

static bool hal_input_poll(void *arg, jr_input_event_t *out)
{
    touch_input_ctx_t *ctx = (touch_input_ctx_t *)arg;
    if (ctx == NULL || ctx->queue == NULL || out == NULL) {
        return false;
    }
    return xQueueReceive(ctx->queue, out, 0) == pdTRUE;
}

jr_input_t jr_hal_input(void)
{
    bool should_start = false;

    portENTER_CRITICAL(&s_input_lock);
    if (s_input.start_state == INPUT_NOT_STARTED) {
        s_input.start_state = INPUT_STARTING;
        should_start = true;
    }
    portEXIT_CRITICAL(&s_input_lock);

    if (should_start) {
        QueueHandle_t queue = xQueueCreate(TOUCH_EVENT_QUEUE_LEN,
                                           sizeof(jr_input_event_t));
        BaseType_t task_created = pdFAIL;
        if (queue != NULL) {
            s_input.queue = queue;
#if defined(CONFIG_FREERTOS_SUPPORT_STATIC_ALLOCATION) && \
    CONFIG_FREERTOS_SUPPORT_STATIC_ALLOCATION && \
    defined(CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM) && \
    CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM && defined(CONFIG_SPIRAM) && \
    CONFIG_SPIRAM && defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && \
    CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
            /* The ISR only gives the controller semaphore. This worker's
             * stack is task-context I2C/gesture state—never DMA or ISR data—
             * so keep its full 8 KB in PSRAM and leave internal SRAM for
             * codec DMA and hardware AES during live voice uplink. */
            task_created = xTaskCreateWithCaps(
                touch_worker, "jr_touch", TOUCH_TASK_STACK_BYTES, &s_input,
                TOUCH_TASK_PRIORITY, &s_input.task,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
            task_created = xTaskCreate(touch_worker, "jr_touch",
                                       TOUCH_TASK_STACK_BYTES, &s_input,
                                       TOUCH_TASK_PRIORITY, &s_input.task);
#endif
        }

        portENTER_CRITICAL(&s_input_lock);
        if (task_created == pdPASS) {
            s_input.start_state = INPUT_RUNNING;
        } else {
            s_input.queue = NULL;
            s_input.task = NULL;
            s_input.start_state = INPUT_NOT_STARTED;
        }
        portEXIT_CRITICAL(&s_input_lock);

        if (task_created != pdPASS) {
            if (queue != NULL) {
                vQueueDelete(queue);
            }
            ESP_LOGE(TAG, "touch input worker creation failed; input disabled");
        }
    }

    jr_input_t input = {
        .ctx = &s_input,
        .poll = hal_input_poll,
    };
    return input;
}

/* Synthetic events share the bounded queue for behavioral QA, but carry
 * explicit non-physical provenance. Security-sensitive consumers must reject
 * this flag; tests can still exercise navigation and harmless feedback. */
esp_err_t jr_hal_input_inject(const jr_input_event_t *event)
{
    if (event == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_input.queue == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    jr_input_event_t injected = *event;
    injected.flags |= JR_INPUT_FLAG_SYNTHETIC;
    injected.emitted_ms = (uint32_t)(esp_timer_get_time() / 1000);
    return xQueueSend(s_input.queue, &injected, 0) == pdTRUE ? ESP_OK
                                                            : ESP_ERR_NO_MEM;
}
