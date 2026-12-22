/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * power.c — CPU gears, deep sleep and the way back.
 *
 * The mood ladder names the state; this file is the mechanism under it:
 * the 240/160/80 MHz gears, the RTC-memory record that survives a sleep, the
 * wake sources, and the probation guard that keeps a sleep from rolling an
 * update back. Split out of main.c on 2026-09-02 with no behavior change.
 */
#ifdef JR_POWER_HOST_TEST
#include "power_app.h"
#else
#include "app.h"
#include "jr_core/paused_sleep.h"
#endif

static const char *TAG = "jarvis_v5";


/* ---- deep sleep when not in use ------------------------------------------
 *
 * The owner: "if not being used it should deep sleep". The rest ladder names
 * the state (DREAM); this is the mechanism under it. Ten minutes into DREAM on
 * battery — never on USB, never mid-update, never with a companion in — the
 * chip sleeps. Three ways back: the QMI8658's own motion engine on INT1
 * (GPIO21: lift it), the CST9217 touch line (GPIO11: tap it), and a timer as
 * the guaranteed road home if both lines are ever wrong. What survives the
 * sleep lives in RTC memory: whether the mic was live, so a lifted device
 * comes back listening instead of asking to be held. */
#define SLEEP_WAKE_IMU_GPIO    GPIO_NUM_21
#define SLEEP_WAKE_TOUCH_GPIO  GPIO_NUM_11
#define SLEEP_WOM_MG           100U
#define SLEEP_ARMED_TIMER      4U
/* Two nominal 1 Hz cache publications. A failed/delayed sampler is not proof
 * USB is absent. This bounds publication age, not the earlier STATUS1 read. */
#define SLEEP_POWER_MAX_AGE_MS 2000U
RTC_DATA_ATTR uint32_t s_rtc_sleep_magic;
RTC_DATA_ATTR uint32_t s_rtc_sleeps;
RTC_DATA_ATTR uint8_t  s_rtc_was_listening;
RTC_DATA_ATTR uint8_t  s_rtc_armed;
#ifndef JR_POWER_HOST_TEST
/* Deep-sleep surviving timer snapshot (N16.4): magic + FNV-1a checksummed so
 * power-on garbage in RTC_NOINIT_ATTR is rejected deterministically. */
RTC_NOINIT_ATTR jr_timer_snapshot_t s_rtc_timer_snap;

static int64_t power_wall_epoch_s(void)
{
    time_t tt = time(NULL);
    struct tm tmv;
    localtime_r(&tt, &tmv);
    return (tmv.tm_year >= 2020 - 1900) ? (int64_t)tt : 0;
}

static uint32_t sleep_clamp_timer_wake_s(uint32_t requested_s)
{
    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    const uint32_t clamped = jr_timer_sleep_wake_s(&s_timers, now_ms, requested_s);
    if (clamped != requested_s) {
        ESP_LOGI(TAG, "deep sleep: timer wake clamped %u -> %u s for active timer",
                 (unsigned)requested_s, (unsigned)clamped);
    }
    return clamped;
}

static void sleep_save_timer_rtc(uint32_t wake_delay_s)
{
    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    const int64_t epoch_s = power_wall_epoch_s();
    const bool saved = jr_timer_snapshot_save(&s_timers, now_ms, epoch_s,
                                              wake_delay_s, &s_rtc_timer_snap);
    if (saved) {
        ESP_LOGI(TAG, "deep sleep: saved %u active timer(s) to RTC (epoch=%lld)",
                 (unsigned)s_rtc_timer_snap.count, (long long)epoch_s);
    }
}

