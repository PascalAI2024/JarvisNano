/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * device_tools.c — the device-tool lane: queue, consent, weather, activity.
 *
 * What a tool call becomes on the device: the result queue the voice task
 * drains, the consent window, the weather refresh the device owns, and
 * the ACTIVITY notes. Split out of main.c on 2026-09-02, no behavior change.
 */
#include "app.h"
#include "jr_ports/expression.h"

#include <inttypes.h>

static const char *TAG = "jarvis_v5";


const char *device_tool_last_status(void)
{
    if (!atomic_load(&s_tool_diag.last_status_valid)) {
        return "idle";
    }
    return jr_tools_status_name(
        (jr_tool_status_t)atomic_load(&s_tool_diag.last_status));
}

static uint32_t device_tool_slot(const char *name)
{
    if (name == NULL) {
        return 0U;
    }
    for (uint32_t i = 0U; i < DEVICE_TOOL_DECL_COUNT; ++i) {
        if (strcmp(name, s_device_tool_fns[i].name) == 0) {
            return i + 1U;
        }
    }
    return 0U;
}

const char *device_tool_last_name(void)
{
    uint32_t slot = atomic_load(&s_tool_diag.last_tool_slot);
    return slot > 0U && slot <= DEVICE_TOOL_DECL_COUNT
        ? s_device_tool_fns[slot - 1U].name : "none";
}

/* ---- WEATHER: the glass's own fetch through the tool worker ---------------
 *
 * A device-originated job, not a Gemini one: it carries a reserved call id,
 * never reaches the orchestrator, and never produces a toolResponse. Fetched
 * once after the worker is ready and then only when the WEATHER screen is
 * entered and the data is over ten minutes old — never on a timer, which
 * would drag Wi-Fi out of min-modem during rest. The job is served by a
 * direct Open-Meteo GET in jr_tools (no gateway, no key). */
#define LOCAL_WEATHER_CALL_ID   0x4C574558u          /* "LWEX" */
#define LOCAL_WEATHER_CALL_TEXT "local:weather"
static uint32_t s_weather_last_fetch_ms;   /* app task only; 0 = never */
static bool     s_weather_inflight;        /* app task only */
static bool     s_weather_failed;          /* app task only; the last fetch brought nothing */
/* THE SUN AND THE HOURS (wave N13). The same glance carries today's
 * sunrise/sunset in minutes past local midnight and 36 hourly rain
 * probabilities from today's midnight; the watch draws the day arc from
 * the first, the rain latch reads the second. -1 / 255 mean "not in the
 * answer", never zero. */
int16_t  s_wx_sun_rise_min = -1;           /* app task writes; the shell publish reads */
int16_t  s_wx_sun_set_min  = -1;
uint8_t  s_wx_rain_pp[JR_RAIN_HOURS];      /* app task only */
_Static_assert(JR_DISPLAY_RAIN_HOURS == JR_RAIN_HOURS &&
               JR_RAIN_PP_UNKNOWN == 255, "the glass reads the glance's hours as-is");
static bool           s_wx_rain_valid;     /* app task only */
static jr_rain_warn_t s_rain_warn = { .armed = true };
jr_display_weather_t s_weather;     /* last good data; app task only */

static jr_display_sky_t weather_sky_from(const char *cond)
{
    char low[40];
    size_t i = 0;
    for (; cond != NULL && cond[i] != '\0' && i + 1U < sizeof low; ++i) {
        low[i] = (char)tolower((unsigned char)cond[i]);
    }
    low[i] = '\0';
    if (strstr(low, "thunder") || strstr(low, "storm")) return JR_DISPLAY_SKY_STORM;
    if (strstr(low, "snow") || strstr(low, "sleet") || strstr(low, "ice")) return JR_DISPLAY_SKY_SNOW;
    if (strstr(low, "rain") || strstr(low, "drizzle") || strstr(low, "shower")) return JR_DISPLAY_SKY_RAIN;
    if (strstr(low, "fog") || strstr(low, "mist") || strstr(low, "haze")) return JR_DISPLAY_SKY_FOG;
    if (strstr(low, "overcast")) return JR_DISPLAY_SKY_CLOUDS;
    if (strstr(low, "cloud")) return JR_DISPLAY_SKY_PARTLY;
    if (strstr(low, "clear") || strstr(low, "sun")) return JR_DISPLAY_SKY_CLEAR;
    return JR_DISPLAY_SKY_UNKNOWN;
}

static int16_t c_to_f(double c) { return (int16_t)lrint(c * 9.0 / 5.0 + 32.0); }

/* One line, once per front: an ACTIVITY row always, spoken when a session
 * is open with the microphone live, a caption otherwise — the same rule the
 * board's announcements follow. The hour is the first in the next three at
 * or above JR_RAIN_WARN_PCT; the latch in jr_core keeps it to one. */
static void rain_announce(int ahead_h, uint8_t pct)
{
    char row[40];                       /* the ACTIVITY row cuts at 24 glyphs */
    snprintf(row, sizeof row, "IN %dH %u%% LIKELY", ahead_h, (unsigned)pct);
    jr_display_activity_push("RAIN", row);
    const jr_state_t p = jr_orch_phase(&s_app.orch);
    const bool open = p == JR_ST_LISTENING || p == JR_ST_SPEAKING ||
                      p == JR_ST_THINKING;
    if (open && !atomic_load(&s_voice_privacy_paused)) {
        char line[120];
        snprintf(line, sizeof line,
                 "Rain is likely in about %d hour%s, %u percent chance.",
                 ahead_h, ahead_h == 1 ? "" : "s", (unsigned)pct);
        handle_say(line);
    } else {
        char cap[24];
        snprintf(cap, sizeof cap, "RAIN IN %dH", ahead_h);
        jr_display_caption_set(cap);
    }
    ESP_LOGI(TAG, "weather: rain in %d h (%u%%)", ahead_h, (unsigned)pct);
}

/* For the morning briefing: hours until the first hour at or above the
 * warning line within `horizon_h` hours of now, or 0. Reads the data, not
 * the latch, so a briefing can name rain the afternoon warning will later
 * repeat. */
int weather_rain_ahead_h(int horizon_h)
{
    if (!s_wx_rain_valid) {
        return 0;
    }
    struct tm tmv;
    time_t tt = time(NULL);
    localtime_r(&tt, &tmv);
    if (tmv.tm_year < 2020 - 1900) {
        return 0;
    }
    for (int k = 1; k <= horizon_h && tmv.tm_hour + k < JR_RAIN_HOURS; ++k) {
        const uint8_t v = s_wx_rain_pp[tmv.tm_hour + k];
        if (v != JR_RAIN_PP_UNKNOWN && v >= JR_RAIN_WARN_PCT) {
            return k;
        }
    }
    return 0;
}

static void weather_apply_result(const jr_tool_result_t *result, uint32_t now)
{
    s_weather_inflight = false;
    s_weather_last_fetch_ms = now;
    if (result->status != JR_TOOL_STATUS_OK) {
        s_weather_failed = true;
        ESP_LOGW(TAG, "weather: fetch failed (%s); glass keeps %s data",
                 jr_tools_status_name(result->status),
                 s_weather.valid ? "the previous" : "no");
        return;
    }
    cJSON *root = cJSON_Parse(result->response_json);
    cJSON *r = cJSON_GetObjectItemCaseSensitive(root, "result");
    if (r == NULL) {
        r = root;
    }
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(r, "t");
    if (!cJSON_IsNumber(t)) {
        s_weather_failed = true;
        ESP_LOGW(TAG, "weather: no temperature in result; keeping old data");
        cJSON_Delete(root);
        return;
    }
    s_weather_failed = false;
    jr_display_weather_t w = {0};
    const cJSON *f = cJSON_GetObjectItemCaseSensitive(r, "f");
    const cJSON *h = cJSON_GetObjectItemCaseSensitive(r, "h");
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(r, "c");
    const cJSON *ws = cJSON_GetObjectItemCaseSensitive(r, "ws");
    const cJSON *hi = cJSON_GetObjectItemCaseSensitive(r, "hi");
    const cJSON *lo = cJSON_GetObjectItemCaseSensitive(r, "lo");
    const cJSON *rain = cJSON_GetObjectItemCaseSensitive(r, "r");
    w.valid = true;
    w.temp_f = c_to_f(t->valuedouble);
    w.feels_f = cJSON_IsNumber(f) ? c_to_f(f->valuedouble) : w.temp_f;
    w.hi_f = cJSON_IsNumber(hi) ? c_to_f(hi->valuedouble) : w.temp_f;
    w.lo_f = cJSON_IsNumber(lo) ? c_to_f(lo->valuedouble) : w.temp_f;
    w.humidity_pct = cJSON_IsNumber(h) && h->valuedouble >= 0 && h->valuedouble <= 100
                         ? (uint8_t)lrint(h->valuedouble) : 0U;
    w.wind_mph = cJSON_IsNumber(ws) && ws->valuedouble >= 0
                     ? (uint8_t)(lrint(ws->valuedouble * 0.621) > 255 ? 255 : lrint(ws->valuedouble * 0.621)) : 0U;
    double mm = cJSON_IsNumber(rain) && rain->valuedouble > 0 ? rain->valuedouble : 0.0;
    w.rain_pct = (uint8_t)(mm >= 25.0 ? 100 : lrint(mm * 4.0));
    const char *cond = cJSON_IsString(c) && c->valuestring ? c->valuestring : "";
    w.sky = weather_sky_from(cond);
    size_t n = 0;
    for (; cond[n] != '\0' && n + 1U < sizeof w.condition; ++n) {
        w.condition[n] = (char)toupper((unsigned char)cond[n]);
    }
    w.condition[n] = '\0';
    w.fetched_ms = now;
    /* The sun and the hours: absent when the extra fetch failed, and then
     * the previous answer's values stand (the sun moves a minute a day). */
    const cJSON *sr = cJSON_GetObjectItemCaseSensitive(r, "sr");
    const cJSON *ss = cJSON_GetObjectItemCaseSensitive(r, "ss");
    if (cJSON_IsNumber(sr) && cJSON_IsNumber(ss) && sr->valuedouble >= 0 &&
        ss->valuedouble >= 0 && sr->valuedouble < 1440 && ss->valuedouble < 1440) {
        s_wx_sun_rise_min = (int16_t)sr->valuedouble;
        s_wx_sun_set_min = (int16_t)ss->valuedouble;
    }
    /* The glass gets this answer's hours or none: an older array would be
     * anchored to a midnight the glass cannot check. */
    memset(w.rain_hours, JR_RAIN_PP_UNKNOWN, sizeof w.rain_hours);
    const cJSON *pp = cJSON_GetObjectItemCaseSensitive(r, "pp");
    if (cJSON_IsArray(pp) && cJSON_GetArraySize(pp) > 0) {
        memset(s_wx_rain_pp, JR_RAIN_PP_UNKNOWN, sizeof s_wx_rain_pp);
        int k = 0;
        const cJSON *v = NULL;
        cJSON_ArrayForEach(v, pp) {
            if (k >= JR_RAIN_HOURS) {
                break;
            }
            if (cJSON_IsNumber(v) && v->valuedouble >= 0 && v->valuedouble <= 100) {
                s_wx_rain_pp[k] = (uint8_t)lrint(v->valuedouble);
            }
            ++k;
        }
        s_wx_rain_valid = true;
        struct tm tmv;
        time_t tt = time(NULL);
        localtime_r(&tt, &tmv);
        if (tmv.tm_year >= 2020 - 1900) {    /* no clock, no anchor, no ring */
            memcpy(w.rain_hours, s_wx_rain_pp, sizeof w.rain_hours);
            w.rain_hours_mday = (uint8_t)tmv.tm_mday;
        }
    }
    cJSON_Delete(root);
    s_weather = w;
    jr_display_weather_set(&s_weather);
    if (s_wx_rain_valid) {
        struct tm tmv;
        time_t tt = time(NULL);
        localtime_r(&tt, &tmv);
        if (tmv.tm_year >= 2020 - 1900) {
            const int ahead = jr_rain_warning_step(&s_rain_warn, s_wx_rain_pp,
                                                   JR_RAIN_HOURS, tmv.tm_hour);
            if (ahead > 0) {
                rain_announce(ahead, s_wx_rain_pp[tmv.tm_hour + ahead]);
            }
        }
    }
    static bool s_rain_announced;
    if (!s_rain_announced && w.rain_pct >= 40U) {
        /* Once per boot, one line, no speech: the glass mentions the day. */
        s_rain_announced = true;
        jr_display_caption_set("RAIN TODAY");
    }
    ESP_LOGI(TAG, "weather: %d F (%s) hi %d lo %d rain %u%% wind %u mph",
             w.temp_f, w.condition, w.hi_f, w.lo_f, w.rain_pct, w.wind_mph);
}

const char *screen_voice_prompt(jr_display_space_t space)
{
    switch (space) {
    case JR_DISPLAY_SPACE_WEATHER:
        return "In two sentences, brief me on the weather in Fort Lauderdale "
               "right now, with today's high and low, in Fahrenheit.";
    case JR_DISPLAY_SPACE_WATCH:
        return "Tell me the time and today's date in one short sentence.";
    case JR_DISPLAY_SPACE_ACTIVITY:
        return "In two sentences, recap what we talked about most recently.";
    default:
        return NULL;
    }
}

/* LIFT TO GLANCE. Picked up after a rest, the glass shows the weather for a
 * few seconds and then goes home by itself — a device that noticed you,
 * without saying a word. Any input keeps whatever screen is up. */
uint32_t s_glance_until_ms;        /* voice task only; 0 = none */

void weather_maybe_fetch(uint32_t now)
{
    /* No gateway needed: the worker serves this job straight from Open-Meteo. */
    if (s_weather_inflight || !atomic_load(&s_tool_diag.worker_ready)) {
        return;
    }
    const bool first = s_weather_last_fetch_ms == 0U;
    const bool on_screen = jr_display_nav_space() == JR_DISPLAY_SPACE_WEATHER;
    /* All roads, including first hydration and retries, share the same rest
     * and network gates. A stale watch cell is cheaper than a sleeping radio
     * repeatedly attempting a fetch that cannot reach the network. */
    jr_net_status_t net = {0};
    const bool connected = jr_net_get_status(&net) == ESP_OK && net.sta_connected;
    if (!jr_mood_weather_due((jr_mood_t)atomic_load(&s_mood_id), connected,
                             now, s_weather_last_fetch_ms,
                             s_weather_failed, on_screen)) {
        return;
    }
    jr_tool_job_t job = {
        .call_id = LOCAL_WEATHER_CALL_ID,
        .call_id_text = LOCAL_WEATHER_CALL_TEXT,
        .name = "weather_glance",
        .args_json = "{}",
        .session_gen = JR_TOOLS_SESSION_ANY,   /* the glass's own fetch */
    };
    if (jr_tools_submit(&job) == ESP_OK) {
        s_weather_inflight = true;
        s_weather_last_fetch_ms = now;    /* also rate-limits a failing fetch */
        ESP_LOGI(TAG, "weather: fetch submitted (%s)",
                 first ? "first" : s_weather_failed ? "retry"
                       : on_screen ? "screen entered" : "half hour");
    }
}

/* ---- THE GATEWAY: is it usable, or only configured? -----------------------
 *
 * `configured` only says an address and a key are stored. The device also
 * keeps the outcome of its calls: three in a row that never reached a server
 * (DNS, connect, TLS) make the gateway unusable until one does. The policy is
 * jr_core/tool_policy.h; this is its one instance. Written on the voice task
 * (results are drained there), read by the voice task at SEND_SETUP and by
 * httpd for the cockpit, where a one-byte stale read is harmless. */
static jr_gateway_t s_gateway;

bool device_gateway_usable(void)
{
    return jr_gateway_usable(&s_gateway, jr_tools_is_configured());
}

uint32_t device_gateway_poll_ms(void)
{
    return jr_gateway_poll_ms(&s_gateway);
}

unsigned device_declared_tools(void)
{
    const bool gateway = device_gateway_usable();
    unsigned n = 0U;
    for (uint32_t i = 0U; i < DEVICE_TOOL_DECL_COUNT; ++i) {
        if (!app_auto_depth() && strcmp(s_device_tool_fns[i].name, "second_opinion") == 0) continue;
        if (gateway || !jr_tool_needs_gateway(s_device_tool_fns[i].name)) {
            ++n;
        }
    }
    return n;
}

const char *device_gateway_why(void)
{
    return jr_gateway_why(&s_gateway, jr_tools_is_configured(),
                          atomic_load(&s_tool_diag.worker_ready));
}

/* A finished gateway job tells us whether the gateway answered. Only the two
 * outcomes that say so count; cancellations, stale results and bad arguments
 * say nothing about the network. The glass's own weather never goes through
 * the gateway and is not passed here. */
static void device_gateway_note_result(jr_tool_status_t status)
{
    switch (status) {
    case JR_TOOL_STATUS_NETWORK_ERROR:
    case JR_TOOL_STATUS_BOARD_UNREACHABLE:
        jr_gateway_note(&s_gateway, false);
        break;
    case JR_TOOL_STATUS_OK:
    case JR_TOOL_STATUS_HTTP_ERROR:
    case JR_TOOL_STATUS_BAD_RESPONSE:
    case JR_TOOL_STATUS_BOARD_NOT_FOUND:
    case JR_TOOL_STATUS_BOARD_ARCHIVED:
        jr_gateway_note(&s_gateway, true);
        break;
    default:
        break;
    }
}

/* ---- THE BOARD: read-only watch and delivery -----------------------------
 *
 * The gateway's event sequence is the checkpoint, not an item's update time:
 * edits are not outcomes, and BLOCKED followed by COMPLETED is two outcomes.
 * Keep the seed and empty poll progress in RAM. Only delivery advances flash. */