unsigned power_restore_rtc_timers(uint32_t now_ms)
{
    if (!jr_timer_snapshot_valid(&s_rtc_timer_snap)) {
        return 0U;
    }
    const int64_t epoch_s = power_wall_epoch_s();
    const uint32_t fallback_s = (s_boot_wake_cause == ESP_SLEEP_WAKEUP_TIMER)
        ? s_rtc_timer_snap.wake_delay_s : 0U;
    const unsigned restored = jr_timer_snapshot_restore(
        &s_timers, &s_rtc_timer_snap, now_ms, epoch_s, fallback_s);
    /* Consume snapshot so a later crash/power-on cannot replay old timers. */
    s_rtc_timer_snap.magic = 0U;
    s_rtc_timer_snap.checksum = 0U;
    if (restored > 0U) {
        ESP_LOGI(TAG, "boot: restored %u timer(s) from RTC snapshot (epoch=%lld)",
                 restored, (long long)epoch_s);
    }
    return restored;
}
#else
static uint32_t sleep_clamp_timer_wake_s(uint32_t requested_s) { return requested_s; }
static void sleep_save_timer_rtc(uint32_t wake_delay_s) { (void)wake_delay_s; }
#endif

/* ---- CPU gears ------------------------------------------------------------
 *
 * The owner: "are we optimizing the megahertz for battery?" We were not: 240
 * from boot to deep sleep. Now the mood picks a gear, max pinned to min so
 * nothing scales underneath a running peripheral. Light sleep is a separate
 * opt-in at 80 MHz; a NO_LIGHT_SLEEP lock fences realtime activity.
 * LIVE (240) whenever active/speaking/OTA/leased/HTTP burst, REST (160) in
 * resting AMBIENT, and DEEP_REST (80, keeping 80 MHz APB) in quiet WHISPER/
 * DREAM or muted USB Nightstand rest. */
_Atomic int s_cpu_mhz;
_Atomic int s_cpu_force;   /* bench: /api/debug/gain?cpu=80|160|240; 0 = auto */
_Atomic bool s_power_off_req;   /* PWR long, or /api/debug/sleep?off=1 */

static esp_err_t pm_configure_gear(int mhz, bool light_sleep)
{
    const esp_pm_config_t cfg = {
        .max_freq_mhz = mhz,
        .min_freq_mhz = mhz,
        .light_sleep_enable = light_sleep,
    };
    return esp_pm_configure(&cfg);
}

#ifndef JR_POWER_HOST_TEST
/* Configuration and release belong to jr_voice. HTTP and the touch worker
 * may take back permission immediately, before they block on network/I2C.
 * Serialize uses of this PM lock handle; the IDF exit callback must not
 * acquire this mux or any PM lock (it already holds the SDK switch mux). */
static portMUX_TYPE s_rest_mux = portMUX_INITIALIZER_UNLOCKED;
static esp_pm_lock_handle_t s_rest_lock;
static _Atomic bool s_rest_enabled = JR_PAUSED_SLEEP_DEFAULT;
static _Atomic bool s_rest_allowed;
static _Atomic uint32_t s_rest_entries, s_rest_elapsed_ms;
static bool s_rest_configured, s_rest_init_tried;
static bool s_rest_http_busy;
static uint32_t s_rest_http_ms, s_rest_touch_ms;

static void rest_hold_locked(void)
{
    if (atomic_load_explicit(&s_rest_allowed, memory_order_relaxed)) {
        ESP_ERROR_CHECK(esp_pm_lock_acquire(s_rest_lock));
        atomic_store_explicit(&s_rest_allowed, false, memory_order_relaxed);
    }
}

void power_rest_inhibit(void)
{
    if (!atomic_load_explicit(&s_rest_allowed, memory_order_relaxed)) return;
    portENTER_CRITICAL(&s_rest_mux);
    rest_hold_locked();
    portEXIT_CRITICAL(&s_rest_mux);
}

void power_rest_request(bool enable)
{
    portENTER_CRITICAL(&s_rest_mux);
    atomic_store(&s_rest_enabled, enable);
    if (!enable) rest_hold_locked();
    portEXIT_CRITICAL(&s_rest_mux);
}

void power_rest_touch(void)
{
    portENTER_CRITICAL(&s_rest_mux);
    s_rest_touch_ms = (uint32_t)(esp_timer_get_time() / 1000);
    rest_hold_locked();
    portEXIT_CRITICAL(&s_rest_mux);
}