#define LOCAL_BOARD_CALL_ID   0x4C425244u
#define LOCAL_BOARD_CALL_TEXT "local:board"
#define BOARD_FIRST_POLL_MS   8000U
#define BOARD_LIT_RECEIPT_MS  60000U
#define BOARD_SEEN_NVS_KEY    "board_seen_v1"

typedef struct {
    uint64_t sequence;
    uint64_t through_ms;
    char project[JR_TOOLS_BOARD_PROJECT_CAP];
} board_checkpoint_t;

typedef struct {
    uint32_t count, done;
    bool blocked;
    bool announced;
    char title[225];                  /* 56 Unicode characters */
    char result[641];                 /* 160 Unicode characters */
} board_delivery_t;

static board_checkpoint_t s_board_checkpoint;  /* voice task only */
RTC_DATA_ATTR static board_checkpoint_t s_board_sleep_checkpoint;
static board_delivery_t *s_board_delivery;     /* allocated in PSRAM only for unread outcomes */
static uint32_t s_board_last_poll_ms;
static bool s_board_inflight, s_board_seeded, s_board_checkpoint_loaded, s_board_waking;
static _Atomic bool s_board_dismissed;
static uint32_t s_board_visible_since, s_board_sample_ms, s_board_lit_ms;

/* What finished since the last morning briefing took it. */
static int s_board_done_count;
static char s_board_done_title[64];

void board_take_done(int *count, char *title, size_t cap)
{
    *count = s_board_done_count;
    if (title != NULL && cap > 0) strlcpy(title, s_board_done_title, cap);
    s_board_done_count = 0;
    s_board_done_title[0] = '\0';
}

static bool board_number(const cJSON *object, const char *key, uint64_t *value)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsNumber(item) || !(item->valuedouble >= 0 &&
        item->valuedouble <= 9007199254740991.0)) return false;
    *value = (uint64_t)item->valuedouble;
    return (double)*value == item->valuedouble;
}