void power_rest_http(bool busy)
{
    portENTER_CRITICAL(&s_rest_mux);
    s_rest_http_busy = busy;
    s_rest_http_ms = (uint32_t)(esp_timer_get_time() / 1000);
    rest_hold_locked();
    portEXIT_CRITICAL(&s_rest_mux);
}

paused_sleep_stats_t power_rest_stats(void)
{
    return (paused_sleep_stats_t){
        .enabled = atomic_load(&s_rest_enabled),
        .entries = atomic_load(&s_rest_entries),
        .elapsed_ms = atomic_load(&s_rest_elapsed_ms),
    };
}

static esp_err_t rest_woke(int64_t slept_us, void *arg)
{
    (void)arg;
    if (slept_us <= 0) return ESP_OK; /* callback can run without an attempt */
    const uint32_t causes = esp_sleep_get_wakeup_causes();
    if (causes == 0 || (causes & (1u << ESP_SLEEP_WAKEUP_UNDEFINED))) return ESP_OK;
    atomic_fetch_add_explicit(&s_rest_entries, 1u, memory_order_relaxed);
    atomic_fetch_add_explicit(&s_rest_elapsed_ms, (uint32_t)(slept_us / 1000),
                              memory_order_relaxed);
    if (causes & (1u << ESP_SLEEP_WAKEUP_EXT1)) jr_hal_touch_wake_from_isr();
    return ESP_OK;
}

static bool rest_init(void)
{
    if (s_rest_init_tried) return s_rest_lock != NULL;
    s_rest_init_tried = true;
    esp_pm_lock_handle_t lock = NULL;
    esp_pm_sleep_cbs_register_config_t cb = { .exit_cb = rest_woke };
    esp_err_t err = esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "jr_paused", &lock);
    if (err == ESP_OK) err = esp_pm_light_sleep_register_cbs(&cb);
    if (err != ESP_OK) {
        if (lock != NULL) (void)esp_pm_lock_delete(lock);
        ESP_LOGW(TAG, "paused light sleep unavailable: %s", esp_err_to_name(err));
        return false;
    }
    ESP_ERROR_CHECK(esp_pm_lock_acquire(lock));
    /* The acquired lock stays owned by the gate; only the voice task can
     * publish allowed=true and let the two IDLE tasks sleep. */
    s_rest_lock = lock;
    return true;
}

static void rest_clear_wake(void)
{
    (void)esp_sleep_disable_ext1_wakeup_io(1ULL << SLEEP_WAKE_TOUCH_GPIO);
    s_rest_configured = false;
}

static void rest_stop(void)
{
    if (!s_rest_configured) return;
    power_rest_inhibit();
    /* Disable before deep sleep configures its own timer and EXT1. The SDK
     * removes the auto-light-sleep timer when the configuration turns off. */
    ESP_ERROR_CHECK(pm_configure_gear(atomic_load(&s_cpu_mhz), false));
    rest_clear_wake();
}

static bool rest_admit_locked(jr_paused_sleep_in_t *in)
{
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    in->enabled = atomic_load(&s_rest_enabled);
    in->touch_quiet = jr_paused_sleep_quiet(now, s_rest_touch_ms);
    in->http_quiet = !s_rest_http_busy && jr_paused_sleep_quiet(now, s_rest_http_ms);
    return jr_paused_sleep_allowed(in);
}

void power_rest_poll(jr_mood_t mood, bool idle, bool probation)
{
    if (!atomic_load(&s_rest_enabled)) {
        rest_stop();
        return;
    }
    if (!idle || probation || atomic_load(&s_cpu_mhz) != CPU_MHZ_DEEP_REST) {
        power_rest_inhibit();
        return;
    }
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    jr_audio_power_stats_t audio;
    jr_audio_power_stats(&audio);
    jr_power_t bat;
    const bool on_battery = jr_power_read(&bat) == ESP_OK && bat.present &&
        bat.sample_seq && bat.age_ms <= SLEEP_POWER_MAX_AGE_MS && !bat.usb_present;
    jr_paused_sleep_in_t in = {
        .paused = atomic_load(&s_voice_privacy_paused),
        .idle = idle, .probation = probation, .mood = mood, .rest_gear = true,
        .mic_on = audio.microphone_enabled, .adc_on = audio.adc_open,
        .dac_on = audio.dac_open, .amp_on = audio.pa_on,
        .playback_pending = jr_audio_playback_pending(),
        .on_battery = on_battery, .updating = atomic_load(&s_ota_active),
        .ringing = jr_timer_any_ringing(&s_timers),
        .wake_ready = jr_hal_touch_irq_ready() && gpio_get_level(SLEEP_WAKE_TOUCH_GPIO),
        .realtime_owner = operator_lease_active(now) || phone_request_pending() ||
            atomic_load(&s_audio_diag_until_ms) != 0u || !jr_net_power_save_active(),
    };
    portENTER_CRITICAL(&s_rest_mux);
    const bool ready = rest_admit_locked(&in);
    if (!ready) rest_hold_locked();
    portEXIT_CRITICAL(&s_rest_mux);
    if (!ready) return;

    if (!s_rest_configured) {
        if (!rest_init()) return;
        esp_err_t err = esp_sleep_enable_ext1_wakeup_io(
            1ULL << SLEEP_WAKE_TOUCH_GPIO, ESP_EXT1_WAKEUP_ANY_LOW);
        if (err == ESP_OK) {
            err = pm_configure_gear(CPU_MHZ_DEEP_REST, true);
            if (err != ESP_OK) rest_clear_wake();
        }
        if (err != ESP_OK) {
            power_rest_request(false);
            ESP_LOGW(TAG, "paused light sleep refused: %s", esp_err_to_name(err));
            return;
        }
        s_rest_configured = true;
    }
    portENTER_CRITICAL(&s_rest_mux);
    /* Configuration may have crossed an HTTP or touch edge. Both record
     * activity under this mux before doing any work. */
    if (rest_admit_locked(&in) &&
        !atomic_load_explicit(&s_rest_allowed, memory_order_relaxed)) {
        ESP_ERROR_CHECK(esp_pm_lock_release(s_rest_lock));
        atomic_store_explicit(&s_rest_allowed, true, memory_order_relaxed);
    }
    portEXIT_CRITICAL(&s_rest_mux);
}
#endif

void cpu_gear_set(int mhz)
{
    if (atomic_load(&s_cpu_mhz) == mhz) {
        return;
    }
#ifndef JR_POWER_HOST_TEST
    power_rest_inhibit();
#endif
    const esp_err_t err = pm_configure_gear(mhz, false);
    if (err == ESP_OK) {
#ifndef JR_POWER_HOST_TEST
        if (s_rest_configured) rest_clear_wake();
#endif
        atomic_store(&s_cpu_mhz, mhz);
        ESP_LOGI(TAG, "cpu gear: %d MHz", mhz);
    } else {
        ESP_LOGW(TAG, "cpu gear %d MHz refused: %s", mhz, esp_err_to_name(err));
    }
}
_Atomic bool     s_sleep_force;
_Atomic uint32_t s_sleep_timer_s;
int              s_boot_wake_cause;
const char *wake_cause_name(int cause)
{
    switch (cause) {
    case ESP_SLEEP_WAKEUP_EXT0:  return "lift";
    case ESP_SLEEP_WAKEUP_EXT1:  return "touch";
    case ESP_SLEEP_WAKEUP_TIMER: return "timer";
    default:                     return "power";
    }
}

/* Does not return. Each wake source is armed only if its line is quiet right
 * now: a line already at its wake level would bring the chip straight back,
 * and a boot loop is worse than a missing wake — the timer is always armed. */
bool image_in_probation(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    return running != NULL &&
           esp_ota_get_state_partition(running, &st) == ESP_OK &&
           st == ESP_OTA_IMG_PENDING_VERIFY;
}