static void board_load_checkpoint(void)
{
    nvs_handle_t h;
    /* RTC memory carries a first-run seed across deep sleep without wearing
     * flash. A cold boot without a saved announcement seeds again. */
    if (s_board_sleep_checkpoint.project[0] != '\0') {
        s_board_checkpoint = s_board_sleep_checkpoint;
    } else if (nvs_open("app", NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof s_board_checkpoint;
        const esp_err_t read = nvs_get_blob(h, BOARD_SEEN_NVS_KEY, &s_board_checkpoint, &len);
        nvs_close(h);
        if (read != ESP_OK || len != sizeof s_board_checkpoint ||
            s_board_checkpoint.project[sizeof s_board_checkpoint.project - 1U] != '\0') {
            memset(&s_board_checkpoint, 0, sizeof s_board_checkpoint);
        }
    }
    s_board_checkpoint_loaded = true;
    s_board_seeded = s_board_checkpoint.project[0] != '\0';
}

static void board_store_checkpoint(void)
{
    nvs_handle_t h;
    esp_err_t saved = nvs_open("app", NVS_READWRITE, &h);
    if (saved == ESP_OK) {
        saved = nvs_set_blob(h, BOARD_SEEN_NVS_KEY, &s_board_checkpoint, sizeof s_board_checkpoint);
        if (saved == ESP_OK) saved = nvs_commit(h);
        nvs_close(h);
    }
    if (saved != ESP_OK) ESP_LOGW(TAG, "board: could not save announcement cursor");
}

static void board_apply_result(const jr_tool_result_t *result)
{
    s_board_inflight = false;
    if (result->status != JR_TOOL_STATUS_OK) return;
    char project[JR_TOOLS_BOARD_PROJECT_CAP];
    jr_tools_copy_board_project(project);
    if (strcmp(project, s_board_checkpoint.project) != 0) return;
    cJSON *root = cJSON_Parse(result->response_json);
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(root, "result");
    if (r == NULL) r = root;
    const cJSON *p = cJSON_GetObjectItemCaseSensitive(r, "p");
    uint64_t sequence, through_ms, count, done;
    if (!cJSON_IsString(p) || strcmp(p->valuestring, s_board_checkpoint.project) != 0 ||
        !board_number(r, "q", &sequence) || !board_number(r, "m", &through_ms) ||
        !board_number(r, "c", &count) || !board_number(r, "d", &done) ||
        sequence < s_board_checkpoint.sequence || through_ms < s_board_checkpoint.through_ms ||
        count > UINT32_MAX || done > count) {
        ESP_LOGW(TAG, "board: invalid poll response");
        cJSON_Delete(root);
        return;
    }

    if (s_board_seeded && count != 0U) {
        const cJSON *status = cJSON_GetObjectItemCaseSensitive(r, "s");
        const cJSON *title = cJSON_GetObjectItemCaseSensitive(r, "n");
        const cJSON *body = cJSON_GetObjectItemCaseSensitive(r, "r");
        if (!cJSON_IsString(status) ||
            (strcmp(status->valuestring, "blocked") != 0 && strcmp(status->valuestring, "completed") != 0) ||
            !cJSON_IsString(title) || !cJSON_IsString(body)) {
            cJSON_Delete(root);
            return;
        }
        board_delivery_t *delivery = heap_caps_calloc(1U, sizeof *delivery, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (delivery == NULL) {
            cJSON_Delete(root);
            return; /* leave the cursor untouched; poll may deliver it later */
        }
        delivery->count = (uint32_t)count;
        delivery->done = (uint32_t)done;
        delivery->blocked = strcmp(status->valuestring, "blocked") == 0;
        strlcpy(delivery->title, title->valuestring, sizeof delivery->title);
        strlcpy(delivery->result, body->valuestring, sizeof delivery->result);
        s_board_delivery = delivery;
    }
    s_board_seeded = true;
    s_board_checkpoint.sequence = sequence;
    s_board_checkpoint.through_ms = through_ms;
    if (s_board_delivery == NULL) s_board_sleep_checkpoint = s_board_checkpoint;
    cJSON_Delete(root);
}

/* Keep valid UTF-8, and favor ending at a whole word when the glass or
 * voice text lane is shorter than the gateway's bounded excerpt. */
static void board_excerpt(char *out, size_t cap, const char *text)
{
    size_t n = strnlen(text, cap);
    if (n == cap) {
        --n;
        while (n && ((unsigned char)text[n] & 0xC0U) == 0x80U) --n;
        for (size_t i = n; i > n / 2; --i) {
            if (text[i] == ' ') {
                n = i;
                break;
            }
        }
    }
    memcpy(out, text, n);
    out[n] = '\0';
}

static void board_delivered(void)
{
    board_delivery_t *delivery = s_board_delivery;
    if (delivery->announced) return;
    delivery->announced = true;
    s_board_sleep_checkpoint = s_board_checkpoint;
    board_store_checkpoint();
    char row[25];
    board_excerpt(row, sizeof row, delivery->title);
    jr_display_activity_push("TASK", row);
    if (delivery->done != 0U) {
        const uint32_t room = 999U - (uint32_t)s_board_done_count;
        s_board_done_count += (int)(delivery->done < room ? delivery->done : room);
        if (!delivery->blocked) {
            board_excerpt(s_board_done_title, sizeof s_board_done_title, delivery->title);
        }
    }
}

static void board_clear_delivery(void)
{
    free(s_board_delivery);
    s_board_delivery = NULL;
    s_board_visible_since = s_board_sample_ms = s_board_lit_ms = 0U;
}

void board_text_accepted(void)
{
    if (s_board_delivery == NULL) return;
    board_delivered();
    board_clear_delivery();
}

void board_notice_dismissed(void)
{
    atomic_store(&s_board_dismissed, true);
}

static bool device_show_job_notice_locked(const char *title, const char *body,
                                          uint32_t expires_ms);
static bool device_job_voice_open(jr_app_t *a);

static void board_notice_tick(uint32_t now, bool resting)
{
    board_delivery_t *delivery = s_board_delivery;
    if (delivery == NULL || board_text_pending()) return;
    if (atomic_exchange(&s_board_dismissed, false)) {
        board_delivered();  /* dismissal required a completed lit scan */
        board_clear_delivery();
        return;
    }
    if (s_brain_lock == NULL || xSemaphoreTake(s_brain_lock, 0) != pdTRUE) return;
    const bool owns = s_brain_surface.active && s_brain_surface.board_notice;
    if (owns) {
        const uint32_t started = jr_display_result_visible_since();
        const uint32_t visible = (int32_t)(now - started) >= 0 ? started : 0U;
        if (visible != 0U) {
            const uint32_t start = s_board_visible_since == visible ? s_board_sample_ms : visible;
            s_board_lit_ms += now - start;
            s_board_sample_ms = now;
        }
        s_board_visible_since = visible;
        const bool expired = s_board_lit_ms >= BOARD_LIT_RECEIPT_MS;
        if (expired) {
            jr_display_surface_dismiss();
            s_brain_surface.active = false;
        }
        xSemaphoreGive(s_brain_lock);
        if (visible != 0U) board_delivered();
        if (expired) board_clear_delivery();
        return;
    }
    xSemaphoreGive(s_brain_lock);
    if (resting) return;  /* no traffic or new foreground work on a resting face */

    const char *status = delivery->blocked ? "blocked" : "done";
    if (!delivery->announced && device_job_voice_open(&s_app)) {
        char line[BOARD_SAY_CAP], name[25];
        board_excerpt(name, sizeof name, delivery->title);
        const int n = delivery->count == 1U
            ? snprintf(line, sizeof line, "Board notification: %s is %s. ", name, status)
            : snprintf(line, sizeof line, "Board notification: %" PRIu32 " jobs updated. Newest: %s, %s. ",
                       delivery->count, name, status);
        board_excerpt(line + n, sizeof line - (size_t)n, delivery->result);
        (void)board_try_say(line); /* wait if the current turn still owns the voice */
        return;
    }

    if (!jr_display_panel_is_on() || atomic_load(&s_ota_active) || jr_display_update_visible() ||
        xSemaphoreTake(s_brain_lock, 0) != pdTRUE) return;
    if (!s_brain_surface.active && !atomic_load(&s_ota_active)) {
        char title[JR_DISPLAY_SURFACE_TITLE_CAP], body[JR_DISPLAY_SURFACE_BODY_CAP];
        if (delivery->count == 1U) {
            strlcpy(title, delivery->blocked ? "JOB BLOCKED" : "JOB DONE", sizeof title);
        } else {
            snprintf(title, sizeof title, "%" PRIu32 " JOB RESULTS", delivery->count);
        }
        /* Several outcomes get one receipt: count, newest job, then a short
         * excerpt. The model can read full entries with delegated_tasks. */
        if (delivery->count > 1U && delivery->result[0] != '\0') {
            board_excerpt(body, 22U, delivery->title);
            size_t n = strlen(body);
            body[n++] = ':';
            body[n++] = ' ';
            board_excerpt(body + n, sizeof body - n, delivery->result);
        } else {
            board_excerpt(body, sizeof body, delivery->result[0] ? delivery->result : delivery->title);
        }
        if (device_show_job_notice_locked(title, body, 0U)) {
            s_brain_surface.board_notice = true;
            s_brain_surface.local_owned = true;
        }
    }
    xSemaphoreGive(s_brain_lock);
}

void board_maybe_poll(uint32_t now)
{
    const uint8_t mood = atomic_load(&s_mood_id);
    const bool resting = mood == (uint8_t)JR_MOOD_WHISPER || mood == (uint8_t)JR_MOOD_DREAM;
    board_notice_tick(now, resting);
    if (resting) {
        s_board_waking = true;
        return;
    }
    if (s_board_inflight || s_board_delivery != NULL ||
        !atomic_load(&s_tool_diag.worker_ready) || !jr_tools_is_configured()) return;

    const uint32_t interval = device_gateway_poll_ms();
    if (s_board_last_poll_ms == 0U) {
        if (now < BOARD_FIRST_POLL_MS) return;
    } else if (now - s_board_last_poll_ms < interval &&
               !(s_board_waking && interval == JR_GW_POLL_MS_NORMAL &&
                 now - s_board_last_poll_ms >= BOARD_FIRST_POLL_MS)) {
        return;
    }
    jr_net_status_t net = {0};
    if (jr_net_get_status(&net) != ESP_OK || !net.sta_connected) return;

    if (!s_board_checkpoint_loaded) board_load_checkpoint();
    char project[JR_TOOLS_BOARD_PROJECT_CAP];
    jr_tools_copy_board_project(project);
    if (strcmp(project, s_board_checkpoint.project) != 0) {
        s_board_checkpoint = (board_checkpoint_t){0};
        strlcpy(s_board_checkpoint.project, project, sizeof s_board_checkpoint.project);
        s_board_seeded = false;
    }

    char args[64];
    if (s_board_seeded) {
        snprintf(args, sizeof args, "{\"cursor\":\"%" PRIu64 ":%" PRIu64 "\"}",
                 s_board_checkpoint.sequence, s_board_checkpoint.through_ms);
    } else {
        strcpy(args, "{\"cursor\":\"seed\"}");
    }
    const jr_tool_job_t job = {
        .call_id = LOCAL_BOARD_CALL_ID,
        .call_id_text = LOCAL_BOARD_CALL_TEXT,
        .name = "board_poll",
        .args_json = args,
        .session_gen = JR_TOOLS_SESSION_ANY,
    };
    if (jr_tools_submit(&job) == ESP_OK) {
        s_board_inflight = true;
        s_board_last_poll_ms = now;
        s_board_waking = false;
    }
}

/* ---- ACTIVITY: what Jarvis actually did this turn ------------------------
 *
 * The kind is decided when a tool is dispatched (WEB, WEATHER, PRICE, ...),
 * the summary is the first words Jarvis spoke in reply, captured from the
 * transcript's HEAD — the caption accumulator keeps the newest words, which
 * is right for a live caption and wrong for a log line. Pushed at turn end. */
static char s_turn_kind[9] = "SAID";     /* voice task only */
static char s_turn_head[40];             /* voice task only */

void activity_note_tool(const char *tool_name, const char *args_json)
{
    const char *kind = NULL;
    char target[JR_TOOLS_NAME_CAP] = {0};
    if (tool_name != NULL && strcmp(tool_name, "execute_tool") == 0) {
        cJSON *args = cJSON_Parse(args_json != NULL ? args_json : "{}");
        const cJSON *t = cJSON_GetObjectItemCaseSensitive(args, "tool");
        if (cJSON_IsString(t) && t->valuestring != NULL) {
            strlcpy(target, t->valuestring, sizeof target);
        }
        cJSON_Delete(args);
        if (strncmp(target, "websearch", 9) == 0 || strncmp(target, "research", 8) == 0 ||
            strncmp(target, "fetch", 5) == 0) kind = "WEB";
        else if (strncmp(target, "weather", 7) == 0) kind = "WEATHER";
        else if (strncmp(target, "wiki", 4) == 0) kind = "WIKI";
        else if (strncmp(target, "crypto", 6) == 0 || strncmp(target, "stocks", 6) == 0 ||
                 strncmp(target, "exchange", 8) == 0 || strncmp(target, "massive", 7) == 0) kind = "PRICE";
        else if (strncmp(target, "memory", 6) == 0) kind = "MEMORY";
        else if (strncmp(target, "time", 4) == 0) kind = "TIME";
        else if (target[0] != '\0') {
            /* the service name, uppercased, at most 8 glyphs */
            size_t n = 0;
            for (; target[n] != '\0' && target[n] != '.' && n < 8U; ++n) {
                s_turn_kind[n] = (char)toupper((unsigned char)target[n]);
            }
            s_turn_kind[n] = '\0';
            return;
        }
    } else if (tool_name != NULL) {
        if (strcmp(tool_name, "recall_memory") == 0 || strcmp(tool_name, "remember") == 0) kind = "MEMORY";
        else if (strcmp(tool_name, "current_time") == 0) kind = "TIME";
        else if (strcmp(tool_name, "weather_here") == 0) kind = "WEATHER";
        else if (strcmp(tool_name, "ask_user") == 0) kind = "ASK";
        else if (strcmp(tool_name, "look_up") == 0) kind = "LOOKUP";
        else if (strcmp(tool_name, "search_tools") == 0) kind = "SEARCH";
        else if (strcmp(tool_name, "delegate_task") == 0) kind = "DELEGATE";
        else if (strcmp(tool_name, "delegated_tasks") == 0) kind = "TASKS";
        else if (strcmp(tool_name, "set_timer") == 0 ||
                 strcmp(tool_name, "cancel_timer") == 0 ||
                 strcmp(tool_name, "list_timers") == 0) kind = "TIMER";
        else if (strcmp(tool_name, "start_focus") == 0) kind = "FOCUS";
        else if (strcmp(tool_name, "set_desk_mode") == 0) kind = "DESK";
        else if (strcmp(tool_name, "start_breathe") == 0) kind = "BREATHE";
        else if (strcmp(tool_name, "stopwatch") == 0) kind = "CHRONO";
        else if (strcmp(tool_name, "add_note") == 0 ||
                 strcmp(tool_name, "list_notes") == 0 ||
                 strcmp(tool_name, "complete_note") == 0 ||
                 strcmp(tool_name, "clear_notes") == 0) kind = "NOTES";
        else if (strcmp(tool_name, "daily_briefing") == 0) kind = "BRIEFING";
        else if (strcmp(tool_name, "set_ui_sounds") == 0) kind = "SOUNDS";
        else if (strcmp(tool_name, "set_sunlight") == 0) kind = "SUNLIGHT";
        else if (strcmp(tool_name, "set_battery_care") == 0) kind = "POWER";
        else if (strcmp(tool_name, "set_glass") == 0) kind = "GLASS";
        else if (strcmp(tool_name, "device_status") == 0) kind = "STATUS";
        else if (strcmp(tool_name, "show_gist") == 0) kind = "GIST";
        else if (strcmp(tool_name, "show_expression") == 0) kind = "FACE";
        else if (strcmp(tool_name, "second_opinion") == 0) kind = "REASON";
        else if (strcmp(tool_name, "aquarium") == 0) kind = "REEF";
    }
    if (kind != NULL) {
        strlcpy(s_turn_kind, kind, sizeof s_turn_kind);
    }
}

void activity_note_said(const char *text)
{
    const size_t have = strlen(s_turn_head);
    if (have + 1U >= sizeof s_turn_head || text == NULL) {
        return;
    }
    strlcpy(s_turn_head + have, text, sizeof s_turn_head - have);
}

void activity_note_turn_end(void)
{
    /* Skip leading spaces the transcript chunks carry, then fit the row:
     * a whole sentence if one fits, else a word boundary and "...". */
    const char *src = s_turn_head;
    while (*src == ' ') {
        src++;
    }
    if (*src != '\0') {
        /* One 24-glyph row holds "KIND summary": the summary gets what the
         * tag and its space leave. */
        char summary[25];
        size_t cap = 24U - strlen(s_turn_kind) - 1U;
        if (cap < 8U) {
            cap = 8U;
        }
        (void)jr_display_activity_fit(summary, cap + 1U, src);
        jr_display_activity_push(s_turn_kind, summary);
    }
    s_turn_head[0] = '\0';
    strlcpy(s_turn_kind, "SAID", sizeof s_turn_kind);
}

void device_tool_record_result(const char *name, jr_tool_status_t status,
                                      uint32_t duration_ms, int http_status)
{
    atomic_store(&s_tool_diag.last_tool_slot, device_tool_slot(name));
    atomic_store(&s_tool_diag.last_status, (int)status);
    atomic_store(&s_tool_diag.last_status_valid, true);
    atomic_store(&s_tool_diag.last_duration_ms, duration_ms);
    atomic_store(&s_tool_diag.last_http_status, http_status);
    atomic_fetch_add(&s_tool_diag.completed, 1U);
    if (status == JR_TOOL_STATUS_OK) {
        atomic_fetch_add(&s_tool_diag.succeeded, 1U);
    } else {
        atomic_fetch_add(&s_tool_diag.failed, 1U);
    }
}

void device_tool_drop_local_results(void)
{
    if (s_local_tool_count > 0U) {
        atomic_fetch_add(&s_tool_diag.stale_dropped,
                         (uint32_t)s_local_tool_count);
        memset(s_local_tool_results, 0, sizeof(s_local_tool_results));
        s_local_tool_head = 0U;
        s_local_tool_count = 0U;
    }
}

/* Queue a finished tool result for the voice task to hand to the model. The
 * JSON is built by the caller into the returned slot's buffer (cap
 * LOCAL_TOOL_ERROR_CAP); NULL when the queue is full. */
static local_tool_result_t *device_tool_queue_slot(uint32_t call_id,
                                                   const char *call_id_text,
                                                   const char *name,
                                                   uint32_t session_gen,
                                                   jr_tool_status_t status)
{
    if (s_local_tool_count >= LOCAL_TOOL_RESULT_CAP) {
        atomic_fetch_add(&s_tool_diag.failed, 1U);
        atomic_fetch_add(&s_tool_diag.response_send_failed, 1U);
        return NULL;
    }

    local_tool_result_t *slot = &s_local_tool_results[
        (s_local_tool_head + s_local_tool_count) % LOCAL_TOOL_RESULT_CAP];
    memset(slot, 0, sizeof(*slot));
    slot->call_id = call_id;
    slot->session_gen = session_gen;
    slot->status = status;
    strlcpy(slot->call_id_text, call_id_text ? call_id_text : "",
            sizeof(slot->call_id_text));
    strlcpy(slot->name, name ? name : "unknown",
            sizeof(slot->name));
    s_local_tool_count++;
    return slot;
}

static void device_tool_queue_error(uint32_t call_id, const char *call_id_text,
                                    const char *name, uint32_t session_gen,
                                    jr_tool_status_t status, const char *code,
                                    const char *message)
{
    local_tool_result_t *slot = device_tool_queue_slot(call_id, call_id_text,
                                                       name, session_gen, status);
    if (slot != NULL) {
        (void)snprintf(slot->response_json, sizeof(slot->response_json),
                       "{\"error\":{\"code\":\"%s\",\"message\":\"%s\"}}",
                       code, message);
    }
}

/* ---- tools the device answers itself --------------------------------------
 *
 * weather_here, set_timer, cancel_timer, list_timers, start_focus, stopwatch,
 * add_note, list_notes, clear_notes, daily_briefing, set_glass, set_ui_sounds,
 * set_sunlight, device_status (always), and current_time (when the gateway is
 * not usable). All run locally with zero network round-trips. */
const char *device_glass_space_name(jr_display_space_t space)
{
    switch (space) {
    case JR_DISPLAY_SPACE_JARVIS:   return "jarvis";
    case JR_DISPLAY_SPACE_WATCH:    return "watch";
    case JR_DISPLAY_SPACE_WEATHER:  return "weather";
    case JR_DISPLAY_SPACE_STATUS:   return "status";
    case JR_DISPLAY_SPACE_DESK:     return "desk";
    case JR_DISPLAY_SPACE_ACTIVITY: return "activity";
    default:                        return "jarvis";
    }
}

bool device_parse_glass_screen(const char *s, jr_display_space_t *out)
{
    if (s == NULL || s[0] == '\0') return false;
    if (strcasecmp(s, "jarvis") == 0 || strcasecmp(s, "home") == 0) {
        *out = JR_DISPLAY_SPACE_JARVIS; return true;
    }
    if (strcasecmp(s, "watch") == 0 || strcasecmp(s, "clock") == 0) {
        *out = JR_DISPLAY_SPACE_WATCH; return true;
    }
    if (strcasecmp(s, "weather") == 0) {
        *out = JR_DISPLAY_SPACE_WEATHER; return true;
    }
    if (strcasecmp(s, "status") == 0) {
        *out = JR_DISPLAY_SPACE_STATUS; return true;
    }
    if (strcasecmp(s, "desk") == 0) {
        *out = JR_DISPLAY_SPACE_DESK; return true;
    }
    if (strcasecmp(s, "activity") == 0) {
        *out = JR_DISPLAY_SPACE_ACTIVITY; return true;
    }
    return false;
}

bool device_parse_watch_style(const char *s, jr_watch_style_t *out)
{
    if (s == NULL || s[0] == '\0') return false;
    if (strcasecmp(s, "jarvis") == 0)    { *out = JR_WATCH_JARVIS;        return true; }
    if (strcasecmp(s, "diver") == 0)     { *out = JR_WATCH_DIVER;         return true; }
    if (strcasecmp(s, "dress") == 0)     { *out = JR_WATCH_DRESS;         return true; }
    if (strcasecmp(s, "pilot") == 0)     { *out = JR_WATCH_PILOT;         return true; }
    if (strcasecmp(s, "minimal") == 0)   { *out = JR_WATCH_MINIMAL;       return true; }
    if (strcasecmp(s, "future") == 0)    { *out = JR_WATCH_FUTURE;        return true; }
    if (strcasecmp(s, "skeleton") == 0)  { *out = JR_WATCH_SKELETON;      return true; }
    if (strcasecmp(s, "celestial") == 0) { *out = JR_WATCH_CELESTIAL;     return true; }
    if (strcasecmp(s, "orrery") == 0)    { *out = JR_WATCH_STYLE_ORRERY;  return true; }
    if (strcasecmp(s, "reactor") == 0)   { *out = JR_WATCH_STYLE_REACTOR; return true; }
    return false;
}

/* ---- NVS-persisted quick desk notes ("jr_notes", PSRAM bank, v2 JRN2) ---- */
#define JR_NOTES_NVS_NS      "jr_notes"
#define JR_NOTES_NVS_KEY     "bank"

static jr_note_bank_t *s_notes;
static SemaphoreHandle_t s_notes_lock;

static int64_t device_wall_epoch_s(void)
{
    time_t tt = time(NULL);
    struct tm tmv;
    localtime_r(&tt, &tmv);
    return (tmv.tm_year >= 2020 - 1900) ? (int64_t)tt : 0;
}

static void notes_sync_inbox_locked(void)
{
    if (s_notes == NULL) {
        jr_display_inbox_set(NULL, 0U, 0U);
        return;
    }
    size_t open_count = 0U;
    (void)jr_notes_counts(s_notes, &open_count, NULL);

    jr_display_inbox_item_t out[JR_DISPLAY_INBOX_MAX];
    memset(out, 0, sizeof(out));
    size_t count = 0U;

    /* Show open items first so active tasks stay on glass; fill remaining
     * slots with completed items so checking one off visually shows done. */
    for (unsigned pass = 0U; pass < 2U && count < JR_DISPLAY_INBOX_MAX; ++pass) {
        const bool want_done = (pass == 1U);
        for (unsigned i = 0U; i < s_notes->count && i < JR_NOTES_MAX &&
                              count < JR_DISPLAY_INBOX_MAX; ++i) {
            const jr_note_item_t *it = &s_notes->items[i];
            if (it->done != want_done) {
                continue;
            }
            out[count].id = it->id;
            out[count].done = it->done;
            out[count].tag = it->tag;
            strlcpy(out[count].text, it->text, sizeof(out[count].text));
            count++;
        }
    }
    jr_display_inbox_set(out, count, open_count);
}

static void notes_persist_locked(void)
{
    if (s_notes == NULL) {
        return;
    }
    uint8_t *buf = heap_caps_calloc(1, JR_NOTES_PACK_MAX_SIZE,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = calloc(1, JR_NOTES_PACK_MAX_SIZE);
    }
    if (buf == NULL) {
        return;
    }
    const size_t packed = jr_notes_pack(s_notes, buf, JR_NOTES_PACK_MAX_SIZE);
    if (packed > 0U) {
        nvs_handle_t h;
        if (nvs_open(JR_NOTES_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
            esp_err_t err = nvs_set_blob(h, JR_NOTES_NVS_KEY, buf, packed);
            if (err == ESP_OK) {
                (void)nvs_commit(h);
            } else {
                ESP_LOGW(TAG, "notes: NVS write failed: %s", esp_err_to_name(err));
            }
            nvs_close(h);
        }
    }
    free(buf);
}

void device_notes_init(void)
{
    if (s_notes_lock == NULL) {
        s_notes_lock = xSemaphoreCreateMutex();
    }
    if (s_notes == NULL) {
        s_notes = heap_caps_calloc(1, sizeof(*s_notes),
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_notes == NULL) {
            s_notes = calloc(1, sizeof(*s_notes));
        }
    }
    if (s_notes == NULL) {
        ESP_LOGE(TAG, "notes: bank alloc failed");
        return;
    }
    jr_notes_init(s_notes);

    nvs_handle_t h;
    if (nvs_open(JR_NOTES_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = 0U;
        if (nvs_get_blob(h, JR_NOTES_NVS_KEY, NULL, &len) == ESP_OK &&
            len > 0U && len <= 1024U) {
            uint8_t *raw = heap_caps_calloc(1, len,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (raw == NULL) {
                raw = calloc(1, len);
            }
            if (raw != NULL) {
                if (nvs_get_blob(h, JR_NOTES_NVS_KEY, raw, &len) == ESP_OK &&
                    jr_notes_unpack(s_notes, raw, len)) {
                    size_t open_n = 0U, done_n = 0U;
                    (void)jr_notes_counts(s_notes, &open_n, &done_n);
                    ESP_LOGI(TAG, "notes: loaded %u note(s) from NVS (%u open, %u done)",
                             (unsigned)s_notes->count, (unsigned)open_n, (unsigned)done_n);
                }
                free(raw);
            }
        }
        nvs_close(h);
    }
    notes_sync_inbox_locked();
}

void device_notes_sync_inbox(void)
{
    if (s_notes == NULL || s_notes_lock == NULL ||
        xSemaphoreTake(s_notes_lock, pdMS_TO_TICKS(50)) != pdTRUE) {
        return;
    }
    notes_sync_inbox_locked();
    xSemaphoreGive(s_notes_lock);
}

uint32_t device_notes_add_ex(const char *text, jr_note_tag_t tag)
{
    if (s_notes == NULL || s_notes_lock == NULL ||
        xSemaphoreTake(s_notes_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        return 0U;
    }
    const uint32_t id = jr_notes_add_ex(s_notes, text, tag, device_wall_epoch_s());
    if (id != 0U) {
        notes_persist_locked();
        notes_sync_inbox_locked();
    }
    xSemaphoreGive(s_notes_lock);
    return id;
}

uint32_t device_notes_add(const char *text)
{
    return device_notes_add_ex(text, JR_NOTE_TAG_LIFE);
}

bool device_notes_toggle(uint32_t id)
{
    if (s_notes == NULL || s_notes_lock == NULL ||
        xSemaphoreTake(s_notes_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        return false;
    }
    size_t open_before = 0U, open_after = 0U;
    (void)jr_notes_counts(s_notes, &open_before, NULL);
    const bool ok = jr_notes_toggle(s_notes, id);
    if (ok) {
        (void)jr_notes_counts(s_notes, &open_after, NULL);
        notes_persist_locked();
        notes_sync_inbox_locked();
    }
    xSemaphoreGive(s_notes_lock);
    if (ok && open_after < open_before) {
        app_aquarium_reward(1U, 8U);
    }
    return ok;
}

bool device_notes_complete(const char *target_or_id, uint32_t *matched_id)
{
    if (matched_id != NULL) {
        *matched_id = 0U;
    }
    if (s_notes == NULL || s_notes_lock == NULL ||
        xSemaphoreTake(s_notes_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        return false;
    }
    size_t open_before = 0U, open_after = 0U;
    (void)jr_notes_counts(s_notes, &open_before, NULL);
    const bool ok = jr_notes_complete(s_notes, target_or_id, matched_id);
    if (ok) {
        (void)jr_notes_counts(s_notes, &open_after, NULL);
        notes_persist_locked();
        notes_sync_inbox_locked();
    }
    xSemaphoreGive(s_notes_lock);
    if (ok && open_after < open_before) {
        app_aquarium_reward(1U, 8U);
    }
    return ok;
}

bool device_notes_delete(uint32_t id)
{
    if (s_notes == NULL || s_notes_lock == NULL ||
        xSemaphoreTake(s_notes_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        return false;
    }
    const bool ok = jr_notes_delete(s_notes, id);
    if (ok) {
        notes_persist_locked();
        notes_sync_inbox_locked();
    }
    xSemaphoreGive(s_notes_lock);
    return ok;
}

unsigned device_notes_clear(const char *target)
{
    if (s_notes == NULL || s_notes_lock == NULL ||
        xSemaphoreTake(s_notes_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        return 0U;
    }
    const unsigned removed = jr_notes_clear(s_notes, target);
    if (removed > 0U) {
        notes_persist_locked();
        notes_sync_inbox_locked();
    }
    xSemaphoreGive(s_notes_lock);
    return removed;
}

void device_notes_snapshot(jr_note_bank_t *out)
{
    if (out == NULL) {
        return;
    }
    jr_notes_init(out);
    if (s_notes == NULL || s_notes_lock == NULL ||
        xSemaphoreTake(s_notes_lock, pdMS_TO_TICKS(50)) != pdTRUE) {
        return;
    }
    *out = *s_notes;
    xSemaphoreGive(s_notes_lock);
}

size_t device_notes_counts(size_t *open_out, size_t *done_out)
{
    if (open_out != NULL) {
        *open_out = 0U;
    }
    if (done_out != NULL) {
        *done_out = 0U;
    }
    if (s_notes == NULL || s_notes_lock == NULL ||
        xSemaphoreTake(s_notes_lock, pdMS_TO_TICKS(50)) != pdTRUE) {
        return 0U;
    }
    const size_t total = jr_notes_counts(s_notes, open_out, done_out);
    xSemaphoreGive(s_notes_lock);
    return total;
}

int device_notes_format_briefing(char *dst, size_t cap)
{
    if (dst == NULL || cap == 0U) {
        return 0;
    }
    dst[0] = '\0';
    if (s_notes == NULL || s_notes_lock == NULL ||
        xSemaphoreTake(s_notes_lock, pdMS_TO_TICKS(50)) != pdTRUE) {
        return 0;
    }
    const int n = jr_notes_format_briefing(s_notes, dst, cap);
    xSemaphoreGive(s_notes_lock);
    return n;
}

/* ---- Chronograph stopwatch state + display publisher -------------------- */
static jr_stopwatch_t s_stopwatch;
static portMUX_TYPE s_stopwatch_mux = portMUX_INITIALIZER_UNLOCKED;

static void stopwatch_fill_snap_locked(uint32_t now_ms, stopwatch_snap_t *snap)
{
    memset(snap, 0, sizeof(*snap));
    snap->active = s_stopwatch.active;
    snap->running = s_stopwatch.running;
    snap->elapsed_ms = jr_stopwatch_elapsed_ms(&s_stopwatch, now_ms);
    snap->lap_count = s_stopwatch.lap_count;
    for (uint8_t i = 0U; i < s_stopwatch.lap_count && i < JR_STOPWATCH_MAX_LAPS; ++i) {
        snap->laps_ms[i] = s_stopwatch.laps_ms[i];
    }
}

void device_stopwatch_snapshot(uint32_t now_ms, stopwatch_snap_t *out_snap)
{
    if (out_snap == NULL) {
        return;
    }
    portENTER_CRITICAL(&s_stopwatch_mux);
    stopwatch_fill_snap_locked(now_ms, out_snap);
    portEXIT_CRITICAL(&s_stopwatch_mux);
}

bool device_stopwatch_action(const char *action, uint32_t now_ms,
                             stopwatch_snap_t *out_snap)
{
    if (action == NULL || action[0] == '\0') {
        return false;
    }
    bool valid = true;
    bool mutated = false;
    stopwatch_snap_t snap = {0};

    portENTER_CRITICAL(&s_stopwatch_mux);
    if (strcasecmp(action, "start") == 0) {
        jr_stopwatch_start(&s_stopwatch, now_ms);
        mutated = true;
    } else if (strcasecmp(action, "stop") == 0 || strcasecmp(action, "pause") == 0) {
        jr_stopwatch_stop(&s_stopwatch, now_ms);
        mutated = true;
    } else if (strcasecmp(action, "lap") == 0) {
        (void)jr_stopwatch_lap(&s_stopwatch, now_ms, NULL);
        mutated = true;
    } else if (strcasecmp(action, "reset") == 0) {
        jr_stopwatch_reset(&s_stopwatch);
        mutated = true;
    } else if (strcasecmp(action, "status") == 0) {
        /* read-only */
    } else {
        valid = false;
    }
    if (valid) {
        stopwatch_fill_snap_locked(now_ms, &snap);
    }
    portEXIT_CRITICAL(&s_stopwatch_mux);

    if (!valid) {
        return false;
    }
    if (mutated) {
        jr_display_stopwatch_set(snap.active, snap.running,
                                 snap.elapsed_ms, snap.lap_count);
    }
    if (out_snap != NULL) {
        *out_snap = snap;
    }
    return true;
}

void device_stopwatch_tick(uint32_t now_ms)
{
    static uint32_t s_sw_next_pub_ms;
    stopwatch_snap_t snap = {0};
    portENTER_CRITICAL(&s_stopwatch_mux);
    const bool running = s_stopwatch.running;
    if (running && (int32_t)(now_ms - s_sw_next_pub_ms) >= 0) {
        stopwatch_fill_snap_locked(now_ms, &snap);
    }
    portEXIT_CRITICAL(&s_stopwatch_mux);
    if (running && (int32_t)(now_ms - s_sw_next_pub_ms) >= 0) {
        jr_display_stopwatch_set(snap.active, snap.running,
                                 snap.elapsed_ms, snap.lap_count);
        s_sw_next_pub_ms = now_ms + 100U;
    }
}

/* ---- CO5300 Sunlight Boost (HBM) policy & 5-minute auto-revert ---------- */
#define HBM_AUTO_REVERT_MS   300000U   /* 5 minutes */
#define HBM_MIN_BATTERY_PCT  25U       /* refused off USB below 25% */
#define HBM_MAX_CHIP_C       65.0f     /* refused above 65 C */
#define HBM_MAX_PMIC_C       65        /* refused above 65 C PMIC die temp */

static _Atomic uint32_t s_hbm_expires_ms;

bool device_sunlight_set(bool enabled, uint32_t now_ms, const char **out_reason)
{
    if (out_reason != NULL) {
        *out_reason = "ok";
    }
    if (!enabled) {
        atomic_store(&s_hbm_expires_ms, 0U);
        jr_display_set_hbm(false);
        ESP_LOGI(TAG, "hbm: sunlight boost OFF");
        return true;
    }
    jr_power_t bat = {0};
    const bool have_bat = jr_power_read(&bat) == ESP_OK && bat.present;
    if (have_bat && !bat.usb_present && bat.percent < HBM_MIN_BATTERY_PCT) {
        if (out_reason != NULL) {
            *out_reason = "battery_low";
        }
        ESP_LOGW(TAG, "hbm: refused (battery %u%% off USB)", (unsigned)bat.percent);
        return false;
    }
    float chip_c = 0.0f;
    if (device_chip_temp_c(&chip_c) && chip_c > HBM_MAX_CHIP_C) {
        if (out_reason != NULL) {
            *out_reason = "thermal_high";
        }
        ESP_LOGW(TAG, "hbm: refused (chip %.1f C > 65 C)", (double)chip_c);
        return false;
    }
    jr_power_care_status_t care = {0};
    jr_power_care_status(&care);
    if (care.pmic_die_c != (int8_t)-128 && (int)care.pmic_die_c > HBM_MAX_PMIC_C) {
        if (out_reason != NULL) {
            *out_reason = "thermal_high";
        }
        ESP_LOGW(TAG, "hbm: refused (pmic %d C > %d C)",
                 (int)care.pmic_die_c, HBM_MAX_PMIC_C);
        return false;
    }
    uint32_t exp = now_ms + HBM_AUTO_REVERT_MS;
    if (exp == 0U) {
        exp = 1U;
    }
    atomic_store(&s_hbm_expires_ms, exp);
    jr_display_set_hbm(true);
    ESP_LOGI(TAG, "hbm: sunlight boost ON (auto-reverts in 5 min)");
    return true;
}

void device_sunlight_tick(uint32_t now_ms, const jr_power_t *bat, bool have_bat)
{
    if (!jr_display_get_hbm()) {
        return;
    }
    const uint32_t exp = atomic_load(&s_hbm_expires_ms);
    const char *why = NULL;
    if (exp != 0U && (int32_t)(now_ms - exp) >= 0) {
        why = "5-min timeout";
    } else if (have_bat && bat != NULL && bat->present &&
               !bat->usb_present && bat->percent < HBM_MIN_BATTERY_PCT) {
        why = "battery <25% off USB";
    } else {
        float chip_c = 0.0f;
        jr_power_care_status_t care = {0};
        jr_power_care_status(&care);
        if (device_chip_temp_c(&chip_c) && chip_c > HBM_MAX_CHIP_C) {
            why = "chip >65 C";
        } else if (care.pmic_die_c != (int8_t)-128 &&
                   (int)care.pmic_die_c > HBM_MAX_PMIC_C) {
            why = "pmic >65 C";
        }
    }
    if (why != NULL) {
        atomic_store(&s_hbm_expires_ms, 0U);
        jr_display_set_hbm(false);
        ESP_LOGI(TAG, "hbm: auto-reverted (%s)", why);
    }
}

static bool json_get_bool_opt(const cJSON *item, bool *out)
{
    if (cJSON_IsBool(item)) {
        *out = cJSON_IsTrue(item);
        return true;
    }
    if (cJSON_IsNumber(item)) {
        *out = item->valuedouble != 0.0;
        return true;
    }
    return false;
}

static int format_stopwatch_json(char *out, size_t cap,
                                 const stopwatch_snap_t *snap)
{
    int n = snprintf(out, cap,
                     "{\"ok\":true,\"active\":%s,\"running\":%s,"
                     "\"elapsed_ms\":%u,\"laps\":[",
                     snap->active ? "true" : "false",
                     snap->running ? "true" : "false",
                     (unsigned)snap->elapsed_ms);
    if (n < 0 || (size_t)n >= cap) {
        return -1;
    }
    for (uint8_t i = 0U; i < snap->lap_count && i < JR_STOPWATCH_MAX_LAPS; ++i) {
        int w = snprintf(out + n, cap - (size_t)n, "%s%u",
                         i == 0U ? "" : ",", (unsigned)snap->laps_ms[i]);
        if (w < 0 || (size_t)n + (size_t)w >= cap) {
            return -1;
        }
        n += w;
    }
    int tail = snprintf(out + n, cap - (size_t)n, "]}");
    if (tail < 0 || (size_t)n + (size_t)tail >= cap) {
        return -1;
    }
    return n + tail;
}

static void gist_show_local(jr_gist_kind_t kind,
                            const char *eyebrow,
                            const char *hero,
                            const char *detail,
                            const char *detail2,
                            const char *footer,
                            uint32_t ttl_ms)
{
    jr_display_gist_t g = {0};
    g.kind = (uint8_t)kind;
    jr_gist_sanitize(g.eyebrow, sizeof g.eyebrow, eyebrow);
    jr_gist_sanitize(g.hero, sizeof g.hero, hero);
    jr_gist_sanitize(g.detail, sizeof g.detail, detail);
    jr_gist_sanitize(g.detail2, sizeof g.detail2, detail2);
    jr_gist_sanitize(g.footer, sizeof g.footer, footer);
    g.ttl_ms = jr_gist_clamp_ttl(ttl_ms);
    if (g.eyebrow[0] == '\0' && g.hero[0] == '\0' && g.detail[0] == '\0') {
        return;
    }
    jr_display_gist_show(&g);
    atomic_store(&s_glass_poke_req, true);
}

static void format_aquarium_tool_json(char *out, size_t cap,
                                      const char *extra_kv,
                                      const jr_aq_tank_t *tank, bool active)
{
    if (out == NULL || cap < 32U || tank == NULL) {
        return;
    }
    int n = snprintf(
        out, cap,
        "{\"ok\":true,%s\"active\":%s,\"biome\":\"%s\","
        "\"coral_level\":%u,\"pearls\":%u,\"algae\":%u,"
        "\"fish_count\":%u,\"fish\":[",
        (extra_kv != NULL) ? extra_kv : "",
        active ? "true" : "false",
        jr_aq_biome_name((jr_aq_biome_t)tank->biome),
        (unsigned)jr_aq_coral_level(tank),
        (unsigned)tank->pearls,
        (unsigned)tank->algae,
        (unsigned)tank->fish_count);
    if (n < 0 || (size_t)n >= cap - 4U) {
        (void)snprintf(out, cap, "{\"ok\":true,\"active\":%s}",
                       active ? "true" : "false");
        return;
    }
    bool first = true;
    for (uint8_t i = 0U; i < JR_AQ_MAX_FISH && (size_t)n < cap - 16U; ++i) {
        const jr_aq_fish_t *f = &tank->fish[i];
        if (!f->active) {
            continue;
        }
        int w = snprintf(
            out + n, cap - (size_t)n,
            "%s{\"name\":\"%s\",\"species\":\"%s\",\"stage\":\"%s\"}",
            first ? "" : ",",
            f->name,
            jr_aq_species_name((jr_aq_species_t)f->species),
            jr_aq_stage_name(jr_aq_fish_stage(f)));
        if (w < 0 || (size_t)n + (size_t)w >= cap - 3U) {
            break;
        }
        n += w;
        first = false;
    }
    if ((size_t)n + 3U <= cap) {
        (void)snprintf(out + n, cap - (size_t)n, "]}");
    }
}

/* Accept only the two named arguments. Reconstruct a renderer ID, then check
 * it against the same vocabulary as the compositor before publishing it. */
static bool voice_expression_name(const char *json, char *name, size_t cap)
{
    if (!json || strlen(json) > 96U || strstr(json, "\\u0000")) return false;
    cJSON *args = cJSON_ParseWithOpts(json, NULL, true);
    const char *mood = NULL, *style = NULL;
    bool valid = cJSON_IsObject(args);
    const cJSON *item;
    cJSON_ArrayForEach(item, args) {
        if (!valid || !cJSON_IsString(item) || !item->valuestring ||
            !item->valuestring[0] || strchr(item->valuestring, '.')) {
            valid = false;
            break;
        }
        if (!mood && strcmp(item->string, "mood") == 0) mood = item->valuestring;
        else if (!style && strcmp(item->string, "style") == 0) style = item->valuestring;
        else { valid = false; break; }
    }
    if (valid && mood) {
        if (!strcasecmp(mood, "smile")) mood = "happy";
        else if (!strcasecmp(mood, "sad")) mood = "oops";
        else if (!strcasecmp(mood, "excited")) mood = "party";
        else if (!strcasecmp(mood, "surprised")) mood = "alert";
        else if (!strcasecmp(mood, "laugh")) mood = "laughing";
        /* A watch dial echoed from device_status behaves like an omitted
         * style. An explicit face changes only this reaction. */
        jr_watch_style_t dial;
        if (!style || device_parse_watch_style(style, &dial))
            style = jr_display_character_name(jr_display_character());
        const bool cyber = !strcasecmp(style, "cyber") ||
            !strcasecmp(style, "cyber-hud") || !strcasecmp(style, "cyberpunk");
        int n = snprintf(name, cap, "%s%s%s", cyber ? "" : style, cyber ? "" : ".", mood);
        valid = n > 0 && (size_t)n < cap;
        for (int i = 0; valid && i < n; ++i) name[i] = (char)tolower((unsigned char)name[i]);
        valid = valid && jr_expression_index(name) >= 0;
    } else {
        valid = false;
    }
    cJSON_Delete(args);
    return valid;
}

/* A reaction changes Talk's face. Ordinary apps stay open underneath.
 * Keep protected surfaces and consent in charge of their own interactions. */
static bool voice_expression_available(uint32_t now_ms)
{
    const uint32_t until = atomic_load(&s_pairing_claim_until_ms);
    return !atomic_load(&s_voice_privacy_paused) && !atomic_load(&s_flip_muted) &&
        !atomic_load(&s_ota_active) && !operator_mode_active(now_ms) &&
        s_demo_start_ms == 0U &&
        !(atomic_load(&s_pairing_claim_code) && (int32_t)(until - now_ms) > 0) &&
        !atomic_load(&s_touch_challenge_active) && !atomic_load(&s_touch_challenge_start_requested) &&
        !s_tool_consent.active && !s_brain_surface.active && !s_brain_surface.local_owned &&
        jr_display_is_ready() && !jr_display_update_visible() &&
        !jr_display_boot_ignition_active() && jr_display_get_test_pattern() == JR_DISPLAY_TEST_OFF &&
        !jr_display_choices_active() && !jr_display_surface_is_active() &&
        !jr_timer_any_ringing(&s_timers);
}

static void device_show_expression(const jr_command_t *cmd, local_tool_result_t *slot,
                                   uint32_t now_ms)
{
    char *out = slot->response_json;
    const size_t cap = sizeof slot->response_json;
    char name[32];
    if (!voice_expression_name(cmd->tool_args, name, sizeof name)) {
        slot->status = JR_TOOL_STATUS_INVALID_ARGS;
        snprintf(out, cap, "{\"error\":{\"code\":\"invalid_expression\","
                 "\"message\":\"Use a listed mood such as wink. Omit style. Every dial supports every expression.\"}}");
        return;
    }
    if (jr_session_gen_is_stale(s_app.orch.session.session_gen, cmd->session_gen)) {
        slot->status = JR_TOOL_STATUS_STALE;
        snprintf(out, cap, "{\"error\":{\"code\":\"stale_session\"}}");
        return;
    }
    const uint32_t ttl_ms = 5000U;
    bool available = false, accepted = false;
    if (s_brain_lock && xSemaphoreTake(s_brain_lock, 0) == pdTRUE) {
        available = voice_expression_available(now_ms);
        accepted = available && jr_display_talk_react(name, now_ms, ttl_ms);
        xSemaphoreGive(s_brain_lock);
    }
    if (!accepted) {
        slot->status = JR_TOOL_STATUS_UNAVAILABLE;
        snprintf(out, cap, "{\"error\":{\"code\":\"%s\","
                 "\"message\":\"Expression not shown. Do not retry this turn.\"}}",
                 available ? "display_unavailable" : "screen_busy");
        return;
    }
    /* Deliberately silent during live microphone capture. The presenter
     * accepted the request; this is not optical confirmation. */
    jr_mood_poke_awake(&s_mood, now_ms);
    atomic_store(&s_glass_poke_req, true);
    char *mood = strchr(name, '.');
    const char *style = mood ? name : "cyber";
    if (mood) *mood++ = '\0';
    else mood = name;
    snprintf(out, cap, "{\"ok\":true,\"accepted\":true,\"mood\":\"%s\","
             "\"style\":\"%s\",\"ttl_ms\":%u}", mood, style, (unsigned)ttl_ms);
}

/* A later status query must not hide why the last face failed. Keep the
 * verdict only, never tool arguments or a transcript. */
static void record_voice_expression(const char *result)
{
    atomic_store(&s_tool_diag.last_expression, result);
    atomic_fetch_add(&s_tool_diag.expression_calls, 1U);
    ESP_LOGI(TAG, "voice show_expression result=%s", result);
}

bool device_try_local_tool(const jr_command_t *cmd)
{
    if (cmd == NULL || cmd->tool_name == NULL) {
        return false;
    }
    const bool weather      = strcmp(cmd->tool_name, "weather_here") == 0;
    const bool clock_tool   = strcmp(cmd->tool_name, "current_time") == 0 &&
                              !device_gateway_usable();
    const bool set_timer    = strcmp(cmd->tool_name, "set_timer") == 0;
    const bool cancel_timer = strcmp(cmd->tool_name, "cancel_timer") == 0;
    const bool list_timers  = strcmp(cmd->tool_name, "list_timers") == 0;
    const bool set_glass    = strcmp(cmd->tool_name, "set_glass") == 0;
    const bool dev_status   = strcmp(cmd->tool_name, "device_status") == 0;
    const bool start_focus  = strcmp(cmd->tool_name, "start_focus") == 0;
    const bool set_desk     = strcmp(cmd->tool_name, "set_desk_mode") == 0;
    const bool start_breath = strcmp(cmd->tool_name, "start_breathe") == 0;
    const bool sw_tool      = strcmp(cmd->tool_name, "stopwatch") == 0;
    const bool add_note     = strcmp(cmd->tool_name, "add_note") == 0;
    const bool list_notes   = strcmp(cmd->tool_name, "list_notes") == 0;
    const bool comp_note    = strcmp(cmd->tool_name, "complete_note") == 0;
    const bool clear_notes  = strcmp(cmd->tool_name, "clear_notes") == 0;
    const bool briefing     = strcmp(cmd->tool_name, "daily_briefing") == 0;
    const bool ui_sounds    = strcmp(cmd->tool_name, "set_ui_sounds") == 0;
    const bool sunlight     = strcmp(cmd->tool_name, "set_sunlight") == 0;
    const bool bat_care     = strcmp(cmd->tool_name, "set_battery_care") == 0;
    const bool show_gist    = strcmp(cmd->tool_name, "show_gist") == 0;
    const bool expression   = strcmp(cmd->tool_name, "show_expression") == 0;
    const bool aq_tool      = strcmp(cmd->tool_name, "aquarium") == 0;
    if (!weather && !clock_tool && !set_timer && !cancel_timer &&
        !list_timers && !set_glass && !dev_status && !start_focus &&
        !set_desk && !start_breath && !sw_tool && !add_note &&
        !list_notes && !comp_note && !clear_notes &&
        !briefing && !ui_sounds && !sunlight && !bat_care && !show_gist &&
        !expression && !aq_tool) {
        return false;
    }
    local_tool_result_t *slot = device_tool_queue_slot(
        cmd->call_id, cmd->call_id_text, cmd->tool_name, cmd->session_gen,
        JR_TOOL_STATUS_OK);
    if (slot == NULL) {
        if (expression) record_voice_expression("busy");
        return true;                      /* counted as a failure; handled */
    }
    char *out = slot->response_json;
    const size_t cap = sizeof(slot->response_json);
    const uint32_t now_ms = (uint32_t)jr_clock_now_ms(&s_app.clock);

    if (weather) {
        if (!s_weather.valid) {
            slot->status = JR_TOOL_STATUS_NETWORK_ERROR;
            (void)snprintf(out, cap,
                "{\"error\":{\"code\":\"weather_unavailable\",\"message\":"
                "\"The device has no weather yet; it fetches on a timer.\"}}");
        } else {
            const uint32_t age_ms = now_ms - s_weather.fetched_ms;
            char hero[JR_GIST_LINE_CAP];
            char det[JR_GIST_LINE_CAP];
            snprintf(hero, sizeof hero, "%d*", (int)s_weather.temp_f);
            snprintf(det, sizeof det, "%s H %d* L %d*",
                     s_weather.condition, (int)s_weather.hi_f, (int)s_weather.lo_f);
            gist_show_local(JR_GIST_WEATHER, JR_WEATHER_PLACE, hero, det, NULL,
                            "ON DEVICE", JR_GIST_DEFAULT_MS);
            (void)snprintf(out, cap,
                "{\"place\":\"%s\",\"temp_f\":%d,\"feels_f\":%d,"
                "\"condition\":\"%s\",\"high_f\":%d,\"low_f\":%d,"
                "\"humidity_pct\":%u,\"wind_mph\":%u,\"age_min\":%u}",
                JR_WEATHER_PLACE, (int)s_weather.temp_f, (int)s_weather.feels_f,
                s_weather.condition, (int)s_weather.hi_f, (int)s_weather.lo_f,
                (unsigned)s_weather.humidity_pct, (unsigned)s_weather.wind_mph,
                (unsigned)(age_ms / 60000U));
        }
    } else if (clock_tool) {
        time_t tt = time(NULL);
        struct tm tmv;
        localtime_r(&tt, &tmv);
        if (tmv.tm_year < 2020 - 1900) {
            slot->status = JR_TOOL_STATUS_INTERNAL_ERROR;
            (void)snprintf(out, cap,
                "{\"error\":{\"code\":\"clock_unset\",\"message\":"
                "\"The device clock has not been set yet.\"}}");
        } else {
            char when[64];
            strftime(when, sizeof when, "%A %B %d, %I:%M %p", &tmv);
            (void)snprintf(out, cap, "{\"local_time\":\"%s\"}", when);
        }
    } else if (set_timer) {
        cJSON *args = cJSON_Parse(cmd->tool_args ? cmd->tool_args : "{}");
        const cJSON *sec_item = cJSON_GetObjectItemCaseSensitive(args, "seconds");
        const cJSON *lbl_item = cJSON_GetObjectItemCaseSensitive(args, "label");
        const cJSON *sil_item = cJSON_GetObjectItemCaseSensitive(args, "silent");
        uint32_t seconds = 0U;
        bool bad_sec = false;
        bool silent = false;
        (void)json_get_bool_opt(sil_item, &silent);
        if (sec_item != NULL && !cJSON_IsNull(sec_item)) {
            if (!cJSON_IsNumber(sec_item) || sec_item->valuedouble < 0.0 ||
                sec_item->valuedouble > (double)JR_TIMER_MAX_S) {
                bad_sec = true;
            } else {
                seconds = (uint32_t)lrint(sec_item->valuedouble);
            }
        }
        const char *label = (cJSON_IsString(lbl_item) && lbl_item->valuestring)
            ? lbl_item->valuestring : NULL;
        char norm[JR_TIMER_LABEL_CAP] = {0};
        uint32_t eff_s = 0U;
        if (!bad_sec &&
            jr_timer_set_ex(&s_timers, now_ms, seconds, label, silent,
                            norm, sizeof norm, &eff_s)) {
            timer_publish_now(now_ms);
            jr_mood_poke_awake(&s_mood, now_ms);
            char cap_txt[32];
            if (eff_s >= 3600U) {
                snprintf(cap_txt, sizeof cap_txt, "%.14s %uH%02uM",
                         norm, (unsigned)(eff_s / 3600U),
                         (unsigned)((eff_s % 3600U) / 60U));
            } else {
                snprintf(cap_txt, sizeof cap_txt, "%.14s %u:%02u",
                         norm, (unsigned)(eff_s / 60U), (unsigned)(eff_s % 60U));
            }
            jr_display_caption_set(cap_txt);
            char hero[JR_GIST_LINE_CAP];
            if (eff_s >= 3600U) {
                snprintf(hero, sizeof hero, "%u:%02u:%02u",
                         (unsigned)(eff_s / 3600U),
                         (unsigned)((eff_s % 3600U) / 60U),
                         (unsigned)(eff_s % 60U));
            } else {
                snprintf(hero, sizeof hero, "%u:%02u",
                         (unsigned)(eff_s / 60U), (unsigned)(eff_s % 60U));
            }
            gist_show_local(JR_GIST_TIMER,
                            norm[0] != '\0' ? norm : "TIMER",
                            hero, "COUNTDOWN RUNNING", NULL,
                            silent ? "SILENT" : "ACTIVE", JR_GIST_DEFAULT_MS);
            (void)snprintf(out, cap,
                "{\"ok\":true,\"label\":\"%s\",\"seconds\":%u,\"silent\":%s,\"active_timers\":%u}",
                norm, (unsigned)eff_s, silent ? "true" : "false",
                (unsigned)jr_timer_active_count(&s_timers));
            ESP_LOGI(TAG, "local tool=set_timer label=%s sec=%u silent=%d",
                     norm, (unsigned)eff_s, silent ? 1 : 0);
        } else {
            slot->status = JR_TOOL_STATUS_INVALID_ARGS;
            const bool full = jr_timer_active_count(&s_timers) >= JR_TIMER_MAX;
            (void)snprintf(out, cap,
                "{\"error\":{\"code\":\"%s\",\"message\":\"%s\"}}",
                full ? "timer_bank_full" : "invalid_timer",
                full ? "All 4 timer slots are already in use."
                     : "Duration must be 5 to 43200 seconds (or label focus/break).");
        }
        cJSON_Delete(args);
    } else if (cancel_timer) {
        cJSON *args = cJSON_Parse(cmd->tool_args ? cmd->tool_args : "{}");
        const cJSON *lbl_item = cJSON_GetObjectItemCaseSensitive(args, "label");
        const char *label = (cJSON_IsString(lbl_item) && lbl_item->valuestring)
            ? lbl_item->valuestring : NULL;
        const unsigned n = jr_timer_cancel(&s_timers, now_ms, label);
        if (n > 0U) {
            timer_publish_now(now_ms);
            jr_display_caption_set("TIMER CANCELLED");
        }
        (void)snprintf(out, cap,
            "{\"ok\":true,\"cancelled\":%u,\"active_timers\":%u}",
            n, (unsigned)jr_timer_active_count(&s_timers));
        ESP_LOGI(TAG, "local tool=cancel_timer cancelled=%u", n);
        cJSON_Delete(args);
    } else if (list_timers) {
        int n = snprintf(out, cap, "{\"count\":%u,\"timers\":[",
                         (unsigned)jr_timer_active_count(&s_timers));
        bool first = true;
        for (unsigned i = 0U; i < JR_TIMER_MAX && n > 0 && (size_t)n < cap - 24U; ++i) {
            const jr_timer_slot_t *s = &s_timers.slots[i];
            if (s->state == JR_TIMER_IDLE) {
                continue;
            }
            const bool ringing = (s->state == JR_TIMER_RINGING);
            const uint16_t rem_s = ringing ? 0U : jr_timer_slot_rem_s(s, now_ms);
            n += snprintf(out + n, cap - (size_t)n,
                "%s{\"label\":\"%s\",\"rem_s\":%u,\"ringing\":%s,\"silent\":%s}",
                first ? "" : ",", s->label, (unsigned)rem_s,
                ringing ? "true" : "false", s->silent ? "true" : "false");
            first = false;
        }
        if (n > 0 && (size_t)n + 3U < cap) {
            snprintf(out + n, cap - (size_t)n, "]}");
        }
    } else if (set_glass) {
        device_navigate(cmd, slot, now_ms);
    } else if (dev_status) {
        jr_power_t bat = {0};
        const bool have_bat = jr_power_read(&bat) == ESP_OK && bat.present;
        jr_net_status_t net = {0};
        const bool have_net = jr_net_get_status(&net) == ESP_OK && net.sta_connected;
        float temp_c = 0.0f;
        const bool have_temp = device_chip_temp_c(&temp_c);
        const int batt_pct = (have_bat && bat.percent <= 100U) ? (int)bat.percent : -1;
        const bool muted = atomic_load(&s_voice_privacy_paused) || s_flip_muted;
        desk_mode_snap_t ds = {0};
        desk_mode_snapshot(&ds);
        jr_power_care_status_t care = {0};
        jr_power_care_status(&care);
        jr_power_analytics_t ana = {0};
        app_power_analytics_get(&ana);
        const int32_t eta_min = (have_bat && bat.usb_present)
            ? ana.eta_full_min : ana.eta_empty_min;
        char pmic_c_str[12];
        if (care.pmic_die_c != (int8_t)-128) {
            snprintf(pmic_c_str, sizeof pmic_c_str, "%d", (int)care.pmic_die_c);
        } else {
            strlcpy(pmic_c_str, "null", sizeof pmic_c_str);
        }
        /* Read counters only. A fresh screenshot would wake the compositor
         * and wait for frame completion on the voice task. */
        jr_display_diag_t display = {0};
        (void)jr_display_get_diag(&display);
        bool can_react = false;
        if (s_brain_lock && xSemaphoreTake(s_brain_lock, 0) == pdTRUE) {
            can_react = voice_expression_available(now_ms);
            xSemaphoreGive(s_brain_lock);
        }
        const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
        const int written = snprintf(out, cap,
            "{\"battery_pct\":%d,\"charging\":%s,\"usb\":%s,"
            "\"care_enabled\":%s,\"care_holding\":%s,\"pmic_die_c\":%s,"
            "\"eta_min\":%d,\"rate_pct_hr\":%.1f,"
            "\"wifi_rssi\":%d,\"chip_temp_c\":%d,\"volume\":%d,"
            "\"brightness\":%u,\"watch_style\":\"%s\",\"character\":\"%s\",\"screen\":\"%s\","
            "\"desk_mode\":\"%s\",\"muted\":%s,\"hbm\":%s,\"holo\":%s,\"ui_sounds\":%s,"
            "\"uptime_s\":%u,\"active_timers\":%u,"
            "\"fps\":%u,\"render_ms\":%u,\"flush_errors\":%u,"
            "\"tools\":%u,\"show_expression\":%s,"
            "\"heap\":%u,\"largest_block\":%u}",
            batt_pct,
            (have_bat && bat.charging) ? "true" : "false",
            (have_bat && bat.usb_present) ? "true" : "false",
            care.enabled ? "true" : "false",
            care.holding ? "true" : "false",
            pmic_c_str,
            (int)eta_min,
            (double)ana.rate_pct_x10_hr / 10.0,
            have_net ? (int)net.rssi : 0,
            have_temp ? (int)lroundf(temp_c) : 0,
            s_out_vol,
            (unsigned)s_brightness_cap,
            jr_display_watch_style_name(jr_display_watch_style()),
            jr_display_character_name(jr_display_character()),
            voice_glass_view(),
            desk_mode_api_name(ds.mode),
            muted ? "true" : "false",
            jr_display_get_hbm() ? "true" : "false",
            jr_display_holo_get() ? "true" : "false",
            atomic_load(&s_ui_sounds) ? "true" : "false",
            (unsigned)(now_ms / 1000U),
            (unsigned)jr_timer_active_count(&s_timers),
            (unsigned)display.actual_fps,
            (unsigned)(display.render_frame_us / 1000U),
            (unsigned)display.flush_errors,
            device_declared_tools(), can_react ? "true" : "false",
            (unsigned)heap_caps_get_free_size(internal),
            (unsigned)heap_caps_get_largest_free_block(internal));
        if (written < 0 || (size_t)written >= cap) {
            slot->status = JR_TOOL_STATUS_INTERNAL_ERROR;
            snprintf(out, cap, "{\"error\":{\"code\":\"status_too_large\"}}");
        }
    } else if (start_focus) {
        cJSON *args = cJSON_Parse(cmd->tool_args ? cmd->tool_args : "{}");
        const cJSON *min_item = cJSON_GetObjectItemCaseSensitive(args, "minutes");
        const cJSON *lbl_item = cJSON_GetObjectItemCaseSensitive(args, "label");
        const cJSON *sil_item = cJSON_GetObjectItemCaseSensitive(args, "silent");
        uint32_t minutes = 25U;
        bool bad_min = false;
        bool silent = false;
        (void)json_get_bool_opt(sil_item, &silent);
        if (min_item != NULL && !cJSON_IsNull(min_item)) {
            if (!cJSON_IsNumber(min_item) || min_item->valuedouble < 1.0 ||
                min_item->valuedouble > 720.0) {
                bad_min = true;
            } else {
                minutes = (uint32_t)lrint(min_item->valuedouble);
            }
        }
        const char *label = (cJSON_IsString(lbl_item) && lbl_item->valuestring &&
                             lbl_item->valuestring[0] != '\0')
            ? lbl_item->valuestring : "FOCUS";
        if (!bad_min) {
            desk_mode_req_t dreq = {
                .mode = JR_DESK_FOCUS,
                .duration_s = minutes * 60U,
                .silent = silent,
            };
            strlcpy(dreq.label, label, sizeof(dreq.label));
            desk_mode_apply_now(&dreq, now_ms, true);
            desk_mode_snap_t ds = {0};
            desk_mode_snapshot(&ds);
            (void)snprintf(out, cap,
                "{\"ok\":true,\"mode\":\"focus\",\"label\":\"%s\",\"minutes\":%u,"
                "\"rem_s\":%u,\"silent\":%s,\"sessions_today\":%u,\"minutes_today\":%u}",
                ds.label, (unsigned)minutes, (unsigned)ds.rem_s,
                ds.silent ? "true" : "false",
                (unsigned)ds.sessions_today, (unsigned)ds.minutes_today);
            ESP_LOGI(TAG, "local tool=start_focus label=%s min=%u silent=%d",
                     ds.label, (unsigned)minutes, silent ? 1 : 0);
        } else {
            slot->status = JR_TOOL_STATUS_INVALID_ARGS;
            (void)snprintf(out, cap,
                "{\"error\":{\"code\":\"invalid_focus\","
                "\"message\":\"Focus minutes must be between 1 and 720.\"}}");
        }
        cJSON_Delete(args);
    } else if (set_desk) {
        cJSON *args = cJSON_Parse(cmd->tool_args ? cmd->tool_args : "{}");
        const cJSON *mode_item = cJSON_GetObjectItemCaseSensitive(args, "mode");
        const cJSON *min_item  = cJSON_GetObjectItemCaseSensitive(args, "minutes");
        const cJSON *lbl_item  = cJSON_GetObjectItemCaseSensitive(args, "label");
        const cJSON *sil_item  = cJSON_GetObjectItemCaseSensitive(args, "silent");
        const cJSON *pat_item  = cJSON_GetObjectItemCaseSensitive(args, "pattern");
        const cJSON *cyc_item  = cJSON_GetObjectItemCaseSensitive(args, "cycles");
        jr_desk_mode_t mode = JR_DESK_NORMAL;
        const bool ok_mode = cJSON_IsString(mode_item) && mode_item->valuestring &&
                             desk_mode_parse_name(mode_item->valuestring, &mode);
        bool bad_arg = !ok_mode;
        uint32_t minutes = 0U;
        if (!bad_arg && min_item != NULL && !cJSON_IsNull(min_item)) {
            if (!cJSON_IsNumber(min_item) || min_item->valuedouble < 0.0 ||
                min_item->valuedouble > 720.0) {
                bad_arg = true;
            } else {
                minutes = (uint32_t)lrint(min_item->valuedouble);
            }
        }
        jr_breathe_pattern_t pat = JR_BREATHE_BOX;
        if (!bad_arg && cJSON_IsString(pat_item) && pat_item->valuestring &&
            pat_item->valuestring[0] != '\0' &&
            !desk_breathe_parse_pattern(pat_item->valuestring, &pat)) {
            bad_arg = true;
        }
        uint8_t cycles = 0U;
        if (!bad_arg && cyc_item != NULL && !cJSON_IsNull(cyc_item)) {
            if (!cJSON_IsNumber(cyc_item) || cyc_item->valuedouble < 1.0 ||
                cyc_item->valuedouble > 8.0) {
                bad_arg = true;
            } else {
                cycles = (uint8_t)lrint(cyc_item->valuedouble);
            }
        }
        bool silent = false;
        (void)json_get_bool_opt(sil_item, &silent);
        if (!bad_arg) {
            desk_mode_req_t dreq = {
                .mode = mode,
                .duration_s = minutes * 60U,
                .pattern = pat,
                .cycles = cycles,
                .silent = silent,
            };
            if (cJSON_IsString(lbl_item) && lbl_item->valuestring) {
                strlcpy(dreq.label, lbl_item->valuestring, sizeof(dreq.label));
            }
            desk_mode_apply_now(&dreq, now_ms, true);
            desk_mode_snap_t ds = {0};
            desk_mode_snapshot(&ds);
            (void)snprintf(out, cap,
                "{\"ok\":true,\"mode\":\"%s\",\"rem_s\":%u,\"silent\":%s,"
                "\"sessions_today\":%u,\"minutes_today\":%u}",
                desk_mode_api_name(ds.mode), (unsigned)ds.rem_s,
                ds.silent ? "true" : "false",
                (unsigned)ds.sessions_today, (unsigned)ds.minutes_today);
            ESP_LOGI(TAG, "local tool=set_desk_mode mode=%s rem_s=%u silent=%d",
                     desk_mode_api_name(ds.mode), (unsigned)ds.rem_s,
                     ds.silent ? 1 : 0);
        } else {
            slot->status = JR_TOOL_STATUS_INVALID_ARGS;
            (void)snprintf(out, cap,
                "{\"error\":{\"code\":\"invalid_desk_mode\","
                "\"message\":\"Use mode on_air, focus, breathe, or normal (minutes 0..720).\"}}");
        }
        cJSON_Delete(args);
    } else if (start_breath) {
        cJSON *args = cJSON_Parse(cmd->tool_args ? cmd->tool_args : "{}");
        const cJSON *pat_item = cJSON_GetObjectItemCaseSensitive(args, "pattern");
        const cJSON *cyc_item = cJSON_GetObjectItemCaseSensitive(args, "cycles");
        const cJSON *sil_item = cJSON_GetObjectItemCaseSensitive(args, "silent");
        jr_breathe_pattern_t pat = JR_BREATHE_BOX;
        uint8_t cycles = JR_DESK_BREATHE_DEFAULT_CYCLES;
        bool bad_arg = false;
        bool silent = false;
        (void)json_get_bool_opt(sil_item, &silent);
        if (pat_item != NULL && !cJSON_IsNull(pat_item)) {
            if (!cJSON_IsString(pat_item) || pat_item->valuestring == NULL ||
                !desk_breathe_parse_pattern(pat_item->valuestring, &pat)) {
                bad_arg = true;
            }
        }
        if (cyc_item != NULL && !cJSON_IsNull(cyc_item)) {
            if (!cJSON_IsNumber(cyc_item) || cyc_item->valuedouble < 1.0 ||
                cyc_item->valuedouble > 8.0) {
                bad_arg = true;
            } else {
                cycles = (uint8_t)lrint(cyc_item->valuedouble);
            }
        }
        if (!bad_arg) {
            desk_mode_req_t dreq = {
                .mode = JR_DESK_BREATHE,
                .pattern = pat,
                .cycles = cycles,
                .silent = silent,
            };
            desk_mode_apply_now(&dreq, now_ms, true);
            desk_mode_snap_t ds = {0};
            desk_mode_snapshot(&ds);
            (void)snprintf(out, cap,
                "{\"ok\":true,\"mode\":\"breathe\",\"pattern\":\"%s\","
                "\"cycles\":%u,\"rem_s\":%u,\"silent\":%s}",
                jr_breathe_pattern_name(pat), (unsigned)cycles,
                (unsigned)ds.rem_s, ds.silent ? "true" : "false");
            ESP_LOGI(TAG, "local tool=start_breathe pattern=%s cycles=%u silent=%d",
                     jr_breathe_pattern_name(pat), (unsigned)cycles, silent ? 1 : 0);
        } else {
            slot->status = JR_TOOL_STATUS_INVALID_ARGS;
            (void)snprintf(out, cap,
                "{\"error\":{\"code\":\"invalid_breathe\","
                "\"message\":\"Use pattern box, calm, or energize and cycles 1..8.\"}}");
        }
        cJSON_Delete(args);
    } else if (sw_tool) {
        cJSON *args = cJSON_Parse(cmd->tool_args ? cmd->tool_args : "{}");
        const cJSON *act_item = cJSON_GetObjectItemCaseSensitive(args, "action");
        const char *action = (cJSON_IsString(act_item) && act_item->valuestring &&
                              act_item->valuestring[0] != '\0')
            ? act_item->valuestring : "status";
        stopwatch_snap_t snap = {0};
        if (device_stopwatch_action(action, now_ms, &snap)) {
            jr_mood_poke_awake(&s_mood, now_ms);
            if (strcasecmp(action, "status") != 0) {
                device_confirm_cue();
            }
            if (format_stopwatch_json(out, cap, &snap) < 0) {
                (void)snprintf(out, cap, "{\"ok\":true,\"active\":%s,\"running\":%s,\"elapsed_ms\":%u}",
                               snap.active ? "true" : "false",
                               snap.running ? "true" : "false",
                               (unsigned)snap.elapsed_ms);
            }
            ESP_LOGI(TAG, "local tool=stopwatch action=%s elapsed_ms=%u laps=%u",
                     action, (unsigned)snap.elapsed_ms, (unsigned)snap.lap_count);
        } else {
            slot->status = JR_TOOL_STATUS_INVALID_ARGS;
            (void)snprintf(out, cap,
                "{\"error\":{\"code\":\"invalid_action\",\"message\":"
                "\"Use start, stop, lap, reset, or status.\"}}");
        }
        cJSON_Delete(args);
    } else if (add_note) {
        cJSON *args = cJSON_Parse(cmd->tool_args ? cmd->tool_args : "{}");
        const cJSON *txt_item = cJSON_GetObjectItemCaseSensitive(args, "text");
        const cJSON *tag_item = cJSON_GetObjectItemCaseSensitive(args, "tag");
        const char *txt = (cJSON_IsString(txt_item) && txt_item->valuestring)
            ? txt_item->valuestring : NULL;
        const jr_note_tag_t tag = (cJSON_IsString(tag_item) && tag_item->valuestring)
            ? jr_note_tag_parse(tag_item->valuestring) : JR_NOTE_TAG_LIFE;
        const uint32_t id = device_notes_add_ex(txt, tag);
        if (id != 0U) {
            jr_note_bank_t bank;
            device_notes_snapshot(&bank);
            jr_mood_poke_awake(&s_mood, now_ms);
            device_confirm_cue();
            jr_display_caption_set("NOTE PINNED");
            char ftr[JR_GIST_EYEBROW_CAP];
            snprintf(ftr, sizeof ftr, "%u %s",
                     (unsigned)bank.count, bank.count == 1U ? "NOTE" : "NOTES");
            gist_show_local(JR_GIST_NOTE,
                            tag == JR_NOTE_TAG_WORK ? "SAVED TO WORK" : "SAVED TO LIFE",
                            txt, NULL, NULL, ftr, JR_GIST_DEFAULT_MS);
            (void)snprintf(out, cap,
                "{\"ok\":true,\"id\":%u,\"tag\":\"%s\",\"count\":%u,\"max\":%u}",
                (unsigned)id, tag == JR_NOTE_TAG_WORK ? "work" : "life",
                (unsigned)bank.count, (unsigned)JR_NOTES_MAX);
            ESP_LOGI(TAG, "local tool=add_note id=%u tag=%s count=%u",
                     (unsigned)id, tag == JR_NOTE_TAG_WORK ? "work" : "life",
                     (unsigned)bank.count);
        } else {
            jr_note_bank_t bank;
            device_notes_snapshot(&bank);
            slot->status = JR_TOOL_STATUS_INVALID_ARGS;
            const bool full = bank.count >= JR_NOTES_MAX;
            (void)snprintf(out, cap,
                "{\"error\":{\"code\":\"%s\",\"message\":\"%s\"}}",
                full ? "notes_full" : "invalid_note",
                full ? "All 6 desk note slots are full; clear one first."
                     : "Provide non-empty note text (up to 64 chars).");
        }
        cJSON_Delete(args);
    } else if (list_notes) {
        jr_note_bank_t bank;
        device_notes_snapshot(&bank);
        size_t open_n = 0U, done_n = 0U;
        (void)jr_notes_counts(&bank, &open_n, &done_n);
        int n = snprintf(out, cap, "{\"count\":%u,\"open\":%u,\"done\":%u,\"max\":%u,\"notes\":[",
                         (unsigned)bank.count, (unsigned)open_n, (unsigned)done_n,
                         (unsigned)JR_NOTES_MAX);
        for (unsigned i = 0U; i < bank.count && n > 0 && (size_t)n < cap - 32U; ++i) {
            const jr_note_item_t *it = &bank.items[i];
            int w = snprintf(out + n, cap - (size_t)n,
                             "%s{\"id\":%u,\"text\":\"%s\",\"done\":%s,\"tag\":\"%s\"}",
                             i == 0U ? "" : ",",
                             (unsigned)it->id, it->text,
                             it->done ? "true" : "false",
                             it->tag == (uint8_t)JR_NOTE_TAG_WORK ? "work" : "life");
            if (w < 0 || (size_t)n + (size_t)w >= cap - 4U) {
                break;
            }
            n += w;
        }
        if (n > 0 && (size_t)n + 3U < cap) {
            snprintf(out + n, cap - (size_t)n, "]}");
        }
    } else if (comp_note) {
        cJSON *args = cJSON_Parse(cmd->tool_args ? cmd->tool_args : "{}");
        const cJSON *tgt_item = cJSON_GetObjectItemCaseSensitive(args, "target");
        char target_buf[JR_NOTE_TEXT_CAP] = {0};
        if (cJSON_IsString(tgt_item) && tgt_item->valuestring != NULL) {
            strlcpy(target_buf, tgt_item->valuestring, sizeof(target_buf));
        } else if (cJSON_IsNumber(tgt_item) && tgt_item->valuedouble >= 1.0) {
            snprintf(target_buf, sizeof(target_buf), "%u",
                     (unsigned)lrint(tgt_item->valuedouble));
        }
        uint32_t matched_id = 0U;
        if (target_buf[0] != '\0' && device_notes_complete(target_buf, &matched_id)) {
            size_t open_n = 0U, done_n = 0U;
            (void)device_notes_counts(&open_n, &done_n);
            jr_mood_poke_awake(&s_mood, now_ms);
            device_confirm_cue();
            jr_display_caption_set("NOTE DONE");
            (void)snprintf(out, cap,
                "{\"ok\":true,\"id\":%u,\"open\":%u,\"done\":%u}",
                (unsigned)matched_id, (unsigned)open_n, (unsigned)done_n);
            ESP_LOGI(TAG, "local tool=complete_note id=%u open=%u done=%u",
                     (unsigned)matched_id, (unsigned)open_n, (unsigned)done_n);
        } else {
            slot->status = JR_TOOL_STATUS_INVALID_ARGS;
            (void)snprintf(out, cap,
                "{\"error\":{\"code\":\"note_not_found\","
                "\"message\":\"No open desk note matched that ID or keyword.\"}}");
        }
        cJSON_Delete(args);
    } else if (clear_notes) {
        cJSON *args = cJSON_Parse(cmd->tool_args ? cmd->tool_args : "{}");
        const cJSON *tgt_item = cJSON_GetObjectItemCaseSensitive(args, "target");
        const char *target = (cJSON_IsString(tgt_item) && tgt_item->valuestring)
            ? tgt_item->valuestring : "all";
        const unsigned removed = device_notes_clear(target);
        jr_note_bank_t bank;
        device_notes_snapshot(&bank);
        if (removed > 0U) {
            jr_mood_poke_awake(&s_mood, now_ms);
            device_confirm_cue();
            jr_display_caption_set(bank.count == 0U ? "NOTES CLEARED" : "NOTE REMOVED");
        }
        (void)snprintf(out, cap,
            "{\"ok\":true,\"removed\":%u,\"remaining\":%u}",
            removed, (unsigned)bank.count);
        ESP_LOGI(TAG, "local tool=clear_notes removed=%u remaining=%u",
                 removed, (unsigned)bank.count);
        cJSON_Delete(args);
    } else if (briefing) {
        jr_power_t bat = {0};
        const bool have_bat = jr_power_read(&bat) == ESP_OK && bat.present;
        char summary[480];
        (void)briefing_compose_live(summary, sizeof summary,
                                    have_bat ? &bat : NULL);
        /* Sanitize any quotes/backslashes so summary embeds safely in JSON. */
        for (char *p = summary; *p != '\0'; ++p) {
            if (*p == '"' || *p == '\\' || (unsigned char)*p < 0x20U) {
                *p = ' ';
            }
        }
        jr_mood_poke_awake(&s_mood, now_ms);
        jr_display_caption_set("DAILY BRIEFING");
        {
            char hero[JR_GIST_LINE_CAP];
            char det[JR_GIST_LINE_CAP];
            char det2[JR_GIST_LINE_CAP];
            if (s_weather.valid) {
                snprintf(hero, sizeof hero, "%d* %s",
                         (int)s_weather.temp_f, s_weather.condition);
            } else if (have_bat && bat.percent <= 100U) {
                snprintf(hero, sizeof hero, "BATTERY %u%%", (unsigned)bat.percent);
            } else {
                strlcpy(hero, "READY ON DESK", sizeof hero);
            }
            size_t open_n = 0U, done_n = 0U;
            (void)device_notes_counts(&open_n, &done_n);
            const unsigned tcnt = jr_timer_active_count(&s_timers);
            snprintf(det, sizeof det, "%u OPEN NOTES - %u TIMERS",
                     (unsigned)open_n, tcnt);
            if (have_bat && bat.percent <= 100U) {
                snprintf(det2, sizeof det2, "BATTERY %u%%%s",
                         (unsigned)bat.percent,
                         bat.charging ? " CHARGING" : "");
            } else {
                det2[0] = '\0';
            }
            gist_show_local(JR_GIST_BRIEFING, "BRIEFING", hero, det,
                            det2[0] != '\0' ? det2 : NULL,
                            "TAP OR SWIPE", JR_GIST_DEFAULT_MS);
        }
        (void)snprintf(out, cap, "{\"ok\":true,\"briefing\":\"%s\"}", summary);
        ESP_LOGI(TAG, "local tool=daily_briefing (%u chars)",
                 (unsigned)strlen(summary));
    } else if (ui_sounds) {
        cJSON *args = cJSON_Parse(cmd->tool_args ? cmd->tool_args : "{}");
        const cJSON *en_item = cJSON_GetObjectItemCaseSensitive(args, "enabled");
        bool enabled = false;
        if (json_get_bool_opt(en_item, &enabled)) {
            ui_sounds_set(enabled);
            jr_mood_poke_awake(&s_mood, now_ms);
            if (enabled) {
                device_confirm_cue();
            }
            jr_display_caption_set(enabled ? "UI SOUNDS ON" : "UI SOUNDS OFF");
            (void)snprintf(out, cap, "{\"ok\":true,\"ui_sounds\":%s}",
                           enabled ? "true" : "false");
            ESP_LOGI(TAG, "local tool=set_ui_sounds enabled=%d", enabled ? 1 : 0);
        } else {
            slot->status = JR_TOOL_STATUS_INVALID_ARGS;
            (void)snprintf(out, cap,
                "{\"error\":{\"code\":\"invalid_arg\",\"message\":"
                "\"Provide boolean enabled (true or false).\"}}");
        }
        cJSON_Delete(args);
    } else if (sunlight) {
        cJSON *args = cJSON_Parse(cmd->tool_args ? cmd->tool_args : "{}");
        const cJSON *en_item = cJSON_GetObjectItemCaseSensitive(args, "enabled");
        bool enabled = false;
        if (!json_get_bool_opt(en_item, &enabled)) {
            slot->status = JR_TOOL_STATUS_INVALID_ARGS;
            (void)snprintf(out, cap,
                "{\"error\":{\"code\":\"invalid_arg\",\"message\":"
                "\"Provide boolean enabled (true or false).\"}}");
        } else {
            const char *reason = "ok";
            if (device_sunlight_set(enabled, now_ms, &reason)) {
                jr_mood_poke_awake(&s_mood, now_ms);
                device_confirm_cue();
                jr_display_caption_set(enabled ? "SUNLIGHT BOOST" : "SUNLIGHT OFF");
                (void)snprintf(out, cap,
                    "{\"ok\":true,\"hbm\":%s,\"auto_revert_min\":%u}",
                    enabled ? "true" : "false", enabled ? 5U : 0U);
            } else {
                slot->status = JR_TOOL_STATUS_INVALID_ARGS;
                (void)snprintf(out, cap,
                    "{\"error\":{\"code\":\"%s\",\"message\":\"%s\"}}",
                    reason,
                    strcmp(reason, "thermal_high") == 0
                        ? "Sunlight boost refused: chip or PMIC temperature is above 65 C."
                        : "Sunlight boost refused: battery is below 25 percent off USB.");
            }
        }
        cJSON_Delete(args);
    } else if (bat_care) {
        cJSON *args = cJSON_Parse(cmd->tool_args ? cmd->tool_args : "{}");
        const cJSON *en_item = cJSON_GetObjectItemCaseSensitive(args, "enable");
        if (en_item == NULL) {
            en_item = cJSON_GetObjectItemCaseSensitive(args, "enabled");
        }
        bool enable = false;
        bool ok_arg = json_get_bool_opt(en_item, &enable);
        if (!ok_arg) {
            const cJSON *mode_item = cJSON_GetObjectItemCaseSensitive(args, "mode");
            if (cJSON_IsString(mode_item) && mode_item->valuestring) {
                if (strcasecmp(mode_item->valuestring, "desk_care") == 0 ||
                    strcasecmp(mode_item->valuestring, "desk") == 0 ||
                    strcasecmp(mode_item->valuestring, "care") == 0 ||
                    strcasecmp(mode_item->valuestring, "80") == 0) {
                    enable = true;
                    ok_arg = true;
                } else if (strcasecmp(mode_item->valuestring, "full") == 0 ||
                           strcasecmp(mode_item->valuestring, "travel") == 0 ||
                           strcasecmp(mode_item->valuestring, "100") == 0 ||
                           strcasecmp(mode_item->valuestring, "off") == 0) {
                    enable = false;
                    ok_arg = true;
                }
            }
        }
        if (!ok_arg) {
            slot->status = JR_TOOL_STATUS_INVALID_ARGS;
            (void)snprintf(out, cap,
                "{\"error\":{\"code\":\"invalid_arg\",\"message\":"
                "\"Provide boolean enable (true for 80 percent Desk Care, false for 100 percent Full).\"}}");
        } else {
            const esp_err_t err = app_set_battery_care(enable);
            if (err != ESP_OK) {
                slot->status = JR_TOOL_STATUS_INTERNAL_ERROR;
                (void)snprintf(out, cap,
                    "{\"error\":{\"code\":\"pmic_unavailable\",\"message\":\"%s\"}}",
                    esp_err_to_name(err));
            } else {
                jr_power_care_status_t care = {0};
                jr_power_care_status(&care);
                jr_mood_poke_awake(&s_mood, now_ms);
                jr_display_caption_set(enable ? "DESK CARE 80% ON"
                                              : "FULL CHARGE 100%");
                (void)snprintf(out, cap,
                    "{\"ok\":true,\"care_enabled\":%s,\"holding\":%s,"
                    "\"cv_mv\":%u,\"icc_ma\":%u}",
                    care.enabled ? "true" : "false",
                    care.holding ? "true" : "false",
                    (unsigned)care.cv_mv,
                    (unsigned)care.icc_ma);
                ESP_LOGI(TAG, "local tool=set_battery_care enable=%d hold=%d cv=%u",
                         enable ? 1 : 0, care.holding ? 1 : 0,
                         (unsigned)care.cv_mv);
            }
        }
        cJSON_Delete(args);
    } else if (expression) {
        device_show_expression(cmd, slot, now_ms);
        record_voice_expression(slot->status == JR_TOOL_STATUS_OK ? "accepted" :
                                slot->status == JR_TOOL_STATUS_INVALID_ARGS ? "invalid" :
                                slot->status == JR_TOOL_STATUS_STALE ? "stale" :
                                strstr(slot->response_json, "screen_busy") ? "busy" : "unavailable");
    } else if (show_gist) {
        cJSON *args = cJSON_Parse(cmd->tool_args ? cmd->tool_args : "{}");
        const cJSON *kind_item = cJSON_GetObjectItemCaseSensitive(args, "kind");
        const cJSON *eye_item  = cJSON_GetObjectItemCaseSensitive(args, "eyebrow");
        const cJSON *hero_item = cJSON_GetObjectItemCaseSensitive(args, "hero");
        const cJSON *det_item  = cJSON_GetObjectItemCaseSensitive(args, "detail");
        const cJSON *det2_item = cJSON_GetObjectItemCaseSensitive(args, "detail2");
        const cJSON *ftr_item  = cJSON_GetObjectItemCaseSensitive(args, "footer");
        const cJSON *ttls_item = cJSON_GetObjectItemCaseSensitive(args, "ttl_s");
        const cJSON *ttlm_item = cJSON_GetObjectItemCaseSensitive(args, "ttl_ms");

        jr_gist_kind_t kind = JR_GIST_ANSWER;
        if (cJSON_IsString(kind_item) && kind_item->valuestring != NULL) {
            const jr_gist_kind_t parsed = jr_gist_parse_kind(kind_item->valuestring);
            if (parsed != JR_GIST_NONE) {
                kind = parsed;
            }
        }
        uint32_t ttl_raw_ms = JR_GIST_DEFAULT_MS;
        if (cJSON_IsNumber(ttls_item) && ttls_item->valuedouble > 0.0) {
            double s = ttls_item->valuedouble;
            if (s > 600.0) {
                s = 600.0;
            }
            ttl_raw_ms = (uint32_t)lrint(s * 1000.0);
        } else if (cJSON_IsNumber(ttlm_item) && ttlm_item->valuedouble > 0.0) {
            double ms = ttlm_item->valuedouble;
            if (ms > 600000.0) {
                ms = 600000.0;
            }
            ttl_raw_ms = (uint32_t)lrint(ms);
        }
        const uint32_t ttl_ms = jr_gist_clamp_ttl(ttl_raw_ms);

        jr_display_gist_t g = {0};
        g.kind = (uint8_t)kind;
        jr_gist_sanitize(g.eyebrow, sizeof g.eyebrow,
                         cJSON_IsString(eye_item) ? eye_item->valuestring : NULL);
        jr_gist_sanitize(g.hero, sizeof g.hero,
                         cJSON_IsString(hero_item) ? hero_item->valuestring : NULL);
        jr_gist_sanitize(g.detail, sizeof g.detail,
                         cJSON_IsString(det_item) ? det_item->valuestring : NULL);
        jr_gist_sanitize(g.detail2, sizeof g.detail2,
                         cJSON_IsString(det2_item) ? det2_item->valuestring : NULL);
        jr_gist_sanitize(g.footer, sizeof g.footer,
                         cJSON_IsString(ftr_item) ? ftr_item->valuestring : NULL);
        g.ttl_ms = ttl_ms;

        if (g.eyebrow[0] == '\0' && g.hero[0] == '\0' && g.detail[0] == '\0') {
            slot->status = JR_TOOL_STATUS_INVALID_ARGS;
            (void)snprintf(out, cap,
                "{\"error\":{\"code\":\"invalid_gist\","
                "\"message\":\"Provide non-empty eyebrow, hero, or detail text.\"}}");
        } else {
            jr_display_gist_show(&g);
            jr_mood_poke_awake(&s_mood, now_ms);
            atomic_store(&s_glass_poke_req, true);
            (void)snprintf(out, cap,
                "{\"ok\":true,\"shown\":true,\"kind\":\"%s\",\"ttl_ms\":%u}",
                jr_gist_kind_name(kind), (unsigned)ttl_ms);
            ESP_LOGI(TAG, "local tool=show_gist kind=%s ttl_ms=%u",
                     jr_gist_kind_name(kind), (unsigned)ttl_ms);
        }
        cJSON_Delete(args);
    } else if (aq_tool) {
        cJSON *args = cJSON_Parse(cmd->tool_args ? cmd->tool_args : "{}");
        const cJSON *act_item   = cJSON_GetObjectItemCaseSensitive(args, "action");
        const cJSON *sp_item    = cJSON_GetObjectItemCaseSensitive(args, "species");
        const cJSON *name_item  = cJSON_GetObjectItemCaseSensitive(args, "name");
        const cJSON *biome_item = cJSON_GetObjectItemCaseSensitive(args, "biome");
        const cJSON *idx_item   = cJSON_GetObjectItemCaseSensitive(args, "idx");

        const char *action = (cJSON_IsString(act_item) && act_item->valuestring &&
                              act_item->valuestring[0] != '\0')
            ? act_item->valuestring : "status";
        const char *sp_str = (cJSON_IsString(sp_item) && sp_item->valuestring)
            ? sp_item->valuestring : NULL;
        const char *name_str = (cJSON_IsString(name_item) && name_item->valuestring)
            ? name_item->valuestring : NULL;
        const char *biome_str = (cJSON_IsString(biome_item) && biome_item->valuestring)
            ? biome_item->valuestring : NULL;

        bool ok_call = true;
        char extra[96] = {0};

        if (strcasecmp(action, "open") == 0) {
            if (biome_str != NULL && biome_str[0] != '\0') {
                jr_aq_biome_t b = JR_AQ_BIOME_REEF;
                if (!jr_aq_biome_parse(biome_str, &b)) {
                    ok_call = false;
                    slot->status = JR_TOOL_STATUS_INVALID_ARGS;
                    (void)snprintf(out, cap,
                        "{\"error\":{\"code\":\"invalid_biome\","
                        "\"message\":\"Use biome reef, abyss, or koi.\"}}");
                } else {
                    app_aquarium_set_biome(b);
                }
            }
            if (ok_call) {
                app_aquarium_set_active(true);
                jr_mood_poke_awake(&s_mood, now_ms);
                device_confirm_cue();
            }
        } else if (strcasecmp(action, "close") == 0) {
            app_aquarium_set_active(false);
            jr_mood_poke_awake(&s_mood, now_ms);
        } else if (strcasecmp(action, "feed") == 0) {
            const int fed = app_aquarium_feed(233U, 180U, false);
            if (fed < 0) {
                ok_call = false;
                slot->status = JR_TOOL_STATUS_INTERNAL_ERROR;
                (void)snprintf(out, cap, "{\"error\":{\"code\":\"aquarium_busy\"}}");
            } else {
                jr_mood_poke_awake(&s_mood, now_ms);
                (void)snprintf(extra, sizeof extra, "\"fed\":%d,", fed);
            }
        } else if (strcasecmp(action, "clean") == 0) {
            app_aquarium_clean();
            jr_mood_poke_awake(&s_mood, now_ms);
            device_confirm_cue();
        } else if (strcasecmp(action, "shake") == 0) {
            app_aquarium_shake();
            jr_mood_poke_awake(&s_mood, now_ms);
        } else if (strcasecmp(action, "status") == 0) {
            /* read-only snapshot below */
        } else if (strcasecmp(action, "biome") == 0) {
            jr_aq_biome_t b = JR_AQ_BIOME_REEF;
            if (biome_str == NULL || !jr_aq_biome_parse(biome_str, &b)) {
                ok_call = false;
                slot->status = JR_TOOL_STATUS_INVALID_ARGS;
                (void)snprintf(out, cap,
                    "{\"error\":{\"code\":\"invalid_biome\","
                    "\"message\":\"Provide biome: reef, abyss, or koi.\"}}");
            } else {
                app_aquarium_set_biome(b);
                jr_mood_poke_awake(&s_mood, now_ms);
                device_confirm_cue();
            }
        } else if (strcasecmp(action, "add") == 0) {
            jr_aq_species_t sp = JR_AQ_SP_CLOWNFISH;
            if (sp_str == NULL || !jr_aq_species_parse(sp_str, &sp)) {
                ok_call = false;
                slot->status = JR_TOOL_STATUS_INVALID_ARGS;
                (void)snprintf(out, cap,
                    "{\"error\":{\"code\":\"invalid_species\","
                    "\"message\":\"Provide species: clownfish, blue_tang, "
                    "neon_tetra, golden_koi, mandarin, jellyfish, manta_ray, "
                    "or seahorse.\"}}");
            } else {
                const int idx = app_aquarium_add(sp, name_str);
                if (idx < 0) {
                    ok_call = false;
                    slot->status = JR_TOOL_STATUS_INVALID_ARGS;
                    (void)snprintf(out, cap,
                        "{\"error\":{\"code\":\"tank_full\","
                        "\"message\":\"Tank is full (8/8 creatures); remove one first.\"}}");
                } else {
                    jr_aq_tank_t snap_add;
                    app_aquarium_snapshot(&snap_add, NULL);
                    const char *added_name =
                        (idx < (int)JR_AQ_MAX_FISH && snap_add.fish[idx].active)
                            ? snap_add.fish[idx].name : "";
                    (void)snprintf(extra, sizeof extra,
                                   "\"added\":\"%s\",\"added_species\":\"%s\",",
                                   added_name, jr_aq_species_name(sp));
                    jr_mood_poke_awake(&s_mood, now_ms);
                    device_confirm_cue();
                }
            }
        } else if (strcasecmp(action, "remove") == 0) {
            bool removed = false;
            if (name_str != NULL && name_str[0] != '\0') {
                removed = app_aquarium_remove_by_name(name_str);
                if (!removed) {
                    char *end = NULL;
                    long parsed = strtol(name_str, &end, 10);
                    if (end != name_str && *end == '\0' &&
                        parsed >= 0 && parsed < (long)JR_AQ_MAX_FISH) {
                        removed = app_aquarium_remove((uint8_t)parsed);
                    }
                }
            } else if (cJSON_IsNumber(idx_item) &&
                       idx_item->valuedouble >= 0.0 &&
                       idx_item->valuedouble < (double)JR_AQ_MAX_FISH) {
                removed = app_aquarium_remove(
                    (uint8_t)lrint(idx_item->valuedouble));
            }
            if (!removed) {
                ok_call = false;
                slot->status = JR_TOOL_STATUS_INVALID_ARGS;
                (void)snprintf(out, cap,
                    "{\"error\":{\"code\":\"fish_not_found\","
                    "\"message\":\"Provide an existing creature name or index (0..7) to remove.\"}}");
            } else {
                jr_mood_poke_awake(&s_mood, now_ms);
                device_confirm_cue();
            }
        } else {
            ok_call = false;
            slot->status = JR_TOOL_STATUS_INVALID_ARGS;
            (void)snprintf(out, cap,
                "{\"error\":{\"code\":\"invalid_action\","
                "\"message\":\"Use open, close, feed, clean, shake, status, biome, add, or remove.\"}}");
        }

        if (ok_call) {
            jr_aq_tank_t tank;
            bool active = false;
            app_aquarium_snapshot(&tank, &active);
            format_aquarium_tool_json(out, cap, extra, &tank, active);
            ESP_LOGI(TAG, "local tool=aquarium action=%s active=%d biome=%s fish=%u",
                     action, active ? 1 : 0,
                     jr_aq_biome_name((jr_aq_biome_t)tank.biome),
                     (unsigned)tank.fish_count);
        }
        cJSON_Delete(args);
    }
    return true;
}

void device_tool_queue_local_error(const jr_command_t *cmd,
                                          esp_err_t submit_error)
{
    const char *code = "worker_unavailable";
    const char *message = "On-device tool worker is unavailable";
    jr_tool_status_t status = JR_TOOL_STATUS_INTERNAL_ERROR;
    if (submit_error == ESP_ERR_TIMEOUT) {
        code = "worker_busy";
        message = "On-device tool queue is busy";
    } else if (submit_error == ESP_ERR_INVALID_ARG ||
               submit_error == ESP_ERR_INVALID_SIZE) {
        code = "invalid_call";
        message = "Tool call metadata is invalid";
        status = JR_TOOL_STATUS_INVALID_ARGS;
    }
    device_tool_queue_error(cmd->call_id, cmd->call_id_text, cmd->tool_name,
                            cmd->session_gen, status, code, message);
}

typedef struct {
    const char *title;
    const char *body;
    const char *say;
} spoken_job_notice_t;

static const spoken_job_notice_t kJobQueued = {
    "JOB QUEUED", "AN AGENT CAN PICK IT UP",
    "Tell Sir the job is queued, but an agent has not started it yet."
};
static const spoken_job_notice_t kJobFailed = {
    "JOB FAILED", "BOARD DID NOT CONFIRM",
    "Tell Sir the board did not confirm the job was queued."
};
static const spoken_job_notice_t kJobOffline = {
    "JOB FAILED", "BOARD UNREACHABLE",
    "Tell Sir the board could not be reached."
};
static const spoken_job_notice_t kJobUnknownProject = {
    "JOB FAILED", "BOARD PROJECT NOT FOUND",
    "Tell Sir the configured board project does not exist."
};
static const spoken_job_notice_t kJobArchivedProject = {
    "JOB FAILED", "BOARD PROJECT ARCHIVED",
    "Tell Sir the configured board project is archived."
};
static const spoken_job_notice_t kJobNoRoute = {
    "JOB FAILED", "BOARD ROUTE UNSUPPORTED",
    "Tell Sir this gateway route does not support creating spoken jobs."
};
static const spoken_job_notice_t kJobCancelled = { "JOB CANCELLED", "NOT SENT", NULL };
static const spoken_job_notice_t kJobTimedOut = { "START TIMED OUT", "JOB NOT SENT", NULL };
static const spoken_job_notice_t kJobUpdating = { "JOB NOT SENT", "UPDATE IN PROGRESS", NULL };
static _Atomic(const spoken_job_notice_t *) s_job_notice;
static uint32_t s_job_submit_failed_gen; /* set only by the voice task's physical START */

static bool device_job_voice_open(jr_app_t *a)
{
    const jr_state_t p = jr_orch_phase(&a->orch);
    return !atomic_load(&s_voice_privacy_paused) && !atomic_load(&s_flip_muted) &&
        (p == JR_ST_LISTENING || p == JR_ST_THINKING ||
         p == JR_ST_SPEAKING || p == JR_ST_ASKING);
}

/* Caller owns the Brain mutex. A local receipt is never a remote outbox action. */
static bool device_show_job_notice_locked(const char *title, const char *body,
                                          uint32_t expires_ms)
{
    brain_surface_state_t surface = {
        .active = true,
        .local_notice = true,
        .expires_ms = expires_ms,
        .view.kind = JR_DISPLAY_SURFACE_RESULT,
    };
    strlcpy(surface.view.title, title, sizeof surface.view.title);
    strlcpy(surface.view.body, body, sizeof surface.view.body);
    if (jr_display_surface_present(&surface.view) != ESP_OK) {
        return false;
    }
    s_brain_surface = surface;
    return true;
}

static void device_job_notice_tick(uint32_t now)
{
    const spoken_job_notice_t *notice = atomic_load(&s_job_notice);
    if (notice == NULL || s_brain_lock == NULL ||
        xSemaphoreTake(s_brain_lock, 0) != pdTRUE) return;
    if (!s_brain_surface.active && !atomic_load(&s_ota_active) &&
        jr_display_panel_is_on() &&
        device_show_job_notice_locked(notice->title, notice->body, now + 15000U)) {
        (void)atomic_compare_exchange_strong(&s_job_notice, &notice, NULL);
    }
    xSemaphoreGive(s_brain_lock);
}

static void device_spoken_job_result(jr_app_t *a, const jr_tool_result_t *result)
{
    const spoken_job_notice_t *notice = &kJobFailed;
    if (result->status == JR_TOOL_STATUS_OK) {
        cJSON *root = cJSON_Parse(result->response_json);
        const cJSON *body = cJSON_GetObjectItemCaseSensitive(root, "result");
        if (body == NULL) body = root;
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(body, "id");
        if (cJSON_IsString(id) && id->valuestring[0] != '\0') notice = &kJobQueued;
        cJSON_Delete(root);
    } else if (result->status == JR_TOOL_STATUS_NETWORK_ERROR ||
               result->status == JR_TOOL_STATUS_NOT_CONFIGURED ||
               result->status == JR_TOOL_STATUS_BOARD_UNREACHABLE) {
        notice = &kJobOffline;
    } else if (result->status == JR_TOOL_STATUS_BOARD_NOT_FOUND) {
        notice = &kJobUnknownProject;
    } else if (result->status == JR_TOOL_STATUS_BOARD_ARCHIVED) {
        notice = &kJobArchivedProject;
    } else if (result->status == JR_TOOL_STATUS_UNAVAILABLE) {
        notice = &kJobNoRoute;
    }
    atomic_store(&s_job_notice, notice);
    if (device_job_voice_open(a) &&
        result->session_gen == a->orch.session.session_gen) {
        /* The original tool call already got waiting_for_tap. This is a
         * separate device notification, not a second response to its call ID. */
        handle_say(notice->say);
    }
}

/* Runs only on the single voice owner task, after the orchestrator has
 * completed its current fixpoint. This avoids recursively injecting a result
 * while DispatchToolCall's command list is still being executed. */
void device_tool_drain_results(jr_app_t *a, uint64_t now)
{
    while (s_local_tool_count > 0U) {
        local_tool_result_t result =
            s_local_tool_results[s_local_tool_head];
        memset(&s_local_tool_results[s_local_tool_head], 0,
               sizeof(s_local_tool_results[s_local_tool_head]));
        s_local_tool_head = (s_local_tool_head + 1U) % LOCAL_TOOL_RESULT_CAP;
        s_local_tool_count--;

        device_tool_record_result(result.name, result.status, 0U, 0);
        if (jr_session_gen_is_stale(a->orch.session.session_gen,
                                    result.session_gen)) {
            atomic_fetch_add(&s_tool_diag.stale_dropped, 1U);
            memset(&result, 0, sizeof(result));
            continue;
        }
        jr_event_t event = jr_event(JR_EV_TOOL_RESULT_READY);
        event.call_id = result.call_id;
        event.call_id_text = result.call_id_text;
        event.tool_name = result.name;
        event.tool_response = result.response_json;
        event.session_gen = result.session_gen;
        jr_orch_inject(&a->orch, event, now);
        memset(&result, 0, sizeof(result));
    }

    if (s_job_submit_failed_gen != 0U) {
        if (s_job_submit_failed_gen == a->orch.session.session_gen && device_job_voice_open(a)) {
            handle_say("Tell Sir the job could not be sent.");
        }
        s_job_submit_failed_gen = 0U;
    }
    while (s_tool_poll_result != NULL && jr_tools_poll(s_tool_poll_result)) {
        jr_tool_result_t *result = s_tool_poll_result;
        if (result->call_id == LOCAL_WEATHER_CALL_ID) {
            weather_apply_result(result, (uint32_t)now);
            memset(result, 0, sizeof(*result));
            continue;
        }
        if (result->call_id == LOCAL_BOARD_CALL_ID) {
            device_gateway_note_result(result->status);
            board_apply_result(result);
            memset(result, 0, sizeof(*result));
            continue;
        }
        device_tool_record_result(result->name, result->status, result->duration_ms,
                                  result->http_status);
        if (strcmp(result->name, "second_opinion") != 0) {
            device_gateway_note_result(result->status);
        }
        if (strcmp(result->name, "delegate_task") == 0) {
            device_spoken_job_result(a, result);
            memset(result, 0, sizeof(*result));
            continue;
        }
        if (result->status == JR_TOOL_STATUS_CANCELLED) {
            atomic_fetch_add(&s_tool_diag.cancelled, 1U);
            memset(result, 0, sizeof(*result));
            continue;
        }
        if (result->status == JR_TOOL_STATUS_STALE ||
            jr_session_gen_is_stale(a->orch.session.session_gen,
                                    result->session_gen)) {
            atomic_fetch_add(&s_tool_diag.stale_dropped, 1U);
            memset(result, 0, sizeof(*result));
            continue;
        }

        jr_event_t event = jr_event(JR_EV_TOOL_RESULT_READY);
        event.call_id = result->call_id;
        event.call_id_text = result->call_id_text;
        event.tool_name = result->name;
        event.tool_response = result->response_json;
        event.session_gen = result->session_gen;
        jr_orch_inject(&a->orch, event, now);
        /* jr_orch_inject synchronously builds/sends the response before it
         * returns, so the owned buffer can be wiped immediately. */
        memset(result, 0, sizeof(*result));
    }
    device_job_notice_tick((uint32_t)now);
}


/* s_brain_lock must be held. The panel state and the pending authority are
 * cleared in the same transaction, so no remote writer can slip a replacement
 * card between a physical tap and submission. */
void device_tool_resolve_consent_locked(tool_consent_outcome_t outcome)
{
    if (!s_tool_consent.active || !s_brain_surface.local_owned) {
        return;
    }

    if (s_tool_consent.spoken_job) {
        if (outcome == TOOL_CONSENT_ALLOW) {
            if (atomic_load(&s_ota_active) || jr_display_update_visible()) {
                atomic_store(&s_job_notice, &kJobUpdating);
                atomic_fetch_add(&s_tool_diag.consent_denied, 1U);
            } else {
                const jr_tool_job_t job = {
                    .call_id = s_tool_consent.call_id,
                    .call_id_text = s_tool_consent.call_id_text,
                    .name = s_tool_consent.name,
                    .session_gen = s_tool_consent.session_gen,
                };
                atomic_fetch_add(&s_tool_diag.consent_approved, 1U);
                const esp_err_t submitted = atomic_load(&s_tool_diag.worker_ready)
                    ? jr_tools_submit_spoken_job(&job, s_tool_consent.args_json,
                                                s_tool_consent.work_item_id)
                    : ESP_ERR_INVALID_STATE;
                if (submitted == ESP_OK) {
                    atomic_fetch_add(&s_tool_diag.submitted, 1U);
                } else {
                    atomic_fetch_add(&s_tool_diag.submit_rejected, 1U);
                    atomic_store(&s_job_notice, &kJobFailed);
                    s_job_submit_failed_gen = s_tool_consent.session_gen;
                }
            }
        } else {
            const bool timeout = outcome == TOOL_CONSENT_TIMEOUT;
            atomic_store(&s_job_notice, timeout ? &kJobTimedOut : &kJobCancelled);
            atomic_fetch_add(&s_tool_diag.consent_denied, 1U);
            if (timeout) atomic_fetch_add(&s_tool_diag.consent_timed_out, 1U);
        }
    } else if (outcome == TOOL_CONSENT_ALLOW) {
        jr_tool_job_t job = {
            .call_id = s_tool_consent.call_id,
            .call_id_text = s_tool_consent.call_id_text,
            .name = s_tool_consent.name,
            .args_json = s_tool_consent.args_json,
            .session_gen = s_tool_consent.session_gen,
            .physical_confirmed = true,
        };
        esp_err_t submitted = atomic_load(&s_tool_diag.worker_ready)
            ? jr_tools_submit(&job) : ESP_ERR_INVALID_STATE;
        atomic_fetch_add(&s_tool_diag.consent_approved, 1U);
        if (submitted == ESP_OK) {
            atomic_fetch_add(&s_tool_diag.submitted, 1U);
            char think_cap[64];
            if (jr_tool_plain_caption(s_tool_consent.name, think_cap,
                                      sizeof think_cap) > 0U) {
                jr_display_caption_set(think_cap);
            }
        } else {
            jr_command_t failed = {
                .call_id = s_tool_consent.call_id,
                .call_id_text = s_tool_consent.call_id_text,
                .tool_name = s_tool_consent.name,
                .session_gen = s_tool_consent.session_gen,
            };
            atomic_fetch_add(&s_tool_diag.submit_rejected, 1U);
            device_tool_queue_local_error(&failed, submitted);
        }
    } else if (outcome == TOOL_CONSENT_DENY ||
               outcome == TOOL_CONSENT_TIMEOUT) {
        const bool timed_out = outcome == TOOL_CONSENT_TIMEOUT;
        device_tool_queue_error(
            s_tool_consent.call_id, s_tool_consent.call_id_text,
            s_tool_consent.name, s_tool_consent.session_gen,
            JR_TOOL_STATUS_CANCELLED,
            timed_out ? "consent_timeout" : "consent_denied",
            timed_out ? "Physical confirmation timed out"
                      : "User denied physical confirmation");
        atomic_fetch_add(&s_tool_diag.consent_denied, 1U);
        if (timed_out) {
            atomic_fetch_add(&s_tool_diag.consent_timed_out, 1U);
        }
    } else {
        /* Gemini cancelled the function or the session closed. Denial is the
         * safe outcome, but a cancelled Gemini call must not receive a late
         * toolResponse for an id the server has already withdrawn. */
        atomic_fetch_add(&s_tool_diag.consent_cancelled, 1U);
    }

    jr_display_surface_dismiss();
    s_brain_surface.active = false;
    s_brain_surface.local_owned = false;
    secure_zero(&s_tool_consent, sizeof(s_tool_consent));
    atomic_store(&s_tool_diag.consent_active, false);
    configASSERT(!jr_display_surface_is_active());
}

/* cJSON exposes decoded strings as NUL-terminated bytes. Reject an embedded
 * NUL escape instead of showing/queuing only a prefix of what the model said. */
static bool spoken_job_json_has_nul(const char *json)
{
    for (const char *p = json; *p; ++p) {
        if (*p == '\\' && p[1]) {
            if (strncmp(p + 1, "u0000", 5) == 0) return true;
            ++p;
        }
    }
    return false;
}

bool device_tool_present_consent(const jr_command_t *cmd, uint32_t now)
{
    const bool spoken = cmd->tool_name != NULL && strcmp(cmd->tool_name, "delegate_task") == 0;
    char text[JR_DISPLAY_JOB_GOAL_CAP] = {0};
    _Static_assert(JR_DISPLAY_JOB_GOAL_MAX == 120U, "update spoken prompts and refusal");
    _Static_assert(sizeof text <= sizeof s_tool_consent.args_json, "approval must not clip");
    const char *json = cmd->tool_args ? cmd->tool_args : "{}";
    cJSON *args = cJSON_ParseWithOpts(json, NULL, true);
    cJSON *item = cJSON_GetObjectItemCaseSensitive(args, spoken ? "goal" : "note");
    const bool valid = cJSON_IsObject(args) && item != NULL && args->child == item &&
        item->next == NULL && cJSON_IsString(item) && item->valuestring != NULL &&
        (spoken ? !spoken_job_json_has_nul(json) && jr_display_job_text_valid(item->valuestring)
                : strnlen(item->valuestring, 48U) < 48U &&
                  brain_render_text_safe(item->valuestring, JR_DISPLAY_SURFACE_BODY_CAP, true));
    if (valid) strlcpy(text, item->valuestring, sizeof text);
    if (cJSON_IsString(item) && item->valuestring != NULL) {
        secure_zero(item->valuestring, strlen(item->valuestring));
    }
    cJSON_Delete(args);
    if (!valid) {
        device_tool_queue_error(
            cmd->call_id, cmd->call_id_text, cmd->tool_name, cmd->session_gen,
            JR_TOOL_STATUS_INVALID_ARGS, "consent_unrenderable",
            spoken ? "Job must fit the glass in 120 characters of plain text."
                   : "Note must fit exactly on the physical confirmation panel");
        return true;
    }
    if (s_brain_lock == NULL ||
        xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(50)) != pdTRUE) {
        device_tool_queue_error(
            cmd->call_id, cmd->call_id_text, cmd->tool_name, cmd->session_gen,
            JR_TOOL_STATUS_INTERNAL_ERROR, "consent_unavailable",
            "Physical confirmation is unavailable");
        secure_zero(text, sizeof text);
        return true;
    }
    const bool updating = atomic_load(&s_ota_active) ||
                          (spoken && jr_display_update_visible());
    if (updating || s_tool_consent.active || s_brain_surface.local_owned) {
        xSemaphoreGive(s_brain_lock);
        device_tool_queue_error(
            cmd->call_id, cmd->call_id_text, cmd->tool_name, cmd->session_gen,
            JR_TOOL_STATUS_CANCELLED, spoken && updating ? "update_in_progress" : "consent_busy",
            spoken && updating ? "Update in progress; the job was not sent."
                               : "Another physical confirmation is pending");
        secure_zero(text, sizeof text);
        return true;
    }

    /* A deterministic test frame suppresses the ordinary surface compositor,
     * and the touch challenge consumes taps before cards. A security prompt
     * must therefore take exclusive local ownership of both lanes. */
    atomic_store(&s_touch_challenge_start_requested, false);
    atomic_store(&s_touch_challenge_cancel_requested, false);
    atomic_store(&s_touch_challenge_active, false);
    atomic_store(&s_touch_challenge_restore_ms, 0U);
    jr_display_nav_shade(false);
    if (jr_display_set_test_pattern(JR_DISPLAY_TEST_OFF) != ESP_OK) {
        xSemaphoreGive(s_brain_lock);
        device_tool_queue_error(
            cmd->call_id, cmd->call_id_text, cmd->tool_name, cmd->session_gen,
            JR_TOOL_STATUS_INTERNAL_ERROR, "consent_unavailable",
            "Physical confirmation display is unavailable");
        secure_zero(text, sizeof text);
        return true;
    }

    /* Security prompts outrank optional Desk cards. Preemption is atomic under
     * the same Brain -> display lock order used by remote present/dismiss. */
    if (s_brain_surface.active || jr_display_surface_is_active()) {
        jr_display_surface_dismiss();
        s_brain_surface.active = false;
    }
    brain_surface_state_t surface = {0};
    surface.active = true;
    surface.local_owned = true;
    surface.expires_ms = now + (spoken ? SPOKEN_JOB_APPROVAL_MS : TOOL_CONSENT_TIMEOUT_MS);
    surface.view.kind = JR_DISPLAY_SURFACE_CONSENT;
    surface.view.action_count = 2U;
    strlcpy(surface.session, "device", sizeof(surface.session));
    strlcpy(surface.id, spoken ? "job-approval" : "memory-consent", sizeof surface.id);
    if (!spoken) {
        strlcpy(surface.view.title, "SAVE MEMORY?", sizeof surface.view.title);
        strlcpy(surface.view.body, text, sizeof surface.view.body);
        strlcpy(surface.action_ids[0], "deny", sizeof surface.action_ids[0]);
        strlcpy(surface.action_ids[1], "allow", sizeof surface.action_ids[1]);
        strlcpy(surface.view.action_labels[0], "DENY", sizeof surface.view.action_labels[0]);
        strlcpy(surface.view.action_labels[1], "ALLOW", sizeof surface.view.action_labels[1]);
    }

    const esp_err_t shown = spoken ? jr_display_job_approval_present(text)
                                  : jr_display_surface_present(&surface.view);
    if (shown != ESP_OK) {
        xSemaphoreGive(s_brain_lock);
        device_tool_queue_error(
            cmd->call_id, cmd->call_id_text, cmd->tool_name, cmd->session_gen,
            JR_TOOL_STATUS_INTERNAL_ERROR, "consent_unavailable",
            "Physical confirmation could not be displayed");
        secure_zero(text, sizeof text);
        secure_zero(&surface, sizeof(surface));
        return true;
    }

    secure_zero(&s_tool_consent, sizeof(s_tool_consent));
    s_tool_consent.active = true;
    s_tool_consent.spoken_job = spoken;
    s_tool_consent.call_id = cmd->call_id;
    s_tool_consent.session_gen = cmd->session_gen;
    s_tool_consent.expires_ms = surface.expires_ms;
    s_tool_consent.presented_ms = now;
    strlcpy(s_tool_consent.call_id_text,
            cmd->call_id_text ? cmd->call_id_text : "",
            sizeof(s_tool_consent.call_id_text));
    strlcpy(s_tool_consent.name, cmd->tool_name ? cmd->tool_name : "remember",
            sizeof(s_tool_consent.name));
    strlcpy(s_tool_consent.args_json, spoken ? text : json,
            sizeof(s_tool_consent.args_json));
    if (spoken) {
        uint32_t nonce[3];
        esp_fill_random(nonce, sizeof nonce);
        snprintf(s_tool_consent.work_item_id, sizeof s_tool_consent.work_item_id,
                 "nano-%08" PRIx32 "%08" PRIx32 "%08" PRIx32,
                 nonce[0], nonce[1], nonce[2]);
    }
    s_brain_surface = surface;
    secure_zero(text, sizeof text);
    secure_zero(&surface, sizeof(surface));
    atomic_store(&s_tool_diag.consent_active, true);
    atomic_fetch_add(&s_tool_diag.consent_prompted, 1U);
    configASSERT(s_brain_surface.active == jr_display_surface_is_active());
    xSemaphoreGive(s_brain_lock);
    if (spoken) {
        jr_mood_poke_awake(&s_mood, now);
        local_tool_result_t *slot = device_tool_queue_slot(
            cmd->call_id, cmd->call_id_text, cmd->tool_name, cmd->session_gen, JR_TOOL_STATUS_OK);
        if (slot != NULL) {
            strlcpy(slot->response_json,
                    "{\"status\":\"waiting_for_tap\",\"message\":\"Tap START on the glass. The job has not been sent.\"}",
                    sizeof slot->response_json);
        }
    }
    return true;
}

bool device_tool_cancel_pending_consent(uint32_t call_id,
                                               const char *call_id_text)
{
    if (s_brain_lock == NULL ||
        xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        return false;
    }
    bool matches = false;
    if (s_tool_consent.active && !s_tool_consent.spoken_job) {
        if (call_id_text != NULL && call_id_text[0] != '\0' &&
            s_tool_consent.call_id_text[0] != '\0') {
            matches = strcmp(call_id_text, s_tool_consent.call_id_text) == 0;
        } else {
            matches = call_id != 0U && call_id == s_tool_consent.call_id;
        }
    }
    if (matches) {
        device_tool_resolve_consent_locked(TOOL_CONSENT_CANCEL);
    }
    xSemaphoreGive(s_brain_lock);
    return matches;
}

void device_tool_abort_pending_consent(void)
{
    if (s_brain_lock != NULL &&
        xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (s_tool_consent.active && !s_tool_consent.spoken_job) {
            device_tool_resolve_consent_locked(TOOL_CONSENT_CANCEL);
        }
        xSemaphoreGive(s_brain_lock);
    }
}