static bool sleep_usb_absence_known(void)
{
    jr_power_t power = {0};
    const esp_err_t err = jr_power_read(&power); /* cache only; no caller I2C */
    if (err != ESP_OK || power.sample_seq == 0U ||
        power.age_ms > SLEEP_POWER_MAX_AGE_MS || power.usb_present) {
        ESP_LOGW(TAG, "deep sleep refused: USB/power cache err=%s seq=%u age=%u USB=%d",
                 esp_err_to_name(err), (unsigned)power.sample_seq,
                 (unsigned)power.age_ms, power.usb_present);
        return false;
    }
    return true;
}

static bool sleep_owner_active(void)
{
    if (phone_request_pending()) return true;
    const bool updating = atomic_load(&s_ota_active);
    const bool leased = operator_lease_active(
        (uint32_t)(esp_timer_get_time() / 1000));
    if (updating || leased) {
        ESP_LOGW(TAG, "deep sleep refused: OTA=%d operator lease=%d",
                 updating, leased);
        return true;
    }
    return false;
}

static void sleep_entry_cancel(bool restore_panel)
{
    const esp_err_t err = esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "deep sleep timer cleanup: %s", esp_err_to_name(err));
    }
    if (restore_panel) {
        /* Only gfx may touch the panel. This request supersedes a pending or
         * completed off; timeout keeps us awake, without claiming recovery. */
        jr_display_panel_on_request();
        for (int i = 0; i < 30 && !jr_display_panel_is_on(); ++i) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        if (!jr_display_panel_is_on()) {
            ESP_LOGW(TAG, "deep sleep refused: panel recovery unconfirmed");
        }
    }
    atomic_store(&s_sleep_force, false);
}

void enter_deep_sleep(const char *why, uint32_t timer_s)
{
    /* A deep sleep is a reboot to the bootloader, and a freshly flashed image
     * that has not been confirmed yet is ROLLED BACK by that reboot. Learned
     * the hard way: a forced sleep at 40 s uptime woke on the old firmware.
     * The real path waits three minutes (validation is at 45 s); this is the
     * guard for everything else. */
    if (image_in_probation()) {
        ESP_LOGW(TAG, "deep sleep refused: image in probation");
        atomic_store(&s_sleep_force, false);
        return;
    }
    /* Applies to forced entry too, including an OTA's borrowed raw lease. */
    if (sleep_owner_active()) {
        atomic_store(&s_sleep_force, false);
        return;
    }
    /* The USB rule applies even to the forced debug path. */
    if (!sleep_usb_absence_known()) {
        atomic_store(&s_sleep_force, false);
        return;
    }
#ifndef JR_POWER_HOST_TEST
    rest_stop();
#endif
    timer_s = sleep_clamp_timer_wake_s(timer_s);
    const esp_err_t timer_err =
        esp_sleep_enable_timer_wakeup((uint64_t)timer_s * 1000000ULL);
    if (timer_err != ESP_OK) {
        ESP_LOGW(TAG, "deep sleep refused: timer arm: %s",
                 esp_err_to_name(timer_err));
        sleep_entry_cancel(false);
        return;
    }
    ESP_LOGI(TAG, "deep sleep: %s (timer %u s)", why, (unsigned)timer_s);
    jr_display_caption_set("SLEEPING - LIFT TO WAKE");
    vTaskDelay(pdMS_TO_TICKS(1200));

    jr_display_panel_off_request();
    for (int i = 0; i < 30 && !jr_display_panel_is_off(); ++i) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (!jr_display_panel_is_off()) {
        ESP_LOGW(TAG, "deep sleep refused: panel off unconfirmed");
        sleep_entry_cancel(true);
        return;
    }
    /* Claims/renewals publish under this same lock. Retain it through sleep:
     * an unlocked final check would still race claims during audio/IMU work.
     * No lock is held across the caption or asynchronous panel hand-off. */
    if (s_brain_lock == NULL ||
        xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        ESP_LOGW(TAG, "deep sleep refused: ownership admission unavailable");
        sleep_entry_cancel(true);
        return;
    }
    if (sleep_owner_active()) {
        xSemaphoreGive(s_brain_lock);
        sleep_entry_cancel(true);
        return;
    }
    /* Final cache observation before irreversible audio/IMU preparation.
     * A later physical plug can still fall between this observation and
     * sleep; the cache cannot prove instantaneous hardware absence. */
    if (!sleep_usb_absence_known()) {
        xSemaphoreGive(s_brain_lock);
        sleep_entry_cancel(true);
        return;
    }
    /* Deep sleep stops the S3, not the external codecs or speaker amp.
     * Successful quiescence latches sleeping: all recoverable refusals must
     * precede it. Its own failure restores audio state and leaves us awake. */
    const esp_err_t audio_err = jr_audio_prepare_sleep();
    if (audio_err != ESP_OK) {
        ESP_LOGW(TAG, "deep sleep refused: audio shutdown: %s",
                 esp_err_to_name(audio_err));
        xSemaphoreGive(s_brain_lock);
        sleep_entry_cancel(true);
        return;
    }
    uint8_t armed = SLEEP_ARMED_TIMER;
    /* The sampler must leave the bus before the wake engine is written. */
    jr_imu_stop();
    vTaskDelay(pdMS_TO_TICKS(80));
    const bool lift = jr_imu_arm_wake_on_motion(SLEEP_WOM_MG) == ESP_OK;
    if (!lift) {
        armed |= SLEEP_LIFT_ARM_FAILED;
    }

    if (lift) {
        rtc_gpio_init(SLEEP_WAKE_IMU_GPIO);
        rtc_gpio_set_direction(SLEEP_WAKE_IMU_GPIO, RTC_GPIO_MODE_INPUT_ONLY);
        rtc_gpio_pullup_dis(SLEEP_WAKE_IMU_GPIO);
        rtc_gpio_pulldown_en(SLEEP_WAKE_IMU_GPIO);
        vTaskDelay(pdMS_TO_TICKS(5));
        if (rtc_gpio_get_level(SLEEP_WAKE_IMU_GPIO) == 0) {
            if (esp_sleep_enable_ext0_wakeup(SLEEP_WAKE_IMU_GPIO, 1) == ESP_OK) {
                armed |= SLEEP_ARMED_LIFT;
            }
        } else {
            armed |= SLEEP_LIFT_LINE_HIGH;
            ESP_LOGW(TAG, "deep sleep: INT1 already high, no lift wake");
        }
    }
    rtc_gpio_init(SLEEP_WAKE_TOUCH_GPIO);
    rtc_gpio_set_direction(SLEEP_WAKE_TOUCH_GPIO, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pulldown_dis(SLEEP_WAKE_TOUCH_GPIO);
    rtc_gpio_pullup_en(SLEEP_WAKE_TOUCH_GPIO);
    vTaskDelay(pdMS_TO_TICKS(5));
    if (rtc_gpio_get_level(SLEEP_WAKE_TOUCH_GPIO) != 0) {
        if (esp_sleep_enable_ext1_wakeup_io(1ULL << SLEEP_WAKE_TOUCH_GPIO,
                                            ESP_EXT1_WAKEUP_ANY_LOW) == ESP_OK) {
            armed |= SLEEP_ARMED_TOUCH;
        }
    } else {
        ESP_LOGW(TAG, "deep sleep: touch INT already low, no touch wake");
    }
    (void)esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
    ESP_LOGI(TAG, "deep sleep: armed lift=%d touch=%d timer=%u s",
             (armed & SLEEP_ARMED_LIFT) != 0U,
             (armed & SLEEP_ARMED_TOUCH) != 0U, (unsigned)timer_s);
    /* A refused entry must not overwrite the previous RTC sleep history. */
    sleep_save_timer_rtc(timer_s);
    s_rtc_sleep_magic = SLEEP_RTC_MAGIC;
    s_rtc_sleeps++;
    s_rtc_was_listening = !atomic_load(&s_voice_privacy_paused);
    s_rtc_armed = armed;
    esp_deep_sleep_start();
}
