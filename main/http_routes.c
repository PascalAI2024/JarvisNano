/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * http_routes.c — the HTTP control plane of the composition root.
 *
 * Every route the desk, the dashboard and the bench talk to. Handlers parse
 * and authenticate, then post bounded commands into the voice task's lanes;
 * none of them owns realtime state (ARCHITECTURE.md, Ownership). Split out
 * of main.c on 2026-09-02 with no behavior change; the helpers that only
 * handlers use stay static here.
 */
#include "app.h"
#include "request_timing.h"
#include "esp_rom_crc.h"
#include "esp_rom_sys.h"
#include "jr_dsp/audio_power.h"
#include "jr_probe/gpio_probe.h"
#include "esp_core_dump.h"
#include "esp_netif.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "lwip/stats.h"
#include <stddef.h>

/* THE FPS FLOOR FOLLOWS THE CADENCE. Health and probation both ask for a
 * live frame rate, but since 2026-09-02 the ladder deliberately renders at
 * 6 or 3 fps when resting — and a device boots muted, which is a watch in
 * five seconds. A floor that ignored the requested cadence would fail an
 * image for doing exactly what it was told; below the floor the request
 * itself is the promise, and the flush-progress check still catches a
 * renderer that has actually stopped. */
static unsigned display_fps_floor(unsigned live_floor)
{
    const unsigned requested = jr_display_render_fps();
    if (requested < live_floor) {
        return requested <= 2U ? 1U : 2U;
    }
    return live_floor;
}

static const char *TAG = "jarvis_v5";

extern const unsigned char diagnostics_html_start[]
    asm("_binary_diagnostics_html_start");
extern const unsigned char diagnostics_html_end[]
    asm("_binary_diagnostics_html_end");

/* ======================================================================== *
 *  diag HTTP: snapshot + /api/debug/say + /api/debug/gain                  *
 * ======================================================================== */
static bool pairing_token_required(httpd_req_t *req);
static bool agent_require_auth(httpd_req_t *req);
static bool companion_query_u64(const char *value, uint64_t *out);

static _Atomic uint32_t s_companion_audio_expected_seq = 1U;
static _Atomic uint32_t s_companion_audio_last_seq;
static _Atomic uint32_t s_companion_audio_last_accepted;
static _Atomic bool s_companion_audio_last_end;
static _Atomic uint32_t s_companion_audio_lease_id;

#define COMPANION_INPUT_MIN_SAMPLES 512U
#define COMPANION_INPUT_MAX_SAMPLES 8192U
#define COMPANION_OUTPUT_MAX_BYTES 16384U

static const char *operator_owner_name(operator_mode_owner_t owner)
{
    switch (owner) {
    case OPERATOR_OWNER_CODEX: return "codex";
    case OPERATOR_OWNER_ZEROCHAT: return "zerochat";
    default: return "normal";
    }
}

static const char *net_ps_level_name(jr_net_ps_level_t ps)
{
    switch (ps) {
    case JR_NET_PS_MAX:  return "max";
    case JR_NET_PS_MIN:  return "min";
    case JR_NET_PS_NONE:
    default:             return "none";
    }
}

static void http_note_activity(void)
{
    uint32_t ms = (uint32_t)(esp_timer_get_time() / 1000);
    if (ms == 0U) {
        ms = 1U;
    }
    atomic_store(&s_http_last_activity_ms, ms);
}

static bool zerochat_operator_active(uint32_t now_ms)
{
    return operator_mode_active(now_ms) &&
           atomic_load(&s_operator_mode_owner) == OPERATOR_OWNER_ZEROCHAT;
}

static esp_err_t diag_get_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) {
        return ESP_OK;
    }
    const jr_state_snapshot_t *s = jr_orch_snapshot(&s_app.orch);
    uint64_t now = jr_clock_now_ms(&s_app.clock);
    uint32_t now32 = (uint32_t)now;
    bool voice_alive = s_voice_task_running &&
                       (uint32_t)(now32 - s_voice_task_heartbeat_ms) < 1000;
    jr_state_t phase = jr_orch_phase(&s_app.orch);
    bool voice_armed = phase != JR_ST_IDLE && phase != JR_ST_DRAINING &&
                       phase != JR_ST_FATAL;
    /* Always 0: this firmware is always-ready listening (VOICE_ALWAYS_READY),
     * so there is no listen window to count down. The deadline it used to read
     * was assigned only ever 0 at four sites. Kept as a field so existing
     * tooling keeps parsing; do not build a countdown rim on it. */
    const uint32_t auto_idle_ms = 0U;
    uint32_t audio_until = atomic_load(&s_audio_diag_until_ms);
    bool audio_diag_running = (int32_t)(audio_until - now32) > 0;
    unsigned stack_hwm = s_voice_task ?
        (unsigned)uxTaskGetStackHighWaterMark(s_voice_task) : 0;
    bool tools_ready = atomic_load(&s_tool_diag.worker_ready);
    bool tools_configured = tools_ready && device_gateway_usable();
    /* Transcript tail, defanged for direct embedding: quotes, backslashes and
     * control bytes become spaces. Lossy on purpose — this is a diag peek, not
     * a transcript API. */
    char said_safe[128];   /* httpd stack is the tight one; clip, don't grow */
    for (size_t i = 0; i < sizeof said_safe; ++i) {
        char ch = s_last_said[i];
        said_safe[i] = (ch != '\0' && (ch == '"' || ch == '\\' ||
                        (unsigned char)ch < 0x20)) ? ' ' : ch;
        if (ch == '\0') break;
    }
    said_safe[sizeof said_safe - 1] = '\0';
    char buf[2304];
    int n = snprintf(buf, sizeof buf,
        "{\"phase\":\"%s\",\"transitions\":%u,\"deaths\":%u,\"reconnects\":%u,"
        "\"fail_count\":%u,\"last_reason\":\"%s\",\"last_error_kind\":%d,"
        "\"aec_us\":%u,\"ws_connected\":%s,\"capturing\":%s,"
        "\"voice_armed\":%s,\"always_ready\":true,"
        "\"privacy_paused\":%s,\"auto_idle_ms\":%u,\"shade_open\":%s,"
        "\"audio_diag_queued\":%s,\"audio_diag_running\":%s,"
        "\"uptime_ms\":%llu,\"voice_task_running\":%s,\"voice_task_alive\":%s,"
        "\"voice_stack_hwm\":%u,\"free_internal_heap\":%u,"
        "\"largest_internal_block\":%u,\"free_psram\":%u,"
        "\"tx_queue_depth\":%u,\"tx_would_block\":%u,\"tx_drops\":%u,"
        "\"rx_parse_errors\":%u,\"rx_alloc_failures\":%u,\"mic_rms\":%.1f,"
        "\"vad_floor\":%.1f,\"vad_starts\":%u,\"vad_ends\":%u,"
        "\"barge_enabled\":%s,\"barge_candidates\":%u,\"barge_events\":%u,"
        "\"activity_open\":%s,\"playback_pending\":%s,\"dac_muted\":%s,"
        "\"terminal_pending\":%s,"
        "\"rx_frames\":%u,\"audio_chunks\":%u,"
        "\"audio_samples\":%u,\"audio_dropped_samples\":%u,"
        "\"text_parts\":%u,\"turn_complete\":%u,"
        "\"generation_complete\":%u,\"server_errors\":%u,"
        "\"last_said\":\"%.120s\","
        "\"tools\":{\"execution\":\"on_device\",\"worker_ready\":%s,"
        "\"configured\":%s,\"declared\":%u,\"last_tool\":\"%s\","
        "\"last_status\":\"%s\","
        "\"last_http_status\":%d,\"last_duration_ms\":%u,"
        "\"calls_received\":%u,\"submitted\":%u,\"submit_rejected\":%u,"
        "\"completed\":%u,\"succeeded\":%u,\"failed\":%u,"
        "\"cancelled\":%u,\"stale_dropped\":%u,\"responses_sent\":%u,"
        "\"response_send_failed\":%u,\"consent_active\":%s,"
        "\"consent_prompted\":%u,\"consent_approved\":%u,"
        "\"consent_denied\":%u,\"consent_timed_out\":%u,"
        "\"consent_cancelled\":%u}}",
        jr_state_name(s->phase), (unsigned)s->transitions, (unsigned)s->deaths,
        (unsigned)s->reconnects, (unsigned)s->fail_count,
        jr_event_name(s->last_reason), (int)s->last_error_kind,
        (unsigned)jr_audio_last_aec_us(),
        s_app.ws.state(s_app.ws.ctx) == JR_WS_OPEN ? "true" : "false",
        s_app.io.capturing ? "true" : "false",
        voice_armed ? "true" : "false",
        atomic_load(&s_voice_privacy_paused) ? "true" : "false",
        (unsigned)auto_idle_ms,
        jr_display_nav_overlay() == JR_DISPLAY_OVERLAY_SHADE ? "true" : "false",
        atomic_load(&s_audio_diag_requested) ? "true" : "false",
        audio_diag_running ? "true" : "false",
        (unsigned long long)now,
        s_voice_task_running ? "true" : "false",
        voice_alive ? "true" : "false",
        stack_hwm,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
        (unsigned)jr_gemini_txq_depth(&s_app.client),
        (unsigned)s_app.client.live.tx_would_block,
        (unsigned)s_app.client.live.tx_drops,
        (unsigned)s_app.client.live.rx_parse_errors,
        (unsigned)s_app.client.live.rx_alloc_failures,
        (double)s_app.mic_rms,
        (double)s_app.turn.noise_floor,
        (unsigned)s_app.vad_starts,
        (unsigned)s_app.vad_ends,
        s_local_barge_enabled ? "true" : "false",
        (unsigned)s_app.barge_candidates,
        (unsigned)s_app.barge_events,
        s_app.io.activity_open ? "true" : "false",
        jr_audio_playback_pending() ? "true" : "false",
        jr_audio_dac_muted() ? "true" : "false",
        s_app.terminal_pending ? "true" : "false",
        (unsigned)s_app.rx_frames,
        (unsigned)s_app.rx_audio_chunks,
        (unsigned)s_app.rx_audio_samples,
        (unsigned)s_app.rx_audio_dropped_samples,
        (unsigned)s_app.rx_text_parts,
        (unsigned)s_app.rx_turn_complete,
        (unsigned)s_app.rx_generation_complete,
        (unsigned)s_app.rx_errors,
        said_safe,
        tools_ready ? "true" : "false",
        tools_configured ? "true" : "false",
        (unsigned)device_declared_tools(),
        device_tool_last_name(),
        device_tool_last_status(),
        atomic_load(&s_tool_diag.last_http_status),
        (unsigned)atomic_load(&s_tool_diag.last_duration_ms),
        (unsigned)atomic_load(&s_tool_diag.calls_received),
        (unsigned)atomic_load(&s_tool_diag.submitted),
        (unsigned)atomic_load(&s_tool_diag.submit_rejected),
        (unsigned)atomic_load(&s_tool_diag.completed),
        (unsigned)atomic_load(&s_tool_diag.succeeded),
        (unsigned)atomic_load(&s_tool_diag.failed),
        (unsigned)atomic_load(&s_tool_diag.cancelled),
        (unsigned)atomic_load(&s_tool_diag.stale_dropped),
        (unsigned)atomic_load(&s_tool_diag.responses_sent),
        (unsigned)atomic_load(&s_tool_diag.response_send_failed),
        atomic_load(&s_tool_diag.consent_active) ? "true" : "false",
        (unsigned)atomic_load(&s_tool_diag.consent_prompted),
        (unsigned)atomic_load(&s_tool_diag.consent_approved),
        (unsigned)atomic_load(&s_tool_diag.consent_denied),
        (unsigned)atomic_load(&s_tool_diag.consent_timed_out),
        (unsigned)atomic_load(&s_tool_diag.consent_cancelled));
    if (n < 0 || (size_t)n >= sizeof buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "status encoding failed");
        return ESP_OK;
    }
    size_t response_len = (size_t)n;
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, buf, response_len);
    return ESP_OK;
}

static esp_err_t dashboard_handler(httpd_req_t *req)
{
    http_note_activity();
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
    httpd_resp_set_hdr(req, "Content-Security-Policy",
        "default-src 'self'; style-src 'self' 'unsafe-inline'; "
        "script-src 'self' 'unsafe-inline'; connect-src 'self'; "
        "img-src 'none'; object-src 'none'; base-uri 'none'; "
        "form-action 'none'; frame-ancestors 'none'");
    size_t length = (size_t)(diagnostics_html_end - diagnostics_html_start);
    if (length > 0U && diagnostics_html_start[length - 1U] == '\0') {
        length--;
    }
    return httpd_resp_send(req, (const char *)diagnostics_html_start, length);
}

static bool query_int(httpd_req_t *req, const char *key, int *out)
{
    char q[256];
    if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK) {
        return false;
    }
    char v[32];
    if (httpd_query_key_value(q, key, v, sizeof v) != ESP_OK) {
        return false;
    }
    *out = atoi(v);
    return true;
}

static bool query_str(httpd_req_t *req, const char *key, char *out, size_t cap)
{
    char q[256];
    if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK) {
        return false;
    }
    return httpd_query_key_value(q, key, out, cap) == ESP_OK && out[0] != '\0';
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') { return c - '0'; }
    if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
    if (c >= 'A' && c <= 'F') { return c - 'A' + 10; }
    return -1;
}

/* esp_http_server extracts the raw query value but does not percent-decode it.
 * Decode in place so the diagnostic endpoint sends the words the caller
 * supplied rather than making Gemini pronounce "%20". */
static bool url_decode_in_place(char *s)
{
    char *src = s;
    char *dst = s;
    while (*src != '\0') {
        if (*src == '+') {
            *dst++ = ' ';
            src++;
            continue;
        }
        if (*src == '%') {
            int hi = hex_nibble(src[1]);
            int lo = src[1] != '\0' ? hex_nibble(src[2]) : -1;
            if (hi < 0 || lo < 0) {
                return false;
            }
            *dst++ = (char)((hi << 4) | lo);
            src += 3;
            continue;
        }
        *dst++ = *src++;
    }
    *dst = '\0';
    return true;
}

/* Mutating diagnostics remain intentionally trusted-LAN rather than bearer
 * authenticated, but they are POST-only and require a non-simple intent
 * header. That blocks link prefetchers and drive-by cross-origin form/fetch
 * requests while keeping the bench CLI and same-origin cockpit usable. */
static bool control_intent_required(httpd_req_t *req)
{
    static const char *header = "X-JarvisNano-Control";
    char value[8] = {0};
    size_t length = httpd_req_get_hdr_value_len(req, header);
    if (length != 1U ||
        httpd_req_get_hdr_value_str(req, header, value, sizeof value) != ESP_OK ||
        strcmp(value, "1") != 0) {
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"explicit local control intent required\"}");
        return false;
    }
    if (atomic_load(&s_tool_diag.consent_active) &&
        strcmp(req->uri, "/api/brain/inbox") != 0) {
        httpd_resp_set_status(req, "423 Locked");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"physical consent owns controls\"}");
        return false;
    }
    return true;
}

/* POST /api/debug/briefing — the morning glance, now, from the bench. */
static esp_err_t briefing_post_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    morning_briefing_force();
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true,\"briefing\":\"delivered\"}");
}

static esp_err_t say_get_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    char q[256];
    char text[200] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK ||
        httpd_query_key_value(q, "text", text, sizeof text) != ESP_OK ||
        text[0] == '\0') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing ?text=");
        return ESP_OK;
    }
    if (!url_decode_in_place(text) || text[0] == '\0') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid ?text= encoding");
        return ESP_OK;
    }
    if (atomic_load(&s_voice_privacy_paused) || s_flip_muted) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"privacy muted\"}");
    }
    /* Hand off to the single-writer app task. Never report success when the
     * queue/task is unavailable; diagnostics must describe reality. */
    if (s_say_q == NULL || !s_voice_task_running ||
        xQueueSend(s_say_q, text, 0) != pdTRUE) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"voice queue unavailable\"}");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true}");
    return ESP_OK;
}

/* POST /api/debug/timer — bench control for the on-device timer bank.
 * Supports ?sec=N[&label=...][&silent=1] | ?focus=25[&label=...][&silent=1] |
 * ?cancel=1[&label=...] | ?dismiss=1.
 * Marshals onto voice_task via s_timer_mux + s_debug_timer_req; never touches
 * privacy or operator lease. */
static esp_err_t debug_timer_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    int sec = -1;
    int focus_min = -1;
    int cancel = 0;
    int dismiss = 0;
    int silent_v = 0;
    const bool have_sec = query_int(req, "sec", &sec);
    const bool have_focus = query_int(req, "focus", &focus_min);
    const bool have_cancel = query_int(req, "cancel", &cancel) && cancel != 0;
    const bool have_dismiss = query_int(req, "dismiss", &dismiss) && dismiss != 0;
    const bool silent = query_int(req, "silent", &silent_v) && silent_v != 0;

    char label[JR_TIMER_LABEL_CAP] = {0};
    char q[160] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK) {
        char raw[48] = {0};
        if (httpd_query_key_value(q, "label", raw, sizeof raw) == ESP_OK &&
            url_decode_in_place(raw)) {
            strlcpy(label, raw, sizeof label);
        }
    }

    timer_debug_req_t dreq = {0};
    const char *action = NULL;
    if (have_dismiss) {
        dreq.kind = TIMER_REQ_DISMISS;
        action = "dismiss";
    } else if (have_cancel) {
        dreq.kind = TIMER_REQ_CANCEL;
        strlcpy(dreq.label, label[0] != '\0' ? label : "all", sizeof dreq.label);
        action = "cancel";
    } else if (have_focus) {
        if (focus_min == 0) {
            focus_min = 25;
        }
        if (focus_min < 1 || focus_min > 720) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                "focus must be 1..720 minutes");
            return ESP_OK;
        }
        dreq.kind = TIMER_REQ_FOCUS;
        dreq.seconds = (uint32_t)focus_min * 60U;
        dreq.silent = silent;
        strlcpy(dreq.label, label[0] != '\0' ? label : "FOCUS", sizeof dreq.label);
        action = "focus";
    } else if (have_sec || label[0] != '\0') {
        if (have_sec && (sec < 0 || sec > (int)JR_TIMER_MAX_S)) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                "sec must be 0..43200");
            return ESP_OK;
        }
        dreq.kind = TIMER_REQ_SET;
        dreq.seconds = have_sec ? (uint32_t)sec : 0U;
        dreq.silent = silent;
        strlcpy(dreq.label, label, sizeof dreq.label);
        action = "set";
    } else {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "need sec=N, focus=M, cancel=1, or dismiss=1");
        return ESP_OK;
    }

    portENTER_CRITICAL(&s_timer_mux);
    s_debug_timer_req_data = dreq;
    portEXIT_CRITICAL(&s_timer_mux);
    atomic_store(&s_debug_timer_req, (uint32_t)dreq.kind);

    char body[128];
    int n = snprintf(body, sizeof body,
                     "{\"ok\":true,\"queued\":\"%s\",\"sec\":%u,\"silent\":%s}",
                     action, (unsigned)dreq.seconds,
                     dreq.silent ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

/* POST /api/desk/mode?mode=normal|focus|on_air|breathe[&minutes=..][&pattern=..]
 * [&cycles=..][&label=..][&silent=0|1] — control-gated Desk Copilot 3.5 mode. */
static esp_err_t desk_mode_post_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    char q[256] = {0};
    char mode_str[24] = {0};
    char pat_str[24] = {0};
    char label[JR_DESK_LABEL_CAP] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK) {
        if (httpd_query_key_value(q, "mode", mode_str, sizeof mode_str) == ESP_OK) {
            (void)url_decode_in_place(mode_str);
        }
        if (httpd_query_key_value(q, "pattern", pat_str, sizeof pat_str) == ESP_OK) {
            (void)url_decode_in_place(pat_str);
        }
        char raw_lbl[48] = {0};
        if (httpd_query_key_value(q, "label", raw_lbl, sizeof raw_lbl) == ESP_OK &&
            url_decode_in_place(raw_lbl)) {
            strlcpy(label, raw_lbl, sizeof label);
        }
    }

    jr_desk_mode_t mode = JR_DESK_NORMAL;
    if (!desk_mode_parse_name(mode_str, &mode)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "mode must be normal, focus, on_air, or breathe");
        return ESP_OK;
    }
    int minutes = 0;
    const bool have_min = query_int(req, "minutes", &minutes);
    if (have_min && (minutes < 0 || minutes > 720)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "minutes must be 0..720");
        return ESP_OK;
    }
    jr_breathe_pattern_t pat = JR_BREATHE_BOX;
    if (pat_str[0] != '\0' && !desk_breathe_parse_pattern(pat_str, &pat)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "pattern must be box, calm, or energize");
        return ESP_OK;
    }
    int cycles = 0;
    const bool have_cyc = query_int(req, "cycles", &cycles);
    if (have_cyc && (cycles < 1 || cycles > 8)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "cycles must be 1..8");
        return ESP_OK;
    }
    int silent_v = 0;
    const bool silent = query_int(req, "silent", &silent_v) && silent_v != 0;

    desk_mode_req_t dreq = {
        .mode = mode,
        .duration_s = have_min ? (uint32_t)minutes * 60U : 0U,
        .pattern = pat,
        .cycles = have_cyc ? (uint8_t)cycles : 0U,
        .silent = silent || (mode == JR_DESK_ON_AIR),
    };
    strlcpy(dreq.label, label, sizeof dreq.label);
    desk_mode_request_async(&dreq);

    desk_mode_snap_t cur = {0};
    desk_mode_snapshot(&cur);
    uint32_t rem_s = 0U;
    if (mode == JR_DESK_ON_AIR) {
        rem_s = dreq.duration_s;
    } else if (mode == JR_DESK_FOCUS) {
        rem_s = dreq.duration_s > 0U ? dreq.duration_s : JR_DESK_FOCUS_DEFAULT_S;
    } else if (mode == JR_DESK_BREATHE) {
        const uint32_t cyc = dreq.cycles > 0U
            ? (uint32_t)dreq.cycles : (uint32_t)JR_DESK_BREATHE_DEFAULT_CYCLES;
        const uint32_t cyc_s = pat == JR_BREATHE_CALM ? 19U
                             : pat == JR_BREATHE_ENERGIZE ? 10U : 16U;
        rem_s = cyc * cyc_s;
    }

    char body[192];
    int n = snprintf(body, sizeof body,
                     "{\"ok\":true,\"mode\":\"%s\",\"rem_s\":%u,"
                     "\"sessions_today\":%u,\"minutes_today\":%u,"
                     "\"breathe_phase\":\"%s\"}",
                     desk_mode_api_name(mode), (unsigned)rem_s,
                     (unsigned)cur.sessions_today, (unsigned)cur.minutes_today,
                     mode == JR_DESK_BREATHE ? "inhale" : "");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

/* POST /api/debug/stopwatch?action=start|stop|lap|reset — control-gated. */
static esp_err_t debug_stopwatch_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    char q[64] = {0};
    char action[16] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK ||
        httpd_query_key_value(q, "action", action, sizeof action) != ESP_OK ||
        action[0] == '\0') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "action=start|stop|lap|reset required");
        return ESP_OK;
    }
    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    stopwatch_snap_t snap = {0};
    if (!device_stopwatch_action(action, now_ms, &snap)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "action must be start|stop|lap|reset");
        return ESP_OK;
    }
    atomic_store(&s_glass_poke_req, true);
    char body[192];
    int n = snprintf(body, sizeof body,
                     "{\"ok\":true,\"active\":%s,\"running\":%s,"
                     "\"elapsed_ms\":%u,\"laps\":[",
                     snap.active ? "true" : "false",
                     snap.running ? "true" : "false",
                     (unsigned)snap.elapsed_ms);
    for (uint8_t i = 0U; i < snap.lap_count && i < JR_STOPWATCH_MAX_LAPS &&
                         n > 0 && (size_t)n < sizeof body - 16U; ++i) {
        n += snprintf(body + n, sizeof body - (size_t)n, "%s%u",
                      i == 0U ? "" : ",", (unsigned)snap.laps_ms[i]);
    }
    if (n > 0 && (size_t)n + 3U < sizeof body) {
        n += snprintf(body + n, sizeof body - (size_t)n, "]}");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

/* POST /api/glass — Command Deck glass switcher & HBM/UI-sounds/Holo toggle.
 * Optional query params: screen, style, character, hbm=0|1, ui_sounds=0|1, holo=0|1.
 * STRICT INVARIANT: never touches privacy/mute or operator lease state. */
static esp_err_t glass_post_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    char q[160] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK || q[0] == '\0') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "need screen, style, character, hbm, ui_sounds, or holo");
        return ESP_OK;
    }
    char scr_raw[24] = {0};
    char sty_raw[24] = {0};
    char character_raw[12] = {0};
    const esp_err_t parsed = httpd_query_key_value(q, "character", character_raw, sizeof character_raw);
    const bool have_character = parsed != ESP_ERR_NOT_FOUND;
    const int character = parsed == ESP_OK ? jr_display_character_index(character_raw) : -1;
    const bool have_scr = httpd_query_key_value(q, "screen", scr_raw, sizeof scr_raw) == ESP_OK &&
                          scr_raw[0] != '\0';
    const bool have_sty = httpd_query_key_value(q, "style", sty_raw, sizeof sty_raw) == ESP_OK &&
                          sty_raw[0] != '\0';
    int hbm_v = -1;
    int ui_v = -1;
    int holo_v = -1;
    const bool have_hbm = query_int(req, "hbm", &hbm_v);
    const bool have_ui = query_int(req, "ui_sounds", &ui_v);
    const bool have_holo = query_int(req, "holo", &holo_v);

    jr_display_space_t sp = jr_display_nav_space();
    jr_watch_style_t ws = jr_display_watch_style();
    if ((!have_scr && !have_sty && !have_character && !have_hbm && !have_ui && !have_holo) ||
        (have_character && character < 0) ||
        (have_scr && !device_parse_glass_screen(scr_raw, &sp)) ||
        (have_sty && !device_parse_watch_style(sty_raw, &ws)) ||
        (have_hbm && hbm_v != 0 && hbm_v != 1) ||
        (have_ui && ui_v != 0 && ui_v != 1) ||
        (have_holo && holo_v != 0 && holo_v != 1)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "invalid screen/style/character/hbm/ui_sounds/holo parameter");
        return ESP_OK;
    }

    if (have_character && !shell_set_character((uint8_t)character)) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "character was not saved");
        return ESP_OK;
    }
    if (have_sty) {
        jr_display_watch_style_set(ws);
        persist_watch_style((uint8_t)ws);
    }
    if (have_scr) {
        jr_display_nav_set(sp);
    }
    if (have_ui) {
        ui_sounds_set(ui_v != 0);
    }
    if (have_holo) {
        jr_display_holo_set(holo_v != 0);
        persist_holo_enabled(holo_v != 0);
    }
    bool ok = true;
    const char *reason = NULL;
    if (have_hbm) {
        const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        if (!device_sunlight_set(hbm_v != 0, now_ms, &reason)) {
            ok = false;
        }
    }
    if (have_scr || have_sty) {
        jr_display_bloom();
    }
    atomic_store(&s_glass_poke_req, true);

    char body[256];
    int n = 0;
    if (ok) {
        n = snprintf(body, sizeof body,
            "{\"ok\":true,\"screen\":\"%s\",\"watch_style\":\"%s\",\"character\":\"%s\","
            "\"hbm\":%s,\"ui_sounds\":%s,\"holo\":%s}",
            device_glass_space_name(jr_display_nav_space()),
            jr_display_watch_style_name(jr_display_watch_style()),
            jr_display_character_name(jr_display_character()),
            jr_display_get_hbm() ? "true" : "false",
            atomic_load(&s_ui_sounds) ? "true" : "false",
            jr_display_holo_get() ? "true" : "false");
    } else {
        httpd_resp_set_status(req, "409 Conflict");
        n = snprintf(body, sizeof body,
            "{\"ok\":false,\"reason\":\"%s\",\"screen\":\"%s\","
            "\"watch_style\":\"%s\",\"character\":\"%s\",\"hbm\":%s,\"ui_sounds\":%s,\"holo\":%s}",
            reason ? reason : "refused",
            device_glass_space_name(jr_display_nav_space()),
            jr_display_watch_style_name(jr_display_watch_style()),
            jr_display_character_name(jr_display_character()),
            jr_display_get_hbm() ? "true" : "false",
            atomic_load(&s_ui_sounds) ? "true" : "false",
            jr_display_holo_get() ? "true" : "false");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

static esp_err_t notes_send_json(httpd_req_t *req, bool include_ok, bool include_max)
{
    const size_t cap = 1408U;
    char *out = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    jr_note_bank_t *bank = heap_caps_calloc(1, sizeof(*bank),
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (out == NULL) {
        out = malloc(cap);
    }
    if (bank == NULL) {
        bank = calloc(1, sizeof(*bank));
    }
    if (out == NULL || bank == NULL) {
        free(out);
        free(bank);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
        return ESP_OK;
    }
    device_notes_snapshot(bank);
    int n = 0;
    if (include_ok && include_max) {
        n = snprintf(out, cap, "{\"ok\":true,\"count\":%u,\"max\":%u,\"notes\":[",
                     (unsigned)bank->count, (unsigned)JR_NOTES_MAX);
    } else if (include_ok) {
        n = snprintf(out, cap, "{\"ok\":true,\"count\":%u,\"notes\":[",
                     (unsigned)bank->count);
    } else {
        n = snprintf(out, cap, "{\"count\":%u,\"max\":%u,\"notes\":[",
                     (unsigned)bank->count, (unsigned)JR_NOTES_MAX);
    }
    for (unsigned i = 0U; i < bank->count && i < JR_NOTES_MAX &&
                         n > 0 && (size_t)n < cap - 48U; ++i) {
        const jr_note_item_t *it = &bank->items[i];
        int w = snprintf(out + n, cap - (size_t)n,
                         "%s{\"id\":%u,\"text\":\"%s\",\"created_s\":%lld,"
                         "\"done\":%s,\"tag\":\"%s\"}",
                         i == 0U ? "" : ",", (unsigned)it->id, it->text,
                         (long long)it->created_s,
                         it->done ? "true" : "false",
                         it->tag == (uint8_t)JR_NOTE_TAG_WORK ? "work" : "life");
        if (w < 0 || (size_t)n + (size_t)w >= cap - 4U) {
            break;
        }
        n += w;
    }
    if (n > 0 && (size_t)n + 3U < cap) {
        n += snprintf(out + n, cap - (size_t)n, "]}");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, out, n);
    free(out);
    free(bank);
    return err;
}

/* GET /api/notes — paired GET returning NVS-persisted desk notes. */
static esp_err_t notes_get_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) {
        return ESP_OK;
    }
    return notes_send_json(req, false, true);
}

/* POST /api/notes — control-gated add (JSON {"text":"...","tag":"work|life"} or
 * ?text=...&tag=work|life), ?toggle=<id>, ?delete=<id>, or ?clear=1. */
static esp_err_t notes_post_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    int clear_v = 0;
    int del_id = 0;
    int tog_id = 0;
    if (query_int(req, "clear", &clear_v) && clear_v != 0) {
        (void)device_notes_clear("all");
        return notes_send_json(req, true, false);
    }
    if (query_int(req, "toggle", &tog_id)) {
        if (tog_id <= 0) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "toggle id must be > 0");
            return ESP_OK;
        }
        if (!device_notes_toggle((uint32_t)tog_id)) {
            httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "note not found");
            return ESP_OK;
        }
        return notes_send_json(req, true, false);
    }
    if (query_int(req, "delete", &del_id)) {
        if (del_id <= 0) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "delete id must be > 0");
            return ESP_OK;
        }
        (void)device_notes_delete((uint32_t)del_id);
        return notes_send_json(req, true, false);
    }

    char note_text[JR_NOTE_TEXT_CAP + 32U] = {0};
    char tag_str[16] = {0};
    char q[200] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK) {
        if (httpd_query_key_value(q, "tag", tag_str, sizeof tag_str) == ESP_OK) {
            (void)url_decode_in_place(tag_str);
        }
        if (req->content_len <= 0 &&
            httpd_query_key_value(q, "text", note_text, sizeof note_text) == ESP_OK) {
            (void)url_decode_in_place(note_text);
        }
    }
    if (req->content_len > 0) {
        if (req->content_len > 256) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "note body too large");
            return ESP_OK;
        }
        char body[260] = {0};
        size_t got = 0U;
        while (got < (size_t)req->content_len) {
            int r = httpd_req_recv(req, body + got, (size_t)req->content_len - got);
            if (r <= 0) {
                if (r == HTTPD_SOCK_ERR_TIMEOUT) {
                    continue;
                }
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "failed to read body");
                return ESP_OK;
            }
            got += (size_t)r;
        }
        body[got] = '\0';
        cJSON *root = cJSON_Parse(body);
        const cJSON *t = cJSON_GetObjectItemCaseSensitive(root, "text");
        if (cJSON_IsString(t) && t->valuestring != NULL) {
            strlcpy(note_text, t->valuestring, sizeof note_text);
        }
        const cJSON *tg = cJSON_GetObjectItemCaseSensitive(root, "tag");
        if (cJSON_IsString(tg) && tg->valuestring != NULL) {
            strlcpy(tag_str, tg->valuestring, sizeof tag_str);
        }
        cJSON_Delete(root);
    }

    if (note_text[0] == '\0') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "need text, ?toggle=<id>, ?delete=<id>, or ?clear=1");
        return ESP_OK;
    }
    const jr_note_tag_t tag = tag_str[0] != '\0'
        ? jr_note_tag_parse(tag_str) : JR_NOTE_TAG_LIFE;
    const uint32_t id = device_notes_add_ex(note_text, tag);
    if (id == 0U) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "note empty or desk note bank full (max 6)");
        return ESP_OK;
    }
    return notes_send_json(req, true, false);
}

static esp_err_t gain_get_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    int mic = -1, ref = -1, vol = -1, barge = -1, vadclean = -1, pbgain = -1;
    int speakmic = -1, echogate = -1;
    int speakgain = -1, aecmode = -1, aecfilter = -1, echovol = -1, wakebarge = -1;
    query_int(req, "mic", &mic);
    query_int(req, "ref", &ref);
    query_int(req, "vol", &vol);
    query_int(req, "barge", &barge);
    query_int(req, "vadclean", &vadclean);
    query_int(req, "pbgain", &pbgain);
    int preroll = -1, refill = -1;
    query_int(req, "preroll", &preroll);
    query_int(req, "refill", &refill);
    jr_audio_set_jitter_ms(preroll, refill);
    int cpu = -1;
    query_int(req, "cpu", &cpu);
    if (cpu == 0 || cpu == 80 || cpu == 160 || cpu == 240) {
        atomic_store(&s_cpu_force, cpu);   /* bench: force a gear, 0 = auto */
    }
    query_int(req, "speakmic", &speakmic);
    query_int(req, "echogate", &echogate);
    query_int(req, "speakgain", &speakgain);
    query_int(req, "aecmode", &aecmode);
    query_int(req, "aecfilter", &aecfilter);
    query_int(req, "echovol", &echovol);
    query_int(req, "wakebarge", &wakebarge);
    jr_audio_set_gains(mic, ref, vol);
    if (speakmic >= 0) {
        jr_audio_set_speak_mic_db(speakmic > 36 ? 36 : speakmic);
    }
    if (speakgain >= 0) {
        jr_audio_set_speak_gain_percent(speakgain);       /* 0..400, 100 = full */
    }
    /* Stored only: the capture caller rebuilds the canceller between frames. */
    jr_audio_request_aec(aecmode, aecfilter);
    if (echovol >= 0) {
        atomic_store(&s_echo_gate_volume_min, echovol > 100 ? 100 : echovol);
    }
    if (wakebarge >= 0) {
        atomic_store(&s_wake_barge_enabled, wakebarge != 0);
    }
    if (barge >= 0) {
        s_local_barge_enabled = barge != 0;
    }
    if (vadclean >= 0) {
        atomic_store(&s_vad_use_clean, vadclean != 0);
    }
    if (echogate >= 0) {
        /* Run-time only, never persisted: 0 lets the microphone reach the
         * server while the speaker is audible, so a session can measure the
         * canceller with real barge-in. Privacy is not behind this switch. */
        atomic_store(&s_echo_gate_enabled, echogate != 0);
    }
    if (pbgain >= 0) {
        jr_audio_set_playback_gain_percent(pbgain);
    }
    /* Report DEVICE state, never the request: a read with no arguments used
     * to answer mic/ref/vol = -1, and a partial write echoed the requested
     * value even when nothing was applied. */
    /* PSRAM buffer (not internal .bss or httpd stack): reclaims 640 B SRAM. */
    const size_t buf_cap = 640U;
    char *buf = heap_caps_malloc(buf_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = malloc(buf_cap);
    }
    if (buf == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
        return ESP_OK;
    }
    int n = snprintf(buf, buf_cap,
                     "{\"ok\":true,\"mic\":%d,\"ref\":%d,\"vol\":%d,"
                     "\"speakmic\":%d,\"speakgain\":%d,"
                     "\"barge\":%s,\"vadclean\":%s,\"pbgain\":%d,"
                     "\"preroll\":%d,\"refill\":%d,\"echogate\":%s,"
                     "\"echovol\":%d,\"wakebarge\":%s,"
                     "\"aecmode\":%d,\"aecfilter\":%d,\"aec_us\":%u,"
                     "\"aec_rebuilds\":%u,\"aec_rebuild_failures\":%u}",
                     jr_audio_mic_db(), jr_audio_ref_db(), jr_audio_out_vol(),
                     jr_audio_speak_mic_db(), jr_audio_speak_gain_percent(),
                     s_local_barge_enabled ? "true" : "false",
                     atomic_load(&s_vad_use_clean) ? "true" : "false",
                     jr_audio_playback_gain_percent(),
                     jr_audio_preroll_ms(), jr_audio_refill_ms(),
                     atomic_load(&s_echo_gate_enabled) ? "true" : "false",
                     atomic_load(&s_echo_gate_volume_min),
                     atomic_load(&s_wake_barge_enabled) ? "true" : "false",
                     jr_audio_aec_mode(), jr_audio_aec_filter(),
                     (unsigned)jr_audio_last_aec_us(),
                     (unsigned)jr_audio_aec_reconfigs(),
                     (unsigned)jr_audio_aec_reconfig_fails());
    if (n < 0 || (size_t)n >= buf_cap) {
        free(buf);
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"reply too long\"}");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, buf, n);
    free(buf);
    return ESP_OK;
}

static esp_err_t device_levels_get_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) {
        return ESP_OK;
    }
    char body[96];
    int n = snprintf(body, sizeof body,
                     "{\"volume\":%d,\"brightness\":%u,\"ui_sounds\":%s}",
                     s_out_vol, (unsigned)s_brightness_cap,
                     atomic_load(&s_ui_sounds) ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

static esp_err_t device_levels_post_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    int volume = -1;
    int brightness = -1;
    const bool have_volume = query_int(req, "volume", &volume);
    const bool have_brightness = query_int(req, "brightness", &brightness);
    if ((!have_volume && !have_brightness) ||
        (have_volume && (volume < 10 || volume > 100)) ||
        (have_brightness && (brightness < 10 || brightness > 100))) {
        httpd_resp_send_err(
            req, HTTPD_400_BAD_REQUEST,
            "volume/brightness must be 10..100");
        return ESP_OK;
    }
    if (have_volume) {
        atomic_store(&s_level_volume_request, volume);
    }
    if (have_brightness) {
        atomic_store(&s_level_brightness_request, brightness);
    }
    char body[112];
    int n = snprintf(body, sizeof body,
        "{\"ok\":true,\"volume\":%d,\"brightness\":%d,"
        "\"privacy_unchanged\":true}",
        have_volume ? volume : -1,
        have_brightness ? brightness : -1);
    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

static const char *ota_image_state_name(esp_ota_img_states_t state)
{
    switch (state) {
    case ESP_OTA_IMG_NEW:            return "new";
    case ESP_OTA_IMG_PENDING_VERIFY: return "pending-verify";
    case ESP_OTA_IMG_VALID:          return "valid";
    case ESP_OTA_IMG_INVALID:        return "invalid";
    case ESP_OTA_IMG_ABORTED:        return "aborted";
    default:                         return "undefined";
    }
}

/* Why this boot happened. Read once at the top of app_main; the log ring is
 * PSRAM and does not survive the reset it would need to explain. */
static esp_reset_reason_t s_reset_reason = ESP_RST_UNKNOWN;

static const char *reset_reason_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:   return "poweron";
    case ESP_RST_EXT:       return "ext";
    case ESP_RST_SW:        return "sw";
    case ESP_RST_PANIC:     return "panic";
    case ESP_RST_INT_WDT:   return "int_wdt";
    case ESP_RST_TASK_WDT:  return "task_wdt";
    case ESP_RST_WDT:       return "wdt";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    case ESP_RST_BROWNOUT:  return "brownout";
    case ESP_RST_SDIO:      return "sdio";
    case ESP_RST_USB:       return "usb";
    case ESP_RST_JTAG:      return "jtag";
    default:                return "unknown";
    }
}

/* RTC slow memory is best effort. No flash writes or audio. Only jr_voice
 * writes the slots. Commit the checksum last so a reset mid-write leaves
 * the preceding sample intact. A later boot consumes both slots once. */
typedef struct {
    uint32_t build, seq, ms, phase, imu, rx, chunks;
    uint16_t reserved;  /* Keep the RTC record layout and checksum stable. */
    uint8_t mhz, target;
    uint8_t muted, capture, playing, reef;
    uint32_t crc;
} crash_sample_t;
static RTC_NOINIT_ATTR volatile crash_sample_t s_samples[2];
static uint32_t s_sample_build, s_sample_seq;
static unsigned s_rom_reset;
static char s_previous[320] = "null";

static uint32_t sample_crc(const crash_sample_t *r)
{
    return esp_rom_crc32_le(0, (const uint8_t *)r, offsetof(crash_sample_t, crc));
}

void crash_checkpoint(uint32_t now, jr_state_t phase, uint32_t imu_seq,
                      bool playing, int target_mhz)
{
    const crash_sample_t r = {
        .build = s_sample_build, .seq = ++s_sample_seq, .ms = now,
        .phase = phase, .imu = imu_seq, .rx = s_app.rx_frames,
        .chunks = s_app.rx_audio_chunks, .reserved = 0,
        .mhz = atomic_load(&s_cpu_mhz), .target = target_mhz,
        .muted = atomic_load(&s_voice_privacy_paused), .capture = s_app.io.capturing,
        .playing = playing, .reef = jr_display_aquarium_active(),
    };
    s_samples[r.seq & 1U] = r;
    s_samples[r.seq & 1U].crc = sample_crc(&r);
}

void crash_note_boot(void)
{
    s_reset_reason = esp_reset_reason();
    s_rom_reset = esp_rom_get_reset_reason(0);
    s_sample_build = esp_rom_crc32_le(0, esp_app_get_description()->app_elf_sha256, 32);
    const bool crash = s_reset_reason == ESP_RST_PANIC || s_reset_reason == ESP_RST_INT_WDT ||
                       s_reset_reason == ESP_RST_TASK_WDT || s_reset_reason == ESP_RST_WDT;
    crash_sample_t prior = {0};
    bool found = false;
    for (unsigned i = 0; i < 2; ++i) {
        const crash_sample_t r = s_samples[i];
        s_samples[i] = (crash_sample_t){0};
        if (crash && r.build == s_sample_build && r.crc == sample_crc(&r) &&
            (!found || (int32_t)(r.seq - prior.seq) > 0)) {
            prior = r;
            found = true;
        }
    }
    strcpy(s_previous, "null");
    if (found) {
        snprintf(s_previous, sizeof s_previous,
            "{\"uptime_ms\":%u,\"phase\":\"%s\",\"imu_seq\":%u,\"rx_frames\":%u,"
            "\"audio_chunks\":%u,\"rotation_deg\":0,\"cpu_mhz\":%u,\"target_mhz\":%u,"
            "\"muted\":%u,\"capturing\":%u,\"playing\":%u,\"reef\":%u}",
            (unsigned)prior.ms, jr_state_name((jr_state_t)prior.phase),
            (unsigned)prior.imu, (unsigned)prior.rx, (unsigned)prior.chunks,
            prior.mhz, prior.target, prior.muted, prior.capture, prior.playing, prior.reef);
    }
    ESP_LOGW(TAG, "boot: reset reason=%s rom=%u", reset_reason_name(s_reset_reason), s_rom_reset);
}

/* GET /api/diag/crash — reset reason plus the stored coredump summary.
 * The summary struct (~300 B) and the JSON both live on the heap: httpd has
 * about 1500 B of stack free. Read-only; nothing here erases the dump.
 *
 * Both IDF summary helpers mmap the dump. Use direct partition reads when
 * the cache cannot map that range or IDF misses the crashed task or PC. */
#define CRASH_JSON_CAP 1792U
#define CRASH_BT_MAX   16U
#define CRASH_REASON_CAP 160U

static bool crash_can_map(size_t addr, size_t size)
{
    /* Match IDF spi_flash/flash_mmap.c. The 1.75C has 32 MiB of flash,
     * but its default cache window ends where the dump partition starts. */
#if CONFIG_BOOTLOADER_CACHE_32BIT_ADDR_QUAD_FLASH || CONFIG_BOOTLOADER_CACHE_32BIT_ADDR_OCTAL_FLASH
    (void)addr;
    return size != 0;
#else
    const size_t limit = 1U << 24;
    return size != 0 && addr < limit && size <= limit - addr;
#endif
}

typedef struct __attribute__((packed)) {
    uint8_t  e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint32_t e_entry;
    uint32_t e_phoff;
    uint32_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} jr_elf32_ehdr_t;

typedef struct __attribute__((packed)) {
    uint32_t p_type;
    uint32_t p_offset;
    uint32_t p_vaddr;
    uint32_t p_paddr;
    uint32_t p_filesz;
    uint32_t p_memsz;
    uint32_t p_flags;
    uint32_t p_align;
} jr_elf32_phdr_t;

typedef struct __attribute__((packed)) {
    uint32_t n_namesz;
    uint32_t n_descsz;
    uint32_t n_type;
} jr_elf32_note_t;

static inline uint32_t crash_align4(uint32_t v) { return (v + 3U) & ~3U; }

static bool crash_parse_elf_fallback(size_t dump_size,
                                     esp_core_dump_summary_t *sum,
                                     char *panic_reason, size_t reason_cap)
{
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    if (part == NULL || dump_size < 76U || dump_size > part->size) {
        return false;
    }

    /* Locate ELF header: normally preceded by 24-byte core_dump_header_t. */
    uint32_t elf_base = 24U;
    jr_elf32_ehdr_t eh = {0};
    if (esp_partition_read(part, elf_base, &eh, sizeof eh) != ESP_OK ||
        eh.e_ident[0] != 0x7FU || eh.e_ident[1] != 'E' ||
        eh.e_ident[2] != 'L' || eh.e_ident[3] != 'F') {
        elf_base = 0U;
        if (esp_partition_read(part, elf_base, &eh, sizeof eh) != ESP_OK ||
            eh.e_ident[0] != 0x7FU || eh.e_ident[1] != 'E' ||
            eh.e_ident[2] != 'L' || eh.e_ident[3] != 'F') {
            return false;
        }
    }
    if (eh.e_phnum == 0U || eh.e_phnum > 256U ||
        eh.e_phentsize < sizeof(jr_elf32_phdr_t) ||
        (uint64_t)elf_base + eh.e_phoff + (uint32_t)eh.e_phnum * eh.e_phentsize > dump_size) {
        return false;
    }

    uint8_t *scratch = heap_caps_calloc(1, 512U,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (scratch == NULL) {
        scratch = calloc(1, 512U);
    }
    if (scratch == NULL) {
        return false;
    }

    uint32_t pr_tcb = 0U;
    uint32_t pr_pc = 0U;
    bool got_any = false;

    /* Pass 1: parse PT_NOTE segments (type == 4) for INFO, EXTRA_INFO,
     * PANIC_DETAILS, and the first PR_STATUS (crashed task). */
    for (uint16_t i = 0U; i < eh.e_phnum; ++i) {
        jr_elf32_phdr_t ph = {0};
        const uint32_t ph_off = elf_base + eh.e_phoff +
                                (uint32_t)i * eh.e_phentsize;
        if (ph_off + sizeof ph > dump_size ||
            esp_partition_read(part, ph_off, &ph, sizeof ph) != ESP_OK) {
            break;
        }
        if (ph.p_type != 4U || ph.p_filesz < sizeof(jr_elf32_note_t) ||
            (uint64_t)elf_base + ph.p_offset + ph.p_filesz > dump_size) {
            continue;
        }
        uint32_t pos = 0U;
        while (pos + sizeof(jr_elf32_note_t) <= ph.p_filesz) {
            jr_elf32_note_t nh = {0};
            if (esp_partition_read(part, elf_base + ph.p_offset + pos,
                                   &nh, sizeof nh) != ESP_OK) {
                break;
            }
            const uint32_t name_a = crash_align4(nh.n_namesz);
            const uint32_t desc_a = crash_align4(nh.n_descsz);
            const uint32_t step = (uint32_t)sizeof(nh) + name_a + desc_a;
            if (step == 0U || pos + step > ph.p_filesz ||
                nh.n_namesz > 64U || nh.n_descsz > 4096U) {
                break;
            }
            const uint32_t desc_off = elf_base + ph.p_offset + pos +
                                      (uint32_t)sizeof(nh) + name_a;
            if (nh.n_type == 8266U && nh.n_descsz >= 8U) {
                /* ESP_CORE_DUMP_INFO: uint32 version + char sha[66] */
                const uint32_t rlen = nh.n_descsz < 128U ? nh.n_descsz : 128U;
                if (esp_partition_read(part, desc_off, scratch, rlen) == ESP_OK) {
                    uint32_t ver = 0U;
                    memcpy(&ver, scratch, 4U);
                    if (sum->core_dump_version == 0U) {
                        sum->core_dump_version = ver;
                    }
                    if (sum->app_elf_sha256[0] == '\0' && rlen > 4U) {
                        size_t slen = rlen - 4U;
                        if (slen >= sizeof sum->app_elf_sha256) {
                            slen = sizeof(sum->app_elf_sha256) - 1U;
                        }
                        memcpy(sum->app_elf_sha256, scratch + 4U, slen);
                        sum->app_elf_sha256[slen] = '\0';
                    }
                    got_any = true;
                }
            } else if (nh.n_type == 677U && nh.n_descsz >= 20U) {
                /* ESP_EXTRA_INFO: crashed_task_tcb (0), exccause pair (4..11), excvaddr pair (12..19) */
                uint32_t words[5] = {0};
                if (esp_partition_read(part, desc_off, words, sizeof words) == ESP_OK) {
                    if (sum->exc_tcb == 0U && words[0] != 0U) {
                        sum->exc_tcb = words[0];
                    }
                    if (sum->ex_info.exc_cause == 0U) {
                        sum->ex_info.exc_cause = words[2];
                    }
                    if (sum->ex_info.exc_vaddr == 0U) {
                        sum->ex_info.exc_vaddr = words[4];
                    }
                    got_any = true;
                }
            } else if (nh.n_type == 679U && nh.n_descsz > 0U &&
                       panic_reason != NULL && panic_reason[0] == '\0' &&
                       reason_cap > 1U) {
                /* ESP_PANIC_DETAILS */
                size_t rlen = nh.n_descsz;
                if (rlen >= reason_cap) {
                    rlen = reason_cap - 1U;
                }
                if (esp_partition_read(part, desc_off, panic_reason, rlen) == ESP_OK) {
                    panic_reason[rlen] = '\0';
                    got_any = true;
                }
            } else if (nh.n_type == 1U && pr_tcb == 0U && nh.n_descsz >= 76U) {
                /* First NT_PRSTATUS normally belongs to the crashed task:
                 * pr_pid (TCB addr) at offset 24, regs.pc at offset 72. */
                if (esp_partition_read(part, desc_off, scratch, 76U) == ESP_OK) {
                    memcpy(&pr_tcb, scratch + 24U, 4U);
                    memcpy(&pr_pc, scratch + 72U, 4U);
                    got_any = true;
                }
            }
            pos += step;
        }
    }

    if (sum->exc_tcb == 0U && pr_tcb != 0U) {
        sum->exc_tcb = pr_tcb;
    }
    /* A missing crashed-task snapshot can leave another task first. */
    if (sum->exc_pc == 0U && pr_pc != 0U && sum->exc_tcb == pr_tcb) {
        sum->exc_pc = pr_pc;
    }

    /* Pass 2: locate crashed task TCB + following stack segment in PT_LOAD (type == 1). */
    const uint32_t target_tcb = sum->exc_tcb;
    bool matched_tcb = false;
    bool saw_first_load = false;
    for (uint16_t i = 0U; i < eh.e_phnum; ++i) {
        jr_elf32_phdr_t ph = {0};
        const uint32_t ph_off = elf_base + eh.e_phoff +
                                (uint32_t)i * eh.e_phentsize;
        if (ph_off + sizeof ph > dump_size ||
            esp_partition_read(part, ph_off, &ph, sizeof ph) != ESP_OK) {
            break;
        }
        if (ph.p_type != 1U || (uint64_t)elf_base + ph.p_offset + ph.p_filesz > dump_size) {
            continue;
        }
        if (matched_tcb) {
            /* Following PT_LOAD is the crashed task's stack (XtExcFrame at top). */
            if (ph.p_filesz >= 88U &&
                esp_partition_read(part, elf_base + ph.p_offset, scratch, 88U) == ESP_OK) {
                uint32_t st_pc = 0U, st_cause = 0U, st_vaddr = 0U;
                memcpy(&st_pc, scratch + 4U, 4U);
                memcpy(&st_cause, scratch + 80U, 4U);
                memcpy(&st_vaddr, scratch + 84U, 4U);
                if (sum->exc_pc == 0U && st_pc != 0U) {
                    sum->exc_pc = st_pc;
                }
                if (sum->ex_info.exc_cause == 0U && st_cause != 0U) {
                    sum->ex_info.exc_cause = st_cause;
                }
                if (sum->ex_info.exc_vaddr == 0U && st_vaddr != 0U) {
                    sum->ex_info.exc_vaddr = st_vaddr;
                }
            }
            break;
        }
        const bool is_match = (target_tcb != 0U && ph.p_vaddr == target_tcb) ||
                              (target_tcb == 0U && !saw_first_load &&
                               ph.p_filesz >= sizeof(StaticTask_t));
        saw_first_load = true;
        if (is_match) {
            if (sum->exc_task[0] == '\0' && ph.p_filesz >= sizeof(StaticTask_t)) {
                const size_t name_off = elf_base + ph.p_offset + offsetof(StaticTask_t, ucDummy7);
                const size_t field_size = sizeof(((StaticTask_t *)0)->ucDummy7);
                const size_t len = field_size < sizeof sum->exc_task
                    ? field_size : sizeof sum->exc_task - 1U;
                if (esp_partition_read(part, name_off, sum->exc_task, len) == ESP_OK) {
                    sum->exc_task[len] = '\0';
                    got_any = true;
                }
            }
            matched_tcb = true;
        }
    }

    if (sum->exc_bt_info.depth == 0U && sum->exc_pc != 0U) {
        sum->exc_bt_info.bt[0] = sum->exc_pc;
        sum->exc_bt_info.depth = 1U;
    }

    free(scratch);
    return got_any;
}

static void crash_sanitize_json_str(char *s)
{
    for (char *c = s; *c != '\0'; ++c) {
        if (*c == '"' || *c == '\\' || (unsigned char)*c < 0x20U ||
            (unsigned char)*c > 0x7EU) {
            *c = ' ';
        }
    }
}

static esp_err_t crash_get_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) {
        return ESP_OK;
    }
    char *out = heap_caps_malloc(CRASH_JSON_CAP,
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    esp_core_dump_summary_t *sum = heap_caps_calloc(1, sizeof *sum,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *reason = heap_caps_calloc(1, CRASH_REASON_CAP,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (out == NULL || sum == NULL || reason == NULL) {
        heap_caps_free(out);
        heap_caps_free(sum);
        heap_caps_free(reason);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
        return ESP_OK;
    }
    size_t addr = 0, size = 0;
    const bool present = esp_core_dump_image_get(&addr, &size) == ESP_OK;
    const bool valid = present && esp_core_dump_image_check() == ESP_OK;
    bool have_sum = false;
    if (valid && crash_can_map(addr, size)) {
        have_sum = esp_core_dump_get_summary(sum) == ESP_OK;
        (void)esp_core_dump_get_panic_reason(reason, CRASH_REASON_CAP);
    }
    if (valid && (!have_sum || sum->exc_task[0] == '\0' || sum->exc_pc == 0U)) {
        have_sum = crash_parse_elf_fallback(size, sum, reason, CRASH_REASON_CAP) || have_sum;
    }

    uint8_t pmic_on = 0, pmic_off = 0;
    const bool pmic_ok = jr_power_boot_status(&pmic_on, &pmic_off) == ESP_OK;

    int n = snprintf(out, CRASH_JSON_CAP,
        "{\"reset\":\"%s\",\"pmic_ok\":%s,\"pmic_on\":%u,\"pmic_off\":%u,"
        "\"rom_reset\":%u,\"previous\":%s,\"dump_present\":%s,\"dump_valid\":%s,"
        "\"dump_bytes\":%u,\"summary\":",
        reset_reason_name(s_reset_reason), pmic_ok ? "true" : "false",
        (unsigned)pmic_on, (unsigned)pmic_off, s_rom_reset, s_previous,
        present ? "true" : "false",
        valid ? "true" : "false", (unsigned)size);
    if (!have_sum) {
        n += snprintf(out + n, CRASH_JSON_CAP - (size_t)n, "null}");
    } else {
        char task[sizeof sum->exc_task + 1];
        memcpy(task, sum->exc_task, sizeof sum->exc_task);
        task[sizeof sum->exc_task] = '\0';
        crash_sanitize_json_str(task);
        crash_sanitize_json_str(reason);

        char sha[sizeof sum->app_elf_sha256 + 1];
        memcpy(sha, sum->app_elf_sha256, sizeof sum->app_elf_sha256);
        sha[sizeof sum->app_elf_sha256] = '\0';
        for (char *c = sha; *c != '\0'; c++) {
            if (!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'f'))) {
                *c = '?';
            }
        }
        n += snprintf(out + n, CRASH_JSON_CAP - (size_t)n,
            "{\"task\":\"%s\",\"exc_pc\":\"0x%08x\",\"exc_cause\":%u,"
            "\"exc_vaddr\":\"0x%08x\",\"panic_reason\":\"%s\","
            "\"elf_sha\":\"%s\",\"version\":%u,"
            "\"bt_corrupted\":%s,\"bt_depth\":%u,\"bt\":[",
            task, (unsigned)sum->exc_pc,
            (unsigned)sum->ex_info.exc_cause, (unsigned)sum->ex_info.exc_vaddr,
            reason, sha, (unsigned)sum->core_dump_version,
            sum->exc_bt_info.corrupted ? "true" : "false",
            (unsigned)sum->exc_bt_info.depth);
        uint32_t depth = sum->exc_bt_info.depth;
        if (depth > CRASH_BT_MAX) {
            depth = CRASH_BT_MAX;
        }
        for (uint32_t i = 0; i < depth && n > 0 &&
                             (size_t)n < CRASH_JSON_CAP - 24U; i++) {
            n += snprintf(out + n, CRASH_JSON_CAP - (size_t)n, "%s\"0x%08x\"",
                          i ? "," : "", (unsigned)sum->exc_bt_info.bt[i]);
        }
        if (n > 0 && (size_t)n < CRASH_JSON_CAP - 8U) {
            n += snprintf(out + n, CRASH_JSON_CAP - (size_t)n, "]}}");
        }
    }
    if (n < 0 || (size_t)n >= CRASH_JSON_CAP) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "crash response too large");
    } else {
        httpd_resp_set_type(req, "application/json");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        httpd_resp_send(req, out, n);
    }
    heap_caps_free(out);
    heap_caps_free(sum);
    heap_caps_free(reason);
    return ESP_OK;
}

/* GET /api/diag/voiceperf — how well the voice loop keeps up with the
 * microphone, per frame class, plus the wake worker's own timing.
 * POST /api/diag/voiceperf?bench=1 queues the no-microphone bench: the wake
 * worker times 64 noise chunks through detect(), the voice task (when it is
 * not carrying live frames) times 64 noise frames through the canceller. Read
 * the results with a GET a couple of seconds later. Static buffer: httpd has
 * about 1.3 KB of stack left. */
static esp_err_t voiceperf_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) {
        return ESP_OK;
    }
    if (req->method == HTTP_POST) {
        if (!control_intent_required(req)) {
            return ESP_OK;
        }
        int bench = 0;
        (void)query_int(req, "bench", &bench);
        /* A repeated POST while either worker is running joins the same
         * sample. Both workers publish their results before clearing pending. */
        if (bench == 1 && !atomic_load(&s_aec_bench_req) && !jr_wake_bench_pending()) {
            atomic_store(&s_aec_bench_have, false);
            atomic_store(&s_aec_bench_req, true);
            jr_wake_bench_request();
        }
    }
    const size_t buf_cap = 1152U;
    char *buf = heap_caps_malloc(buf_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = malloc(buf_cap);
    }
    if (buf == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
        return ESP_OK;
    }
    int n = 0;
    n += snprintf(buf + n, buf_cap - (size_t)n, "{\"ok\":true,\"classes\":[");
    for (int i = 0; i < 2; ++i) {
        const voiceperf_class_t *c = &s_vperf[i];
        const uint32_t f = atomic_load(&c->frames);
        const uint32_t d = f != 0U ? f : 1U;
        n += snprintf(buf + n, buf_cap - (size_t)n,
            "%s{\"class\":\"%s\",\"frames\":%u,\"fps\":%u.%02u,"
            "\"iter_mean_ms\":%u.%u,\"iter_max_ms\":%u.%u,\"read_mean_us\":%u}",
            i ? "," : "", i == 0 ? "speaking" : "other",
            (unsigned)f,
            (unsigned)(atomic_load(&c->fps_x100) / 100U),
            (unsigned)(atomic_load(&c->fps_x100) % 100U),
            (unsigned)(atomic_load(&c->iter_sum_us) / d / 1000U),
            (unsigned)(atomic_load(&c->iter_sum_us) / d / 100U % 10U),
            (unsigned)(atomic_load(&c->iter_max_us) / 1000U),
            (unsigned)(atomic_load(&c->iter_max_us) / 100U % 10U),
            (unsigned)(atomic_load(&c->read_sum_us) / d));
    }
    const bool pending = atomic_load(&s_aec_bench_req) || jr_wake_bench_pending();
    uint32_t wmean = 0, wmax = 0;
    const bool wbench = jr_wake_bench_result(&wmean, &wmax);
    n += snprintf(buf + n, buf_cap - (size_t)n,
        "],\"tick_skips\":%u,\"tick_sleeps\":%u,"
        "\"cpu_mhz\":%d,"
        "\"wake\":{\"ready\":%s,\"chunks\":%u,\"detect_last_us\":%u,"
        "\"detect_max_us\":%u,\"dropped\":%u,\"stale_hits\":%u,"
        "\"hits\":%u,\"stack_free\":%u},"
        "\"bench\":{\"pending\":%s,\"cpu_mhz\":%d,"
        "\"wake_chunk_mean_us\":%d,\"wake_chunk_max_us\":%d,"
        "\"aec_frame_mean_us\":%d,\"aec_frame_max_us\":%u}}",
        (unsigned)atomic_load(&s_vperf_tick_skips),
        (unsigned)atomic_load(&s_vperf_tick_sleeps),
        atomic_load(&s_cpu_mhz),
        jr_wake_ready() ? "true" : "false",
        (unsigned)jr_wake_chunks(), (unsigned)jr_wake_detect_last_us(),
        (unsigned)jr_wake_detect_max_us(), (unsigned)jr_wake_dropped(),
        (unsigned)jr_wake_stale_hits(), (unsigned)jr_wake_detections(),
        (unsigned)jr_wake_stack_free(),
        pending ? "true" : "false",
        atomic_load(&s_aec_bench_cpu_mhz),
        wbench ? (int)wmean : -1, wbench ? (int)wmax : -1,
        atomic_load(&s_aec_bench_have) ? atomic_load(&s_aec_bench_mean_us) : -1,
        atomic_load(&s_aec_bench_have) ? (unsigned)atomic_load(&s_aec_bench_max_us) : 0U);
    if (n < 0 || (size_t)n >= buf_cap) {
        free(buf);
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"reply too long\"}");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, buf, n);
    free(buf);
    return ESP_OK;
}

/* POST /api/diag/crash?clear=1 — the only thing that erases the dump. */
static esp_err_t crash_clear_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    char q[24], v[4];
    if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK ||
        httpd_query_key_value(q, "clear", v, sizeof v) != ESP_OK ||
        v[0] != '1') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "clear=1 required");
        return ESP_OK;
    }
    const esp_err_t err = esp_core_dump_image_erase();
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_status(req, err == ESP_OK ? "200 OK" : "500 Internal Server Error");
    httpd_resp_sendstr(req, err == ESP_OK ? "{\"ok\":true}" : "{\"ok\":false}");
    return ESP_OK;
}

/* GET /api/diag/coredump.bin — the raw stored image, 4 KB at a time. */
static esp_err_t coredump_bin_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) {
        return ESP_OK;
    }
    size_t addr = 0, size = 0;
    if (esp_core_dump_image_get(&addr, &size) != ESP_OK || size == 0) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "no coredump");
        return ESP_OK;
    }
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    uint8_t *buf = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (part == NULL || buf == NULL || addr < part->address ||
        addr - part->address + size > part->size) {
        heap_caps_free(buf);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "coredump unreadable");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    const size_t base = addr - part->address;
    for (size_t off = 0; off < size; off += 4096U) {
        const size_t len = size - off < 4096U ? size - off : 4096U;
        if (esp_partition_read(part, base + off, buf, len) != ESP_OK ||
            httpd_resp_send_chunk(req, (const char *)buf, (ssize_t)len) != ESP_OK) {
            heap_caps_free(buf);
            httpd_resp_send_chunk(req, NULL, 0);   /* short body: client sees it */
            return ESP_FAIL;
        }
    }
    heap_caps_free(buf);
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t voice_history_reply(httpd_req_t *req)
{
    jr_voice_history_t *history = heap_caps_malloc(sizeof *history,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (history == NULL) history = malloc(sizeof *history);
    if (history == NULL) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "voice history unavailable");
    }
    voice_history_snapshot(history);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr_chunk(req, "{\"voice_history\":[");
    for (uint32_t i = 0; err == ESP_OK && i < history->count; ++i) {
        const jr_voice_reply_t *r = jr_voice_history_at(history, i);
        const jr_voice_playback_t *p = &r->playback;
        char row[512];
        const int n = snprintf(row, sizeof row,
            "%s{\"start_unix_s\":%lu,\"start_uptime_ms\":%lu,\"duration_ms\":%lu,"
            "\"preroll_ms\":%lu,\"holes\":%lu,\"hole_max_ms\":%lu,"
            "\"refill_holds\":%lu,\"refill_total_ms\":%lu,\"refill_max_ms\":%lu,"
            "\"rx_gap_max_ms\":%lu,\"parser_wait_max_ms\":%lu,\"feeder_stall_max_ms\":%lu,"
            "\"fps_min_x10\":%lu,\"cpu_mhz\":%lu,\"rssi_dbm\":%ld,\"verdict\":\"%s\"}",
            i ? "," : "", (unsigned long)r->start_unix_s, (unsigned long)r->start_uptime_ms,
            (unsigned long)r->duration_ms, (unsigned long)p->preroll_ms,
            (unsigned long)p->holes, (unsigned long)p->hole_max_ms,
            (unsigned long)p->refill_holds, (unsigned long)p->refill_total_ms,
            (unsigned long)p->refill_max_ms, (unsigned long)r->rx_gap_max_ms,
            (unsigned long)r->parser_wait_max_ms, (unsigned long)p->feeder_stall_max_ms,
            (unsigned long)r->fps_min_x10, (unsigned long)r->cpu_mhz, (long)r->rssi_dbm,
            jr_voice_verdict_name(r->verdict));
        if (n < 0 || (size_t)n >= sizeof row) {
            err = ESP_FAIL;
            break;
        }
        err = httpd_resp_send_chunk(req, row, n);
    }
    free(history);
    if (err == ESP_OK) err = httpd_resp_sendstr_chunk(req, "]}");
    return err == ESP_OK ? httpd_resp_sendstr_chunk(req, NULL) : err;
}

typedef struct {
    unsigned counter_bits, rx_segments, rx_drops;
} tcp_health_t;

#if TCP_STATS
/* lwIP's counters are owned by the TCP/IP thread. The drop count includes
 * packets discarded while refused_data is still queued, but is not a count
 * of full receive mailboxes or peer retransmits. */
static esp_err_t sample_tcp_health(void *ctx)
{
    tcp_health_t *stats = ctx;
    stats->counter_bits = 8U * sizeof(lwip_stats.tcp.recv);
    stats->rx_segments = lwip_stats.tcp.recv;
    stats->rx_drops = lwip_stats.tcp.drop;
    return ESP_OK;
}
#endif

static esp_err_t device_health_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) {
        return ESP_OK;
    }
    char history[2];
    if (query_str(req, "voice_history", history, sizeof history) && history[0] == '1') {
        return voice_history_reply(req);
    }
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    const jr_state_t phase = jr_orch_phase(&s_app.orch);
    const bool privacy = atomic_load(&s_voice_privacy_paused);
    const bool operator_active = operator_mode_active(now);
    const jr_state_snapshot_t *snapshot = jr_orch_snapshot(&s_app.orch);
    const bool voice_alive = s_voice_task_running &&
        (uint32_t)(now - s_voice_task_heartbeat_ms) < 2000U;
    const uint32_t largest = (uint32_t)heap_caps_get_largest_free_block(
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const uint32_t free_psram =
        (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    jr_display_diag_t display = {0};
    (void)jr_display_get_diag(&display);
    const bool tool_status_valid =
        atomic_load(&s_tool_diag.last_status_valid);
    const jr_tool_status_t tool_status = tool_status_valid
        ? (jr_tool_status_t)atomic_load(&s_tool_diag.last_status)
        : JR_TOOL_STATUS_OK;
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *last_invalid =
        esp_ota_get_last_invalid_partition();
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    esp_ota_img_states_t ota_state = ESP_OTA_IMG_UNDEFINED;
    const bool ota_state_known = running != NULL &&
        esp_ota_get_state_partition(running, &ota_state) == ESP_OK;
    const int ota_last_error = atomic_load(&s_ota_last_error);
    const uint32_t last_tx_drop_ms = atomic_load(&s_last_tx_drop_ms);
    const bool recent_tx_drop = last_tx_drop_ms != 0U &&
        (uint32_t)(now - last_tx_drop_ms) < 10000U;

    jr_audio_playback_stats_t playback = {0};
    jr_audio_playback_stats(&playback);
    jr_audio_power_stats_t audio_power = {0};
    jr_audio_power_stats(&audio_power);
    jr_ws_rx_diag_t rx = {0};
    jr_gemini_ws_rx_diag(&rx);
    tcp_health_t tcp = {0};
#if TCP_STATS
    (void)esp_netif_tcpip_exec(sample_tcp_health, &tcp);
#endif

    const char *verdict = "ok";
    bool repairable = false;
    if (privacy || s_flip_muted) {
        verdict = "privacy-muted";
    } else if (operator_active) {
        verdict = "operator-active";
    } else if (!voice_alive ||
               ((phase == JR_ST_IDLE || phase == JR_ST_BACKOFF ||
                 phase == JR_ST_FATAL) && !s_mood_rest_disarmed)) {
        verdict = "session-dead";
        repairable = true;
    } else if (recent_tx_drop) {
        verdict = "uplink-dropping";
    } else if (largest < 8192U || free_psram < 2U * 1024U * 1024U) {
        verdict = "memory-critical";
    } else if (display.flush_errors > 0U ||
               display.actual_fps < display_fps_floor(10U)) {
        /* 12 straddled the shell screens' real cadence (measured 12-14 fps
         * with JARVIS at 19), so a healthy ring screen read as a fault. */
        verdict = "display-fault";
    } else if (jr_audio_dac_muted()) {
        verdict = "audio-fault";
        repairable = true;
    } else if (tool_status_valid && tool_status != JR_TOOL_STATUS_OK) {
        verdict = "tool-fault";
    }

    const esp_app_desc_t *app_desc = esp_app_get_description();
    char elf_sha[17] = {0};
    (void)esp_app_get_elf_sha256(elf_sha, sizeof(elf_sha));

    char body[2048];
    int n = snprintf(body, sizeof body,
        "{\"verdict\":\"%s\",\"repairable\":%s,\"reset\":\"%s\","
        "\"fw\":{\"elf_sha\":\"%s\",\"built\":\"%s %s\"},"
        "\"boot_ms\":{\"core\":%u,\"audio\":%u,\"wifi\":%u,\"ready\":%u},"
        "\"privacy\":%s,\"flip_muted\":%s,\"operator\":%s,"
        "\"phase\":\"%s\",\"voice_alive\":%s,"
        "\"levels\":{\"volume\":%d,\"brightness_cap\":%u,"
        "\"brightness_actual\":%u},"
        "\"audio_power\":{\"mic\":%s,\"adc\":%s,\"dac\":%s,\"pa\":%s,"
        "\"reads\":%u,\"silent\":%u,\"failures\":%u,\"gain_failures\":%u},"
        "\"memory\":{\"largest_internal\":%u,\"free_psram\":%u},"
        "\"transport\":{\"model\":\"%s\",\"setups\":%u,"
        "\"would_block\":%u,\"drops\":%u,\"deaths\":%u},"
        "\"playback\":{\"underruns\":%u,\"max_gap_ms\":%u,"
        "\"low_water_ms\":%d,\"dac_failures\":%u,\"replies\":%u,"
        "\"prerolls\":%u,\"preroll_short\":%u,\"preroll_ms\":%d,"
        "\"holes_ignored\":%u,\"feeder_stall_max_ms\":%u,"
        "\"refill_holds\":%u,\"refill_hold_max_ms\":%u,"
        "\"refill_hold_total_ms\":%u},"
        "\"rx\":{\"frames\":%u,\"max_gap_ms\":%u,\"queue_wait_max_ms\":%u,"
        "\"queue_hwm\":%u,\"drops\":%u},"
        "\"tcp\":{\"counter_bits\":%u,\"rx_segments\":%u,\"rx_drops\":%u},"
        "\"display\":{\"fps\":%u,\"flush_errors\":%u},"
        "\"ota\":{\"active\":%s,\"running\":\"%s\",\"boot\":\"%s\","
        "\"state\":\"%s\",\"received\":%u,\"total\":%u,"
        "\"last_error\":\"%s\",\"last_invalid\":\"%s\"},"
        "\"tools\":{\"status\":\"%s\",\"http\":%d}}",
        verdict, repairable ? "true" : "false", reset_reason_name(s_reset_reason),
        elf_sha,
        app_desc != NULL ? app_desc->date : "",
        app_desc != NULL ? app_desc->time : "",
        (unsigned)s_boot_stage_ms[0], (unsigned)s_boot_stage_ms[1],
        (unsigned)s_boot_stage_ms[2], (unsigned)s_boot_stage_ms[3],
        privacy ? "true" : "false",
        s_flip_muted ? "true" : "false",
        operator_active ? "true" : "false",
        jr_state_name(phase), voice_alive ? "true" : "false",
        s_out_vol, (unsigned)s_brightness_cap,
        (unsigned)atomic_load(&s_mood_brightness),
        audio_power.microphone_enabled ? "true" : "false",
        audio_power.adc_open ? "true" : "false",
        audio_power.dac_open ? "true" : "false",
        audio_power.pa_on ? "true" : "false",
        (unsigned)audio_power.hardware_reads, (unsigned)audio_power.silent_frames,
        (unsigned)audio_power.failures, (unsigned)audio_power.gain_failures,
        (unsigned)largest, (unsigned)free_psram,
        s_app.cfg.model, (unsigned)atomic_load(&s_gemini_setups),
        (unsigned)s_app.client.live.tx_would_block,
        (unsigned)s_app.client.live.tx_drops,
        (unsigned)snapshot->deaths,
        (unsigned)playback.underruns, (unsigned)playback.max_gap_ms,
        playback.low_water_valid ? (int)playback.low_water_ms : -1,
        (unsigned)playback.dac_failures, (unsigned)playback.replies_ended,
        (unsigned)playback.prerolls, (unsigned)playback.preroll_timeouts,
        jr_audio_preroll_ms(),
        (unsigned)playback.holes_ignored,
        (unsigned)playback.feeder_stall_max_ms,
        (unsigned)playback.refill_holds, (unsigned)playback.refill_hold_max_ms,
        (unsigned)playback.refill_hold_total_ms,
        (unsigned)rx.frames, (unsigned)rx.max_gap_ms,
        (unsigned)rx.queue_wait_max_ms, (unsigned)rx.queue_hwm,
        (unsigned)rx.drops,
        tcp.counter_bits, tcp.rx_segments, tcp.rx_drops,
        (unsigned)display.actual_fps, (unsigned)display.flush_errors,
        atomic_load(&s_ota_active) ? "true" : "false",
        running != NULL ? running->label : "unknown",
        boot != NULL ? boot->label : "unknown",
        ota_state_known ? ota_image_state_name(ota_state) : "unknown",
        (unsigned)atomic_load(&s_ota_received_bytes),
        (unsigned)atomic_load(&s_ota_total_bytes),
        esp_err_to_name((esp_err_t)ota_last_error),
        last_invalid != NULL ? last_invalid->label : "none",
        jr_tools_status_name(tool_status),
        tool_status_valid ? atomic_load(&s_tool_diag.last_http_status) : 0);
    if (n < 0 || (size_t)n >= sizeof body) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "health response too large");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

static esp_err_t voice_depth_handler(httpd_req_t *req)
{
    if (!control_intent_required(req) || !agent_require_auth(req)) return ESP_OK;
    char mode[12];
    if (!query_str(req, "mode", mode, sizeof mode) ||
        (strcmp(mode, "auto") != 0 && strcmp(mode, "fast") != 0)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "use ?mode=auto or ?mode=fast");
    }
    const bool enable = strcmp(mode, "auto") == 0;
    if (enable && (!s_app.cfg.model || strcmp(s_app.cfg.model, "models/gemini-4-live") != 0)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Auto requires Gemini 4 Live");
    }
    /* Never reconnect or arm the microphone for a preference change. */
    atomic_store(&s_consult_enabled, enable);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, enable ? "{\"ok\":true,\"auto\":true}" :
                                            "{\"ok\":true,\"auto\":false}");
}

static esp_err_t voice_control_handler(httpd_req_t *req)
{
    if (!control_intent_required(req) || !agent_require_auth(req)) {
        return ESP_OK;
    }
    int armed = -1;
    int resume = -1;
    const bool have_armed = query_int(req, "armed", &armed);
    const bool have_resume = query_int(req, "resume", &resume);
    if (have_resume && resume == 1) {
        atomic_store(&s_voice_control_request, VOICE_CONTROL_RESUME);
        httpd_resp_set_status(req, "202 Accepted");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(
            req, "{\"ok\":true,\"queued\":true,\"resume\":\"privacy-safe\"}");
        return ESP_OK;
    }
    if (!have_armed || (armed != 0 && armed != 1) || have_resume) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                           "use ?armed=0|1 or paired ?resume=1");
        return ESP_OK;
    }
    atomic_store(&s_voice_control_request,
                 armed ? VOICE_CONTROL_RESUME : VOICE_CONTROL_DISARM);
    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, armed
        ? "{\"ok\":true,\"queued\":true,\"resume\":\"privacy-safe\"}"
        : "{\"ok\":true,\"queued\":true,\"armed\":false}");
    return ESP_OK;
}

static const char *audio_tap_name(jr_audio_tap_kind_t kind)
{
    switch (kind) {
    case JR_AUDIO_TAP_MIC_CLEAN: return "mic-clean";
    case JR_AUDIO_TAP_MIC_RAW:   return "mic-raw";
    case JR_AUDIO_TAP_REFERENCE: return "reference";
    case JR_AUDIO_TAP_PLAYBACK:  return "playback";
    default:                     return "unknown";
    }
}

static bool audio_tap_parse(const char *name, jr_audio_tap_kind_t *kind)
{
    for (int i = 0; i < JR_AUDIO_TAP_COUNT; ++i) {
        if (strcmp(name, audio_tap_name((jr_audio_tap_kind_t)i)) == 0) {
            *kind = (jr_audio_tap_kind_t)i;
            return true;
        }
    }
    return false;
}

static esp_err_t audio_self_test_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    if (atomic_load(&s_voice_privacy_paused) || s_flip_muted) {
        httpd_resp_set_status(req, "423 Locked");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(
            req, "{\"ok\":false,\"error\":\"privacy blocks self-test\"}");
        return ESP_OK;
    }
    bool already_queued = atomic_exchange(&s_audio_diag_requested, true);
    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, already_queued
        ? "{\"ok\":true,\"queued\":true,\"already_queued\":true}"
        : "{\"ok\":true,\"queued\":true,\"capture_ms\":1800,"
          "\"evidence\":[\"electrical_reference\",\"acoustic_microphone\"]}");
    return ESP_OK;
}

static esp_err_t audio_taps_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) {
        return ESP_OK;
    }
    jr_audio_tap_info_t info[JR_AUDIO_TAP_COUNT];
    for (int i = 0; i < JR_AUDIO_TAP_COUNT; ++i) {
        esp_err_t err = jr_audio_diag_get_info((jr_audio_tap_kind_t)i, &info[i]);
        if (err != ESP_OK) {
            httpd_resp_set_status(req, "503 Service Unavailable");
            httpd_resp_set_type(req, "application/json");
            char body[128];
            int n = snprintf(body, sizeof body,
                             "{\"available\":false,\"error\":\"%s\"}",
                             esp_err_to_name(err));
            httpd_resp_send(req, body, n);
            return ESP_OK;
        }
    }

    char body[1024];
    size_t used = 0;
    int n = snprintf(body, sizeof body,
                     "{\"available\":true,\"capture_source\":"
                     "\"codec_single_owner_taps\",\"taps\":{");
    if (n < 0) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "encoding failed");
        return ESP_OK;
    }
    used = (size_t)n;
    for (int i = 0; i < JR_AUDIO_TAP_COUNT && used < sizeof body; ++i) {
        n = snprintf(body + used, sizeof body - used,
            "%s\"%s\":{\"sample_rate\":%u,\"available_samples\":%u,"
            "\"capacity_samples\":%u,"
            "\"total_samples\":%llu,\"peak\":%d,\"rms\":%.2f,"
            "\"clipped_samples\":%u}",
            i == 0 ? "" : ",", audio_tap_name((jr_audio_tap_kind_t)i),
            (unsigned)info[i].sample_rate,
            (unsigned)info[i].available_samples,
            (unsigned)info[i].capacity_samples,
            (unsigned long long)info[i].total_samples,
            (int)info[i].peak, (double)info[i].rms,
            (unsigned)info[i].clipped_samples);
        if (n < 0 || (size_t)n >= sizeof body - used) {
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                "encoding overflow");
            return ESP_OK;
        }
        used += (size_t)n;
    }
    n = snprintf(body + used, sizeof body - used, "}}");
    if (n < 0 || (size_t)n >= sizeof body - used) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "encoding overflow");
        return ESP_OK;
    }
    used += (size_t)n;
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, used);
    return ESP_OK;
}

static void write_le16(uint8_t *dst, uint16_t value)
{
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)(value >> 8);
}

static void write_le32(uint8_t *dst, uint32_t value)
{
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)(value >> 8);
    dst[2] = (uint8_t)(value >> 16);
    dst[3] = (uint8_t)(value >> 24);
}

static esp_err_t audio_tap_wav_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) {
        return ESP_OK;
    }
    char query[96];
    char source[24] = {0};
    jr_audio_tap_kind_t kind;
    if (httpd_req_get_url_query_str(req, query, sizeof query) != ESP_OK ||
        httpd_query_key_value(query, "source", source, sizeof source) != ESP_OK ||
        !audio_tap_parse(source, &kind)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
            "missing ?source=mic-clean|mic-raw|reference|playback");
        return ESP_OK;
    }

    if (kind != JR_AUDIO_TAP_PLAYBACK &&
        (atomic_load(&s_voice_privacy_paused) || s_flip_muted)) {
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"error\":\"privacy muted\"}");
        return ESP_OK;
    }

    jr_audio_tap_info_t info;
    esp_err_t err = jr_audio_diag_get_info(kind, &info);
    size_t capacity = err == ESP_OK ? info.capacity_samples : 0U;
    int16_t *pcm = capacity > 0
        ? heap_caps_malloc(capacity * sizeof(int16_t),
                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
        : NULL;
    if (pcm == NULL ||
        jr_audio_diag_copy(kind, pcm, capacity, &info) != ESP_OK ||
        info.available_samples == 0U) {
        heap_caps_free(pcm);
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"available\":false,\"error\":\"audio tap empty\"}");
        return ESP_OK;
    }

    if (kind != JR_AUDIO_TAP_PLAYBACK &&
        (atomic_load(&s_voice_privacy_paused) || s_flip_muted)) {
        heap_caps_free(pcm);
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"error\":\"privacy muted\"}");
        return ESP_OK;
    }

    size_t samples = info.available_samples;
    uint32_t data_bytes = (uint32_t)(samples * sizeof(int16_t));
    uint8_t header[44] = {0};
    memcpy(header + 0, "RIFF", 4);
    write_le32(header + 4, 36U + data_bytes);
    memcpy(header + 8, "WAVEfmt ", 8);
    write_le32(header + 16, 16U);
    write_le16(header + 20, 1U);
    write_le16(header + 22, 1U);
    write_le32(header + 24, info.sample_rate);
    write_le32(header + 28, info.sample_rate * 2U);
    write_le16(header + 32, 2U);
    write_le16(header + 34, 16U);
    memcpy(header + 36, "data", 4);
    write_le32(header + 40, data_bytes);

    httpd_resp_set_type(req, "audio/wav");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Jarvis-Audio-Source", source);
    httpd_resp_set_hdr(req, "X-Jarvis-Evidence-Level",
        kind == JR_AUDIO_TAP_REFERENCE ? "electrical" :
        kind == JR_AUDIO_TAP_MIC_RAW || kind == JR_AUDIO_TAP_MIC_CLEAN
            ? "acoustic" : "software");
    err = httpd_resp_send_chunk(req, (const char *)header, sizeof header);
    const uint8_t *bytes = (const uint8_t *)pcm;
    size_t sent = 0;
    while (err == ESP_OK && sent < data_bytes) {
        size_t chunk = data_bytes - sent;
        if (chunk > 4096U) {
            chunk = 4096U;
        }
        if (kind != JR_AUDIO_TAP_PLAYBACK &&
            (atomic_load(&s_voice_privacy_paused) || s_flip_muted)) {
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        err = httpd_resp_send_chunk(req, (const char *)bytes + sent, chunk);
        sent += chunk;
    }
    heap_caps_free(pcm);
    if (err != ESP_OK) {
        (void)httpd_resp_send_chunk(req, NULL, 0);
        return err;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

static const char *touch_kind_name(jr_input_kind_t kind)
{
    switch (kind) {
    case JR_INPUT_TAP:        return "tap";
    case JR_INPUT_LONG_PRESS: return "long_press";
    case JR_INPUT_SWIPE:      return "swipe";
    case JR_INPUT_PRESS_DOWN: return "press_down";
    case JR_INPUT_PRESS_UP:   return "press_up";
    case JR_INPUT_BEZEL_SCRUB: return "bezel_scrub";
    default:                  return "none";
    }
}

int touch_sector_from_point(uint16_t x, uint16_t y)
{
    int dx = 2 * (int)x - 465;
    int dy = 2 * (int)y - 465;
    int ax = abs(dx);
    int ay = abs(dy);
    if (ax * 1000 < ay * 414) {
        return dy < 0 ? 0 : 4;
    }
    if (ay * 1000 < ax * 414) {
        return dx > 0 ? 2 : 6;
    }
    if (dx > 0) {
        return dy < 0 ? 1 : 3;
    }
    return dy < 0 ? 7 : 5;
}


/* /api/diag/tasks — per-task stack high-water marks, for right-sizing stacks.
 *
 * "High-water" is FreeRTOS's minimum-ever-free figure in BYTES on ESP-IDF: the
 * closest that task has come to overflowing since it started. Slack = stack
 * size minus peak usage, and slack in INTERNAL RAM is exactly what the TLS
 * handshake is starving for (see docs/JARVISNANO_OS_PLAN.md "Internal RAM
 * budget"). Sorted by headroom so the biggest reclaim candidates come first.
 *
 * Read this AFTER exercising the device (a full voice turn, a display
 * transition) — a task that has not yet hit its worst case reports misleadingly
 * generous headroom, and shrinking a stack on that basis is how you get a
 * stack-overflow panic three weeks later. */
static esp_err_t tasks_diag_handler(httpd_req_t *req)
{
    const UBaseType_t count = uxTaskGetNumberOfTasks();
    TaskStatus_t *snap = calloc(count, sizeof *snap);
    if (snap == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
        return ESP_OK;
    }
    uint32_t total_runtime = 0;
    const UBaseType_t got = uxTaskGetSystemState(snap, count, &total_runtime);

    char *body = malloc(4096);
    if (body == NULL) {
        free(snap);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
        return ESP_OK;
    }
    /* total_runtime and each task's run counter come from the esp_timer
     * (CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS): two snapshots a few seconds
     * apart give each core's idle share from IDLE0/IDLE1 — the number the
     * CPU gears are chosen from. */
    int off = snprintf(body, 4096,
        "{\"free_internal\":%u,\"largest_internal_block\":%u,"
        "\"cpu_mhz\":%d,\"total_runtime\":%u,\"tasks\":[",
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
        atomic_load(&s_cpu_mhz), (unsigned)total_runtime);

    for (UBaseType_t i = 0; i < got && off > 0 && off < 4000; ++i) {
        off += snprintf(body + off, (size_t)(4096 - off),
            "%s{\"name\":\"%s\",\"prio\":%u,\"stack_free\":%u,\"run\":%u}",
            i ? "," : "",
            snap[i].pcTaskName ? snap[i].pcTaskName : "?",
            (unsigned)snap[i].uxCurrentPriority,
            (unsigned)snap[i].usStackHighWaterMark,
            (unsigned)snap[i].ulRunTimeCounter);
    }
    if (off > 0 && off < 4090) {
        off += snprintf(body + off, (size_t)(4096 - off), "]}");
    }
    free(snap);

    if (off <= 0 || off >= 4090) {
        free(body);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "task encoding overflow");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, off);
    free(body);
    return ESP_OK;
}

/* GET /api/diag/board[?watch=pwr|touch][&gyro=1] — measures the hardware the
 * firmware leaves idle (docs/reference/board-capabilities.md, "How to probe").
 *
 * Read-only apart from two bounded exceptions, both undone before returning:
 * the QMI8658 gyro is on for about 300 ms (only with gyro=1) and the AXP2101
 * TS/VBUS/VSYS/die-temperature ADC channels are on for about 100 ms. Each
 * probe reports ok:false and a reason instead of failing the response. Only
 * one watch window runs per request (3 s power key or 4 s touch), so the worst
 * case is just under 5 s. Probes that need another task's bus go through that
 * task (touch) or the shared I2C master's own serialisation (IMU, PMIC);
 * nothing here sends a panel command. */
#define BOARD_PROBE_JSON_CAP   2048
#define BOARD_PROBE_TE_MS      500
#define BOARD_PROBE_PWR_MS     3000
#define BOARD_PROBE_TOUCH_MS   4000
#define BOARD_PROBE_SPI_HZ     40000000u   /* CO5300_PANEL_IO_QSPI_CONFIG macro */

static esp_err_t board_diag_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) {
        return ESP_OK;
    }
    char q[64] = "";
    char watch[8] = "";
    char gyro[4] = "";
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK) {
        (void)httpd_query_key_value(q, "watch", watch, sizeof watch);
        (void)httpd_query_key_value(q, "gyro", gyro, sizeof gyro);
    }
    const bool watch_pwr = strcmp(watch, "pwr") == 0;
    const bool watch_touch = strcmp(watch, "touch") == 0;
    if (watch[0] != '\0' && !watch_pwr && !watch_touch) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "watch must be pwr or touch");
        return ESP_OK;
    }
    const bool want_gyro = strcmp(gyro, "1") == 0;

    char *body = malloc(BOARD_PROBE_JSON_CAP);
    jr_probe_report_t *rep = calloc(1, sizeof *rep);
    if (body == NULL || rep == NULL) {
        free(body);
        free(rep);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
        return ESP_OK;
    }

    jr_probe_te(BOARD_PROBE_TE_MS, &rep->te);
    jr_probe_pwr_key(watch_pwr ? BOARD_PROBE_PWR_MS : 0, &rep->pwr_key);
    jr_imu_probe(want_gyro, &rep->imu);
    jr_hal_touch_probe(watch_touch ? BOARD_PROBE_TOUCH_MS : 0, &rep->touch);
    jr_power_probe(&rep->pmic);
    rep->spi_hz = BOARD_PROBE_SPI_HZ;
    rep->spi_source = "library macro default, not overridden";

    const int n = jr_probe_report_json(rep, body, BOARD_PROBE_JSON_CAP);
    free(rep);
    if (n < 0) {
        free(body);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "board report overflow");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, n);
    free(body);
    return ESP_OK;
}

/* /api/sensors — live IMU + battery telemetry. Both reads are non-blocking
 * snapshot copies (their sampler tasks own the shared I2C bus), so this handler
 * never parks the httpd task on a transaction. Phase 1 acceptance gate. */
/* POST /api/display/choices?n=3 — present test arcs, or n=0 to dismiss.
 *
 * Exists so the choice-arc RENDERING can be proven on glass independently of a
 * live Gemini ask_user call. The labels are static, so they satisfy the borrow
 * contract in jr_display.h without any lifetime games. */
static esp_err_t choices_debug_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    int n = 3;
    if (!query_int(req, "n", &n) || n < 0 || n > HUD_CHOICE_MAX) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "n must be 0..3");
        return ESP_OK;
    }
    /* MARSHALLED, not applied here: the choice statics are single-writer (the
     * app task), and the httpd task writing them raced the flush. The app
     * task drains this next loop; poll /api/display/choices/hit (or a
     * snapshot) for the applied state. A queued-but-undrained request is
     * simply replaced — last writer wins, matching the old semantics. */
    atomic_store(&s_debug_choices_req, (uint32_t)n + 1U);
    char body[96];
    int len = snprintf(body, sizeof body, "{\"queued\":%d,\"active\":%s}",
                       n, jr_display_choices_active() ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, body, len);
    return ESP_OK;
}

/* POST /api/input/tap?x=..&y=.. — inject one synthetic tap through the real
 * input handler (see input_next). This is the finger-free end of the ask loop:
 * present arcs, sim-tap one, and the full CHOICE_PICKED -> functionResponse
 * path runs exactly as it would under glass. */
static esp_err_t tap_sim_handler(httpd_req_t *req)
{
    if (!control_intent_required(req) || !agent_require_auth(req)) {
        return ESP_OK;
    }
    int shake = 0;
    if (query_int(req, "shake", &shake) && shake == 1) {
        atomic_store(&s_sim_shake, 2U);   /* two 10 Hz polls = a real shake */
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"queued\":true,\"gesture\":\"shake\"}");
        return ESP_OK;
    }
    int flip = 0;
    if (query_int(req, "flip", &flip) && flip == 1) {
        atomic_store(&s_sim_flip, 30U);   /* ~3 s face-down, then auto face-up */
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"queued\":true,\"gesture\":\"flip\"}");
        return ESP_OK;
    }
    int x = -1, y = -1;
    if (!query_int(req, "x", &x) || !query_int(req, "y", &y) ||
        x < 0 || x >= 466 || y < 0 || y >= 466) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "need x and y in 0..465");
        return ESP_OK;
    }
    /* CAS-from-zero: a second tap posted before the app task drains the first
     * must be REFUSED, not silently swallowed after being acknowledged. */
    uint32_t expected = 0U;
    const uint32_t packed = (((uint32_t)x + 1U) << 16) | ((uint32_t)y + 1U);
    bool queued = atomic_compare_exchange_strong(&s_sim_touch, &expected,
                                                 packed);
    if (!queued) {
        httpd_resp_set_status(req, "409 Conflict");
    }
    char body[64];
    int len = snprintf(body, sizeof body,
                       "{\"queued\":%s,\"x\":%d,\"y\":%d}",
                       queued ? "true" : "false", x, y);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, body, len);
    return ESP_OK;
}

/* POST /api/demo — run the 27 s attract reel (POLISH-06). Starts only from a
 * quiet Listening/Idle; a live ask aborts it and any tap ends it. */
static esp_err_t demo_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    /* Answer what will actually happen. The consumer only starts the reel
     * from LISTENING or IDLE and only when one is not already running; every
     * other request was consumed and dropped while this said "queued". The
     * phase can still move before the app task looks, so a rare late drop
     * remains possible — it is now logged there too. */
    const jr_state_t p = jr_orch_phase(&s_app.orch);
    httpd_resp_set_type(req, "application/json");
    if (s_demo_start_ms != 0U) {
        httpd_resp_sendstr(req, "{\"queued\":false,\"reason\":\"running\"}");
        return ESP_OK;
    }
    if (p != JR_ST_LISTENING && p != JR_ST_IDLE) {
        char buf[96];
        int n = snprintf(buf, sizeof buf,
                         "{\"queued\":false,\"reason\":\"phase\","
                         "\"phase\":\"%s\"}", jr_state_name(p));
        httpd_resp_send(req, buf, n);
        return ESP_OK;
    }
    atomic_store(&s_demo_req, true);
    httpd_resp_sendstr(req, "{\"queued\":true,\"reel_s\":27}");
    return ESP_OK;
}

/* GET /api/display/choices/hit?x=..&y=.. — resolve a panel point to an arc.
 * Lets the hit geometry be checked against the rendered pixels without a finger. */
static esp_err_t choices_hit_handler(httpd_req_t *req)
{
    int x = -1, y = -1;
    if (!query_int(req, "x", &x) || !query_int(req, "y", &y)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "need x and y");
        return ESP_OK;
    }
    const int idx = jr_display_choice_hit(x, y);
    char body[96];
    int len = snprintf(body, sizeof body, "{\"x\":%d,\"y\":%d,\"index\":%d}", x, y, idx);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, body, len);
    return ESP_OK;
}

/* POST /api/display/hud?on=0|1 — A/B the HUD's frame-rate cost on real glass. */
static esp_err_t hud_toggle_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    int on = 1;
    if (!query_int(req, "on", &on) || (on != 0 && on != 1)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "on must be 0 or 1");
        return ESP_OK;
    }
    jr_display_set_hud_enabled(on != 0);
    char body[64];
    int n = snprintf(body, sizeof body, "{\"hud\":%s}", on ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

/* POST /api/display/holo?on=0|1 — toggle Wave 4 / Glass 3.0 3D Geodesic Core. */
static esp_err_t holo_toggle_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    int on = 1;
    if (!query_int(req, "on", &on) || (on != 0 && on != 1)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "on must be 0 or 1");
        return ESP_OK;
    }
    jr_display_holo_set(on != 0);
    char body[64];
    int n = snprintf(body, sizeof body, "{\"ok\":true,\"holo\":%s}", on ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

/* POST /api/display/glass3?mode=auto|chrono|aetherium|classic&transition=shutter|iris|glide|classic
 * Switch Glass 3.0 ring mode and/or Glass 3.7 Cinema transition mode (0 new HTTP slots). */
static esp_err_t glass3_mode_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    char q[24] = {0};
    if (query_str(req, "mode", q, sizeof q)) {
        if (strcmp(q, "auto") == 0) {
            jr_display_glass3_set(JR_GLASS3_AUTO);
        } else if (strcmp(q, "chrono") == 0) {
            jr_display_glass3_set(JR_GLASS3_CHRONO);
        } else if (strcmp(q, "aetherium") == 0) {
            jr_display_glass3_set(JR_GLASS3_AETHERIUM);
        } else if (strcmp(q, "classic") == 0) {
            jr_display_glass3_set(JR_GLASS3_CLASSIC);
        } else {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "mode must be auto|chrono|aetherium|classic");
            return ESP_OK;
        }
    }
    char tq[24] = {0};
    if (query_str(req, "transition", tq, sizeof tq)) {
        if (strcmp(tq, "shutter") == 0) {
            app_set_transition_mode(JR_TRANSITION_SHUTTER);
        } else if (strcmp(tq, "iris") == 0) {
            app_set_transition_mode(JR_TRANSITION_IRIS);
        } else if (strcmp(tq, "glide") == 0) {
            app_set_transition_mode(JR_TRANSITION_GLIDE);
        } else if (strcmp(tq, "classic") == 0) {
            app_set_transition_mode(JR_TRANSITION_CLASSIC);
        } else {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                "transition must be shutter|iris|glide|classic");
            return ESP_OK;
        }
    }
    const jr_glass3_mode_t cur = jr_display_glass3_get();
    const jr_display_transition_t tr = jr_display_transition_get();
    char body[160];
    int n = snprintf(body, sizeof body,
                     "{\"ok\":true,\"glass3_mode\":\"%s\",\"glass3\":%s,\"transition\":\"%s\"}",
                     jr_display_glass3_name(cur),
                     cur != JR_GLASS3_CLASSIC ? "true" : "false",
                     jr_display_transition_name(tr));
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

/* POST /api/display/gist[?clear=1] — Glass 3.7 20-second Reply Gist card.
 * Control-gated. JSON body: {kind, eyebrow, hero, detail, detail2, footer, ttl_ms}. */
static esp_err_t display_gist_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    int clear_v = 0;
    if (query_int(req, "clear", &clear_v) && clear_v == 1) {
        jr_display_gist_dismiss();
        httpd_resp_set_type(req, "application/json");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        httpd_resp_sendstr(req, "{\"ok\":true,\"active\":false}");
        return ESP_OK;
    }
    if (req->content_len <= 0 || req->content_len > 512) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "gist JSON body required (1..512 bytes) or ?clear=1");
        return ESP_OK;
    }
    char body[516] = {0};
    size_t got = 0U;
    while (got < (size_t)req->content_len) {
        int r = httpd_req_recv(req, body + got, (size_t)req->content_len - got);
        if (r <= 0) {
            if (r == HTTPD_SOCK_ERR_TIMEOUT) {
                continue;
            }
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "failed to read gist body");
            return ESP_OK;
        }
        got += (size_t)r;
    }
    body[got] = '\0';

    cJSON *root = cJSON_Parse(body);
    if (root == NULL || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid JSON object");
        return ESP_OK;
    }
    const cJSON *kind_item = cJSON_GetObjectItemCaseSensitive(root, "kind");
    const cJSON *eye_item  = cJSON_GetObjectItemCaseSensitive(root, "eyebrow");
    const cJSON *hero_item = cJSON_GetObjectItemCaseSensitive(root, "hero");
    const cJSON *det_item  = cJSON_GetObjectItemCaseSensitive(root, "detail");
    const cJSON *det2_item = cJSON_GetObjectItemCaseSensitive(root, "detail2");
    const cJSON *ftr_item  = cJSON_GetObjectItemCaseSensitive(root, "footer");
    const cJSON *ttlm_item = cJSON_GetObjectItemCaseSensitive(root, "ttl_ms");
    const cJSON *ttls_item = cJSON_GetObjectItemCaseSensitive(root, "ttl_s");

    jr_gist_kind_t kind = JR_GIST_ANSWER;
    if (kind_item != NULL && !cJSON_IsNull(kind_item)) {
        if (!cJSON_IsString(kind_item) || kind_item->valuestring == NULL) {
            cJSON_Delete(root);
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                "kind must be number|event|timer|note|weather|briefing|answer");
            return ESP_OK;
        }
        kind = jr_gist_parse_kind(kind_item->valuestring);
        if (kind == JR_GIST_NONE) {
            cJSON_Delete(root);
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                "kind must be number|event|timer|note|weather|briefing|answer");
            return ESP_OK;
        }
    }
    uint32_t ttl_raw_ms = JR_GIST_DEFAULT_MS;
    if (cJSON_IsNumber(ttlm_item) && ttlm_item->valuedouble > 0.0) {
        double ms = ttlm_item->valuedouble;
        if (ms > 600000.0) {
            ms = 600000.0;
        }
        ttl_raw_ms = (uint32_t)lrint(ms);
    } else if (cJSON_IsNumber(ttls_item) && ttls_item->valuedouble > 0.0) {
        double s = ttls_item->valuedouble;
        if (s > 600.0) {
            s = 600.0;
        }
        ttl_raw_ms = (uint32_t)lrint(s * 1000.0);
    }
    const uint32_t ttl_ms = jr_gist_clamp_ttl(ttl_raw_ms);

    jr_display_gist_t dg = {0};
    dg.kind = (uint8_t)kind;
    jr_gist_sanitize(dg.eyebrow, sizeof dg.eyebrow,
                     cJSON_IsString(eye_item) ? eye_item->valuestring : NULL);
    jr_gist_sanitize(dg.hero, sizeof dg.hero,
                     cJSON_IsString(hero_item) ? hero_item->valuestring : NULL);
    jr_gist_sanitize(dg.detail, sizeof dg.detail,
                     cJSON_IsString(det_item) ? det_item->valuestring : NULL);
    jr_gist_sanitize(dg.detail2, sizeof dg.detail2,
                     cJSON_IsString(det2_item) ? det2_item->valuestring : NULL);
    jr_gist_sanitize(dg.footer, sizeof dg.footer,
                     cJSON_IsString(ftr_item) ? ftr_item->valuestring : NULL);
    dg.ttl_ms = ttl_ms;
    cJSON_Delete(root);

    if (dg.eyebrow[0] == '\0' && dg.hero[0] == '\0' && dg.detail[0] == '\0') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "need non-empty eyebrow, hero, or detail");
        return ESP_OK;
    }
    jr_display_gist_show(&dg);
    atomic_store(&s_glass_poke_req, true);

    char resp[128];
    int n = snprintf(resp, sizeof resp,
                     "{\"ok\":true,\"active\":true,\"kind\":\"%s\",\"ttl_ms\":%u}",
                     jr_gist_kind_name(kind), (unsigned)ttl_ms);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, resp, n);
    return ESP_OK;
}

/* ---- Glass 3.7+: Nano Reef Virtual Aquarium HTTP Control ---------------- */
static uint32_t http_aquarium_now_epoch_s(void)
{
    time_t tt = time(NULL);
    struct tm tmv;
    localtime_r(&tt, &tmv);
    return (tmv.tm_year >= 2020 - 1900 && tt > 0) ? (uint32_t)tt : 0U;
}

static esp_err_t aquarium_send_json(httpd_req_t *req)
{
    const size_t cap = 2048U;
    jr_aq_tank_t *tank = heap_caps_calloc(1, sizeof(*tank),
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tank == NULL) {
        tank = calloc(1, sizeof(*tank));
    }
    char *out = heap_caps_calloc(1, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (out == NULL) {
        out = calloc(1, cap);
    }
    if (tank == NULL || out == NULL) {
        free(tank);
        free(out);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
        return ESP_OK;
    }

    bool active = false;
    app_aquarium_snapshot(tank, &active);
    const uint32_t now_epoch = http_aquarium_now_epoch_s();

    int n = snprintf(
        out, cap,
        "{\"ok\":true,\"active\":%s,\"biome\":\"%s\","
        "\"coral_level\":%u,\"coral_xp\":%u,\"pearls\":%u,"
        "\"algae\":%u,\"total_feeds\":%u,\"fish\":[",
        active ? "true" : "false",
        jr_aq_biome_name((jr_aq_biome_t)tank->biome),
        (unsigned)jr_aq_coral_level(tank),
        (unsigned)tank->coral_xp,
        (unsigned)tank->pearls,
        (unsigned)tank->algae,
        (unsigned)tank->total_feeds);

    bool first = true;
    for (uint8_t i = 0U; i < JR_AQ_MAX_FISH && n > 0 && (size_t)n < cap - 32U; ++i) {
        const jr_aq_fish_t *f = &tank->fish[i];
        if (!f->active) {
            continue;
        }
        int w = snprintf(
            out + n, cap - (size_t)n,
            "%s{\"idx\":%u,\"name\":\"%s\",\"species\":\"%s\","
            "\"stage\":\"%s\",\"xp\":%u,\"hunger\":%u,"
            "\"happiness\":%u,\"age_hours\":%u}",
            first ? "" : ",",
            (unsigned)i,
            f->name,
            jr_aq_species_name((jr_aq_species_t)f->species),
            jr_aq_stage_name(jr_aq_fish_stage(f)),
            (unsigned)f->xp,
            (unsigned)f->hunger,
            (unsigned)f->happiness,
            (unsigned)jr_aq_fish_age_hours(f, now_epoch));
        if (w < 0 || (size_t)n + (size_t)w >= cap - 4U) {
            break;
        }
        n += w;
        first = false;
    }
    if (n > 0 && (size_t)n + 3U <= cap) {
        n += snprintf(out + n, cap - (size_t)n, "]}");
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, out, n);
    free(out);
    free(tank);
    return err;
}

/* GET /api/aquarium — paired GET returning living Nano Reef tank state. */
static esp_err_t aquarium_get_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) {
        return ESP_OK;
    }
    return aquarium_send_json(req);
}

/* POST /api/aquarium — control-gated actions:
 * ?action=open|close|feed|clean|shake|biome|add|remove
 * with optional biome=, species=, name=, idx=. */
/* The legacy feed action has no coordinates. A mirror tap must supply both
 * pixel indices exactly once, inside the 466 px circular glass. */
static bool aquarium_feed_point(const char *query, uint16_t *x, uint16_t *y, bool *targeted)
{
    unsigned seen = 0;
    for (const char *key = query; *key; ) {
        const char *end = strchr(key, '&');
        if (!end) end = key + strlen(key);
        const bool is_x = *key == 'x' || *key == 'X';
        if ((is_x || *key == 'y' || *key == 'Y') && (key + 1 == end || key[1] == '=')) {
            const unsigned bit = is_x ? 1U : 2U;
            if ((seen & bit) || end - key < 3 || end - key > 5) return false;
            unsigned value = 0;
            for (const char *p = key + 2; p < end; ++p) {
                if (*p < '0' || *p > '9') return false;
                value = value * 10U + (unsigned)(*p - '0');
            }
            if (value >= 466U) return false;
            if (bit == 1U) *x = (uint16_t)value;
            else *y = (uint16_t)value;
            seen |= bit;
        }
        key = *end ? end + 1 : end;
    }
    *targeted = seen != 0;
    if (!seen) return true;
    if (seen != 3U) return false;
    const int dx = 2 * *x - 465, dy = 2 * *y - 465;
    return dx * dx + dy * dy <= 466 * 466;
}

static esp_err_t aquarium_post_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    char q[256] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK || q[0] == '\0') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "missing action (open|close|feed|clean|shake|biome|add|remove)");
        return ESP_OK;
    }
    char act[24] = {0};
    if (httpd_query_key_value(q, "action", act, sizeof act) != ESP_OK ||
        !url_decode_in_place(act) || act[0] == '\0') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "missing action (open|close|feed|clean|shake|biome|add|remove)");
        return ESP_OK;
    }

    if (strcasecmp(act, "open") == 0) {
        app_aquarium_set_active(true);
    } else if (strcasecmp(act, "close") == 0) {
        app_aquarium_set_active(false);
    } else if (strcasecmp(act, "feed") == 0) {
        uint16_t x = 233U, y = 180U;
        bool targeted;
        if (!aquarium_feed_point(q, &x, &y, &targeted)) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid aquarium coordinates");
            return ESP_OK;
        }
        if (targeted && (!app_aquarium_is_active() || !jr_display_aquarium_visible())) {
            httpd_resp_set_status(req, "409 Conflict");
            httpd_resp_set_type(req, "application/json");
            httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"aquarium not visible\"}");
            return ESP_OK;
        }
        if (app_aquarium_feed(x, y, targeted) < 0) {
            httpd_resp_set_status(req, "503 Service Unavailable");
            httpd_resp_set_type(req, "application/json");
            httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"aquarium busy\"}");
            return ESP_OK;
        }
    } else if (strcasecmp(act, "clean") == 0) {
        app_aquarium_clean();
    } else if (strcasecmp(act, "shake") == 0) {
        app_aquarium_shake();
    } else if (strcasecmp(act, "biome") == 0) {
        char bio[32] = {0};
        jr_aq_biome_t b = JR_AQ_BIOME_REEF;
        if (httpd_query_key_value(q, "biome", bio, sizeof bio) != ESP_OK ||
            !url_decode_in_place(bio) || !jr_aq_biome_parse(bio, &b)) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                "invalid biome (use reef|abyss|koi)");
            return ESP_OK;
        }
        app_aquarium_set_biome(b);
    } else if (strcasecmp(act, "add") == 0) {
        char sp_str[32] = {0};
        jr_aq_species_t sp = JR_AQ_SP_CLOWNFISH;
        if (httpd_query_key_value(q, "species", sp_str, sizeof sp_str) != ESP_OK ||
            !url_decode_in_place(sp_str) || !jr_aq_species_parse(sp_str, &sp)) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                "invalid species");
            return ESP_OK;
        }
        char name_str[64] = {0};
        if (httpd_query_key_value(q, "name", name_str, sizeof name_str) == ESP_OK) {
            if (!url_decode_in_place(name_str)) {
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                    "malformed URL encoding in name");
                return ESP_OK;
            }
        }
        const int idx = app_aquarium_add(sp, name_str[0] != '\0' ? name_str : NULL);
        if (idx < 0) {
            httpd_resp_set_status(req, "409 Conflict");
            httpd_resp_set_type(req, "application/json");
            httpd_resp_set_hdr(req, "Cache-Control", "no-store");
            httpd_resp_sendstr(req,
                "{\"ok\":false,\"error\":\"tank full (max 8 creatures)\"}");
            return ESP_OK;
        }
    } else if (strcasecmp(act, "remove") == 0) {
        char idx_str[16] = {0};
        char name_str[64] = {0};
        if (httpd_query_key_value(q, "idx", idx_str, sizeof idx_str) == ESP_OK &&
            idx_str[0] != '\0') {
            char *end = NULL;
            long val = strtol(idx_str, &end, 10);
            if (end == idx_str || *end != '\0' ||
                val < 0 || val >= (long)JR_AQ_MAX_FISH) {
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                    "idx must be 0..7");
                return ESP_OK;
            }
            if (!app_aquarium_remove((uint8_t)val)) {
                httpd_resp_send_err(req, HTTPD_404_NOT_FOUND,
                                    "creature not found");
                return ESP_OK;
            }
        } else if (httpd_query_key_value(q, "name", name_str, sizeof name_str) == ESP_OK &&
                   name_str[0] != '\0') {
            if (!url_decode_in_place(name_str)) {
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                    "malformed URL encoding in name");
                return ESP_OK;
            }
            if (!app_aquarium_remove_by_name(name_str)) {
                httpd_resp_send_err(req, HTTPD_404_NOT_FOUND,
                                    "creature not found");
                return ESP_OK;
            }
        } else {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                "provide idx (0..7) or name");
            return ESP_OK;
        }
    } else {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "invalid action (open|close|feed|clean|shake|biome|add|remove)");
        return ESP_OK;
    }

    return aquarium_send_json(req);
}

/* POST /api/debug/cue?kind=tick|scrub|confirm|dismiss|limit|mode|mute_on|mute_off|wake|timer
 * Audition Glass 3.0 sculpted 24 kHz acoustic feedback from Command Deck. */
static esp_err_t cue_audition_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    char kind[20] = {0};
    if (!query_str(req, "kind", kind, sizeof kind)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "kind required");
        return ESP_OK;
    }
    esp_err_t err = ESP_OK;
    if (strcmp(kind, "wake") == 0) {
        jr_audio_play_wake_cue();
    } else if (strcmp(kind, "timer") == 0) {
        jr_audio_play_timer_chime();
    } else {
        jr_cue_kind_t ck = JR_CUE_KIND_COUNT;
        if (strcmp(kind, "tick") == 0)           ck = JR_CUE_TICK;
        else if (strcmp(kind, "scrub") == 0)     ck = JR_CUE_SCRUB;
        else if (strcmp(kind, "confirm") == 0)   ck = JR_CUE_CONFIRM;
        else if (strcmp(kind, "dismiss") == 0)   ck = JR_CUE_DISMISS;
        else if (strcmp(kind, "limit") == 0)     ck = JR_CUE_LIMIT;
        else if (strcmp(kind, "mode") == 0)      ck = JR_CUE_MODE;
        else if (strcmp(kind, "mute_on") == 0)   ck = JR_CUE_MUTE_ON;
        else if (strcmp(kind, "mute_off") == 0)  ck = JR_CUE_MUTE_OFF;
        else {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "unknown cue kind");
            return ESP_OK;
        }
        err = jr_audio_play_cue(ck, jr_cue_amplitude_permille(ck, s_out_vol));
    }
    char body[96];
    int n = snprintf(body, sizeof body, "{\"ok\":%s,\"kind\":\"%s\",\"err\":\"%s\"}",
                     err == ESP_OK ? "true" : "false", kind, esp_err_to_name(err));
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

/* The charge route copies only the sampler's fixed cache. Request input never
 * chooses an address or starts I2C, and settings are limits, not current draw.
 * Small chunks avoid a multi-kilobyte allocation from the TLS internal heap. */
static esp_err_t power_charge_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) { return ESP_OK; }
    jr_power_charge_t sample;
    const esp_err_t read_error = jr_power_charge_read(&sample);
    jr_power_charge_decoded_t decoded;
    jr_power_charge_decode(&sample, &decoded);
    char body[384];
    int n = snprintf(body, sizeof body,
        "{\"read_error\":\"%s\",\"complete\":%s,\"sample_seq\":%u,"
        "\"age_ms\":%u,\"span_ms\":%u,\"started_ms\":%llu,\"completed_ms\":%llu,"
        "\"atomic_snapshot\":false,\"measured_current\":false,\"registers\":[",
        esp_err_to_name(read_error), sample.complete ? "true" : "false",
        (unsigned)sample.sample_seq, (unsigned)sample.age_ms,
        (unsigned)sample.span_ms, (unsigned long long)sample.started_ms,
        (unsigned long long)sample.completed_ms);
    if (n < 0 || (size_t)n >= sizeof body) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "charge encoding failed");
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send_chunk(req, body, (size_t)n);
    if (err != ESP_OK) { return err; }
    for (size_t i = 0; i < JR_POWER_CHARGE_REG_COUNT; ++i) {
        const jr_power_charge_reg_t *reg = &sample.regs[i];
        n = snprintf(body, sizeof body,
            "%s{\"address\":%u,\"raw\":%u,\"attempted\":%s,\"read_ok\":%s,"
            "\"available\":%s,\"has_success\":%s,\"error\":%ld,"
            "\"attempt_age_ms\":%u,\"last_success_age_ms\":%u}",
            i ? "," : "", (unsigned)reg->address, (unsigned)reg->raw,
            reg->attempted ? "true" : "false", reg->read_ok ? "true" : "false",
            reg->available ? "true" : "false", reg->has_success ? "true" : "false",
            (long)reg->error, (unsigned)reg->attempt_age_ms,
            (unsigned)reg->last_success_age_ms);
        if (n < 0 || (size_t)n >= sizeof body) { return ESP_FAIL; }
        err = httpd_resp_send_chunk(req, body, (size_t)n);
        if (err != ESP_OK) { return err; }
    }
    err = httpd_resp_sendstr_chunk(req, "],\"decoded\":{");
    if (err != ESP_OK) { return err; }
    const struct {
        const char *name;
        jr_power_charge_value_t value;
    } fields[] = {
        {"usb_present", decoded.usb_present},
        {"battery_present", decoded.battery_present},
        {"thermal_regulation", decoded.thermal_regulation},
        {"current_limited", decoded.current_limited},
        {"direction", decoded.direction},
        {"charge_phase", decoded.charge_phase},
        {"vindpm_active", decoded.vindpm_active},
        {"vindpm_millivolts", decoded.vindpm_millivolts},
        {"input_limit_milliamps", decoded.input_limit_milliamps},
        {"charge_enabled", decoded.charge_enabled},
        {"precharge_milliamps", decoded.precharge_milliamps},
        {"constant_current_milliamps", decoded.constant_current_milliamps},
        {"termination_enabled", decoded.termination_enabled},
        {"termination_milliamps", decoded.termination_milliamps},
        {"cv_millivolts", decoded.cv_millivolts},
        {"thermal_threshold_c", decoded.thermal_threshold_c},
        {"precharge_timeout_enabled", decoded.precharge_timeout_enabled},
        {"precharge_timeout_minutes", decoded.precharge_timeout_minutes},
        {"charge_timeout_enabled", decoded.charge_timeout_enabled},
        {"charge_timeout_hours", decoded.charge_timeout_hours},
        {"timeout_slows_when_limited", decoded.timeout_slows_when_limited},
    };
    for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i) {
        char value[16] = "null";
        if (fields[i].value.available) {
            (void)snprintf(value, sizeof value, "%u", (unsigned)fields[i].value.value);
        }
        n = snprintf(body, sizeof body, "%s\"%s\":%s",
                     i ? "," : "", fields[i].name, value);
        if (n < 0 || (size_t)n >= sizeof body) { return ESP_FAIL; }
        err = httpd_resp_send_chunk(req, body, (size_t)n);
        if (err != ESP_OK) { return err; }
    }
    err = httpd_resp_sendstr_chunk(req, "}}");
    return err == ESP_OK ? httpd_resp_send_chunk(req, NULL, 0) : err;
}

/* POST /api/power/care?enable=1|0 — toggle 80% Desk Battery Care (or JSON
 * body {"enable":true|false}). Pairing token + control intent required. */
static esp_err_t power_care_post_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    bool have_enable = false;
    bool enable = false;
    char q[64] = {0};
    char v[16] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK &&
        httpd_query_key_value(q, "enable", v, sizeof v) == ESP_OK &&
        v[0] != '\0') {
        if (strcmp(v, "1") == 0 || strcasecmp(v, "true") == 0 ||
            strcasecmp(v, "on") == 0) {
            have_enable = true;
            enable = true;
        } else if (strcmp(v, "0") == 0 || strcasecmp(v, "false") == 0 ||
                   strcasecmp(v, "off") == 0) {
            have_enable = true;
            enable = false;
        }
    }
    if (!have_enable && req->content_len > 0 && req->content_len <= 128) {
        char jbuf[129] = {0};
        size_t got = 0U;
        while (got < (size_t)req->content_len) {
            int r = httpd_req_recv(req, jbuf + got,
                                   (size_t)req->content_len - got);
            if (r <= 0) {
                break;
            }
            got += (size_t)r;
        }
        jbuf[got] = '\0';
        cJSON *root = cJSON_Parse(jbuf);
        if (root != NULL) {
            const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, "enable");
            if (item == NULL) {
                item = cJSON_GetObjectItemCaseSensitive(root, "enabled");
            }
            if (cJSON_IsBool(item)) {
                have_enable = true;
                enable = cJSON_IsTrue(item);
            } else if (cJSON_IsNumber(item)) {
                have_enable = true;
                enable = item->valuedouble != 0.0;
            }
            cJSON_Delete(root);
        }
    }
    if (!have_enable) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "enable=1|0 or JSON {\"enable\":bool} required");
        return ESP_OK;
    }
    const esp_err_t err = app_set_battery_care(enable);
    if (err != ESP_OK) {
        char ebuf[96];
        int en = snprintf(ebuf, sizeof ebuf,
                          "{\"ok\":false,\"error\":\"%s\"}",
                          esp_err_to_name(err));
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        httpd_resp_send(req, ebuf, en > 0 && (size_t)en < sizeof ebuf ? en : 0);
        return ESP_OK;
    }
    jr_power_care_status_t care = {0};
    jr_power_care_status(&care);
    char body[224];
    int n = snprintf(body, sizeof body,
                     "{\"ok\":true,\"care_enabled\":%s,\"holding\":%s,"
                     "\"cv_mv\":%u,\"icc_ma\":%u,"
                     "\"thermal_throttle\":%s,\"thermal_pause\":%s}",
                     care.enabled ? "true" : "false",
                     care.holding ? "true" : "false",
                     (unsigned)care.cv_mv,
                     (unsigned)care.icc_ma,
                     care.thermal_throttle ? "true" : "false",
                     care.thermal_pause ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, n > 0 && (size_t)n < sizeof body ? n : 0);
    return ESP_OK;
}

static esp_err_t sensors_handler(httpd_req_t *req)
{
    http_note_activity();
    /* Start the samplers on first use rather than at boot — see the note in
     * app_main(). Both calls are idempotent. The first request after boot
     * therefore reports available=false while the samplers warm up (one 10 ms
     * period for the IMU, one 5 s period for the battery); the next is live. */
    (void)jr_imu_start();
    (void)jr_power_start();

    jr_imu_t imu = {0};
    jr_power_t bat = {0};
    const bool have_imu = jr_imu_read(&imu) == ESP_OK;
    const bool have_bat = jr_power_read(&bat) == ESP_OK;
    jr_power_care_status_t care = {0};
    jr_power_care_status(&care);
    jr_power_analytics_t ana = {0};
    app_power_analytics_get(&ana);
    char pmic_die_str[12];
    if (care.pmic_die_c != (int8_t)-128) {
        snprintf(pmic_die_str, sizeof pmic_die_str, "%d", (int)care.pmic_die_c);
    } else {
        strlcpy(pmic_die_str, "null", sizeof pmic_die_str);
    }

    char body[1536];
    int n = snprintf(body, sizeof body,
        "{\"imu\":{\"available\":%s,\"present\":%s,\"i2c_addr\":\"0x%02X\","
        "\"raw\":{\"ax\":%d,\"ay\":%d,\"az\":%d},"
        "\"g\":{\"x\":%.3f,\"y\":%.3f,\"z\":%.3f},"
        "\"pitch_deg\":%.1f,\"roll_deg\":%.1f,\"orientation\":\"%s\","
        "\"motion_mg\":%.1f,\"moving\":%s,\"shake\":%s,"
        "\"sample_seq\":%u,\"age_ms\":%u},"
        "\"battery\":{\"available\":%s,\"present\":%s,\"charging\":%s,"
        "\"usb_present\":%s,\"percent\":%d,\"millivolts\":%u,"
        "\"sample_seq\":%u,\"age_ms\":%u},"
        "\"pmic_die_c\":%s,\"vbus_mv\":%u,\"vsys_mv\":%u,"
        "\"pmic_i2c_err\":%u,\"imu_i2c_err\":%u,"
        "\"power_care\":{\"enabled\":%s,\"holding\":%s,"
        "\"thermal_throttle\":%s,\"thermal_pause\":%s,"
        "\"cv_mv\":%u,\"icc_ma\":%u},"
        "\"battery_analytics\":{\"rate_valid\":%s,\"rate_pct_hr\":%.1f,"
        "\"mv_per_hr\":%d,\"eta_empty_min\":%d,\"eta_full_min\":%d,"
        "\"sag_mv\":%u,\"chip_c_max\":%d,\"pmic_c_max\":%d,"
        "\"time_on_bat_s\":%u,\"time_on_usb_s\":%u}}",
        have_imu ? "true" : "false",
        imu.present ? "true" : "false",
        (unsigned)imu.i2c_addr,
        (int)imu.ax, (int)imu.ay, (int)imu.az,
        (double)imu.gx, (double)imu.gy, (double)imu.gz,
        (double)imu.pitch_deg, (double)imu.roll_deg,
        imu.orientation ? imu.orientation : "unknown",
        (double)imu.motion_mg,
        imu.moving ? "true" : "false",
        imu.shake ? "true" : "false",
        (unsigned)imu.sample_seq, (unsigned)imu.age_ms,
        have_bat ? "true" : "false",
        bat.present ? "true" : "false",
        bat.charging ? "true" : "false",
        bat.usb_present ? "true" : "false",
        bat.percent == 0xFF ? -1 : (int)bat.percent,
        (unsigned)bat.millivolts,
        (unsigned)bat.sample_seq, (unsigned)bat.age_ms,
        pmic_die_str,
        (unsigned)care.vbus_mv,
        (unsigned)care.vsys_mv,
        (unsigned)jr_power_i2c_errors(),
        (unsigned)jr_imu_i2c_errors(),
        care.enabled ? "true" : "false",
        care.holding ? "true" : "false",
        care.thermal_throttle ? "true" : "false",
        care.thermal_pause ? "true" : "false",
        (unsigned)care.cv_mv,
        (unsigned)care.icc_ma,
        ana.rate_valid ? "true" : "false",
        (double)ana.rate_pct_x10_hr / 10.0,
        (int)ana.mv_per_hr,
        (int)ana.eta_empty_min,
        (int)ana.eta_full_min,
        (unsigned)ana.sag_mv,
        (int)ana.chip_c_max,
        (int)ana.pmic_c_max,
        (unsigned)ana.time_on_bat_s,
        (unsigned)ana.time_on_usb_s);
    if (n < 0 || (size_t)n >= sizeof body) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "sensor status encoding failed");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

static esp_err_t touch_status_handler(httpd_req_t *req)
{
    http_note_activity();
    bool active = atomic_load(&s_touch_challenge_active);
    bool verified = atomic_load(&s_touch_challenge_verified);
    char body[768];
    int n = snprintf(body, sizeof body,
        "{\"available\":true,\"events\":%u,\"taps\":%u,"
        "\"long_presses\":%u,\"swipes\":%u,\"last\":{"
        "\"kind\":\"%s\",\"x\":%u,\"y\":%u,\"dx\":%d,"
        "\"dy\":%d,\"duration_ms\":%u},\"shade_open\":%s,"
        "\"panel_touch_challenge\":{\"pending\":%s,\"active\":%s,"
        "\"verified\":%s,\"evidence_level\":\"%s\","
        "\"expected_sector\":%u,\"correct_rounds\":%u,"
        "\"attempts\":%u,\"wrong\":%u,\"last_mapped_sector\":%u,"
        "\"last_latency_ms\":%u}}",
        (unsigned)atomic_load(&s_touch_events),
        (unsigned)atomic_load(&s_touch_taps),
        (unsigned)atomic_load(&s_touch_long_presses),
        (unsigned)atomic_load(&s_touch_swipes),
        touch_kind_name((jr_input_kind_t)atomic_load(&s_touch_last_kind)),
        (unsigned)atomic_load(&s_touch_last_x),
        (unsigned)atomic_load(&s_touch_last_y),
        atomic_load(&s_touch_last_dx), atomic_load(&s_touch_last_dy),
        (unsigned)atomic_load(&s_touch_last_duration_ms),
        jr_display_nav_overlay() == JR_DISPLAY_OVERLAY_SHADE ? "true" : "false",
        atomic_load(&s_touch_challenge_start_requested) ? "true" : "false",
        active ? "true" : "false", verified ? "true" : "false",
        verified ? "physical_human_challenge" :
                   active ? "control_path_waiting_for_human" : "software",
        (unsigned)atomic_load(&s_touch_challenge_expected),
        (unsigned)atomic_load(&s_touch_challenge_correct),
        (unsigned)atomic_load(&s_touch_challenge_attempts),
        (unsigned)atomic_load(&s_touch_challenge_wrong),
        (unsigned)atomic_load(&s_touch_challenge_last_mapped),
        (unsigned)atomic_load(&s_touch_challenge_last_latency_ms));
    if (n < 0 || (size_t)n >= sizeof body) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "touch status encoding failed");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

static esp_err_t panel_touch_control_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    char query[64];
    char action[16] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof query) != ESP_OK ||
        httpd_query_key_value(query, "action", action, sizeof action) != ESP_OK) {
        return touch_status_handler(req);
    }
    if (strcmp(action, "start") == 0) {
        atomic_store(&s_touch_challenge_cancel_requested, false);
        atomic_store(&s_touch_challenge_start_requested, true);
        httpd_resp_set_status(req, "202 Accepted");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":true,\"queued\":true,\"rounds_required\":3}"
        );
        return ESP_OK;
    }
    if (strcmp(action, "cancel") == 0) {
        atomic_store(&s_touch_challenge_start_requested, false);
        atomic_store(&s_touch_challenge_cancel_requested, true);
        httpd_resp_set_status(req, "202 Accepted");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":true,\"cancelled\":true}");
        return ESP_OK;
    }
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                        "?action=start|cancel");
    return ESP_OK;
}

static esp_err_t ui_shade_control_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    char query[64];
    char action[16] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof query) != ESP_OK ||
        httpd_query_key_value(query, "action", action, sizeof action) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "?action=open|close|toggle");
        return ESP_OK;
    }
    bool open = jr_display_nav_overlay() == JR_DISPLAY_OVERLAY_SHADE;
    if (strcmp(action, "open") == 0) {
        open = true;
    } else if (strcmp(action, "close") == 0) {
        open = false;
    } else if (strcmp(action, "toggle") == 0) {
        open = !open;
    } else {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "?action=open|close|toggle");
        return ESP_OK;
    }
    jr_display_nav_shade(open);
    if (open) atomic_store(&s_glass_poke_req, true);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, open
        ? "{\"ok\":true,\"shade_open\":true}"
        : "{\"ok\":true,\"shade_open\":false}");
    return ESP_OK;
}

void secure_zero(void *ptr, size_t size)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (size-- > 0U) {
        *p++ = 0U;
    }
}

/* cJSON's parser is recursive. Bound structural depth before parsing so a
 * paired LAN client cannot turn a small (<=1536-byte) but pathological body
 * into an HTTP-task stack overflow. The accepted Agent Link schema needs only
 * root -> evidence array -> evidence object (depth three). */
static bool json_depth_within(const char *json, size_t length,
                              unsigned max_depth)
{
    unsigned depth = 0U;
    bool in_string = false;
    bool escaped = false;
    for (size_t i = 0; i < length; ++i) {
        char ch = json[i];
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                in_string = false;
            }
            continue;
        }
        if (ch == '"') {
            in_string = true;
        } else if (ch == '{' || ch == '[') {
            if (++depth > max_depth) {
                return false;
            }
        } else if (ch == '}' || ch == ']') {
            if (depth == 0U) {
                return false;
            }
            depth--;
        }
    }
    return !in_string && depth == 0U;
}

static esp_err_t pairing_claim_handler(httpd_req_t *req)
{
    if (!control_intent_required(req)) {
        return ESP_OK;
    }
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    uint32_t until = atomic_load(&s_pairing_claim_until_ms);
    if (until == 0U || (int32_t)(until - now) <= 0) {
        atomic_store(&s_pairing_claim_until_ms, 0U);
        atomic_store(&s_pairing_claim_code, 0U);
        atomic_store(&s_pairing_claim_attempts, 0U);
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"hold BOOT 1.5-5 seconds; retry within 60 seconds\"}");
        return ESP_OK;
    }

    static const char *code_header = "X-JarvisNano-Pair-Code";
    char code_text[8] = {0};
    size_t code_length = httpd_req_get_hdr_value_len(req, code_header);
    uint64_t parsed_code = 0U;
    const uint32_t expected_code = atomic_load(&s_pairing_claim_code);
    bool code_ok = code_length == 6U &&
        httpd_req_get_hdr_value_str(req, code_header, code_text,
                                    sizeof code_text) == ESP_OK &&
        companion_query_u64(code_text, &parsed_code) &&
        parsed_code == expected_code;
    secure_zero(code_text, sizeof code_text);
    if (!code_ok || expected_code == 0U) {
        const uint32_t attempts =
            atomic_fetch_add(&s_pairing_claim_attempts, 1U) + 1U;
        if (attempts >= 3U) {
            atomic_store(&s_pairing_claim_until_ms, 0U);
            atomic_store(&s_pairing_claim_code, 0U);
        }
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            attempts >= 3U
                ? "{\"ok\":false,\"error\":\"pairing code rejected; open a new physical window\"}"
                : "{\"ok\":false,\"error\":\"pairing code rejected\"}");
        return ESP_OK;
    }

    int rotate = 0;
    (void)query_int(req, "rotate", &rotate);
    if (rotate != 0) {
        (void)operator_mode_release(now, "pairing rotation", false, false,
                                    OPERATOR_OWNER_NONE, 0U);
        esp_err_t clear_err = jr_cfg_set(JR_CFG_PAIRING_TOKEN, "");
        if (clear_err != ESP_OK) {
            httpd_resp_set_status(req, "503 Service Unavailable");
            httpd_resp_sendstr(req, "pairing rotation failed");
            return ESP_OK;
        }
    }
    char token[JR_CFG_PAIRING_TOKEN_CAP] = {0};
    bool created = false;
    esp_err_t err = jr_net_pairing_token_ensure(token, sizeof token, &created);
    if (err != ESP_OK || !created || token[0] == '\0') {
        secure_zero(token, sizeof token);
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, rotate == 0
            ? "{\"ok\":false,\"error\":\"token already exists; claim with rotate=1\"}"
            : "{\"ok\":false,\"error\":\"new token unavailable\"}");
        return ESP_OK;
    }
    atomic_store(&s_pairing_claim_until_ms, 0U);
    atomic_store(&s_pairing_claim_code, 0U);
    atomic_store(&s_pairing_claim_attempts, 0U);
    jr_display_nav_shade(false);
    if (VOICE_ALWAYS_READY) {
        atomic_store(&s_voice_control_request, VOICE_CONTROL_RESUME);
    }
    char body[128];
    int n = snprintf(body, sizeof body,
                     "{\"ok\":true,\"token\":\"%s\",\"one_time\":true}",
                     token);
    secure_zero(token, sizeof token);
    if (n < 0 || (size_t)n >= sizeof body) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "pairing response failed");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, n);
    secure_zero(body, sizeof body);
    return ESP_OK;
}

/* ── DEV MODE ────────────────────────────────────────────────────────────────
 * Set to 0 before shipping. One digit, and grep for JR_DEV_OPEN_DIAGNOSTICS.
 *
 * While this is 1 the pairing token is NOT required on the diagnostic and
 * control endpoints — /api/logs, /api/cockpit, the /api/audio routes,
 * /api/debug/input and the rest answer any caller that can reach the device
 * on the LAN. That is
 * the whole point: during bring-up the token was pure friction, it lives in a
 * keychain entry that may not exist on a fresh machine, and claiming a new one
 * needs a physical long-press on the very device you are trying to debug
 * remotely.
 *
 * What it costs: anything on your network can read the logs, hear the mic taps,
 * drive the display and inject input. On a home LAN behind a router that is a
 * considered trade; on any shared or public network it is not. The boot log
 * says so loudly on every boot so this cannot ship unnoticed.
 *
 * The X-JarvisNano-Control header gate on mutating POSTs is deliberately NOT
 * bypassed — it costs a caller nothing and still blocks drive-by cross-origin
 * requests and link prefetchers. */
#define JR_DEV_OPEN_DIAGNOSTICS 0

static bool pairing_token_required(httpd_req_t *req)
{
    static const char *header = "X-JarvisNano-Token";
    size_t length = httpd_req_get_hdr_value_len(req, header);
    if (length == 0U || length >= JR_CFG_PAIRING_TOKEN_CAP) {
        httpd_resp_set_status(req, length == 0U
            ? "401 Unauthorized" : "403 Forbidden");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"pairing token required\"}");
        return false;
    }
    char token[JR_CFG_PAIRING_TOKEN_CAP] = {0};
    bool matches = false;
    esp_err_t err = httpd_req_get_hdr_value_str(req, header, token,
                                                 sizeof token);
    if (err == ESP_OK) {
        err = jr_net_pairing_token_verify(token, &matches);
    }
    secure_zero(token, sizeof token);
    if (err != ESP_OK || !matches) {
        httpd_resp_set_status(req, err == ESP_OK
            ? "403 Forbidden" : "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, err == ESP_OK
            ? "{\"ok\":false,\"error\":\"pairing token rejected\"}"
            : "{\"ok\":false,\"error\":\"pairing not initialised\"}");
        return false;
    }
    if (http_needs_boost(req->method == HTTP_GET, req->uri)) http_note_activity();
    return true;
}

static bool agent_require_auth(httpd_req_t *req)
{
#if JR_DEV_OPEN_DIAGNOSTICS
    if (http_needs_boost(req->method == HTTP_GET, req->uri)) http_note_activity();
    return true;
#else
    return pairing_token_required(req);
#endif /* JR_DEV_OPEN_DIAGNOSTICS */
}

static bool url_ends_with(const char *url, const char *suffix)
{
    if (url == NULL || suffix == NULL) return false;
    size_t url_len = strlen(url);
    size_t suffix_len = strlen(suffix);
    return suffix_len <= url_len &&
        strcmp(url + url_len - suffix_len, suffix) == 0;
}

static const char *device_tool_route_kind(const char *url)
{
    if (url_ends_with(url, "/device/v1/invoke")) return "typed_device";
    if (url_ends_with(url, "/act")) return "legacy_fixed_template";
    return "none";
}

static void device_tool_config_snapshot(bool *configured, bool *typed,
                                        bool *legacy)
{
    jr_net_config_t stored = {0};
    bool ready = atomic_load(&s_tool_diag.worker_ready);
    bool loaded = jr_cfg_load(&stored, JR_CFG_VIEW_INTERNAL) == ESP_OK;
    const char *kind = loaded
        ? device_tool_route_kind(stored.jarvis_mcp_url) : "none";
    *configured = ready && jr_tools_is_configured();
    *typed = *configured && strcmp(kind, "typed_device") == 0;
    *legacy = *configured && strcmp(kind, "legacy_fixed_template") == 0;
    secure_zero(&stored, sizeof(stored));
}

static void device_tool_config_reply(httpd_req_t *req)
{
    bool configured = false;
    bool typed = false;
    bool legacy = false;
    device_tool_config_snapshot(&configured, &typed, &legacy);
    const char *kind = typed ? "typed_device" :
        legacy ? "legacy_fixed_template" : "none";
    char body[256];
    int n = snprintf(body, sizeof(body),
        "{\"configured\":%s,\"route_kind\":\"%s\","
        "\"typed_device\":%s,\"legacy_fixed_template\":%s,"
        "\"project_id\":\"%s\"}",
        configured ? "true" : "false", kind,
        typed ? "true" : "false", legacy ? "true" : "false",
        jr_tools_board_project());
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body,
                    n > 0 && (size_t)n < sizeof(body) ? n : 0);
}

static esp_err_t device_tool_config_get_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    device_tool_config_reply(req);
    return ESP_OK;
}

static esp_err_t device_tool_config_post_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    enum { TOOL_CONFIG_BODY_CAP = 768 };
    size_t length = req->content_len;
    if (length == 0U || length >= TOOL_CONFIG_BODY_CAP) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "invalid tools config length");
        return ESP_OK;
    }
    char *raw = heap_caps_malloc(TOOL_CONFIG_BODY_CAP,
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (raw == NULL) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "tools config buffer unavailable");
        return ESP_OK;
    }
    size_t received = 0U;
    while (received < length) {
        int got = httpd_req_recv(req, raw + received, length - received);
        if (got <= 0) {
            secure_zero(raw, TOOL_CONFIG_BODY_CAP);
            heap_caps_free(raw);
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                "tools config body read failed");
            return ESP_OK;
        }
        received += (size_t)got;
    }
    raw[length] = '\0';
    cJSON *root = json_depth_within(raw, length, 3U)
        ? cJSON_ParseWithLengthOpts(raw, length + 1U, NULL, true) : NULL;
    secure_zero(raw, TOOL_CONFIG_BODY_CAP);
    heap_caps_free(raw);

    cJSON *url = cJSON_GetObjectItemCaseSensitive(root, "url");
    cJSON *key = cJSON_GetObjectItemCaseSensitive(root, "key");
    /* Optional third field: the coordination project the device queues
     * spoken jobs on. Not a secret; "" restores the default. */
    cJSON *project = cJSON_GetObjectItemCaseSensitive(root, "project_id");
    bool valid = cJSON_IsObject(root) && cJSON_IsString(url) &&
        cJSON_IsString(key) && url->valuestring != NULL &&
        key->valuestring != NULL &&
        (project == NULL ||
         (cJSON_IsString(project) && project->valuestring != NULL));
    unsigned fields = 0U;
    bool saw_url = false;
    bool saw_key = false;
    bool saw_project = false;
    for (cJSON *item = valid ? root->child : NULL;
         item != NULL; item = item->next) {
        fields++;
        if (item->string != NULL && strcmp(item->string, "url") == 0 &&
            !saw_url) saw_url = true;
        else if (item->string != NULL && strcmp(item->string, "key") == 0 &&
                 !saw_key) saw_key = true;
        else if (item->string != NULL &&
                 strcmp(item->string, "project_id") == 0 && !saw_project)
            saw_project = true;
        else valid = false;
    }
    valid = valid && fields == (saw_project ? 3U : 2U) && saw_url && saw_key;

    jr_net_config_t next = {0};
    if (valid) {
        size_t url_len = strnlen(url->valuestring, sizeof(next.jarvis_mcp_url));
        size_t key_len = strnlen(key->valuestring, sizeof(next.jarvis_mcp_key));
        bool clearing = url_len == 0U && key_len == 0U;
        valid = url_len < sizeof(next.jarvis_mcp_url) &&
            key_len < sizeof(next.jarvis_mcp_key) &&
            ((clearing) ||
             (url_len > 8U && key_len >= 32U &&
              strncmp(url->valuestring, "https://", 8U) == 0 &&
              strcmp(device_tool_route_kind(url->valuestring), "none") != 0));
        if (valid) {
            strlcpy(next.jarvis_mcp_url, url->valuestring,
                    sizeof(next.jarvis_mcp_url));
            strlcpy(next.jarvis_mcp_key, key->valuestring,
                    sizeof(next.jarvis_mcp_key));
            valid = jr_cfg_validate(JR_CFG_JARVIS_MCP_URL,
                                    next.jarvis_mcp_url) == ESP_OK &&
                jr_cfg_validate(JR_CFG_JARVIS_MCP_KEY,
                                next.jarvis_mcp_key) == ESP_OK;
        }
        if (valid && saw_project) {
            valid = strnlen(project->valuestring, sizeof(next.board_project)) <
                        sizeof(next.board_project) &&
                    jr_cfg_validate(JR_CFG_BOARD_PROJECT,
                                    project->valuestring) == ESP_OK;
            if (valid) {
                strlcpy(next.board_project, project->valuestring,
                        sizeof(next.board_project));
            }
        }
    }
    if (cJSON_IsString(key) && key->valuestring != NULL) {
        secure_zero(key->valuestring, strlen(key->valuestring));
    }
    cJSON_Delete(root);
    if (!valid) {
        secure_zero(&next, sizeof(next));
        httpd_resp_set_status(req, "422 Unprocessable Entity");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"invalid bounded tools config\"}");
        return ESP_OK;
    }

    esp_err_t applied = jr_cfg_apply(&next,
        JR_CFG_F_JARVIS_MCP_URL | JR_CFG_F_JARVIS_MCP_KEY |
        (saw_project ? JR_CFG_F_BOARD_PROJECT : 0U));
    secure_zero(&next, sizeof(next));
    if (applied == ESP_OK) {
        applied = jr_tools_reload_config();
    }
    if (applied != ESP_OK) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"tools config unavailable\"}");
        return ESP_OK;
    }
    device_tool_config_reply(req);
    return ESP_OK;
}

static bool agent_text_safe(const char *value, size_t capacity,
                            bool allow_space)
{
    if (value == NULL) {
        return false;
    }
    size_t length = strnlen(value, capacity);
    if (length == 0U || length >= capacity) {
        return false;
    }
    if (strstr(value, "http://") != NULL || strstr(value, "https://") != NULL ||
        strstr(value, "<script") != NULL) {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)value[i];
        if (c < 0x20U || c == 0x7fU || c == '<' || c == '>' ||
            c == '\"' || c == '\\' || (!allow_space && c == ' ')) {
            return false;
        }
    }
    return true;
}

/* Surface text must match the panel's deliberately tiny 5x7 glyph set. The
 * transport rejects characters that would otherwise turn into invisible
 * spaces on the physical display. */
bool brain_render_text_safe(const char *value, size_t capacity,
                                   bool allow_space)
{
    if (!agent_text_safe(value, capacity, allow_space)) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)value; *p; ++p) {
        if (isalnum(*p) || *p == '-' || *p == '_' || *p == '.' ||
            *p == ':' || *p == '/' || *p == '?' || *p == '!' ||
            *p == '+' || *p == ',' || *p == '\'' || *p == '(' ||
            *p == ')' || *p == '&' || *p == '%' ||
            (allow_space && *p == ' ')) {
            continue;
        }
        return false;
    }
    return true;
}

static bool agent_state_valid(const char *state)
{
    return state != NULL &&
        (strcmp(state, "working") == 0 || strcmp(state, "verifying") == 0 ||
         strcmp(state, "waiting") == 0 || strcmp(state, "succeeded") == 0 ||
         strcmp(state, "failed") == 0);
}

static bool evidence_state_valid(const char *state)
{
    return state != NULL &&
        (strcmp(state, "pass") == 0 || strcmp(state, "working") == 0 ||
         strcmp(state, "wait") == 0 || strcmp(state, "fail") == 0);
}

static bool brain_surface_kind_parse(const char *name,
                                     jr_display_surface_kind_t *out)
{
    if (name == NULL || out == NULL) return false;
    if (strcmp(name, "notice") == 0) *out = JR_DISPLAY_SURFACE_NOTICE;
    else if (strcmp(name, "progress") == 0) *out = JR_DISPLAY_SURFACE_PROGRESS;
    else if (strcmp(name, "result") == 0) *out = JR_DISPLAY_SURFACE_RESULT;
    else if (strcmp(name, "choice") == 0) *out = JR_DISPLAY_SURFACE_CHOICE;
    else if (strcmp(name, "consent") == 0) *out = JR_DISPLAY_SURFACE_CONSENT;
    else if (strcmp(name, "expression") == 0) *out = JR_DISPLAY_SURFACE_EXPRESSION;
    else return false;
    return true;
}

static const char *brain_surface_kind_name(jr_display_surface_kind_t kind)
{
    switch (kind) {
    case JR_DISPLAY_SURFACE_PROGRESS: return "progress";
    case JR_DISPLAY_SURFACE_RESULT:   return "result";
    case JR_DISPLAY_SURFACE_CHOICE:   return "choice";
    case JR_DISPLAY_SURFACE_CONSENT:  return "consent";
    case JR_DISPLAY_SURFACE_EXPRESSION: return "expression";
    case JR_DISPLAY_SURFACE_NOTICE:
    default:                          return "notice";
    }
}

/* Called with s_brain_lock held, including during OTA admission. */
static void brain_surface_expire_locked(uint32_t now)
{
    if (!s_brain_surface.active || s_brain_surface.board_notice ||
        (int32_t)(now - s_brain_surface.expires_ms) < 0) {
        return;
    }
    if (s_brain_surface.local_owned && s_tool_consent.active) {
        device_tool_resolve_consent_locked(TOOL_CONSENT_TIMEOUT);
        return;
    }
    /* Brain state and the glass compositor are one transaction. Keep
     * the lock order brain -> display everywhere so a newer present
     * cannot be erased by an older deferred dismiss. */
    jr_display_surface_dismiss();
    s_brain_surface.active = false;
    configASSERT(!jr_display_surface_is_active());
}

void brain_surface_expire(uint32_t now)
{
    if (s_brain_lock != NULL &&
        xSemaphoreTake(s_brain_lock, 0) == pdTRUE) {
        brain_surface_expire_locked(now);
        xSemaphoreGive(s_brain_lock);
    }
}

/* Glass 3.7: True while a destructive 2-action CONSENT card (local tool
 * consent OR remote Codex/Brain consent) currently owns the glass. */
bool brain_surface_is_consent_active(void)
{
    if (!jr_display_surface_is_active() || s_brain_lock == NULL) {
        return false;
    }
    if (xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(10)) != pdTRUE) {
        return false;
    }
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    const bool active = s_brain_surface.active &&
        (int32_t)(now - s_brain_surface.expires_ms) < 0 &&
        !(s_brain_surface.local_owned && s_tool_consent.spoken_job) &&
        s_brain_surface.view.kind == JR_DISPLAY_SURFACE_CONSENT &&
        s_brain_surface.view.action_count == 2U;
    xSemaphoreGive(s_brain_lock);
    return active;
}

/* Glass 3.7: Commit ALLOW (action_index == 1) after a deliberate 0.8s physical
 * hold on a CONSENT card. Handles BOTH local tool consent and remote Codex
 * surface.action outbox events. */
bool brain_surface_commit_consent_allow(uint32_t now, uint32_t emitted_ms, uint32_t token)
{
    if (s_brain_lock == NULL ||
        xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(50)) != pdTRUE) {
        return false;
    }
    bool committed = false;
    if (token && token == jr_display_consent_token(emitted_ms) &&
        s_brain_surface.active &&
        !(s_brain_surface.local_owned && s_tool_consent.spoken_job) &&
        (int32_t)(now - s_brain_surface.expires_ms) < 0 &&
        s_brain_surface.view.kind == JR_DISPLAY_SURFACE_CONSENT &&
        s_brain_surface.view.action_count == 2U) {
        if (s_brain_surface.local_owned) {
            if ((int32_t)(emitted_ms - s_tool_consent.presented_ms) >= 0) {
                device_tool_resolve_consent_locked(TOOL_CONSENT_ALLOW);
                committed = true;
            } else {
                ESP_LOGW(TAG, "consent hold ignored stale press");
            }
        } else {
            const char *action_id = s_brain_surface.action_ids[1];
            if (action_id[0] != '\0') {
                uint32_t seq = ++s_brain_event_seq;
                brain_action_event_t *event =
                    &s_brain_events[(seq - 1U) % BRAIN_EVENT_CAP];
                memset(event, 0, sizeof *event);
                event->seq = seq;
                event->ts_ms = now;
                strlcpy(event->session, s_brain_surface.session,
                        sizeof event->session);
                strlcpy(event->id, s_brain_surface.id, sizeof event->id);
                strlcpy(event->action_id, action_id, sizeof event->action_id);
                jr_display_surface_dismiss();
                s_brain_surface.active = false;
                configASSERT(!jr_display_surface_is_active());
                committed = true;
            }
        }
    }
    xSemaphoreGive(s_brain_lock);
    return committed;
}

/* Returns true whenever a Desk surface owns the tap, even if the tap missed a
 * choice button. This prevents a card interaction from accidentally toggling
 * the always-ready microphone underneath it. */
bool brain_surface_handle_tap(uint16_t x, uint16_t y, uint32_t now,
                                     bool physical, uint32_t emitted_ms)
{
    /* Read glass ownership before taking the Brain mutex. If the mutex is
     * contended, swallowing a tap is safer than letting a visible card toggle
     * the always-ready microphone underneath it. */
    bool glass_owned = jr_display_surface_is_active();
    bool owned = glass_owned;
    if (s_brain_lock == NULL) {
        return glass_owned;
    }
    if (xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(20)) != pdTRUE) {
        /* A contended Brain transaction may be installing a card right now.
         * Lose one tap rather than route it to the microphone underneath. */
        return true;
    }
    bool tapped_action = false;
    bool tapped_dismiss = false;
    bool consent_hold_hint = false;
    if (s_brain_surface.active &&
        (s_brain_surface.board_notice || (int32_t)(now - s_brain_surface.expires_ms) < 0)) {
        owned = true;
        int action_index = jr_display_surface_hit_test(x, y);
        const bool is_consent_pair =
            s_brain_surface.view.kind == JR_DISPLAY_SURFACE_CONSENT &&
            s_brain_surface.view.action_count == 2U;
        if (is_consent_pair && (!physical || !jr_display_consent_token(emitted_ms))) {
            xSemaphoreGive(s_brain_lock);
            return true;
        }
        if (s_brain_surface.local_notice) {
            const bool board = s_brain_surface.board_notice;
            const uint32_t shown = board ? jr_display_result_visible_since() : 0U;
            if (physical && (!board || (shown && (int32_t)(emitted_ms - shown) >= 0))) {
                tapped_action = true;
                tapped_dismiss = true;
                if (board) board_notice_dismissed();
                jr_display_surface_dismiss();
                s_brain_surface.active = false;
            }
        } else if (s_brain_surface.local_owned) {
            if (!physical || (int32_t)(emitted_ms - s_tool_consent.presented_ms) < 0) {
                ESP_LOGW(TAG, "consent ignored non-physical/stale tap");
                xSemaphoreGive(s_brain_lock);
                return true;
            }
            if (action_index == 0) {
                tapped_action = true;
                tapped_dismiss = true;
                device_tool_resolve_consent_locked(TOOL_CONSENT_DENY);
            } else if (action_index == 1) {
                if (s_tool_consent.spoken_job) {
                    tapped_action = true;
                    device_tool_resolve_consent_locked(TOOL_CONSENT_ALLOW);
                } else {
                    /* Destructive memory ALLOW still requires a 0.8 s hold. */
                    consent_hold_hint = true;
                }
            }
        } else {
            uint8_t count = s_brain_surface.view.action_count;
            const char *action_id = NULL;
            if (is_consent_pair && action_index == 1) {
                /* Glass 3.7: destructive ALLOW requires a 0.8s deliberate hold. */
                consent_hold_hint = true;
            } else if (action_index >= 0 && action_index < count) {
                action_id = s_brain_surface.action_ids[action_index];
            } else if (count == 0U &&
                       s_brain_surface.view.kind != JR_DISPLAY_SURFACE_PROGRESS) {
                action_id = "dismiss";
            }
            if (action_id != NULL) {
                tapped_action = true;
                tapped_dismiss =
                    strcasecmp(action_id, "deny") == 0 ||
                    strcasecmp(action_id, "dismiss") == 0 ||
                    strcasecmp(action_id, "cancel") == 0;
                uint32_t seq = ++s_brain_event_seq;
                brain_action_event_t *event =
                    &s_brain_events[(seq - 1U) % BRAIN_EVENT_CAP];
                memset(event, 0, sizeof *event);
                event->seq = seq;
                event->ts_ms = now;
                strlcpy(event->session, s_brain_surface.session,
                        sizeof event->session);
                strlcpy(event->id, s_brain_surface.id, sizeof event->id);
                strlcpy(event->action_id, action_id, sizeof event->action_id);
                jr_display_surface_dismiss();
                s_brain_surface.active = false;
                configASSERT(!jr_display_surface_is_active());
            }
        }
    } else if (s_brain_surface.active) {
        /* The expiry edge still owns this physical tap. Otherwise the user can
         * touch a card that has not yet been repainted away and accidentally
         * stop or resume voice in the same input event. */
        owned = true;
        if (s_brain_surface.local_owned && s_tool_consent.active) {
            device_tool_resolve_consent_locked(TOOL_CONSENT_TIMEOUT);
        } else {
            jr_display_surface_dismiss();
            s_brain_surface.active = false;
        }
        configASSERT(!jr_display_surface_is_active());
    } else if (glass_owned) {
        /* Defensive repair for any pre-existing state/glass skew. */
        jr_display_surface_dismiss();
        configASSERT(!jr_display_surface_is_active());
    }
    xSemaphoreGive(s_brain_lock);
    if (tapped_action) {
        jr_display_ripple(x, y);
        if (physical) {
            app_play_soft_cue(tapped_dismiss ? JR_CUE_DISMISS : JR_CUE_CONFIRM);
        }
    } else if (consent_hold_hint) {
        jr_display_ripple(x, y);
        if (physical) {
            app_play_soft_cue(JR_CUE_TICK);
        }
        ESP_LOGI(TAG, "consent: quick tap on ALLOW ignored (hold 0.8s to allow)");
    }
    return owned;
}


/* PANIC-HOME CLEARS THE WHOLE GLASS, NOT MOST OF IT.
 *
 * BOOT held past 5 s is the owner's last resort, so it has to win against
 * every tenant. The old service block cleared the overlays and left the two
 * lanes that replace the ENTIRE frame — a diagnostic test pattern and a
 * pushed canvas — plus the touch challenge, which consumes taps before
 * cards. A panic-home under any of those visibly did nothing.
 *
 * It also dismissed the brain surface without s_brain_lock and without
 * clearing s_brain_surface.active, the one invariant every other dismiss
 * site keeps (brain state and glass are one transaction, lock order brain ->
 * display). A local consent prompt is resolved as a timeout, i.e. denial —
 * a panic gesture must never count as approval. */
void panic_home_clear_glass(void)
{
    demo_stop();
    atomic_store(&s_touch_challenge_start_requested, false);
    atomic_store(&s_touch_challenge_cancel_requested, false);
    atomic_store(&s_touch_challenge_active, false);
    atomic_store(&s_touch_challenge_restore_ms, 0U);
    (void)jr_display_set_test_pattern(JR_DISPLAY_TEST_OFF);
    jr_display_canvas_clear();
    if (s_brain_lock != NULL &&
        xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_brain_surface.local_owned && s_tool_consent.active) {
            device_tool_resolve_consent_locked(TOOL_CONSENT_TIMEOUT);
        } else {
            if (s_brain_surface.board_notice && jr_display_result_visible_since() != 0U) {
                board_notice_dismissed();
            }
            jr_display_surface_dismiss();
            s_brain_surface.active = false;
        }
        configASSERT(!jr_display_surface_is_active());
        xSemaphoreGive(s_brain_lock);
    } else {
        /* The glass must clear even if the brain is busy; the state skew is
         * repaired by the next brain_surface_expire() pass. */
        jr_display_surface_dismiss();
        ESP_LOGW(TAG, "ui: panic-home cleared glass without brain lock");
    }
    jr_display_dismiss_choices();
    jr_display_gist_dismiss();
    app_aquarium_set_active(false);
    jr_display_surface_hold_set(0U);
    const desk_mode_req_t normal_req = { .mode = JR_DESK_NORMAL };
    desk_mode_request_async(&normal_req);
    jr_display_desk_mode_set(0U, 0U, 0U, 0U, 0U, 0U, 4U, false, "");
    jr_display_nav_home();
    s_watch_peek_until_ms = 0U;
    s_hold_start_ms = 0U;
    jr_display_commit_ring(0U);
}

bool operator_mode_release(uint32_t now, const char *reason,
                           bool physical_feedback, bool only_if_expired,
                           operator_mode_owner_t expected_owner,
                           uint32_t expected_lease_id)
{
    if (s_brain_lock == NULL ||
        xSemaphoreTake(s_brain_lock, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    if (only_if_expired &&
        (!atomic_load(&s_operator_mode_active) ||
         operator_lease_active(now))) {
        xSemaphoreGive(s_brain_lock);
        return false;
    }
    if (expected_owner != OPERATOR_OWNER_NONE &&
        atomic_load(&s_operator_mode_owner) != expected_owner) {
        xSemaphoreGive(s_brain_lock);
        return false;
    }
    if (expected_lease_id != 0U &&
        atomic_load(&s_companion_audio_lease_id) != expected_lease_id) {
        xSemaphoreGive(s_brain_lock);
        return false;
    }

    const operator_mode_owner_t released_owner =
        (operator_mode_owner_t)atomic_load(&s_operator_mode_owner);
    jr_audio_flush_playback();
    atomic_store(&s_operator_mode_active, false);
    atomic_store(&s_operator_mode_entered_ms, 0U);
    atomic_store(&s_operator_lease_until_ms, 0U);
    atomic_store(&s_operator_mode_owner, OPERATOR_OWNER_NONE);
    atomic_store(&s_companion_audio_expected_seq, 1U);
    atomic_store(&s_companion_audio_last_seq, 0U);
    atomic_store(&s_companion_audio_last_accepted, 0U);
    atomic_store(&s_companion_audio_lease_id, 0U);
    atomic_store(&s_companion_audio_last_end, false);
    jr_display_canvas_clear();
    if (s_brain_surface.active && !s_brain_surface.local_owned) {
        jr_display_surface_dismiss();
        s_brain_surface.active = false;
    }
    const bool privacy_held =
        atomic_load(&s_voice_privacy_paused) || s_flip_muted;
    atomic_store(&s_voice_control_request, VOICE_CONTROL_RESUME);
    if (privacy_held) {
        jr_display_caption_set("MUTED - HOLD TO RESUME");
    } else {
        jr_mood_poke_awake(&s_mood, now);
        jr_display_caption_set("LISTENING");
    }
    jr_audio_set_speaking(false);
    xSemaphoreGive(s_brain_lock);

    if (physical_feedback && !privacy_held) {
        jr_display_bloom();
        (void)jr_audio_play_cue(JR_CUE_MODE,
                                jr_cue_amplitude_permille(JR_CUE_MODE, s_out_vol));
    }
    ESP_LOGI(TAG, "operator: %s mode released (%s)",
             operator_owner_name(released_owner), reason);
    return true;
}

static esp_err_t agent_link_get_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) {
        return ESP_OK;
    }
    agent_link_state_t state = {0};
    uint32_t revision_hwm = 0U;
    uint32_t next_revision = 0U;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (s_agent_link_lock == NULL ||
        xSemaphoreTake(s_agent_link_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "agent link unavailable");
        return ESP_OK;
    }
    if (s_agent_link.active &&
        (int32_t)(now - s_agent_link.expires_ms) >= 0) {
        s_agent_link.active = false;
    }
    state = s_agent_link;
    revision_hwm = s_agent_link_revision_hwm;
    next_revision = revision_hwm + 1U;
    xSemaphoreGive(s_agent_link_lock);

    char body[1024];
    size_t used = 0U;
    int n;
    if (!state.active) {
        n = snprintf(body, sizeof body,
            "{\"active\":false,\"revision_hwm\":%u,\"next_revision\":%u,"
            "\"updates\":%u,\"rejects\":%u}",
            (unsigned)revision_hwm, (unsigned)next_revision,
            (unsigned)state.updates, (unsigned)state.rejects);
    } else {
        uint32_t ttl_ms = (int32_t)(state.expires_ms - now) > 0
            ? state.expires_ms - now : 0U;
        n = snprintf(body, sizeof body,
            "{\"active\":true,\"task_id\":\"%s\",\"revision\":%u,"
            "\"state\":\"%s\",\"progress\":%u,\"title\":\"%s\","
            "\"summary\":\"%s\",\"ttl_ms\":%u,\"evidence\":[",
            state.task_id, (unsigned)state.revision, state.state,
            (unsigned)state.progress, state.title, state.summary,
            (unsigned)ttl_ms);
        if (n > 0 && (size_t)n < sizeof body) {
            used = (size_t)n;
            for (uint8_t i = 0; i < state.evidence_count; ++i) {
                n = snprintf(body + used, sizeof body - used,
                    "%s{\"label\":\"%s\",\"state\":\"%s\"}",
                    i == 0 ? "" : ",", state.evidence[i].label,
                    state.evidence[i].state);
                if (n < 0 || (size_t)n >= sizeof body - used) {
                    used = sizeof body;
                    break;
                }
                used += (size_t)n;
            }
            if (used < sizeof body) {
                n = snprintf(body + used, sizeof body - used,
                             "],\"revision_hwm\":%u,\"next_revision\":%u,"
                             "\"updates\":%u,\"rejects\":%u}",
                             (unsigned)revision_hwm,
                             (unsigned)next_revision,
                             (unsigned)state.updates,
                             (unsigned)state.rejects);
                if (n > 0 && (size_t)n < sizeof body - used) {
                    used += (size_t)n;
                    n = (int)used;
                } else {
                    n = -1;
                }
            } else {
                n = -1;
            }
        }
    }
    if (n < 0 || (size_t)n >= sizeof body) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "agent link encoding failed");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

static esp_err_t agent_link_post_handler(httpd_req_t *req)
{
    /* The one mutating POST that skipped the control-intent gate. With
     * JR_DEV_OPEN_DIAGNOSTICS on, agent_require_auth() is unconditionally
     * true, so this route had NO gate at all: any page the owner visited could
     * push agent-link state cross-origin, and it bypassed the 423 consent
     * lock every other mutating route honours. */
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    if (req->content_len <= 0 || req->content_len > 1536) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "JSON payload must be 1..1536 bytes");
        return ESP_OK;
    }
    size_t length = (size_t)req->content_len;
    char *payload = heap_caps_malloc(length + 1U,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (payload == NULL) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "device busy");
        return ESP_OK;
    }
    size_t received = 0U;
    while (received < length) {
        int got = httpd_req_recv(req, payload + received, length - received);
        if (got <= 0) {
            secure_zero(payload, length + 1U);
            heap_caps_free(payload);
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "body read failed");
            return ESP_OK;
        }
        received += (size_t)got;
    }
    payload[length] = '\0';
    cJSON *root = json_depth_within(payload, length, 6U)
        ? cJSON_ParseWithLengthOpts(payload, length + 1U, NULL, true)
        : NULL;
    secure_zero(payload, length + 1U);
    heap_caps_free(payload);

    agent_link_state_t next = {0};
    uint32_t ttl_s = 900U;
    bool valid = root != NULL && cJSON_IsObject(root);
    cJSON *task_id = cJSON_GetObjectItemCaseSensitive(root, "task_id");
    cJSON *revision = cJSON_GetObjectItemCaseSensitive(root, "revision");
    cJSON *state = cJSON_GetObjectItemCaseSensitive(root, "state");
    cJSON *progress = cJSON_GetObjectItemCaseSensitive(root, "progress");
    cJSON *title = cJSON_GetObjectItemCaseSensitive(root, "title");
    cJSON *summary = cJSON_GetObjectItemCaseSensitive(root, "summary");
    cJSON *evidence = cJSON_GetObjectItemCaseSensitive(root, "evidence");
    cJSON *ttl = cJSON_GetObjectItemCaseSensitive(root, "ttl_s");
    enum {
        AGENT_FIELD_TASK_ID  = 1U << 0,
        AGENT_FIELD_REVISION = 1U << 1,
        AGENT_FIELD_STATE    = 1U << 2,
        AGENT_FIELD_PROGRESS = 1U << 3,
        AGENT_FIELD_TITLE    = 1U << 4,
        AGENT_FIELD_SUMMARY  = 1U << 5,
        AGENT_FIELD_EVIDENCE = 1U << 6,
        AGENT_FIELD_TTL      = 1U << 7,
    };
    const unsigned required_fields = AGENT_FIELD_TASK_ID |
        AGENT_FIELD_REVISION | AGENT_FIELD_STATE | AGENT_FIELD_PROGRESS |
        AGENT_FIELD_TITLE | AGENT_FIELD_SUMMARY;
    unsigned seen_fields = 0U;
    for (cJSON *it = valid ? root->child : NULL; it != NULL; it = it->next) {
        unsigned field = 0U;
        if (it->string == NULL) {
            valid = false;
        } else if (strcmp(it->string, "task_id") == 0) {
            field = AGENT_FIELD_TASK_ID;
        } else if (strcmp(it->string, "revision") == 0) {
            field = AGENT_FIELD_REVISION;
        } else if (strcmp(it->string, "state") == 0) {
            field = AGENT_FIELD_STATE;
        } else if (strcmp(it->string, "progress") == 0) {
            field = AGENT_FIELD_PROGRESS;
        } else if (strcmp(it->string, "title") == 0) {
            field = AGENT_FIELD_TITLE;
        } else if (strcmp(it->string, "summary") == 0) {
            field = AGENT_FIELD_SUMMARY;
        } else if (strcmp(it->string, "evidence") == 0) {
            field = AGENT_FIELD_EVIDENCE;
        } else if (strcmp(it->string, "ttl_s") == 0) {
            field = AGENT_FIELD_TTL;
        } else {
            valid = false;
        }
        if (field != 0U) {
            if ((seen_fields & field) != 0U) {
                valid = false;
            }
            seen_fields |= field;
        }
    }
    valid = valid && (seen_fields & required_fields) == required_fields &&
        cJSON_IsString(task_id) && cJSON_IsNumber(revision) &&
        revision->valuedouble == (double)revision->valueint &&
        revision->valueint >= 1 && cJSON_IsString(state) &&
        cJSON_IsNumber(progress) &&
        progress->valuedouble == (double)progress->valueint &&
        progress->valueint >= 0 && progress->valueint <= 100 &&
        cJSON_IsString(title) && cJSON_IsString(summary) &&
        agent_text_safe(task_id->valuestring, sizeof next.task_id, false) &&
        agent_text_safe(title->valuestring, sizeof next.title, true) &&
        agent_text_safe(summary->valuestring, sizeof next.summary, true) &&
        agent_state_valid(state->valuestring);
    if (valid && ttl != NULL) {
        valid = cJSON_IsNumber(ttl) &&
            ttl->valuedouble == (double)ttl->valueint &&
            ttl->valueint >= 30 && ttl->valueint <= 3600;
        if (valid) {
            ttl_s = (uint32_t)ttl->valueint;
        }
    }
    if (valid && evidence != NULL) {
        valid = cJSON_IsArray(evidence) &&
                cJSON_GetArraySize(evidence) <= AGENT_EVIDENCE_CAP;
        cJSON *item = NULL;
        cJSON_ArrayForEach(item, evidence) {
            cJSON *label = cJSON_GetObjectItemCaseSensitive(item, "label");
            cJSON *ev_state = cJSON_GetObjectItemCaseSensitive(item, "state");
            unsigned item_fields = 0U;
            for (cJSON *field = cJSON_IsObject(item) ? item->child : NULL;
                 field != NULL; field = field->next) {
                if (field->string == NULL ||
                    (strcmp(field->string, "label") != 0 &&
                     strcmp(field->string, "state") != 0)) {
                    valid = false;
                }
                item_fields++;
            }
            valid = valid && cJSON_IsObject(item) && item_fields == 2U &&
                    label != NULL && ev_state != NULL && label != ev_state &&
                    cJSON_IsString(label) && cJSON_IsString(ev_state) &&
                    agent_text_safe(label->valuestring,
                                    AGENT_LABEL_CAP, true) &&
                    evidence_state_valid(ev_state->valuestring);
            if (!valid) {
                break;
            }
            strlcpy(next.evidence[next.evidence_count].label,
                    label->valuestring, AGENT_LABEL_CAP);
            strlcpy(next.evidence[next.evidence_count].state,
                    ev_state->valuestring, AGENT_STATE_CAP);
            next.evidence_count++;
        }
    }
    if (!valid) {
        cJSON_Delete(root);
        if (s_agent_link_lock != NULL &&
            xSemaphoreTake(s_agent_link_lock, pdMS_TO_TICKS(50)) == pdTRUE) {
            s_agent_link.rejects++;
            xSemaphoreGive(s_agent_link_lock);
        }
        httpd_resp_set_status(req, "422 Unprocessable Entity");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"invalid bounded Agent Link payload\"}");
        return ESP_OK;
    }

    strlcpy(next.task_id, task_id->valuestring, sizeof next.task_id);
    next.revision = (uint32_t)revision->valueint;
    strlcpy(next.state, state->valuestring, sizeof next.state);
    next.progress = (uint8_t)progress->valueint;
    strlcpy(next.title, title->valuestring, sizeof next.title);
    strlcpy(next.summary, summary->valuestring, sizeof next.summary);
    cJSON_Delete(root);
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    next.active = true;
    next.updated_ms = now;
    next.expires_ms = now + ttl_s * 1000U;

    if (s_agent_link_lock == NULL ||
        xSemaphoreTake(s_agent_link_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "agent link busy");
        return ESP_OK;
    }
    uint32_t expected_revision = s_agent_link_revision_hwm + 1U;
    if (next.revision != expected_revision) {
        uint32_t revision_hwm = s_agent_link_revision_hwm;
        s_agent_link.rejects++;
        xSemaphoreGive(s_agent_link_lock);
        char conflict[160];
        int conflict_len = snprintf(conflict, sizeof conflict,
            "{\"ok\":false,\"error\":\"revision must equal next_revision\","
            "\"revision_hwm\":%u,\"next_revision\":%u}",
            (unsigned)revision_hwm, (unsigned)expected_revision);
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        if (conflict_len > 0 && (size_t)conflict_len < sizeof conflict) {
            httpd_resp_send(req, conflict, conflict_len);
        } else {
            httpd_resp_sendstr(req,
                "{\"ok\":false,\"error\":\"invalid revision sequence\"}");
        }
        return ESP_OK;
    }
    next.updates = s_agent_link.updates + 1U;
    next.rejects = s_agent_link.rejects;
    s_agent_link_revision_hwm = next.revision;
    s_agent_link = next;
    xSemaphoreGive(s_agent_link_lock);

    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, "{\"ok\":true,\"accepted\":true}");
    return ESP_OK;
}

static esp_err_t brain_inbox_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    if (req->content_len <= 0 || req->content_len > 1536) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "brain envelope must be 1..1536 bytes");
        return ESP_OK;
    }
    size_t length = (size_t)req->content_len;
    char *raw = heap_caps_malloc(length + 1U,
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (raw == NULL) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "brain inbox busy");
        return ESP_OK;
    }
    size_t received = 0U;
    while (received < length) {
        int got = httpd_req_recv(req, raw + received, length - received);
        if (got <= 0) {
            secure_zero(raw, length + 1U);
            heap_caps_free(raw);
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                "brain body read failed");
            return ESP_OK;
        }
        received += (size_t)got;
    }
    raw[length] = '\0';
    cJSON *root = json_depth_within(raw, length, 5U)
        ? cJSON_ParseWithLengthOpts(raw, length + 1U, NULL, true) : NULL;
    secure_zero(raw, length + 1U);
    heap_caps_free(raw);

    cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "v");
    cJSON *type = cJSON_GetObjectItemCaseSensitive(root, "type");
    cJSON *seq = cJSON_GetObjectItemCaseSensitive(root, "seq");
    cJSON *session = cJSON_GetObjectItemCaseSensitive(root, "session");
    cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "id");
    cJSON *ttl_ms = cJSON_GetObjectItemCaseSensitive(root, "ttl_ms");
    cJSON *payload = cJSON_GetObjectItemCaseSensitive(root, "payload");
    bool valid = root != NULL && cJSON_IsObject(root);
    unsigned seen = 0U;
    enum {
        BF_VERSION = 1U << 0, BF_TYPE = 1U << 1, BF_SEQ = 1U << 2,
        BF_SESSION = 1U << 3, BF_ID = 1U << 4, BF_TTL = 1U << 5,
        BF_PAYLOAD = 1U << 6,
    };
    for (cJSON *it = valid ? root->child : NULL; it != NULL; it = it->next) {
        unsigned bit = 0U;
        if (it->string == NULL) valid = false;
        else if (strcmp(it->string, "v") == 0) bit = BF_VERSION;
        else if (strcmp(it->string, "type") == 0) bit = BF_TYPE;
        else if (strcmp(it->string, "seq") == 0) bit = BF_SEQ;
        else if (strcmp(it->string, "session") == 0) bit = BF_SESSION;
        else if (strcmp(it->string, "id") == 0) bit = BF_ID;
        else if (strcmp(it->string, "ttl_ms") == 0) bit = BF_TTL;
        else if (strcmp(it->string, "payload") == 0) bit = BF_PAYLOAD;
        else valid = false;
        if (bit != 0U) {
            if ((seen & bit) != 0U) valid = false;
            seen |= bit;
        }
    }
    const unsigned required = BF_VERSION | BF_TYPE | BF_SEQ | BF_SESSION |
        BF_ID | BF_TTL | BF_PAYLOAD;
    valid = valid && seen == required && cJSON_IsNumber(version) &&
        version->valuedouble == 1.0 && cJSON_IsString(type) &&
        cJSON_IsNumber(seq) && seq->valuedouble == (double)seq->valueint &&
        seq->valueint >= 1 && cJSON_IsString(session) && cJSON_IsString(id) &&
        agent_text_safe(session->valuestring, BRAIN_SESSION_CAP, false) &&
        agent_text_safe(id->valuestring, BRAIN_SURFACE_ID_CAP, false) &&
        cJSON_IsNumber(ttl_ms) &&
        ttl_ms->valuedouble == (double)ttl_ms->valueint &&
        ttl_ms->valueint >= 1000 && ttl_ms->valueint <= 600000 &&
        cJSON_IsObject(payload);

    bool dismiss = valid && strcmp(type->valuestring, "surface.dismiss") == 0;
    bool update = valid && strcmp(type->valuestring, "surface.update") == 0;
    bool present = valid &&
        (strcmp(type->valuestring, "surface.present") == 0 || update);
    valid = valid && (dismiss || present);

    brain_surface_state_t next = {0};
    if (valid && present) {
        cJSON *kind = cJSON_GetObjectItemCaseSensitive(payload, "kind");
        cJSON *title = cJSON_GetObjectItemCaseSensitive(payload, "title");
        cJSON *body = cJSON_GetObjectItemCaseSensitive(payload, "body");
        cJSON *actions = cJSON_GetObjectItemCaseSensitive(payload, "actions");
        unsigned p_seen = 0U;
        enum { PF_KIND=1U, PF_TITLE=2U, PF_BODY=4U, PF_ACTIONS=8U };
        for (cJSON *it = payload->child; it != NULL; it = it->next) {
            unsigned bit = 0U;
            if (it->string == NULL) valid = false;
            else if (strcmp(it->string, "kind") == 0) bit = PF_KIND;
            else if (strcmp(it->string, "title") == 0) bit = PF_TITLE;
            else if (strcmp(it->string, "body") == 0) bit = PF_BODY;
            else if (strcmp(it->string, "actions") == 0) bit = PF_ACTIONS;
            else valid = false;
            if (bit != 0U) {
                if ((p_seen & bit) != 0U) valid = false;
                p_seen |= bit;
            }
        }
        valid = valid && p_seen == (PF_KIND|PF_TITLE|PF_BODY|PF_ACTIONS) &&
            cJSON_IsString(kind) && cJSON_IsString(title) &&
            cJSON_IsString(body) && cJSON_IsArray(actions) &&
            cJSON_GetArraySize(actions) <= JR_DISPLAY_SURFACE_ACTION_CAP &&
            brain_surface_kind_parse(kind->valuestring, &next.view.kind) &&
            brain_render_text_safe(title->valuestring,
                                   JR_DISPLAY_SURFACE_TITLE_CAP, true) &&
            (next.view.kind == JR_DISPLAY_SURFACE_EXPRESSION
                ? (jr_display_expression_valid(title->valuestring) &&
                   ttl_ms->valueint >= 2000 && ttl_ms->valueint <= 30000 &&
                   (!body->valuestring[0] ||
                    brain_render_text_safe(body->valuestring, JR_DISPLAY_EXPRESSION_CAP, true)))
                : brain_render_text_safe(body->valuestring, JR_DISPLAY_SURFACE_BODY_CAP, true));
        cJSON *action = NULL;
        cJSON_ArrayForEach(action, actions) {
            cJSON *action_id = cJSON_GetObjectItemCaseSensitive(action, "id");
            cJSON *label = cJSON_GetObjectItemCaseSensitive(action, "label");
            unsigned fields = 0U;
            for (cJSON *field = cJSON_IsObject(action) ? action->child : NULL;
                 field != NULL; field = field->next) {
                if (field->string == NULL ||
                    (strcmp(field->string, "id") != 0 &&
                     strcmp(field->string, "label") != 0)) valid = false;
                fields++;
            }
            valid = valid && cJSON_IsObject(action) && fields == 2U &&
                cJSON_IsString(action_id) && cJSON_IsString(label) &&
                agent_text_safe(action_id->valuestring,
                                BRAIN_ACTION_ID_CAP, false) &&
                brain_render_text_safe(label->valuestring,
                                       JR_DISPLAY_SURFACE_LABEL_CAP, true);
            if (!valid) break;
            uint8_t index = next.view.action_count++;
            strlcpy(next.action_ids[index], action_id->valuestring,
                    sizeof next.action_ids[index]);
            strlcpy(next.view.action_labels[index], label->valuestring,
                    sizeof next.view.action_labels[index]);
        }
        if (valid) {
            if (next.view.kind == JR_DISPLAY_SURFACE_CONSENT) {
                valid = next.view.action_count == 2U &&
                    strcasecmp(next.action_ids[0], "deny") == 0 &&
                    strcasecmp(next.action_ids[1], "allow") == 0 &&
                    strcasecmp(next.view.action_labels[0], "deny") == 0 &&
                    strcasecmp(next.view.action_labels[1], "allow") == 0;
            } else if (next.view.kind == JR_DISPLAY_SURFACE_CHOICE) {
                valid = next.view.action_count >= 2U;
            } else if (next.view.kind == JR_DISPLAY_SURFACE_PROGRESS ||
                       next.view.kind == JR_DISPLAY_SURFACE_EXPRESSION) {
                valid = next.view.action_count == 0U;
            }
        }
        if (valid) {
            strlcpy(next.view.title, title->valuestring,
                    sizeof next.view.title);
            strlcpy(next.view.body, body->valuestring,
                    sizeof next.view.body);
        }
    } else if (valid && dismiss && payload->child != NULL) {
        valid = false;
    }

    if (!valid) {
        cJSON_Delete(root);
        httpd_resp_set_status(req, "422 Unprocessable Entity");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"invalid bounded brain envelope\"}");
        return ESP_OK;
    }
    uint32_t envelope_seq = (uint32_t)seq->valueint;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    strlcpy(next.session, session->valuestring, sizeof next.session);
    strlcpy(next.id, id->valuestring, sizeof next.id);
    next.inbox_seq = envelope_seq;
    next.expires_ms = now + (uint32_t)ttl_ms->valueint;
    next.active = present;
    cJSON_Delete(root);

    if (s_brain_lock == NULL ||
        xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "brain link unavailable");
        return ESP_OK;
    }
    if (s_brain_surface.local_owned) {
        /* A paired network client is still not a finger on this panel. Local
         * write consent cannot be replaced, updated, or dismissed remotely. */
        xSemaphoreGive(s_brain_lock);
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"physical consent owns panel\"}");
        return ESP_OK;
    }
    /* Reactions are decorative. Even a sequence-valid present must not
     * replace a decision, work in flight, another session or a live turn. */
    if (present && next.view.kind == JR_DISPLAY_SURFACE_EXPRESSION &&
        (jr_display_canvas_active() || app_voice_turn_busy() || atomic_load(&s_ota_active) ||
         jr_display_choices_active() || jr_timer_any_ringing(&s_timers) ||
         (s_brain_surface.active && (!update ||
          s_brain_surface.view.kind == JR_DISPLAY_SURFACE_CONSENT ||
          s_brain_surface.view.kind == JR_DISPLAY_SURFACE_CHOICE)))) {
        xSemaphoreGive(s_brain_lock);
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"panel busy\"}");
        return ESP_OK;
    }
    uint32_t expected = s_brain_inbox_seq_hwm + 1U;
    if (envelope_seq != expected) {
        xSemaphoreGive(s_brain_lock);
        char conflict[128];
        int n = snprintf(conflict, sizeof conflict,
            "{\"ok\":false,\"error\":\"seq must equal next_inbox_seq\","
            "\"next_inbox_seq\":%u}", (unsigned)expected);
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req, conflict,
                        n > 0 && (size_t)n < sizeof conflict ? n : 0);
        return ESP_OK;
    }
    /* Updates and dismissals are conditional operations. A delayed client may
     * not mutate a newer surface merely because it owns the same pairing key. */
    if ((update || dismiss) &&
        (!s_brain_surface.active ||
         strcmp(s_brain_surface.session, next.session) != 0 ||
         strcmp(s_brain_surface.id, next.id) != 0)) {
        xSemaphoreGive(s_brain_lock);
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"surface target is not active\"}");
        return ESP_OK;
    }
    esp_err_t surface_err = ESP_OK;
    if (present) {
        surface_err = jr_display_surface_present(&next.view);
    } else {
        jr_display_surface_dismiss();
    }
    if (surface_err != ESP_OK) {
        xSemaphoreGive(s_brain_lock);
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"panel surface unavailable\"}");
        return ESP_OK;
    }
    s_brain_inbox_seq_hwm = envelope_seq;
    s_brain_last_seen_ms = now;
    const bool new_expression = present && next.view.kind == JR_DISPLAY_SURFACE_EXPRESSION &&
        (!update || s_brain_surface.view.kind != next.view.kind ||
         strcmp(s_brain_surface.view.title, next.view.title) != 0);
    if (present) {
        s_brain_surface = next;
    } else {
        s_brain_surface.active = false;
    }
    configASSERT(s_brain_surface.active == jr_display_surface_is_active());
    uint32_t next_seq = s_brain_inbox_seq_hwm + 1U;
    xSemaphoreGive(s_brain_lock);

    if (present) {
        atomic_store(&s_glass_poke_req, true);
        if (new_expression) {
            app_play_expression(next.view.title);
        } else if (!update && next.view.kind != JR_DISPLAY_SURFACE_EXPRESSION) {
            app_play_soft_cue(JR_CUE_MODE);
        }
    }

    char accepted[96];
    int n = snprintf(accepted, sizeof accepted,
        "{\"ok\":true,\"accepted\":true,\"next_inbox_seq\":%u}",
        (unsigned)next_seq);
    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, accepted, n);
    return ESP_OK;
}

static esp_err_t brain_outbox_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) return ESP_OK;
    int after_query = 0;
    (void)query_int(req, "after", &after_query);
    uint32_t after = after_query > 0 ? (uint32_t)after_query : 0U;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    const char *voice_route =
        zerochat_operator_active(now) ? "private_wifi" : "cloud_gemini";
    brain_surface_state_t surface = {0};
    brain_action_event_t events[BRAIN_EVENT_CAP] = {0};
    size_t event_count = 0U;
    uint32_t latest = 0U;
    uint32_t next_inbox = 1U;
    if (s_brain_lock == NULL ||
        xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "brain link unavailable");
        return ESP_OK;
    }
    s_brain_last_seen_ms = now;
    if (s_brain_surface.active && !s_brain_surface.local_owned &&
        (int32_t)(now - s_brain_surface.expires_ms) >= 0) {
        jr_display_surface_dismiss();
        s_brain_surface.active = false;
        configASSERT(!jr_display_surface_is_active());
    }
    surface = s_brain_surface;
    latest = s_brain_event_seq;
    next_inbox = s_brain_inbox_seq_hwm + 1U;
    uint32_t earliest = latest >= BRAIN_EVENT_CAP
        ? latest - BRAIN_EVENT_CAP + 1U : 1U;
    uint32_t first = after + 1U;
    if (first < earliest) first = earliest;
    for (uint32_t seq_no = first;
         seq_no <= latest && event_count < BRAIN_EVENT_CAP; ++seq_no) {
        brain_action_event_t *event =
            &s_brain_events[(seq_no - 1U) % BRAIN_EVENT_CAP];
        if (event->seq == seq_no) events[event_count++] = *event;
    }
    xSemaphoreGive(s_brain_lock);

    char *body = heap_caps_malloc(3072U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (body == NULL) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "brain outbox busy");
        return ESP_OK;
    }
    int n = snprintf(body, 3072U,
        "{\"v\":1,\"voice_route\":\"%s\","
        "\"desk_connected\":true,\"expressions\":true,\"next_after\":%u,"
        "\"next_inbox_seq\":%u,\"surface\":{\"active\":%s",
        voice_route, (unsigned)latest, (unsigned)next_inbox,
        surface.active ? "true" : "false");
    size_t used = n > 0 ? (size_t)n : 3072U;
    if (surface.active && used < 3072U) {
        n = snprintf(body + used, 3072U - used,
            ",\"session\":\"%s\",\"id\":\"%s\",\"kind\":\"%s\","
            "\"title\":\"%s\",\"body\":\"%s\",\"ttl_ms\":%u",
            surface.session, surface.id,
            brain_surface_kind_name(surface.view.kind), surface.view.title,
            surface.view.body,
            (unsigned)((int32_t)(surface.expires_ms - now) > 0
                ? surface.expires_ms - now : 0U));
        used += n > 0 ? (size_t)n : 3072U;
    }
    if (used < 3072U) {
        n = snprintf(body + used, 3072U - used, "},\"events\":[");
        used += n > 0 ? (size_t)n : 3072U;
    }
    for (size_t i = 0; i < event_count && used < 3072U; ++i) {
        n = snprintf(body + used, 3072U - used,
            "%s{\"v\":1,\"seq\":%u,\"type\":\"surface.action\","
            "\"session\":\"%s\",\"id\":\"%s\","
            "\"payload\":{\"action_id\":\"%s\",\"ts_ms\":%u}}",
            i == 0U ? "" : ",", (unsigned)events[i].seq,
            events[i].session, events[i].id, events[i].action_id,
            (unsigned)events[i].ts_ms);
        used += n > 0 ? (size_t)n : 3072U;
    }
    if (used < 3072U) {
        n = snprintf(body + used, 3072U - used, "]}");
        used += n > 0 ? (size_t)n : 3072U;
    }
    if (used >= 3072U) {
        heap_caps_free(body);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "brain outbox encoding overflow");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, body, used);
    heap_caps_free(body);
    return err;
}

/* The cockpit snapshot buffer. Lives in PSRAM so expanding for Glass 3.5
 * (desk mode, silent timer, tagged/done notes, weather, power, HBM/TE stats)
 * costs 0 internal RAM. */
#define COCKPIT_BODY_CAP 8192U

static esp_err_t cockpit_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) {
        return ESP_OK;
    }
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    const char *voice_route =
        zerochat_operator_active(now) ? "private_wifi" : "cloud_gemini";
    const jr_state_snapshot_t *voice = jr_orch_snapshot(&s_app.orch);
    jr_display_diag_t display = {0};
    jr_net_status_t net = {0};
    agent_link_state_t agent = {0};
    uint32_t agent_revision_hwm = 0U;
    uint32_t agent_next_revision = 0U;
    brain_surface_state_t brain_surface = {0};
    uint32_t brain_inbox_next = 1U;
    uint32_t brain_event_cursor = 0U;
    bool desk_connected = false;
    (void)jr_display_get_diag(&display);
    (void)jr_net_get_status(&net);
    if (s_agent_link_lock != NULL &&
        xSemaphoreTake(s_agent_link_lock, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_agent_link.active &&
            (int32_t)(now - s_agent_link.expires_ms) >= 0) {
            s_agent_link.active = false;
        }
        agent = s_agent_link;
        agent_revision_hwm = s_agent_link_revision_hwm;
        agent_next_revision = agent_revision_hwm + 1U;
        xSemaphoreGive(s_agent_link_lock);
    }
    if (s_brain_lock != NULL &&
        xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (s_brain_surface.active && !s_brain_surface.local_owned &&
            (int32_t)(now - s_brain_surface.expires_ms) >= 0) {
            jr_display_surface_dismiss();
            s_brain_surface.active = false;
            configASSERT(!jr_display_surface_is_active());
        }
        brain_surface = s_brain_surface;
        brain_inbox_next = s_brain_inbox_seq_hwm + 1U;
        brain_event_cursor = s_brain_event_seq;
        desk_connected = s_brain_last_seen_ms != 0U &&
            (uint32_t)(now - s_brain_last_seen_ms) <= BRAIN_DESK_FRESH_MS;
        xSemaphoreGive(s_brain_lock);
    }

    char *body = heap_caps_malloc(COCKPIT_BODY_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (body == NULL) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "cockpit snapshot unavailable");
        return ESP_OK;
    }
    /* Always 0: this firmware is always-ready listening (VOICE_ALWAYS_READY),
     * so there is no listen window to count down. The deadline it used to read
     * was assigned only ever 0 at four sites. Kept as a field so existing
     * tooling keeps parsing; do not build a countdown rim on it. */
    const uint32_t auto_idle_ms = 0U;
    bool challenge_active = atomic_load(&s_touch_challenge_active);
    bool challenge_verified = atomic_load(&s_touch_challenge_verified);
    bool tools_ready = atomic_load(&s_tool_diag.worker_ready);
    /* "configured" means USABLE: a key stored and a gateway that answers. The
     * reason it is not is the next field. */
    bool tools_configured = tools_ready && device_gateway_usable();
    char last_target[JR_TOOLS_NAME_CAP];
    jr_tools_last_target(last_target, sizeof last_target);
    bool te_sync = false;
    uint32_t te_waits = 0U, te_timeouts = 0U;
    jr_display_get_te_stats(&te_sync, &te_waits, &te_timeouts);
    size_t used = 0U;
    jr_consult_policy_t consult;
    uint32_t wait_ms;
    jr_tools_consult_stats(&consult, &wait_ms);
    const uint32_t canvas_left = jr_display_canvas_remaining_ms();
    /* Hardware support and Gemini's local tool catalogue are separate.
     * Report what the next setup offers even while privacy is engaged. */
    const char *talk_phase, *talk_mood;
    jr_display_talk_status(&talk_phase, &talk_mood);
    bool voice_expression = false, navigation = false;
    const unsigned expression_calls = (unsigned)atomic_load(&s_tool_diag.expression_calls);
    const char *last_expression = atomic_load(&s_tool_diag.last_expression);
    for (unsigned i = 0; i < DEVICE_TOOL_DECL_COUNT; ++i) {
        if (strcmp(s_device_tool_fns[i].name, "show_expression") == 0) {
            voice_expression = !jr_tool_needs_gateway(s_device_tool_fns[i].name);
        } else if (strcmp(s_device_tool_fns[i].name, "set_glass") == 0) {
            navigation = !jr_tool_needs_gateway(s_device_tool_fns[i].name);
        }
    }
    int n = snprintf(body, COCKPIT_BODY_CAP,
        "{\"uptime_ms\":%u,\"ui_sounds\":%s,\"memory\":{\"free_internal\":%u,"
        "\"largest_internal_block\":%u,\"free_psram\":%u},"
        "\"network\":{\"connected\":%s,"
        "\"ip\":\"%s\",\"rssi\":%d,\"channel\":%u,\"disconnects\":%u,"
        "\"retry_count\":%u,\"last_disconnect_reason\":%u,\"ps_level\":\"%s\"},"
        "\"voice\":{\"phase\":\"%s\",\"model\":\"%s\",\"setups\":%u,"
        "\"consult\":{\"auto\":%s,\"busy\":%s,\"attempts\":%u,\"successes\":%u,"
        "\"failures\":%u,\"latency_ms\":%u,\"wait_ms\":%u},"
        "\"voice_armed\":%s,\"always_ready\":true,"
        "\"privacy_paused\":%s,\"mood\":\"%s\",\"brightness\":%u,"
        "\"rtc\":%s,\"capturing\":%s,\"ws_connected\":%s,"
        "\"auto_idle_ms\":%u,\"mic_rms\":%.1f,\"clean_rms\":%.1f,"
        "\"vad_clean\":%s,"
        "\"vad_starts\":%u,"
        "\"unanswered\":%u,\"answered\":%u,\"srv_interrupts\":%u,"
        "\"phantom_interrupts\":%u,"
        "\"echo_gate\":%s,\"echo_gated_frames\":%u,"
        "\"echo_passed_frames\":%u,\"reply_cuts\":%u,"
        "\"reply_cut_dropped_chunks\":%u,\"wake_cuts\":%u,"
        "\"mic_dead\":%s,\"mic_recoveries\":%u,"
        "\"audio_diag_running\":%s},\"tools\":{"
        "\"execution\":\"on_device\",\"worker_ready\":%s,"
        "\"configured\":%s,\"why\":\"%s\",\"declared\":%u,\"last_tool\":\"%s\","
        "\"last_status\":\"%s\",\"last_http_status\":%d,"
        "\"last_duration_ms\":%u,\"oversize\":%u,\"last_target\":\"%s\","
        "\"calls_received\":%u,\"submitted\":%u,\"submit_rejected\":%u,"
        "\"completed\":%u,"
        "\"succeeded\":%u,\"failed\":%u,\"cancelled\":%u,"
        "\"stale_dropped\":%u,\"responses_sent\":%u,"
        "\"response_send_failed\":%u,\"consent_active\":%s,"
        "\"consent_prompted\":%u,\"consent_approved\":%u,"
        "\"consent_denied\":%u,\"consent_timed_out\":%u,"
        "\"consent_cancelled\":%u,\"show_expression\":%s,\"tour_steps\":%u,"
        "\"expression_calls\":%u,\"last_expression\":\"%s\"},"
        "\"display\":{\"init\":\"%s\",\"view\":\"%s\","
        "\"return_view\":\"%s\",\"talk_visible\":%s,\"talk_phase\":\"%s\",\"talk_mood\":\"%s\","
        "\"expression_active\":%s,\"render_frames\":%u,"
        "\"actual_fps\":%u,\"render_fps_x10\":%u,\"render_frame_us\":%u,"
        "\"motion_intervals\":%u,\"motion_slow\":%u,"
        "\"flush_completions\":%u,\"flush_errors\":%u,"
        "\"rotation_deg\":0,\"requested_face\":%d,\"applied_face\":%d,"
        "\"canvas_active\":%s,\"canvas_ttl_ms\":%u,\"expressions\":true,"
        "\"choices_active\":%s,\"space\":\"%s\",\"watch_style\":\"%s\",\"character\":\"%s\","
        "\"hbm\":%s,\"holo\":%s,\"hud\":%s,\"glass3_mode\":\"%s\","
        "\"transition\":\"%s\",\"gist_active\":%s,\"aquarium_active\":%s,\"aquarium_visible\":%s,\"te_sync\":%s,\"te_waits\":%u,\"te_timeouts\":%u,"
        "\"sun_rise_min\":%d,\"sun_set_min\":%d},\"touch\":{"
        "\"events\":%u,\"last\":{\"kind\":\"%s\",\"x\":%u,\"y\":%u},"
        "\"shade_open\":%s,\"panel_touch_challenge\":{\"pending\":%s,"
        "\"active\":%s,\"verified\":%s,\"correct_rounds\":%u,"
        "\"wrong\":%u,\"expected_sector\":%u,\"last_latency_ms\":%u}},"
        "\"agent\":{\"active\":%s,\"revision_hwm\":%u,"
        "\"next_revision\":%u",
        (unsigned)now,
        atomic_load(&s_ui_sounds) ? "true" : "false",
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
        net.sta_connected ? "true" : "false", net.sta_ip,
        (int)net.rssi, (unsigned)net.channel, (unsigned)net.disconnects,
        (unsigned)net.retry_count, (unsigned)net.last_disconnect_reason,
        net_ps_level_name(jr_net_get_ps_level()),
        jr_state_name(voice->phase),
        s_app.cfg.model, (unsigned)atomic_load(&s_gemini_setups),
        app_auto_depth() ? "true" : "false", consult.busy ? "true" : "false",
        (unsigned)consult.attempts, (unsigned)consult.successes, (unsigned)consult.failures,
        (unsigned)consult.latency_ms, (unsigned)wait_ms,
        voice->phase != JR_ST_IDLE && voice->phase != JR_ST_DRAINING &&
            voice->phase != JR_ST_FATAL ? "true" : "false",
        atomic_load(&s_voice_privacy_paused) ? "true" : "false",
        jr_mood_name((jr_mood_t)atomic_load(&s_mood_id)),
        (unsigned)atomic_load(&s_mood_brightness),
        jr_rtc_present() ? "true" : "false",
        s_app.io.capturing ? "true" : "false",
        s_app.ws.state(s_app.ws.ctx) == JR_WS_OPEN ? "true" : "false",
        (unsigned)auto_idle_ms, (double)s_app.mic_rms,
        (double)jr_audio_clean_rms(),
        atomic_load(&s_vad_use_clean) ? "true" : "false",
        (unsigned)s_app.vad_starts,
        (unsigned)s_utt.misses_total, (unsigned)s_utt.answered_total,
        (unsigned)atomic_load(&s_srv_interrupts),
        (unsigned)atomic_load(&s_srv_phantom_interrupts),
        atomic_load(&s_echo_gate_enabled) ? "true" : "false",
        (unsigned)s_echo_gate.gated_frames,
        (unsigned)s_echo_gate.passed_frames,
        (unsigned)s_reply_cut.cuts, (unsigned)s_reply_cut.dropped_chunks,
        (unsigned)atomic_load(&s_wake_cuts),
        jr_audio_mic_dead() ? "true" : "false",
        (unsigned)jr_audio_mic_recoveries(),
        (int32_t)(atomic_load(&s_audio_diag_until_ms) - now) > 0
            ? "true" : "false",
        tools_ready ? "true" : "false",
        tools_configured ? "true" : "false",
        device_gateway_why(),
        (unsigned)device_declared_tools(),
        device_tool_last_name(),
        device_tool_last_status(),
        atomic_load(&s_tool_diag.last_http_status),
        (unsigned)atomic_load(&s_tool_diag.last_duration_ms),
        (unsigned)jr_tools_oversize_count(), last_target,
        (unsigned)atomic_load(&s_tool_diag.calls_received),
        (unsigned)atomic_load(&s_tool_diag.submitted),
        (unsigned)atomic_load(&s_tool_diag.submit_rejected),
        (unsigned)atomic_load(&s_tool_diag.completed),
        (unsigned)atomic_load(&s_tool_diag.succeeded),
        (unsigned)atomic_load(&s_tool_diag.failed),
        (unsigned)atomic_load(&s_tool_diag.cancelled),
        (unsigned)atomic_load(&s_tool_diag.stale_dropped),
        (unsigned)atomic_load(&s_tool_diag.responses_sent),
        (unsigned)atomic_load(&s_tool_diag.response_send_failed),
        atomic_load(&s_tool_diag.consent_active) ? "true" : "false",
        (unsigned)atomic_load(&s_tool_diag.consent_prompted),
        (unsigned)atomic_load(&s_tool_diag.consent_approved),
        (unsigned)atomic_load(&s_tool_diag.consent_denied),
        (unsigned)atomic_load(&s_tool_diag.consent_timed_out),
        (unsigned)atomic_load(&s_tool_diag.consent_cancelled),
        voice_expression ? "true" : "false", navigation ? voice_tour_steps() : 0U,
        expression_calls, last_expression ? last_expression : "none",
        display.init_state == JR_DISPLAY_INIT_READY ? "ready" :
        display.init_state == JR_DISPLAY_INIT_STARTING ? "starting" :
        display.init_state == JR_DISPLAY_INIT_FAILED ? "failed" : "stopped",
        talk_phase ? "talk" : voice_glass_view(), voice_glass_view(),
        talk_phase ? "true" : "false", talk_phase ? talk_phase : "off",
        talk_mood ? talk_mood : "none", jr_display_expression_active() ? "true" : "false",
        (unsigned)display.render_frames,
        (unsigned)display.actual_fps,
        (unsigned)display.render_fps_x10,
        (unsigned)display.render_frame_us,
        (unsigned)display.motion_intervals, (unsigned)display.motion_slow,
        (unsigned)display.flush_completions,
        (unsigned)display.flush_errors,
        (int)display.requested_face, (int)display.applied_face,
        canvas_left ? "true" : "false", (unsigned)canvas_left,
        jr_display_choices_active() ? "true" : "false",
        device_glass_space_name(jr_display_nav_space()),
        jr_display_watch_style_name(jr_display_watch_style()),
        jr_display_character_name(jr_display_character()),
        jr_display_get_hbm() ? "true" : "false",
        jr_display_holo_get() ? "true" : "false",
        jr_display_hud_enabled() ? "true" : "false",
        jr_display_glass3_name(jr_display_glass3_get()),
        jr_display_transition_name(jr_display_transition_get()),
        jr_display_gist_active() ? "true" : "false",
        app_aquarium_is_active() ? "true" : "false",
        jr_display_aquarium_visible() ? "true" : "false",
        te_sync ? "true" : "false",
        (unsigned)te_waits, (unsigned)te_timeouts,
        (int)s_wx_sun_rise_min, (int)s_wx_sun_set_min,
        (unsigned)atomic_load(&s_touch_events),
        touch_kind_name((jr_input_kind_t)atomic_load(&s_touch_last_kind)),
        (unsigned)atomic_load(&s_touch_last_x),
        (unsigned)atomic_load(&s_touch_last_y),
        jr_display_nav_overlay() == JR_DISPLAY_OVERLAY_SHADE ? "true" : "false",
        atomic_load(&s_touch_challenge_start_requested) ? "true" : "false",
        challenge_active ? "true" : "false",
        challenge_verified ? "true" : "false",
        (unsigned)atomic_load(&s_touch_challenge_correct),
        (unsigned)atomic_load(&s_touch_challenge_wrong),
        (unsigned)atomic_load(&s_touch_challenge_expected),
        (unsigned)atomic_load(&s_touch_challenge_last_latency_ms),
        agent.active ? "true" : "false",
        (unsigned)agent_revision_hwm, (unsigned)agent_next_revision);
    if (n < 0 || (size_t)n >= COCKPIT_BODY_CAP) {
        heap_caps_free(body);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "cockpit encoding failed");
        return ESP_OK;
    }
    used = (size_t)n;
    if (agent.active) {
        uint32_t ttl_ms = (int32_t)(agent.expires_ms - now) > 0
            ? agent.expires_ms - now : 0U;
        n = snprintf(body + used, COCKPIT_BODY_CAP - used,
            ",\"task_id\":\"%s\",\"revision\":%u,\"state\":\"%s\","
            "\"progress\":%u,\"title\":\"%s\",\"summary\":\"%s\","
            "\"ttl_ms\":%u,\"evidence\":[",
            agent.task_id, (unsigned)agent.revision, agent.state,
            (unsigned)agent.progress, agent.title, agent.summary,
            (unsigned)ttl_ms);
        if (n < 0 || (size_t)n >= COCKPIT_BODY_CAP - used) {
            used = COCKPIT_BODY_CAP;
        } else {
            used += (size_t)n;
            for (uint8_t i = 0; i < agent.evidence_count; ++i) {
                n = snprintf(body + used, COCKPIT_BODY_CAP - used,
                    "%s{\"label\":\"%s\",\"state\":\"%s\"}",
                    i == 0 ? "" : ",", agent.evidence[i].label,
                    agent.evidence[i].state);
                if (n < 0 || (size_t)n >= COCKPIT_BODY_CAP - used) {
                    used = COCKPIT_BODY_CAP;
                    break;
                }
                used += (size_t)n;
            }
            if (used < COCKPIT_BODY_CAP) {
                n = snprintf(body + used, COCKPIT_BODY_CAP - used, "]");
                used += n > 0 ? (size_t)n : COCKPIT_BODY_CAP;
            }
        }
    }
    if (used < COCKPIT_BODY_CAP) {
        timer_snap_t tsnap = {0};
        portENTER_CRITICAL(&s_timer_mux);
        tsnap = s_timer_snap;
        portEXIT_CRITICAL(&s_timer_mux);
        desk_mode_snap_t dsnap = {0};
        desk_mode_snapshot(&dsnap);
        stopwatch_snap_t sw = {0};
        device_stopwatch_snapshot(now, &sw);
        jr_power_t bat = {0};
        const bool have_bat = jr_power_read(&bat) == ESP_OK && bat.present;
        float chip_c = 0.0f;
        const bool have_chip = device_chip_temp_c(&chip_c);
        const uint32_t wx_age_s = s_weather.valid
            ? (uint32_t)((now - s_weather.fetched_ms) / 1000U) : 0U;
        uint32_t surface_ttl_ms = brain_surface.active &&
            (int32_t)(brain_surface.expires_ms - now) > 0
            ? brain_surface.expires_ms - now : 0U;
        n = snprintf(body + used, COCKPIT_BODY_CAP - used,
            "},\"desk\":{\"mode\":\"%s\",\"rem_s\":%u,\"sessions_today\":%u,"
            "\"minutes_today\":%u,\"breathe_phase\":\"%s\"},"
            "\"timer\":{\"active\":%s,\"ringing\":%s,\"silent\":%s,\"rem_s\":%u,"
            "\"total_s\":%u,\"pct_left\":%u,\"label\":\"%s\",\"count\":%u},"
            "\"stopwatch\":{\"active\":%s,\"running\":%s,\"elapsed_ms\":%u,\"laps\":[",
            desk_mode_api_name(dsnap.mode),
            (unsigned)dsnap.rem_s,
            (unsigned)dsnap.sessions_today,
            (unsigned)dsnap.minutes_today,
            dsnap.mode == JR_DESK_BREATHE
                ? desk_breathe_phase_api_name(dsnap.breathe_phase) : "",
            tsnap.active ? "true" : "false",
            tsnap.ringing ? "true" : "false",
            tsnap.silent ? "true" : "false",
            (unsigned)tsnap.rem_s,
            (unsigned)tsnap.total_s,
            (unsigned)tsnap.pct_left,
            tsnap.label,
            (unsigned)tsnap.count,
            sw.active ? "true" : "false",
            sw.running ? "true" : "false",
            (unsigned)sw.elapsed_ms);
        if (n > 0 && (size_t)n < COCKPIT_BODY_CAP - used) {
            used += (size_t)n;
        } else {
            used = COCKPIT_BODY_CAP;
        }
        for (uint8_t i = 0U; i < sw.lap_count && i < JR_STOPWATCH_MAX_LAPS &&
                             used < COCKPIT_BODY_CAP; ++i) {
            n = snprintf(body + used, COCKPIT_BODY_CAP - used, "%s%u",
                         i == 0U ? "" : ",", (unsigned)sw.laps_ms[i]);
            if (n > 0 && (size_t)n < COCKPIT_BODY_CAP - used) {
                used += (size_t)n;
            } else {
                used = COCKPIT_BODY_CAP;
            }
        }
        if (used < COCKPIT_BODY_CAP) {
            jr_note_bank_t *nb = heap_caps_calloc(1, sizeof(*nb),
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (nb == NULL) {
                nb = calloc(1, sizeof(*nb));
            }
            if (nb != NULL) {
                device_notes_snapshot(nb);
            }
            const unsigned ncnt = nb != NULL ? (unsigned)nb->count : 0U;
            n = snprintf(body + used, COCKPIT_BODY_CAP - used,
                         "]},\"notes\":{\"count\":%u,\"items\":[", ncnt);
            if (n > 0 && (size_t)n < COCKPIT_BODY_CAP - used) {
                used += (size_t)n;
            } else {
                used = COCKPIT_BODY_CAP;
            }
            for (unsigned i = 0U; nb != NULL && i < ncnt && i < JR_NOTES_MAX &&
                                  used < COCKPIT_BODY_CAP; ++i) {
                const jr_note_item_t *it = &nb->items[i];
                n = snprintf(body + used, COCKPIT_BODY_CAP - used,
                             "%s{\"id\":%u,\"text\":\"%s\",\"done\":%s,\"tag\":\"%s\"}",
                             i == 0U ? "" : ",",
                             (unsigned)it->id, it->text,
                             it->done ? "true" : "false",
                             it->tag == (uint8_t)JR_NOTE_TAG_WORK ? "work" : "life");
                if (n > 0 && (size_t)n < COCKPIT_BODY_CAP - used) {
                    used += (size_t)n;
                } else {
                    used = COCKPIT_BODY_CAP;
                }
            }
            free(nb);
        }
        if (used < COCKPIT_BODY_CAP) {
            uint8_t spec[16] = {0};
            jr_audio_get_spectrum(spec);
            const bool op_active = operator_mode_active(now);
            const uint32_t op_until = atomic_load(&s_operator_lease_until_ms);
            const uint32_t op_ttl_ms = op_active && (int32_t)(op_until - now) > 0
                ? op_until - now : 0U;
            const operator_mode_owner_t op_owner = op_active
                ? (operator_mode_owner_t)atomic_load(&s_operator_mode_owner)
                : OPERATOR_OWNER_NONE;
            jr_power_care_status_t care = {0};
            jr_power_care_status(&care);
            jr_power_analytics_t ana = {0};
            app_power_analytics_get(&ana);
            const int32_t care_eta_min = (have_bat && bat.usb_present)
                ? ana.eta_full_min : ana.eta_empty_min;
            n = snprintf(body + used, COCKPIT_BODY_CAP - used,
                "]},\"weather\":{\"ok\":%s,\"temp_f\":%d,\"hi_f\":%d,"
                "\"lo_f\":%d,\"cond\":\"%s\",\"rain_pct\":%u,\"age_s\":%u,"
                "\"sun_rise_min\":%d,\"sun_set_min\":%d},"
                "\"power\":{\"percent\":%d,\"mv\":%u,\"charging\":%s,"
                "\"usb\":%s,\"chip_c\":%d,\"cpu_mhz\":%d},"
                "\"power_care\":{\"enabled\":%s,\"holding\":%s,"
                "\"eta_min\":%d,\"rate_pct_hr\":%.1f,"
                "\"pmic_die_c\":%d,\"thermal_throttle\":%s,\"thermal_pause\":%s},"
                "\"operator\":{\"active\":%s,\"mode\":\"%s\",\"owner\":\"%s\",\"ttl_ms\":%u},"
                "\"brain\":{\"voice_route\":\"%s\","
                "\"desk_connected\":%s,\"private_android_ready\":false,"
                "\"private_android_reason\":\"BLE firmware not enabled\","
                "\"next_inbox_seq\":%u,\"event_cursor\":%u,"
                "\"surface_active\":%s,\"surface_kind\":\"%s\","
                "\"surface_title\":\"%s\",\"surface_ttl_ms\":%u},"
                "\"spectrum\":[%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u]}",
                s_weather.valid ? "true" : "false",
                s_weather.valid ? (int)s_weather.temp_f : 0,
                s_weather.valid ? (int)s_weather.hi_f : 0,
                s_weather.valid ? (int)s_weather.lo_f : 0,
                s_weather.valid ? s_weather.condition : "",
                s_weather.valid ? (unsigned)s_weather.rain_pct : 0U,
                (unsigned)wx_age_s,
                (int)s_wx_sun_rise_min, (int)s_wx_sun_set_min,
                (have_bat && bat.percent <= 100U) ? (int)bat.percent : -1,
                have_bat ? (unsigned)bat.millivolts : 0U,
                (have_bat && bat.charging) ? "true" : "false",
                (have_bat && bat.usb_present) ? "true" : "false",
                have_chip ? (int)lroundf(chip_c) : 0,
                atomic_load(&s_cpu_mhz),
                care.enabled ? "true" : "false",
                care.holding ? "true" : "false",
                (int)care_eta_min,
                (double)ana.rate_pct_x10_hr / 10.0,
                (int)care.pmic_die_c,
                care.thermal_throttle ? "true" : "false",
                care.thermal_pause ? "true" : "false",
                op_active ? "true" : "false",
                operator_owner_name(op_owner),
                op_owner == OPERATOR_OWNER_NONE
                    ? "none" : operator_owner_name(op_owner),
                (unsigned)op_ttl_ms,
                voice_route, desk_connected ? "true" : "false",
                (unsigned)brain_inbox_next, (unsigned)brain_event_cursor,
                brain_surface.active ? "true" : "false",
                brain_surface.active
                    ? brain_surface_kind_name(brain_surface.view.kind) : "none",
                brain_surface.active ? brain_surface.view.title : "",
                (unsigned)surface_ttl_ms,
                (unsigned)spec[0], (unsigned)spec[1], (unsigned)spec[2], (unsigned)spec[3],
                (unsigned)spec[4], (unsigned)spec[5], (unsigned)spec[6], (unsigned)spec[7],
                (unsigned)spec[8], (unsigned)spec[9], (unsigned)spec[10], (unsigned)spec[11],
                (unsigned)spec[12], (unsigned)spec[13], (unsigned)spec[14], (unsigned)spec[15]);
            if (n > 0 && (size_t)n < COCKPIT_BODY_CAP - used) {
                used += (size_t)n;
            } else {
                used = COCKPIT_BODY_CAP;
            }
        }
    }
    if (used >= COCKPIT_BODY_CAP) {
        heap_caps_free(body);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "cockpit encoding overflow");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, body, used);
    heap_caps_free(body);
    return err;
}

/* Presenter observability: init state, applied face/bucket, flush + asset
 * counters, actual fps. The "never ask the user what the screen is doing"
 * endpoint — pairs with the /api/gemini/live voice snapshot. */
/* Dump the VAD/barge ring as CSV, oldest -> newest. Columns:
 * t_ms,phase,event,barge_on,rms,floor,gate,peak_play. Streamed in chunks so a
 * 6000-row log never needs a big contiguous buffer. This is the barge-tuning
 * data source: have the user talk to the device, then GET this. */
static esp_err_t vadlog_csv_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) {
        return ESP_OK;
    }
    if (s_vadlog == NULL) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "vadlog unavailable");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "text/csv");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr_chunk(req, "t_ms,phase,event,barge_on,rms,floor,gate,peak_play\n");

    uint32_t seq = atomic_load(&s_vadlog_seq);
    uint32_t total = seq < VADLOG_CAP ? seq : VADLOG_CAP;
    uint32_t start = seq < VADLOG_CAP ? 0 : seq % VADLOG_CAP;  /* oldest slot */
    char line[96];
    for (uint32_t k = 0; k < total; ++k) {
        const vadlog_entry_t *e = &s_vadlog[(start + k) % VADLOG_CAP];
        int n = snprintf(line, sizeof line, "%u,%u,%u,%u,%d,%d,%d,%d\n",
                         (unsigned)e->t_ms, (unsigned)e->phase, (unsigned)e->event,
                         (unsigned)e->barge_on, (int)e->rms, (int)e->floor,
                         (int)e->gate, (int)e->peak_play);
        if (n > 0 && httpd_resp_send_chunk(req, line, (size_t)n) != ESP_OK) {
            break;   /* client hung up */
        }
    }
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t display_diag_handler(httpd_req_t *req)
{
    jr_display_diag_t d;
    if (jr_display_get_diag(&d) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "diag failed");
        return ESP_OK;
    }
    {
        /* ?split=1: where the hud layer's time goes, summed over the frames
         * since boot (divide by render_frames). Its own response, because the
         * full document's size is pinned and this adds ~15 keys. */
        char q[24], v[4];
        if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK &&
            httpd_query_key_value(q, "split", v, sizeof v) == ESP_OK &&
            v[0] == '1') {
            jr_display_split_arm();   /* the timers run only while somebody asks */
            char sb[640];
            int m = snprintf(sb, sizeof sb, "{\"render_frames\":%u,\"render_frame_us\":%u,\"split_us\":{",
                             (unsigned)d.render_frames, (unsigned)d.render_frame_us);
            for (unsigned i = 0; m > 0 && (size_t)m < sizeof sb &&
                                 i < (unsigned)JR_DISPLAY_SPLIT_COUNT; i++) {
                m += snprintf(sb + m, sizeof sb - (size_t)m, "%s\"%s\":%u",
                              i ? "," : "", jr_display_split_name(i),
                              (unsigned)d.split_us[i]);
            }
            if (m > 0 && (size_t)m < sizeof sb - 3) {
                m += snprintf(sb + m, sizeof sb - (size_t)m, "}}");
            }
            if (m < 0 || (size_t)m >= sizeof sb) {
                httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "encoding failed");
                return ESP_OK;
            }
            httpd_resp_set_type(req, "application/json");
            httpd_resp_set_hdr(req, "Cache-Control", "no-store");
            httpd_resp_send(req, sb, (size_t)m);
            return ESP_OK;
        }
    }
    static const char *init_names[] = { "stopped", "starting", "ready", "failed" };
    const char *init_name = d.init_state <= JR_DISPLAY_INIT_FAILED
                                ? init_names[d.init_state] : "?";
    char buf[1536];   /* the tilt pair made 1280 a tight fit; the dial cache took 128 more */
    int n = snprintf(buf, sizeof buf,
        "{\"init\":\"%s\",\"last_error\":\"%s\",\"task_running\":%s,"
        "\"blanked\":%s,\"requested_face\":%d,\"applied_face\":%d,"
        "\"requested_amplitude\":%u,\"applied_bucket\":%u,"
        "\"requests\":%u,\"state_changes\":%u,\"segment_sets\":%u,"
        "\"asset_load_failures\":%u,\"flush_submissions\":%u,"
        "\"flush_completions\":%u,\"flush_errors\":%u,\"actual_fps\":%u,"
        "\"render_us\":%u,\"render_frames\":%u,\"render_fps_x10\":%u,\"render_frame_us\":%u,"
        "\"motion_intervals\":%u,\"motion_slow\":%u,"
        "\"layer_us\":[%u,%u,%u,%u,%u],"
        "\"space\":%u,\"overlay\":%u,\"knob\":%u,"
        "\"light\":{\"gx_mg\":%d,\"gy_mg\":%d,"
        "\"shadow_dx_q4\":%d,\"shadow_dy_q4\":%d},"
        "\"tilt\":[%d,%d],"
        "\"dip\":%u,\"dip_writes\":%u,\"dip_hold_ms\":%u,"
        "\"dial_cache\":{\"n\":%u,\"bytes\":%u,\"hits\":%u,\"misses\":%u,"
        "\"evictions\":%u,\"warms\":%u,\"decode_ms\":%u},"
        "\"current_asset_bytes\":%u,\"free_psram\":%u,\"stack_hwm\":%u,"
        "\"boot_timing\":{\"time_base\":\"esp_timer_since_boot\","
        "\"optical\":false,\"includes_rom\":false,"
        "\"init_started\":%s,\"init_finished\":%s,\"first_transfer_valid\":%s,"
        "\"init_start_boot_ms\":%u,\"init_end_boot_ms\":%u,"
        "\"first_transfer_done_boot_ms\":%u,"
        "\"first_glance_time_transfer_valid\":%s,"
        "\"first_glance_time_transfer_done_boot_ms\":%u}}",
        init_name, esp_err_to_name(d.last_error),
        d.task_running ? "true" : "false",
        d.blanked ? "true" : "false",
        (int)d.requested_face, (int)d.applied_face,
        (unsigned)d.requested_amplitude, (unsigned)d.applied_bucket,
        (unsigned)d.requests, (unsigned)d.state_changes,
        (unsigned)d.segment_sets, (unsigned)d.asset_load_failures,
        (unsigned)d.flush_submissions, (unsigned)d.flush_completions,
        (unsigned)d.flush_errors, (unsigned)d.actual_fps,
        (unsigned)d.render_us, (unsigned)d.render_frames,
        (unsigned)d.render_fps_x10, (unsigned)d.render_frame_us,
        (unsigned)d.motion_intervals, (unsigned)d.motion_slow,
        (unsigned)d.layer_us[0], (unsigned)d.layer_us[1],
        (unsigned)d.layer_us[2], (unsigned)d.layer_us[3],
        (unsigned)d.layer_us[4],
        /* Which screen is up: a script driving the ring by swipes cannot
         * otherwise tell where it landed (DESK joins the ring under a lease). */
        (unsigned)jr_display_nav_space(), (unsigned)jr_display_nav_overlay(),
        (unsigned)jr_display_perf_knob(),
        (int)d.light_gx_mg, (int)d.light_gy_mg,
        (int)d.light_shadow_dx_q4, (int)d.light_shadow_dy_q4,
        (int)d.tilt_x, (int)d.tilt_y,
        (unsigned)d.dip, (unsigned)d.dip_writes, (unsigned)d.dip_hold_ms,
        (unsigned)d.dial_cached, (unsigned)d.dial_bytes, (unsigned)d.dial_hits,
        (unsigned)d.dial_misses, (unsigned)d.dial_evictions, (unsigned)d.dial_warms,
        (unsigned)d.dial_decode_ms,
        (unsigned)d.current_asset_bytes, (unsigned)d.free_psram_bytes,
        (unsigned)d.task_stack_hwm,
        d.boot_timing.init_started ? "true" : "false",
        d.boot_timing.init_finished ? "true" : "false",
        d.boot_timing.first_transfer_valid ? "true" : "false",
        (unsigned)d.boot_timing.init_start_boot_ms,
        (unsigned)d.boot_timing.init_end_boot_ms,
        (unsigned)d.boot_timing.first_transfer_done_boot_ms,
        d.boot_timing.first_glance_time_transfer_valid ? "true" : "false",
        (unsigned)d.boot_timing.first_glance_time_transfer_done_boot_ms);
    if (n < 0 || (size_t)n >= sizeof buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "encoding failed");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, buf, (size_t)n);
    return ESP_OK;
}

static const char *display_pattern_name(jr_display_test_pattern_t pattern)
{
    switch (pattern) {
    case JR_DISPLAY_TEST_OFF:        return "off";
    case JR_DISPLAY_TEST_COLOR_BARS: return "bars";
    case JR_DISPLAY_TEST_GRID:       return "grid";
    case JR_DISPLAY_TEST_WHITE:      return "white";
    case JR_DISPLAY_TEST_RED:        return "red";
    case JR_DISPLAY_TEST_GREEN:      return "green";
    case JR_DISPLAY_TEST_BLUE:       return "blue";
    case JR_DISPLAY_TEST_TOUCH_CHALLENGE: return "touch-challenge";
    default:                         return "unknown";
    }
}

static bool display_pattern_parse(const char *name,
                                  jr_display_test_pattern_t *out)
{
    if (strcmp(name, "off") == 0 || strcmp(name, "normal") == 0) {
        *out = JR_DISPLAY_TEST_OFF;
    } else if (strcmp(name, "bars") == 0 || strcmp(name, "color-bars") == 0) {
        *out = JR_DISPLAY_TEST_COLOR_BARS;
    } else if (strcmp(name, "grid") == 0) {
        *out = JR_DISPLAY_TEST_GRID;
    } else if (strcmp(name, "white") == 0) {
        *out = JR_DISPLAY_TEST_WHITE;
    } else if (strcmp(name, "red") == 0) {
        *out = JR_DISPLAY_TEST_RED;
    } else if (strcmp(name, "green") == 0) {
        *out = JR_DISPLAY_TEST_GREEN;
    } else if (strcmp(name, "blue") == 0) {
        *out = JR_DISPLAY_TEST_BLUE;
    } else {
        return false;
    }
    return true;
}

/* POST /api/display/canvas[?ttl=ms] — raw RGB565 little-endian, exactly
 * 466*466*2 bytes: the glass as a remote canvas (owner request 2026-08-27).
 * Body is streamed into a PSRAM staging buffer, handed to the display, and
 * freed; the display keeps its own copy with a TTL so an abandoned image can
 * never permanently cover the face. DELETE via ?clear=1. */
static esp_err_t display_canvas_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    char query[64];
    bool idle_only = false;
    uint32_t ttl_ms = 0;
    if (httpd_req_get_url_query_str(req, query, sizeof query) == ESP_OK) {
        char val[16] = {0};
        if (httpd_query_key_value(query, "clear", val, sizeof val) == ESP_OK &&
            val[0] == '1') {
            const esp_err_t have_id = httpd_query_key_value(query, "canvas_id", val, sizeof val);
            if (have_id == ESP_ERR_NOT_FOUND) {
                jr_display_canvas_clear();  /* explicit legacy/operator clear */
            } else {
                char *end = NULL;
                const uint64_t id = have_id == ESP_OK ? strtoull(val, &end, 10) : 0;
                if (!id || id > UINT32_MAX || !end || *end || val[0] < '1' || val[0] > '9' ||
                    !jr_display_canvas_clear_if((uint32_t)id)) {
                    httpd_resp_set_status(req, "409 Conflict");
                    httpd_resp_set_type(req, "application/json");
                    httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"image changed\"}");
                    return ESP_OK;
                }
            }
            httpd_resp_set_type(req, "application/json");
            httpd_resp_sendstr(req, "{\"ok\":true,\"cleared\":true}");
            return ESP_OK;
        }
        idle_only = httpd_query_key_value(query, "idle", val, sizeof val) == ESP_OK &&
                    strcmp(val, "1") == 0;
        if (httpd_query_key_value(query, "ttl", val, sizeof val) == ESP_OK) {
            ttl_ms = (uint32_t)strtoul(val, NULL, 10);
        }
    }
    const size_t want = 466U * 466U * 2U;
    if (req->content_len != want) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "body must be raw RGB565 466x466 (434312 bytes)");
        return ESP_OK;
    }
    uint8_t *buf = heap_caps_malloc(want, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no psram");
        return ESP_OK;
    }
    size_t got = 0;
    while (got < want) {
        int r = httpd_req_recv(req, (char *)buf + got, want - got);
        if (r <= 0) {
            heap_caps_free(buf);
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "short body");
            return ESP_OK;
        }
        got += (size_t)r;
    }
    /* Admission is checked after the last byte. A turn, approval or alarm
     * could have started while the photo was crossing Wi-Fi. */
    const uint32_t crc = esp_rom_crc32_le(0, buf, want);
    if (s_brain_lock == NULL ||
        xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        heap_caps_free(buf);
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "panel unavailable");
        return ESP_OK;
    }
    if (s_brain_surface.active || jr_display_choices_active() ||
        (idle_only && jr_display_canvas_active()) || app_voice_turn_busy() || atomic_load(&s_ota_active) || jr_timer_any_ringing(&s_timers)) {
        xSemaphoreGive(s_brain_lock);
        heap_caps_free(buf);
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"panel busy\"}");
        return ESP_OK;
    }
    uint32_t canvas_id;
    do { canvas_id = esp_random(); } while (!canvas_id);
    const esp_err_t err = jr_display_canvas_submit((uint16_t *)buf, 466U, 466U,
                                                    ttl_ms, canvas_id);
    xSemaphoreGive(s_brain_lock);
    if (err != ESP_OK) {
        heap_caps_free(buf);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
        return ESP_OK;
    }
    atomic_store(&s_glass_poke_req, true);
    char receipt[96];
    snprintf(receipt, sizeof receipt, "{\"ok\":true,\"crc32\":\"%08x\",\"ttl_ms\":%u,\"canvas_id\":%u}",
             (unsigned)crc, (unsigned)jr_display_canvas_remaining_ms(), (unsigned)canvas_id);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, receipt);
    return ESP_OK;
}

/* POST /api/debug/display?knob=<n> — the dev-only perf knob (jr_display.h,
 * JR_KNOB_*): which of the pixel-identical cost candidates the render task
 * runs. 0 is the shipped path. Answers the value now in force. */
static esp_err_t debug_display_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    int knob = 0;
    if (query_int(req, "knob", &knob) && knob >= 0) {
        jr_display_set_perf_knob((uint32_t)knob);
    }
    char b[40];
    int n = snprintf(b, sizeof b, "{\"ok\":true,\"knob\":%u}", (unsigned)jr_display_perf_knob());
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, b, (size_t)n);
    return ESP_OK;
}

/* POST /api/debug/audio-stats?reset=1 — zero the playback and receive
 * counters so a soak, or one spoken turn, is read from a clean slate. */
static esp_err_t audio_stats_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    int reset = 0;
    query_int(req, "reset", &reset);
    if (reset) {
        jr_audio_playback_stats_reset();
        jr_gemini_ws_rx_diag_reset();
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, reset ? "{\"ok\":true,\"reset\":true}"
                                  : "{\"ok\":true,\"reset\":false}");
    return ESP_OK;
}

/* GET  /api/debug/sleep            -> how the device last woke, how often it
 *                                     has slept, which wake sources were armed
 * POST /api/debug/sleep?now=1[&wake_s=N]
 *                                  -> sleep on the next mood tick with an
 *                                     N-second timer (default 60) as the
 *                                     guaranteed way back. Proves the wake
 *                                     lines from a desk: a wake before the
 *                                     timer means a line was at its wake
 *                                     level, a timer wake means both were
 *                                     quiet. */
static esp_err_t debug_sleep_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    if (req->method == HTTP_POST) {
        int now = 0, wake_s = 60, off = 0;
        query_int(req, "now", &now);
        query_int(req, "wake_s", &wake_s);
        query_int(req, "off", &off);
        if (off) {
            /* The same road PWR long takes: rails off, hold PWR to start. */
            atomic_store(&s_power_off_req, true);
            httpd_resp_set_type(req, "application/json");
            httpd_resp_sendstr(req, "{\"ok\":true,\"off\":true}");
            return ESP_OK;
        }
        if (now && image_in_probation()) {
            httpd_resp_set_status(req, "409 Conflict");
            httpd_resp_set_type(req, "application/json");
            httpd_resp_sendstr(req, "{\"error\":\"image in probation; a sleep "
                                    "would roll it back\"}");
            return ESP_OK;
        }
        if (now) {
            atomic_store(&s_sleep_timer_s, (uint32_t)(wake_s < 5 ? 5 : wake_s));
            atomic_store(&s_sleep_force, true);
        }
    }
    char body[224];
    snprintf(body, sizeof body,
             "{\"wake\":\"%s\",\"sleeps\":%u,\"armed\":{\"lift\":%s,"
             "\"touch\":%s},\"lift_fail\":\"%s\",\"force\":%s,"
             "\"after_dream_ms\":%u}",
             wake_cause_name(s_boot_wake_cause), (unsigned)s_rtc_sleeps,
             (s_rtc_armed & SLEEP_ARMED_LIFT) ? "true" : "false",
             (s_rtc_armed & SLEEP_ARMED_TOUCH) ? "true" : "false",
             (s_rtc_armed & SLEEP_LIFT_ARM_FAILED) ? "arm"
                 : (s_rtc_armed & SLEEP_LIFT_LINE_HIGH) ? "high" : "none",
             atomic_load(&s_sleep_force) ? "true" : "false",
             (unsigned)JR_MOOD_SLEEP_MS);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, body);
    return ESP_OK;
}

/* POST /api/debug/input?kind=tap|double|long|swipe
 * [&dir=left|right|up|down] [&x=&y=&edge=1] synthesizes an event through the
 * real queue. "double" enqueues two taps inside the double-tap window. */
static esp_err_t debug_input_handler(httpd_req_t *req)
{
    if (!control_intent_required(req) || !agent_require_auth(req)) {
        return ESP_OK;
    }
    char query[96], kind[12] = {0}, dirs[12] = {0}, val[8] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof query) != ESP_OK ||
        httpd_query_key_value(query, "kind", kind, sizeof kind) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "kind=tap|double|long|swipe required");
        return ESP_OK;
    }
    jr_input_event_t ev = { .kind = JR_INPUT_TAP, .x = 233, .y = 233,
                            .start_x = 233, .start_y = 233,
                            .end_x = 233, .end_y = 233,
                            .duration_ms = 80,
                            .direction = JR_INPUT_DIRECTION_NONE, .flags = 0 };
    if (httpd_query_key_value(query, "x", val, sizeof val) == ESP_OK) {
        ev.x = ev.start_x = ev.end_x = (uint16_t)strtoul(val, NULL, 10);
    }
    if (httpd_query_key_value(query, "y", val, sizeof val) == ESP_OK) {
        ev.y = ev.start_y = ev.end_y = (uint16_t)strtoul(val, NULL, 10);
    }
    int repeats = 1;
    if (strcmp(kind, "long") == 0) {
        ev.kind = JR_INPUT_LONG_PRESS;
        ev.duration_ms = 1300;
    } else if (strcmp(kind, "double") == 0) {
        repeats = 2;
    } else if (strcmp(kind, "swipe") == 0) {
        ev.kind = JR_INPUT_SWIPE;
        ev.duration_ms = 250;
        (void)httpd_query_key_value(query, "dir", dirs, sizeof dirs);
        if (strcmp(dirs, "left") == 0) {
            ev.direction = JR_INPUT_DIRECTION_LEFT;
            ev.start_x = 400; ev.end_x = 60; ev.delta_x = -340;
        } else if (strcmp(dirs, "right") == 0) {
            ev.direction = JR_INPUT_DIRECTION_RIGHT;
            ev.start_x = 60; ev.end_x = 400; ev.delta_x = 340;
        } else if (strcmp(dirs, "up") == 0) {
            ev.direction = JR_INPUT_DIRECTION_UP;
            /* Starts inside the safe radius (168 px from centre): from y=400
             * this stroke began on the rim, where a vertical swipe is a level
             * slide, so "up" raised the brightness cap and never navigated. */
            ev.start_y = 380; ev.end_y = 60; ev.delta_y = -320;
        } else if (strcmp(dirs, "down") == 0) {
            ev.direction = JR_INPUT_DIRECTION_DOWN;
            ev.start_y = 90; ev.end_y = 400; ev.delta_y = 310;
            if (httpd_query_key_value(query, "edge", val, sizeof val)
                    == ESP_OK && val[0] == '1') {
                ev.start_y = 20; ev.delta_y = 380;
                ev.flags = JR_INPUT_FLAG_TOP_EDGE;
            }
        } else {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                "dir=left|right|up|down required for swipe");
            return ESP_OK;
        }
    } else if (strcmp(kind, "tap") != 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "unknown kind");
        return ESP_OK;
    }
    esp_err_t err = ESP_OK;
    for (int i = 0; i < repeats && err == ESP_OK; ++i) {
        err = jr_hal_input_inject(&ev);
        if (repeats > 1 && i == 0) {
            vTaskDelay(pdMS_TO_TICKS(120));   /* inside the 400 ms window */
        }
    }
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            esp_err_to_name(err));
        return ESP_OK;
    }
    ESP_LOGI(TAG, "debug: injected input kind=%s dir=%s", kind, dirs);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true}");
    return ESP_OK;
}

/* GET /api/logs?tail=N — last N bytes of the log ring, chronological, plain
 * text. Reads are chunked with the mux held only per-chunk, so a concurrent
 * writer can at worst garble the OLDEST lines of a snapshot mid-read —
 * acceptable for a diagnostic tail, and it never stalls logging. */
static esp_err_t logs_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) {
        return ESP_OK;
    }
    if (s_logring == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "log ring unavailable");
        return ESP_OK;
    }
    size_t tail = 16384;
    bool have_since = false;
    uint64_t since = 0U;
    char query[96], val[24] = {0};
    const bool have_query =
        httpd_req_get_url_query_str(req, query, sizeof query) == ESP_OK;
    if (have_query &&
        httpd_query_key_value(query, "since", val, sizeof val) == ESP_OK &&
        companion_query_u64(val, &since)) {
        have_since = true;
    } else if (have_query &&
               httpd_query_key_value(query, "tail", val, sizeof val) == ESP_OK) {
        tail = (size_t)strtoul(val, NULL, 10);
    }
    portENTER_CRITICAL(&s_logring_mux);
    size_t len = s_logring_len;
    size_t head = s_logring_head;
    uint64_t total = s_logring_total;
    portEXIT_CRITICAL(&s_logring_mux);

    char cursor_hdr[24];
    char dropped_hdr[24] = {0};
    snprintf(cursor_hdr, sizeof cursor_hdr, "%llu", (unsigned long long)total);
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Jarvis-Log-Cursor", cursor_hdr);

    if (have_since) {
        if (since >= total) {
            return httpd_resp_send(req, "", 0);
        }
        const uint64_t delta = total - since;
        if (delta > (uint64_t)len) {
            const uint64_t dropped = delta - (uint64_t)len;
            snprintf(dropped_hdr, sizeof dropped_hdr, "%llu",
                     (unsigned long long)dropped);
            httpd_resp_set_hdr(req, "X-Jarvis-Log-Dropped", dropped_hdr);
            tail = len;
        } else {
            tail = (size_t)delta;
        }
    } else if (tail > len) {
        tail = len;
    }
    /* oldest byte of the requested window */
    size_t start = (head + LOGRING_CAP - tail) % LOGRING_CAP;
    char chunk[1024];
    size_t sent = 0;
    while (sent < tail) {
        size_t n = tail - sent < sizeof chunk ? tail - sent : sizeof chunk;
        size_t pos = (start + sent) % LOGRING_CAP;
        size_t first = LOGRING_CAP - pos;
        if (first > n) first = n;
        portENTER_CRITICAL(&s_logring_mux);
        memcpy(chunk, s_logring + pos, first);
        if (first < n) memcpy(chunk + first, s_logring, n - first);
        portEXIT_CRITICAL(&s_logring_mux);
        if (httpd_resp_send_chunk(req, chunk, (ssize_t)n) != ESP_OK) {
            return ESP_OK;
        }
        sent += n;
    }
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

/* Sleep retains this same lock from its final admission through the reboot.
 * Publishing active before releasing it makes all subsequent OTA work a
 * sleep veto; no bus, flash or response operation runs inside this section. */
static esp_err_t ota_admit_upload(uint32_t *started_ms,
                                  uint32_t *previous_lease_until_ms,
                                  bool *was_privacy_paused)
{
    if (s_brain_lock == NULL ||
        xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    if (atomic_load(&s_ota_active)) {
        xSemaphoreGive(s_brain_lock);
        return ESP_ERR_INVALID_STATE;
    }
    /* A card or an ask obscures the pinned update warning. Never dismiss
     * live consent to make room, even for an authenticated uploader. */
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    brain_surface_expire_locked(now);
    if (s_brain_surface.active || jr_display_surface_is_active() ||
        jr_display_choices_active()) {
        xSemaphoreGive(s_brain_lock);
        return ESP_ERR_NOT_FINISHED;
    }
    *started_ms = now;
    *previous_lease_until_ms = atomic_load(&s_operator_lease_until_ms);
    *was_privacy_paused = atomic_load(&s_voice_privacy_paused);
    atomic_store(&s_ota_active, true);
    atomic_store(&s_operator_lease_until_ms, *started_ms + 180000U);
    atomic_store(&s_voice_control_request, VOICE_CONTROL_PAUSE);
    xSemaphoreGive(s_brain_lock);
    return ESP_OK;
}

static void ota_admission_error(httpd_req_t *req, esp_err_t admission)
{
    httpd_resp_set_status(req, admission == ESP_ERR_TIMEOUT
        ? "503 Service Unavailable" : "409 Conflict");
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_sendstr(req, admission == ESP_ERR_NOT_FINISHED
        ? "Panel busy. Wait for the current card or question to close, then retry."
        : admission == ESP_ERR_TIMEOUT ? "Update admission unavailable. Retry shortly."
                                      : "An update is already in progress.");
}

static void ota_restore_control_state(bool was_privacy_paused,
                                      uint32_t previous_lease_until_ms)
{
    /* Active stays true until lease restoration is complete. Sleep therefore
     * cannot reserve the lock between clearing active and restoring a lease. */
    if (s_brain_lock == NULL ||
        xSemaphoreTake(s_brain_lock, portMAX_DELAY) != pdTRUE) {
        ESP_LOGW(TAG, "ota: control restoration unavailable; update veto retained");
        return;
    }
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    /* Privacy is fail-closed: never arm if voice was private before OTA or a
     * physical gesture made it private while the upload was running. */
    const bool keep_private =
        was_privacy_paused || atomic_load(&s_voice_privacy_paused);
    atomic_store(&s_voice_control_request,
                 keep_private ? VOICE_CONTROL_PAUSE : VOICE_CONTROL_RESUME);

    /* A physical owner tap clears the OTA lease and must win. Otherwise restore
     * a still-live pre-existing lease rather than inventing a new one. */
    if (atomic_load(&s_operator_lease_until_ms) != 0U) {
        atomic_store(&s_operator_lease_until_ms,
                     (int32_t)(previous_lease_until_ms - now) > 0
                         ? previous_lease_until_ms : 0U);
    }
    atomic_store(&s_ota_active, false);
    xSemaphoreGive(s_brain_lock);
}

bool ota_confirm_running_image_if_healthy(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (running == NULL) {
        return false;
    }
    esp_err_t state_err = esp_ota_get_state_partition(running, &state);
    if (state_err != ESP_OK || state != ESP_OTA_IMG_PENDING_VERIFY) {
        return state_err == ESP_OK;
    }

    static uint32_t observed_flush_errors = UINT32_MAX;
    static uint32_t observed_flush_completions;
    static uint32_t flush_stable_since_ms;
    static uint32_t last_flush_progress_ms;
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (now >= 120000U) {
        ESP_LOGE(TAG, "ota: probation deadline failed; rolling back");
        (void)esp_ota_mark_app_invalid_rollback_and_reboot();
        return false;
    }
    const bool voice_alive = s_voice_task_running &&
        (uint32_t)(now - s_voice_task_heartbeat_ms) < 2000U;
    const bool subsystems_healthy =
        voice_alive && jr_net_is_connected() &&
        atomic_load(&s_tool_diag.worker_ready) &&
        atomic_load(&s_http_ready) && jr_wake_ready();
    if (!subsystems_healthy) {
        flush_stable_since_ms = now;
        return false;
    }

    jr_display_diag_t display = {0};
    if (jr_display_get_diag(&display) != ESP_OK ||
        display.init_state != JR_DISPLAY_INIT_READY ||
        !display.task_running) {
        return false;
    }
    /* Display stability must hold alongside every required subsystem. */
    if (display.flush_completions != observed_flush_completions) {
        observed_flush_completions = display.flush_completions;
        last_flush_progress_ms = now;
    }
    if (display.flush_errors != observed_flush_errors) {
        observed_flush_errors = display.flush_errors;
        flush_stable_since_ms = now;
        return false;
    }
    if (display.actual_fps < display_fps_floor(12U) ||
        last_flush_progress_ms == 0U ||
        (uint32_t)(now - last_flush_progress_ms) > 1000U) {
        flush_stable_since_ms = now;
        return false;
    }
    if ((uint32_t)(now - flush_stable_since_ms) < 10000U) {
        return false;
    }

    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
        uint8_t slot = strcmp(running->label, "ota_0") == 0 ? 0U :
                       strcmp(running->label, "ota_1") == 0 ? 1U : 0xFFU;
        jr_display_ota_set(JR_DISPLAY_OTA_VALID, 100U, slot, 0xFFU, true);
        persist_ota_attempt(-1);
        ESP_LOGI(TAG,
                 "ota: image valid after voice/display stable window");
        return true;
    }
    ESP_LOGE(TAG, "ota: could not mark running image valid: %s",
             esp_err_to_name(err));
    return false;
}

/* POST /api/ota/upload — stream a jarvisrobot_v5.bin into the IDLE app slot
 * over Wi-Fi, set it as boot, reboot. The last cable-flash killer: the live
 * app keeps running (UI may stutter during erase bursts — flash-cache
 * physics — but Wi-Fi, voice state, and the glass survive), and a failed
 * write leaves the RUNNING slot untouched. Control-gated; auto-claims the
 * operator lease so the glass announces itself. */
static esp_err_t ota_upload_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    const size_t len = req->content_len;
    if (len < 256U * 1024U || len > 0x400000U) {
        atomic_store(&s_ota_last_error, ESP_ERR_INVALID_SIZE);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "implausible app image size");
        return ESP_OK;
    }
    atomic_store(&s_ota_preflight_blocked, false);
    const ota_preflight_t preflight = ota_preflight();
    if (!preflight.ok) {
        atomic_store(&s_ota_preflight_blocked, true);
        atomic_store(&s_ota_last_error, ESP_OK);
        jr_display_ota_set(JR_DISPLAY_OTA_BLOCKED, 0U,
                           preflight.active_slot, preflight.target_slot,
                           false);
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "text/plain");
        httpd_resp_sendstr(req, preflight.reason);
        return ESP_OK;
    }
    const esp_partition_t *next = preflight.target;
    uint32_t upload_started_ms = 0U;
    uint32_t previous_lease_until_ms = 0U;
    bool was_privacy_paused = true;
    const esp_err_t admission = ota_admit_upload(
        &upload_started_ms, &previous_lease_until_ms, &was_privacy_paused);
    if (admission != ESP_OK) {
        ota_admission_error(req, admission);
        return ESP_OK;
    }
    const uint32_t upload_deadline_ms = upload_started_ms + 240000U;
    atomic_store(&s_ota_received_bytes, 0U);
    atomic_store(&s_ota_total_bytes, (uint32_t)len);
    atomic_store(&s_ota_last_error, ESP_OK);
    jr_display_ota_set(JR_DISPLAY_OTA_PREFLIGHT, 0U,
                       preflight.active_slot, preflight.target_slot, true);
    ESP_LOGI(TAG, "ota: receiving %u bytes into %s", (unsigned)len,
             next->label);

    esp_ota_handle_t ota = 0;
    esp_err_t err = esp_ota_begin(next, len, &ota);
    if (err != ESP_OK) {
        atomic_store(&s_ota_last_error, err);
        jr_display_ota_set(JR_DISPLAY_OTA_FAILED, 0U, preflight.active_slot,
                           preflight.target_slot, true);
        ota_restore_control_state(was_privacy_paused,
                                  previous_lease_until_ms);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            esp_err_to_name(err));
        ESP_LOGE(TAG, "ota: begin failed: %s", esp_err_to_name(err));
        return ESP_OK;
    }
    const uint8_t active_slot = preflight.active_slot;
    jr_display_ota_set(JR_DISPLAY_OTA_RECEIVING, 0U, active_slot,
                       preflight.target_slot, true);
    uint8_t shown_pct = 0;
    /* Keep the staging buffer internal: esp_ota_write performs flash
     * operations with the cache disabled, so this avoids depending on
     * external-memory cache behavior in the update path. */
    const size_t chunk_size = 4096U;
    char *buf = heap_caps_malloc(chunk_size,
                                 MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t got = 0;
    unsigned recv_timeouts = 0U;
    if (buf == NULL) {
        err = ESP_ERR_NO_MEM;
    }
    while (got < len && err == ESP_OK) {
        uint32_t receive_now = (uint32_t)(esp_timer_get_time() / 1000);
        if ((int32_t)(receive_now - upload_deadline_ms) >= 0) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        int r = httpd_req_recv(req, buf,
                               len - got < chunk_size
                                   ? len - got : chunk_size);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++recv_timeouts < 6U) {
                continue;
            }
            err = ESP_ERR_TIMEOUT;
            break;
        }
        if (r <= 0) {
            err = ESP_FAIL;
            break;
        }
        recv_timeouts = 0U;
        err = esp_ota_write(ota, buf, (size_t)r);
        if (err != ESP_OK) break;
        got += (size_t)r;
        atomic_store(&s_ota_received_bytes, (uint32_t)got);
        const uint8_t pct = (uint8_t)(got * 100U / len);
        if (pct != shown_pct) {
            shown_pct = pct;
            jr_display_ota_set(JR_DISPLAY_OTA_RECEIVING, pct, active_slot, preflight.target_slot, true);
        }
        atomic_store(&s_operator_lease_until_ms,
                     (uint32_t)(esp_timer_get_time() / 1000) + 180000U);
    }
    heap_caps_free(buf);
    if (err == ESP_OK && got == len) {
        jr_display_ota_set(JR_DISPLAY_OTA_VERIFYING, 100U, active_slot,
                           preflight.target_slot, true);
        err = esp_ota_end(ota);
    } else {
        (void)esp_ota_abort(ota);
        err = err == ESP_OK ? ESP_FAIL : err;
    }
    if (err == ESP_OK) {
        esp_app_desc_t app_desc = {0};
        err = esp_ota_get_partition_description(next, &app_desc);
        if (err == ESP_OK &&
            strcmp(app_desc.project_name, "jarvisrobot_v5") != 0) {
            ESP_LOGE(TAG, "ota: refusing project \"%s\"", app_desc.project_name);
            err = ESP_ERR_INVALID_RESPONSE;
        }
    }
    if (err == ESP_OK) {
        err = esp_ota_set_boot_partition(next);
    }
    if (err != ESP_OK) {
        atomic_store(&s_ota_last_error, err);
        jr_display_ota_set(
            JR_DISPLAY_OTA_FAILED,
            len > 0U ? (uint8_t)((got * 100U) / len) : 0U,
            active_slot, strcmp(next->label, "ota_0") == 0 ? 0U : 1U, true);
        ota_restore_control_state(was_privacy_paused,
                                  previous_lease_until_ms);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            esp_err_to_name(err));
        ESP_LOGE(TAG, "ota: failed: %s", esp_err_to_name(err));
        return ESP_OK;
    }
    persist_ota_attempt(strcmp(next->label, "ota_0") == 0 ? 0 : 1);
    ESP_LOGI(TAG, "ota: %u bytes verified into %s — rebooting to swap",
             (unsigned)got, next->label);
    jr_display_ota_set(JR_DISPLAY_OTA_REBOOTING, 100U, active_slot,
                       preflight.target_slot, true);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true,\"rebooting\":true}");
    vTaskDelay(pdMS_TO_TICKS(600));
    esp_restart();
    return ESP_OK;
}

/* POST /api/ota/assets — the art image, whole, into the emote_assets
 * partition. The app image travels over /api/ota/upload and the faces do not
 * ride with it, so a firmware that names a new clip lands on a partition that
 * lacks it (it shows the parent face, see jr_display face_fallback) until this
 * runs. Whole-partition erase, streamed write, reboot to remount. Refused in
 * probation: that reboot would roll the app back. */
static esp_err_t ota_assets_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    if (image_in_probation()) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"app image in probation; try again in a minute\"}");
        return ESP_OK;
    }
    if (atomic_load(&s_ota_active)) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"an update is in flight\"}");
        return ESP_OK;
    }
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "emote_assets");
    if (part == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "no emote_assets partition");
        return ESP_OK;
    }
    const size_t len = req->content_len;
    if (len < 1024U * 1024U || len > part->size) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "art image must be between 1 MiB and the partition size");
        return ESP_OK;
    }
    uint32_t started_ms = 0U;
    uint32_t previous_lease_until_ms = 0U;
    bool was_privacy_paused = true;
    const esp_err_t admission = ota_admit_upload(
        &started_ms, &previous_lease_until_ms, &was_privacy_paused);
    if (admission != ESP_OK) {
        ota_admission_error(req, admission);
        return ESP_OK;
    }
    const uint32_t deadline_ms = started_ms + 420000U;
    atomic_store(&s_ota_received_bytes, 0U);
    atomic_store(&s_ota_total_bytes, (uint32_t)len);
    jr_display_ota_set(JR_DISPLAY_OTA_PREFLIGHT, 0U, 0xFFu, 0xFFu, true);
    uint8_t shown_pct = 0;
    ESP_LOGI(TAG, "art: receiving %u bytes into %s (%u bytes)", (unsigned)len,
             part->label, (unsigned)part->size);

    esp_err_t err = esp_partition_erase_range(part, 0, part->size);
    const size_t chunk_size = 4096U;
    char *buf = err == ESP_OK
        ? heap_caps_malloc(chunk_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
        : NULL;
    if (err == ESP_OK && buf == NULL) {
        err = ESP_ERR_NO_MEM;
    }
    size_t got = 0;
    unsigned recv_timeouts = 0U;
    while (got < len && err == ESP_OK) {
        const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        if ((int32_t)(now_ms - deadline_ms) >= 0) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        int r = httpd_req_recv(req, buf,
                               len - got < chunk_size ? len - got : chunk_size);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++recv_timeouts < 6U) {
                continue;
            }
            err = ESP_ERR_TIMEOUT;
            break;
        }
        if (r <= 0) {
            err = ESP_FAIL;
            break;
        }
        recv_timeouts = 0U;
        err = esp_partition_write(part, got, buf, (size_t)r);
        if (err != ESP_OK) break;
        got += (size_t)r;
        atomic_store(&s_ota_received_bytes, (uint32_t)got);
        const uint8_t pct = (uint8_t)(got * 100U / len);
        if (pct != shown_pct) {
            shown_pct = pct;
            jr_display_ota_set(JR_DISPLAY_OTA_RECEIVING, pct, 0xFFu, 0xFFu, true);
        }
        atomic_store(&s_operator_lease_until_ms, now_ms + 180000U);
    }
    heap_caps_free(buf);
    if (err == ESP_OK && got != len) {
        err = ESP_FAIL;
    }
    atomic_store(&s_ota_last_error, err);
    if (err != ESP_OK) {
        jr_display_ota_set(JR_DISPLAY_OTA_FAILED, shown_pct, 0xFFu, 0xFFu, true);
        ota_restore_control_state(was_privacy_paused, previous_lease_until_ms);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            esp_err_to_name(err));
        ESP_LOGE(TAG, "art: failed after %u bytes: %s", (unsigned)got,
                 esp_err_to_name(err));
        return ESP_OK;
    }
    ESP_LOGI(TAG, "art: %u bytes written into %s — rebooting to remount",
             (unsigned)got, part->label);
    jr_display_ota_set(JR_DISPLAY_OTA_REBOOTING, 100U, 0xFFu, 0xFFu, true);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true,\"rebooting\":true}");
    vTaskDelay(pdMS_TO_TICKS(600));
    esp_restart();
    return ESP_OK;
}

static bool companion_request_lease_id(httpd_req_t *req, bool required,
                                       uint32_t *out_lease_id)
{
    static const char *lease_header = "X-JarvisNano-Lease";
    char lease_text[16] = {0};
    uint64_t parsed_lease = 0U;
    const size_t lease_length =
        httpd_req_get_hdr_value_len(req, lease_header);
    if (lease_length == 0U && !required) {
        *out_lease_id = 0U;
        return true;
    }
    if (lease_length == 0U || lease_length >= sizeof lease_text ||
        httpd_req_get_hdr_value_str(req, lease_header, lease_text,
                                    sizeof lease_text) != ESP_OK ||
        !companion_query_u64(lease_text, &parsed_lease) ||
        parsed_lease == 0U || parsed_lease > UINT32_MAX) {
        secure_zero(lease_text, sizeof lease_text);
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"companion lease identifier rejected\"}");
        return false;
    }
    secure_zero(lease_text, sizeof lease_text);
    *out_lease_id = (uint32_t)parsed_lease;
    return true;
}

static bool companion_require_live_lease(httpd_req_t *req, bool microphone,
                                         uint32_t *out_lease_id)
{
    if (!pairing_token_required(req)) {
        return false;
    }
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (!zerochat_operator_active(now)) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"ZeroChat does not own a live lease\"}");
        return false;
    }
    uint32_t request_lease_id = 0U;
    if (!companion_request_lease_id(req, true, &request_lease_id) ||
        request_lease_id != atomic_load(&s_companion_audio_lease_id)) {
        if (request_lease_id != 0U) {
            httpd_resp_set_status(req, "409 Conflict");
            httpd_resp_set_type(req, "application/json");
            httpd_resp_sendstr(req,
                "{\"ok\":false,\"error\":\"companion lease identifier rejected\"}");
        }
        return false;
    }
    if (out_lease_id != NULL) {
        *out_lease_id = request_lease_id;
    }
    if (microphone &&
        (atomic_load(&s_voice_privacy_paused) || s_flip_muted)) {
        httpd_resp_set_status(req, "423 Locked");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"physical microphone privacy is active\"}");
        return false;
    }
    return true;
}

static bool companion_query_u64(const char *value, uint64_t *out)
{
    if (value == NULL || value[0] == '\0' || out == NULL) {
        return false;
    }
    uint64_t parsed = 0U;
    for (const unsigned char *cursor = (const unsigned char *)value;
         *cursor != '\0'; ++cursor) {
        if (!isdigit(*cursor)) {
            return false;
        }
        const uint64_t digit = (uint64_t)(*cursor - (unsigned char)'0');
        if (parsed > (UINT64_MAX - digit) / 10U) {
            return false;
        }
        parsed = parsed * 10U + digit;
    }
    *out = parsed;
    return true;
}

static void companion_audio_window_headers(
    httpd_req_t *req, const jr_audio_tap_window_t *window)
{
    char rate[16];
    char oldest[24];
    char start[24];
    char end[24];
    snprintf(rate, sizeof rate, "%u", (unsigned)window->sample_rate);
    snprintf(oldest, sizeof oldest, "%llu",
             (unsigned long long)window->oldest_sample);
    snprintf(start, sizeof start, "%llu",
             (unsigned long long)window->start_sample);
    snprintf(end, sizeof end, "%llu",
             (unsigned long long)window->end_sample);
    httpd_resp_set_hdr(req, "X-Jarvis-Audio-Rate", rate);
    httpd_resp_set_hdr(req, "X-Jarvis-Audio-Oldest", oldest);
    httpd_resp_set_hdr(req, "X-Jarvis-Audio-Start", start);
    httpd_resp_set_hdr(req, "X-Jarvis-Audio-End", end);
    httpd_resp_set_hdr(req, "X-Jarvis-Audio-Dropped",
                       window->dropped ? "1" : "0");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
}

static bool companion_microphone_privacy_rejected(httpd_req_t *req)
{
    jr_audio_power_stats_t power;
    jr_audio_power_stats(&power);
    if (jr_audio_microphone_export_allowed(
            atomic_load(&s_voice_privacy_paused), s_flip_muted,
            power.microphone_enabled)) {
        return false;
    }
    httpd_resp_set_status(req, "423 Locked");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req,
        "{\"ok\":false,\"error\":\"physical microphone privacy is active\"}");
    return true;
}

/* GET /api/companion/audio/in — bounded cursor reads from the sole clean-mic
 * tap. The absolute cursor makes ring overrun observable instead of silently
 * stitching unrelated audio together. */
static esp_err_t companion_audio_in_handler(httpd_req_t *req)
{
    uint32_t request_lease_id = 0U;
    if (!companion_require_live_lease(req, true, &request_lease_id)) {
        return ESP_OK;
    }

    char query[96] = {0};
    char after_text[24] = {0};
    char max_text[16] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof query) != ESP_OK ||
        httpd_query_key_value(query, "after", after_text,
                              sizeof after_text) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "missing after cursor");
        return ESP_OK;
    }
    bool latest = strcmp(after_text, "latest") == 0;
    uint64_t after = 0U;
    if (!latest && !companion_query_u64(after_text, &after)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "after must be latest or an absolute cursor");
        return ESP_OK;
    }

    size_t max_samples = COMPANION_INPUT_MAX_SAMPLES;
    if (httpd_query_key_value(query, "max_samples", max_text,
                              sizeof max_text) == ESP_OK) {
        uint64_t parsed = 0U;
        if (!companion_query_u64(max_text, &parsed) ||
            parsed < COMPANION_INPUT_MIN_SAMPLES ||
            parsed > COMPANION_INPUT_MAX_SAMPLES) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                "max_samples must be 512..8192");
            return ESP_OK;
        }
        max_samples = (size_t)parsed;
    }

    int16_t *pcm = latest ? NULL :
        heap_caps_malloc(max_samples * sizeof(int16_t),
                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!latest && pcm == NULL) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "audio window unavailable");
        return ESP_OK;
    }
    jr_audio_tap_window_t window = {0};
    esp_err_t err = jr_audio_diag_copy_since(
        JR_AUDIO_TAP_MIC_CLEAN, after, latest, pcm,
        latest ? 0U : max_samples, &window);
    if (companion_microphone_privacy_rejected(req)) {
        heap_caps_free(pcm);
        return ESP_OK;
    }
    if (err != ESP_OK) {
        heap_caps_free(pcm);
        httpd_resp_set_status(req,
            err == ESP_ERR_INVALID_ARG ? "409 Conflict"
                                       : "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, err == ESP_ERR_INVALID_ARG
            ? "{\"ok\":false,\"error\":\"audio cursor is ahead of producer\"}"
            : "{\"ok\":false,\"error\":\"microphone audio unavailable\"}");
        return ESP_OK;
    }
    const uint32_t response_now =
        (uint32_t)(esp_timer_get_time() / 1000);
    if (!zerochat_operator_active(response_now) ||
        atomic_load(&s_companion_audio_lease_id) != request_lease_id) {
        heap_caps_free(pcm);
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"companion lease ended during capture\"}");
        return ESP_OK;
    }

    if (!jr_audio_playback_pending()) {
        jr_audio_set_speaking(false);
    }
    companion_audio_window_headers(req, &window);
    if (window.copied_samples == 0U) {
        heap_caps_free(pcm);
        if (companion_microphone_privacy_rejected(req)) return ESP_OK;
        httpd_resp_set_status(req, "204 No Content");
        return httpd_resp_send(req, NULL, 0);
    }
    httpd_resp_set_type(req, "application/octet-stream");
    if (companion_microphone_privacy_rejected(req)) {
        heap_caps_free(pcm);
        return ESP_OK;
    }
    err = httpd_resp_send(req, (const char *)pcm,
                          window.copied_samples * sizeof(int16_t));
    heap_caps_free(pcm);
    return err;
}

static uint32_t companion_audio_next_seq(uint32_t seq)
{
    return seq == UINT32_MAX ? 1U : seq + 1U;
}

static esp_err_t companion_audio_receipt(httpd_req_t *req, uint32_t seq,
                                         uint32_t accepted, bool end)
{
    char body[160];
    const uint32_t next = companion_audio_next_seq(seq);
    int n = snprintf(body, sizeof body,
        "{\"ok\":true,\"accepted_samples\":%u,\"next_seq\":%u,"
        "\"end\":%s,\"playback_pending\":%s}",
        (unsigned)accepted, (unsigned)next, end ? "true" : "false",
        jr_audio_playback_pending() ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, n);
}

/* POST /api/companion/audio/out — one bounded, receipt-bearing PCM chunk.
 * Duplicate delivery of the immediately previous sequence is idempotent, so a
 * lost HTTP response cannot make a retry play twice. */
static esp_err_t companion_audio_out_handler(httpd_req_t *req)
{
    uint32_t request_lease_id = 0U;
    if (!companion_require_live_lease(req, false, &request_lease_id) ||
        !control_intent_required(req)) {
        return ESP_OK;
    }
    char query[80] = {0};
    char seq_text[16] = {0};
    char end_text[8] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof query) != ESP_OK ||
        httpd_query_key_value(query, "seq", seq_text,
                              sizeof seq_text) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing seq");
        return ESP_OK;
    }
    uint64_t parsed_seq = 0U;
    if (!companion_query_u64(seq_text, &parsed_seq) ||
        parsed_seq == 0U || parsed_seq > UINT32_MAX) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "seq must be 1..4294967295");
        return ESP_OK;
    }
    const uint32_t seq = (uint32_t)parsed_seq;
    bool end = false;
    if (httpd_query_key_value(query, "end", end_text,
                              sizeof end_text) == ESP_OK) {
        if (strcmp(end_text, "1") == 0) {
            end = true;
        } else if (strcmp(end_text, "0") != 0) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                "end must be 0 or 1");
            return ESP_OK;
        }
    }
    const size_t bytes = req->content_len;
    if (bytes > COMPANION_OUTPUT_MAX_BYTES || (bytes & 1U) != 0U ||
        (bytes == 0U && !end)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "body must be even PCM16 bytes <=16384; empty only with end=1");
        return ESP_OK;
    }

    uint8_t *body = bytes > 0U
        ? heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
        : NULL;
    if (bytes > 0U && body == NULL) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "speaker buffer unavailable");
        return ESP_OK;
    }
    size_t received = 0U;
    unsigned timeouts = 0U;
    bool receive_failed = false;
    const uint32_t receive_deadline =
        (uint32_t)(esp_timer_get_time() / 1000) + 12000U;
    while (received < bytes) {
        const uint32_t receive_now =
            (uint32_t)(esp_timer_get_time() / 1000);
        if ((int32_t)(receive_now - receive_deadline) >= 0) {
            receive_failed = true;
            break;
        }
        int r = httpd_req_recv(req, (char *)body + received, bytes - received);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 4U) {
            continue;
        }
        if (r <= 0) {
            receive_failed = true;
            break;
        }
        timeouts = 0U;
        received += (size_t)r;
    }
    if (receive_failed ||
        (int32_t)((uint32_t)(esp_timer_get_time() / 1000) -
                  receive_deadline) >= 0) {
        heap_caps_free(body);
        httpd_resp_set_status(req, "408 Request Timeout");
        httpd_resp_sendstr(req, "incomplete audio chunk");
        return ESP_OK;
    }

    if (s_brain_lock == NULL ||
        xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        heap_caps_free(body);
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "operator mode unavailable");
        return ESP_OK;
    }
    const uint32_t commit_now =
        (uint32_t)(esp_timer_get_time() / 1000);
    if (!zerochat_operator_active(commit_now) ||
        atomic_load(&s_companion_audio_lease_id) != request_lease_id) {
        xSemaphoreGive(s_brain_lock);
        heap_caps_free(body);
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"companion lease ended during upload\"}");
        return ESP_OK;
    }

    const uint32_t expected = atomic_load(&s_companion_audio_expected_seq);
    const uint32_t last = atomic_load(&s_companion_audio_last_seq);
    if (last != 0U && seq == last &&
        expected == companion_audio_next_seq(last)) {
        const uint32_t accepted =
            atomic_load(&s_companion_audio_last_accepted);
        const bool last_end = atomic_load(&s_companion_audio_last_end);
        xSemaphoreGive(s_brain_lock);
        heap_caps_free(body);
        return companion_audio_receipt(req, seq, accepted, last_end);
    }
    if (seq != expected) {
        xSemaphoreGive(s_brain_lock);
        heap_caps_free(body);
        char error[112];
        int n = snprintf(error, sizeof error,
            "{\"ok\":false,\"error\":\"audio sequence mismatch\","
            "\"expected_seq\":%u}", (unsigned)expected);
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req, error, n);
        return ESP_OK;
    }

    int accepted = 0;
    if (bytes > 0U) {
        jr_audio_set_speaking(true);
        jr_audio_dac_unmute();
        accepted = jr_audio_sink_write(&s_app.spk, (const int16_t *)body,
                                       bytes / sizeof(int16_t));
    }
    heap_caps_free(body);
    if (accepted < 0) {
        xSemaphoreGive(s_brain_lock);
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"speaker rejected audio\"}");
        return ESP_OK;
    }

    atomic_store(&s_companion_audio_last_seq, seq);
    atomic_store(&s_companion_audio_last_accepted, (uint32_t)accepted);
    atomic_store(&s_companion_audio_last_end, end);
    atomic_store(&s_companion_audio_expected_seq,
                 companion_audio_next_seq(seq));
    xSemaphoreGive(s_brain_lock);
    return companion_audio_receipt(req, seq, (uint32_t)accepted, end);
}

/* POST /api/operator/lease?ttl=seconds&mode=codex|zerochat — claim/renew;
 * ?release=1 hands the current owner back. ZeroChat always requires a real
 * pairing token even while development diagnostics are open. */
static esp_err_t operator_lease_handler(httpd_req_t *req)
{
    char query[96] = {0};
    char val[16] = {0};
    const bool have_query =
        httpd_req_get_url_query_str(req, query, sizeof query) == ESP_OK;
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    const bool release = have_query &&
        httpd_query_key_value(query, "release", val, sizeof val) == ESP_OK &&
        val[0] == '1';

    operator_mode_owner_t requested_owner = OPERATOR_OWNER_CODEX;
    memset(val, 0, sizeof val);
    if (have_query &&
        httpd_query_key_value(query, "mode", val, sizeof val) == ESP_OK) {
        if (strcmp(val, "zerochat") == 0) {
            requested_owner = OPERATOR_OWNER_ZEROCHAT;
        } else if (strcmp(val, "codex") != 0) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                "mode must be codex or zerochat");
            return ESP_OK;
        }
    }
    if (!pairing_token_required(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    uint32_t request_lease_id = 0U;
    const bool zerochat_live =
        requested_owner == OPERATOR_OWNER_ZEROCHAT &&
        zerochat_operator_active(now);
    if (requested_owner == OPERATOR_OWNER_ZEROCHAT &&
        !companion_request_lease_id(req, release || zerochat_live,
                                    &request_lease_id)) {
        return ESP_OK;
    }



    if (release) {
        httpd_resp_set_type(req, "application/json");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        if (!operator_mode_active(now)) {
            if (atomic_load(&s_operator_mode_owner) != OPERATOR_OWNER_NONE) {
                (void)operator_mode_release(now, "expired", false, true,
                                            OPERATOR_OWNER_NONE, 0U);
            }
            httpd_resp_sendstr(req,
                "{\"ok\":true,\"leased\":false,\"already_released\":true,\"mode\":\"normal\"}");
            return ESP_OK;
        }
        const bool released = operator_mode_release(
            now, "remote", false, false, requested_owner, request_lease_id);
        if (!released) {
            if (!operator_mode_active(now)) {
                httpd_resp_sendstr(req,
                    "{\"ok\":true,\"leased\":false,\"already_released\":true,\"mode\":\"normal\"}");
            } else {
                httpd_resp_set_status(req, "409 Conflict");
                httpd_resp_sendstr(req,
                    "{\"ok\":false,\"error\":\"lease mode does not own the operator\"}");
            }
        } else {
            httpd_resp_sendstr(req, "{\"ok\":true,\"leased\":false,\"mode\":\"normal\"}");
        }
        return ESP_OK;
    }

    uint32_t ttl_s = 300U;
    memset(val, 0, sizeof val);
    if (have_query &&
        httpd_query_key_value(query, "ttl", val, sizeof val) == ESP_OK) {
        ttl_s = (uint32_t)strtoul(val, NULL, 10);
    }
    if (ttl_s < 10U) ttl_s = 10U;
    if (ttl_s > 900U) ttl_s = 900U;
    if (s_brain_lock == NULL ||
        xSemaphoreTake(s_brain_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "operator mode unavailable");
        return ESP_OK;
    }

    const bool renewing = operator_mode_active(now);
    const operator_mode_owner_t owner =
        (operator_mode_owner_t)atomic_load(&s_operator_mode_owner);
    if (renewing && owner != requested_owner) {
        xSemaphoreGive(s_brain_lock);
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"another operator owns the live lease\"}");
        return ESP_OK;
    }
    if (renewing && requested_owner == OPERATOR_OWNER_ZEROCHAT &&
        (request_lease_id == 0U ||
         request_lease_id != atomic_load(&s_companion_audio_lease_id))) {
        xSemaphoreGive(s_brain_lock);
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"companion lease identifier rejected\"}");
        return ESP_OK;
    }
    if (!renewing && requested_owner == OPERATOR_OWNER_ZEROCHAT &&
        request_lease_id != 0U) {
        xSemaphoreGive(s_brain_lock);
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"companion lease is no longer active\"}");
        return ESP_OK;
    }
    if (!renewing) {
        atomic_store(&s_operator_mode_entered_ms, now);
        if (requested_owner == OPERATOR_OWNER_ZEROCHAT) {
            atomic_store(&s_companion_audio_expected_seq, 1U);
            atomic_store(&s_companion_audio_last_seq, 0U);
            atomic_store(&s_companion_audio_last_accepted, 0U);
            atomic_store(&s_companion_audio_last_end, false);
            uint32_t lease_id = 0U;
            while (lease_id == 0U) {
                lease_id = esp_random();
            }
            atomic_store(&s_companion_audio_lease_id, lease_id);
        }
    }
    atomic_store(&s_operator_mode_owner, requested_owner);
    atomic_store(&s_operator_lease_until_ms, now + ttl_s * 1000U);
    atomic_store(&s_voice_control_request, VOICE_CONTROL_PAUSE);
    jr_display_caption_set(requested_owner == OPERATOR_OWNER_ZEROCHAT
        ? "ZEROCHAT MODE - DOUBLE TAP TO EXIT"
        : "CODEX MODE - DOUBLE TAP TO EXIT");
    atomic_store(&s_operator_mode_active, true); /* publish complete state last */
    xSemaphoreGive(s_brain_lock);

    const char *mode = operator_owner_name(requested_owner);
    ESP_LOGI(TAG, "operator: %s mode %s for %u s", mode,
             renewing ? "renewed" : "claimed", (unsigned)ttl_s);
    char body[128];
    int n = requested_owner == OPERATOR_OWNER_ZEROCHAT
        ? snprintf(body, sizeof body,
                   "{\"ok\":true,\"leased\":true,\"mode\":\"%s\","
                   "\"ttl_s\":%u,\"lease_id\":%u}",
                   mode, (unsigned)ttl_s,
                   (unsigned)atomic_load(&s_companion_audio_lease_id))
        : snprintf(body, sizeof body,
                   "{\"ok\":true,\"leased\":true,\"mode\":\"%s\",\"ttl_s\":%u}",
                   mode, (unsigned)ttl_s);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

static esp_err_t operator_status_handler(httpd_req_t *req)
{
    http_note_activity();
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    const uint32_t until = atomic_load(&s_operator_lease_until_ms);
    const bool active = operator_mode_active(now);
    const uint32_t ttl_ms = active && (int32_t)(until - now) > 0
        ? until - now : 0U;
    const operator_mode_owner_t owner = active
        ? (operator_mode_owner_t)atomic_load(&s_operator_mode_owner)
        : OPERATOR_OWNER_NONE;
    char body[96];
    int n = snprintf(body, sizeof body,
                     "{\"active\":%s,\"mode\":\"%s\",\"ttl_ms\":%u}",
                     active ? "true" : "false", operator_owner_name(owner),
                     (unsigned)ttl_ms);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

static esp_err_t display_test_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req) || !control_intent_required(req)) {
        return ESP_OK;
    }
    char query[96];
    char name[24] = {0};
    if (httpd_req_get_url_query_str(req, query, sizeof query) != ESP_OK ||
        httpd_query_key_value(query, "pattern", name, sizeof name) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                           "missing ?pattern=off|bars|grid|white|red|green|blue");
        return ESP_OK;
    }
    jr_display_test_pattern_t pattern;
    if (!display_pattern_parse(name, &pattern)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "unknown pattern");
        return ESP_OK;
    }
    esp_err_t err = jr_display_set_test_pattern(pattern);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            esp_err_to_name(err));
        return ESP_OK;
    }
    char body[96];
    int n = snprintf(body, sizeof body,
                     "{\"ok\":true,\"pattern\":\"%s\"}",
                     display_pattern_name(pattern));
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

static esp_err_t display_snapshot_info_handler(httpd_req_t *req)
{
    http_note_activity();
    jr_display_snapshot_info_t info;
    esp_err_t err = jr_display_snapshot_get_info(&info);
    if (err != ESP_OK) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        char body[128];
        int n = snprintf(body, sizeof body,
                         "{\"available\":false,\"error\":\"%s\"}",
                         esp_err_to_name(err));
        httpd_resp_send(req, body, n);
        return ESP_OK;
    }
    uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    bool fresh = info.valid &&
        (uint32_t)(now_ms - (uint32_t)info.last_flush_ms) <= 1000U;
    char body[384];
    int n = snprintf(body, sizeof body,
        "{\"available\":true,\"capture_source\":\"panel_submission_mirror\","
        "\"panel_readback\":false,\"width\":%u,\"height\":%u,"
        "\"bytes\":%u,\"frame_id\":%llu,\"last_flush_ms\":%llu,"
        "\"valid\":%s,\"mirror_fresh\":%s,\"test_pattern\":\"%s\"}",
        (unsigned)info.width, (unsigned)info.height, (unsigned)info.bytes,
        (unsigned long long)info.frame_id,
        (unsigned long long)info.last_flush_ms,
        info.valid ? "true" : "false", fresh ? "true" : "false",
        display_pattern_name(info.test_pattern));
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, body, n);
    return ESP_OK;
}

static void panel_rgb565_to_rgb888(uint16_t panel_px, uint8_t out[3])
{
    uint16_t px = __builtin_bswap16(panel_px);
    uint8_t r = (uint8_t)((px >> 11) & 0x1fU);
    uint8_t g = (uint8_t)((px >> 5) & 0x3fU);
    uint8_t b = (uint8_t)(px & 0x1fU);
    out[0] = (uint8_t)((r << 3) | (r >> 2));
    out[1] = (uint8_t)((g << 2) | (g >> 4));
    out[2] = (uint8_t)((b << 3) | (b >> 2));
}

/* The panel geometry is fixed. Asking the renderer for metadata first
 * would force a second full refresh before either image could be served. */
static uint16_t *display_snapshot_frame(jr_display_snapshot_info_t *info)
{
    size_t bytes = jr_display_snapshot_size();
    uint16_t *frame = bytes
        ? heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
        : NULL;
    if (frame && jr_display_snapshot_copy_rgb565(frame, bytes, info) != ESP_OK) {
        heap_caps_free(frame);
        return NULL;
    }
    return frame;
}

static esp_err_t display_snapshot_ppm_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) {
        return ESP_OK;
    }
    enum { PPM_BATCH_ROWS = 8 };
    jr_display_snapshot_info_t info;
    esp_err_t err = ESP_OK;
    uint16_t *frame = display_snapshot_frame(&info);
    if (frame == NULL) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "display mirror not ready");
        return ESP_OK;
    }

    size_t pixels = (size_t)info.width * (size_t)info.height;
    size_t lit = 0;
    uint32_t checksum = 2166136261U;
    for (size_t i = 0; i < pixels; ++i) {
        uint16_t native = __builtin_bswap16(frame[i]);
        if (native != 0U) {
            lit++;
        }
        checksum = (checksum ^ (uint8_t)frame[i]) * 16777619U;
        checksum = (checksum ^ (uint8_t)(frame[i] >> 8)) * 16777619U;
    }

    char header[64];
    int header_len = snprintf(header, sizeof header, "P6\n%u %u\n255\n",
                              (unsigned)info.width, (unsigned)info.height);
    size_t rgb_row_bytes = (size_t)info.width * 3U;
    size_t rgb_batch_bytes = rgb_row_bytes * PPM_BATCH_ROWS;
    uint8_t *rgb_rows = heap_caps_malloc(
        rgb_batch_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (rgb_rows == NULL) {
        rgb_rows = heap_caps_malloc(
            rgb_batch_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (rgb_rows == NULL) {
        heap_caps_free(frame);
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "display conversion buffer unavailable");
        return ESP_OK;
    }
    char frame_value[32];
    char lit_value[32];
    char checksum_value[32];
    char width_value[16];
    char height_value[16];
    snprintf(frame_value, sizeof frame_value, "%llu",
             (unsigned long long)info.frame_id);
    snprintf(lit_value, sizeof lit_value, "%u", (unsigned)lit);
    snprintf(checksum_value, sizeof checksum_value, "%08x",
             (unsigned)checksum);
    snprintf(width_value, sizeof width_value, "%u", (unsigned)info.width);
    snprintf(height_value, sizeof height_value, "%u", (unsigned)info.height);
    httpd_resp_set_type(req, "image/x-portable-pixmap");
    err = httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (err == ESP_OK) err = httpd_resp_set_hdr(req,
        "X-Jarvis-Display-Source", "panel_submission_mirror");
    if (err == ESP_OK) err = httpd_resp_set_hdr(req,
        "X-Jarvis-Display-Owner", "jr_display");
    if (err == ESP_OK) err = httpd_resp_set_hdr(req,
        "X-Jarvis-Panel-Readback", "false");
    if (err == ESP_OK) err = httpd_resp_set_hdr(req,
        "X-Jarvis-Display-Fresh", "true");
    if (err == ESP_OK) err = httpd_resp_set_hdr(req,
        "X-Jarvis-Display-Frame", frame_value);
    if (err == ESP_OK) err = httpd_resp_set_hdr(req,
        "X-Jarvis-Display-Width", width_value);
    if (err == ESP_OK) err = httpd_resp_set_hdr(req,
        "X-Jarvis-Display-Height", height_value);
    if (err == ESP_OK) err = httpd_resp_set_hdr(req,
        "X-Jarvis-Lit-Pixels", lit_value);
    if (err == ESP_OK) err = httpd_resp_set_hdr(req,
        "X-Jarvis-Frame-Checksum", checksum_value);
    if (err != ESP_OK) {
        heap_caps_free(rgb_rows);
        heap_caps_free(frame);
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "display metadata unavailable");
        return ESP_OK;
    }

    err = httpd_resp_send_chunk(req, header, header_len);
    for (uint16_t y = 0; y < info.height && err == ESP_OK;
         y = (uint16_t)(y + PPM_BATCH_ROWS)) {
        uint16_t rows = (uint16_t)(info.height - y);
        if (rows > PPM_BATCH_ROWS) {
            rows = PPM_BATCH_ROWS;
        }
        for (uint16_t batch_y = 0; batch_y < rows; ++batch_y) {
            const uint16_t *src = frame +
                (size_t)(y + batch_y) * info.width;
            uint8_t *dst = rgb_rows + (size_t)batch_y * rgb_row_bytes;
            for (uint16_t x = 0; x < info.width; ++x) {
                panel_rgb565_to_rgb888(src[x], dst + (size_t)x * 3U);
            }
        }
        err = httpd_resp_send_chunk(req, (const char *)rgb_rows,
                                    (ssize_t)((size_t)rows * rgb_row_bytes));
    }
    heap_caps_free(rgb_rows);
    heap_caps_free(frame);
    if (err != ESP_OK) {
        httpd_resp_send_chunk(req, NULL, 0);
        return err;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

/* Native RGB565 mirror for the cockpit and CLI. The snapshot buffer already
 * contains the exact bytes submitted to the panel; sending it once avoids the
 * 50% PPM expansion and conversion/network churn on-device. On this
 * little-endian S3 with panel byte swap enabled, the byte stream is native
 * RGB565 in big-endian order (high byte, low byte). */
/* rle1 preserves the native byte order. The low seven bits are count-1.
 * A high bit repeats one pixel, otherwise the packet holds literal pixels.
 * Stop a literal before three identical pixels. No second full-frame buffer
 * or extra work for clients requesting the original raw format. */
static esp_err_t display_send_rle1(httpd_req_t *req, const uint16_t *src,
                                   size_t count, uint8_t *buf, size_t capacity)
{
    const size_t max_packet = 1U + 128U * sizeof *src;
    if (capacity < max_packet) return ESP_ERR_INVALID_SIZE;
    size_t used = 0;
    while (count) {
        if (capacity - used < max_packet) {
            esp_err_t err = httpd_resp_send_chunk(req, (const char *)buf, used);
            if (err != ESP_OK) return err;
            used = 0;
        }
        size_t limit = count < 128 ? count : 128;
        size_t n = 1;
        while (n < limit && src[n] == src[0]) ++n;
        bool repeat = n >= 3;
        if (!repeat) {
            while (n < limit) {
                if (n + 2 < count && src[n] == src[n + 1] && src[n] == src[n + 2]) break;
                ++n;
            }
        }
        buf[used++] = (uint8_t)((repeat ? 0x80 : 0) | (n - 1));
        size_t bytes = (repeat ? 1 : n) * sizeof *src;
        memcpy(buf + used, src, bytes);
        used += bytes;
        src += n;
        count -= n;
    }
    if (used) {
        esp_err_t err = httpd_resp_send_chunk(req, (const char *)buf, used);
        if (err != ESP_OK) return err;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t display_snapshot_rgb565_handler(httpd_req_t *req)
{
    if (!agent_require_auth(req)) {
        return ESP_OK;
    }
    jr_display_snapshot_info_t info;
    esp_err_t err = ESP_OK;
    uint16_t *frame = display_snapshot_frame(&info);
    if (frame == NULL) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "display mirror not ready");
        return ESP_OK;
    }

    char frame_value[32];
    char width_value[16];
    char height_value[16];
    snprintf(frame_value, sizeof frame_value, "%llu",
             (unsigned long long)info.frame_id);
    snprintf(width_value, sizeof width_value, "%u", (unsigned)info.width);
    snprintf(height_value, sizeof height_value, "%u", (unsigned)info.height);
    httpd_resp_set_type(req, "application/octet-stream");
    err = httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (err == ESP_OK) err = httpd_resp_set_hdr(req,
        "X-Jarvis-Display-Source", "panel_submission_mirror");
    if (err == ESP_OK) err = httpd_resp_set_hdr(req,
        "X-Jarvis-Display-Owner", "jr_display");
    if (err == ESP_OK) err = httpd_resp_set_hdr(req,
        "X-Jarvis-Panel-Readback", "false");
    if (err == ESP_OK) err = httpd_resp_set_hdr(req,
        "X-Jarvis-Display-Fresh", "true");
    if (err == ESP_OK) err = httpd_resp_set_hdr(req,
        "X-Jarvis-RGB565-Order", "big-endian-native");
    if (err == ESP_OK) err = httpd_resp_set_hdr(req,
        "X-Jarvis-Display-Frame", frame_value);
    if (err == ESP_OK) err = httpd_resp_set_hdr(req,
        "X-Jarvis-Display-Width", width_value);
    if (err == ESP_OK) err = httpd_resp_set_hdr(req,
        "X-Jarvis-Display-Height", height_value);
    if (err != ESP_OK) {
        heap_caps_free(frame);
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "display metadata unavailable");
        return ESP_OK;
    }
    enum { PACK_BUFFER_BYTES = 8192 };
    char query[32], value[4];
    const bool pack =
        httpd_req_get_url_query_str(req, query, sizeof query) == ESP_OK &&
        httpd_query_key_value(query, "rle", value, sizeof value) == ESP_OK &&
        strcmp(value, "1") == 0;
    uint8_t *scratch = pack
        ? heap_caps_malloc(PACK_BUFFER_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
        : NULL;
    if (scratch) {
        err = httpd_resp_set_hdr(req, "X-Jarvis-RGB565-Packing", "rle1");
        if (err == ESP_OK) {
            err = display_send_rle1(req, frame, info.bytes / sizeof *frame,
                                    scratch, PACK_BUFFER_BYTES);
        }
        heap_caps_free(scratch);
    } else {
        err = httpd_resp_send(req, (const char *)frame, (ssize_t)info.bytes);
    }
    heap_caps_free(frame);
    return err;
}

/* Handler slots the server allocates (4 B each, internal RAM). The table
 * below is checked against it at compile time. */
/* Request only a radio switch. Passkey entry and recording remain physical. */
static esp_err_t phone_mode_handler(httpd_req_t *req)
{
    if (!pairing_token_required(req) || !control_intent_required(req)) return ESP_OK;
    httpd_resp_set_type(req, "application/json");
    if (!phone_request()) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"mute and finish updates first\"}");
    }
    httpd_resp_set_status(req, "202 Accepted");
    return httpd_resp_sendstr(req, "{\"ok\":true,\"queued\":true}");
}

static esp_err_t security_demo_handler(httpd_req_t *req)
{
    if (!pairing_token_required(req) || !control_intent_required(req)) return ESP_OK;
    httpd_resp_set_type(req, "application/json");
    if (!security_demo_request()) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"finish active tasks and updates first\"}");
    }
    httpd_resp_set_status(req, "202 Accepted");
    return httpd_resp_sendstr(req, "{\"ok\":true,\"queued\":true}");
}

#define JR_HTTP_ROUTE_SLOTS 74

void start_diag_http(void)
{
    httpd_handle_t server = NULL;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    /* Live watermark: 3,880 B free at 7,168 after doctor/snapshots/tools.
     * 6,400 retains ~3.1 KB measured margin and returns another 768 B. */
    cfg.stack_size = 6400;
    cfg.max_uri_handlers = JR_HTTP_ROUTE_SLOTS;
    cfg.max_resp_headers = 16;
    cfg.lru_purge_enable = true;
    if (httpd_start(&server, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "diag httpd failed to start");
        return;
    }
    httpd_uri_t routes[] = {
        { .uri = "/",                .method = HTTP_GET, .handler = dashboard_handler },
        { .uri = "/api/cockpit",     .method = HTTP_GET, .handler = cockpit_handler },
        { .uri = "/api/gemini/live", .method = HTTP_GET, .handler = diag_get_handler },
        { .uri = "/api/debug/say",   .method = HTTP_POST, .handler = say_get_handler  },
        { .uri = "/api/debug/briefing", .method = HTTP_POST, .handler = briefing_post_handler },
        { .uri = "/api/debug/timer", .method = HTTP_POST, .handler = debug_timer_handler },
        { .uri = "/api/desk/mode",   .method = HTTP_POST, .handler = desk_mode_post_handler },
        { .uri = "/api/debug/stopwatch", .method = HTTP_POST, .handler = debug_stopwatch_handler },
        { .uri = "/api/glass",       .method = HTTP_POST, .handler = glass_post_handler },
        { .uri = "/api/notes",       .method = HTTP_GET,  .handler = notes_get_handler },
        { .uri = "/api/notes",       .method = HTTP_POST, .handler = notes_post_handler },
        { .uri = "/api/debug/gain",  .method = HTTP_POST, .handler = gain_get_handler },
        { .uri = "/api/voice/depth", .method = HTTP_POST, .handler = voice_depth_handler },
        { .uri = "/api/voice/control", .method = HTTP_POST,
          .handler = voice_control_handler },
        { .uri = "/api/audio/self-test", .method = HTTP_POST,
          .handler = audio_self_test_handler },
        { .uri = "/api/audio/taps", .method = HTTP_GET,
          .handler = audio_taps_handler },
        { .uri = "/api/audio/tap.wav", .method = HTTP_GET,
          .handler = audio_tap_wav_handler },
        { .uri = "/api/touch", .method = HTTP_GET,
          .handler = touch_status_handler },
        { .uri = "/api/sensors", .method = HTTP_GET,
          .handler = sensors_handler },
        { .uri = "/api/diag/tasks", .method = HTTP_GET,
          .handler = tasks_diag_handler },
        { .uri = "/api/diag/board", .method = HTTP_GET,
          .handler = board_diag_handler },
        { .uri = "/api/display/hud", .method = HTTP_POST,
          .handler = hud_toggle_handler },
        { .uri = "/api/display/holo", .method = HTTP_POST,
          .handler = holo_toggle_handler },
        { .uri = "/api/display/glass3", .method = HTTP_POST,
          .handler = glass3_mode_handler },
        { .uri = "/api/display/gist", .method = HTTP_POST,
          .handler = display_gist_handler },
        { .uri = "/api/aquarium", .method = HTTP_GET,
          .handler = aquarium_get_handler },
        { .uri = "/api/aquarium", .method = HTTP_POST,
          .handler = aquarium_post_handler },
        { .uri = "/api/debug/cue", .method = HTTP_POST,
          .handler = cue_audition_handler },
        { .uri = "/api/display/choices", .method = HTTP_POST,
          .handler = choices_debug_handler },
        { .uri = "/api/display/choices/hit", .method = HTTP_GET,
          .handler = choices_hit_handler },
        { .uri = "/api/input/tap", .method = HTTP_POST,
          .handler = tap_sim_handler },
        { .uri = "/api/demo", .method = HTTP_POST,
          .handler = demo_handler },
        { .uri = "/api/diag/panel-touch", .method = HTTP_POST,
          .handler = panel_touch_control_handler },
        { .uri = "/api/ui/shade", .method = HTTP_POST,
          .handler = ui_shade_control_handler },
        { .uri = "/api/agent/link", .method = HTTP_GET,
          .handler = agent_link_get_handler },
        { .uri = "/api/agent/link", .method = HTTP_POST,
          .handler = agent_link_post_handler },
        { .uri = "/api/brain/outbox", .method = HTTP_GET,
          .handler = brain_outbox_handler },
        { .uri = "/api/brain/inbox", .method = HTTP_POST,
          .handler = brain_inbox_handler },
        { .uri = "/api/tools/config", .method = HTTP_GET,
          .handler = device_tool_config_get_handler },
        { .uri = "/api/tools/config", .method = HTTP_POST,
          .handler = device_tool_config_post_handler },
        { .uri = "/api/device/levels", .method = HTTP_GET,
          .handler = device_levels_get_handler },
        { .uri = "/api/device/levels", .method = HTTP_POST,
          .handler = device_levels_post_handler },
        { .uri = "/api/pairing/claim", .method = HTTP_POST,
          .handler = pairing_claim_handler },
        { .uri = "/api/companion/audio/in", .method = HTTP_GET,
          .handler = companion_audio_in_handler },
        { .uri = "/api/companion/audio/out", .method = HTTP_POST,
          .handler = companion_audio_out_handler },
        { .uri = "/api/display",     .method = HTTP_GET, .handler = display_diag_handler },
        { .uri = "/api/power/charge", .method = HTTP_GET, .handler = power_charge_handler },
        { .uri = "/api/power/care", .method = HTTP_POST, .handler = power_care_post_handler },
        { .uri = "/api/diag/vadlog", .method = HTTP_GET, .handler = vadlog_csv_handler },
        { .uri = "/api/diag/voiceperf", .method = HTTP_GET,
          .handler = voiceperf_handler },
        { .uri = "/api/diag/voiceperf", .method = HTTP_POST,
          .handler = voiceperf_handler },
        { .uri = "/api/diag/crash", .method = HTTP_GET,
          .handler = crash_get_handler },
        { .uri = "/api/diag/crash", .method = HTTP_POST,
          .handler = crash_clear_handler },
        { .uri = "/api/diag/coredump.bin", .method = HTTP_GET,
          .handler = coredump_bin_handler },
        { .uri = "/api/device/health", .method = HTTP_GET,
          .handler = device_health_handler },
        { .uri = "/api/display/snapshot.json", .method = HTTP_GET,
          .handler = display_snapshot_info_handler },
        { .uri = "/api/display/snapshot.ppm", .method = HTTP_GET,
          .handler = display_snapshot_ppm_handler },
        { .uri = "/api/display/snapshot.rgb565", .method = HTTP_GET,
          .handler = display_snapshot_rgb565_handler },
        { .uri = "/api/display/test", .method = HTTP_POST,
          .handler = display_test_handler },
        { .uri = "/api/display/canvas", .method = HTTP_POST,
          .handler = display_canvas_handler },
        { .uri = "/api/operator/lease", .method = HTTP_GET,
          .handler = operator_status_handler },
        { .uri = "/api/operator/lease", .method = HTTP_POST,
          .handler = operator_lease_handler },
        { .uri = "/api/logs", .method = HTTP_GET,
          .handler = logs_handler },
        { .uri = "/api/debug/input", .method = HTTP_POST,
          .handler = debug_input_handler },
        { .uri = "/api/debug/display", .method = HTTP_POST,
          .handler = debug_display_handler },
        { .uri = "/api/debug/audio-stats", .method = HTTP_POST,
          .handler = audio_stats_handler },
        { .uri = "/api/debug/sleep", .method = HTTP_GET,
          .handler = debug_sleep_handler },
        { .uri = "/api/debug/sleep", .method = HTTP_POST,
          .handler = debug_sleep_handler },
        { .uri = "/api/phone/local", .method = HTTP_POST,
          .handler = phone_mode_handler },
        { .uri = "/api/security/demo", .method = HTTP_POST,
          .handler = security_demo_handler },
        { .uri = "/api/ota/upload", .method = HTTP_POST,
          .handler = ota_upload_handler },
        { .uri = "/api/ota/assets", .method = HTTP_POST,
          .handler = ota_assets_handler },
    };
    /* A 49th route into 48 slots registered nothing and logged one line at
     * boot: /api/ota/assets was gone from the running image. Now the build
     * fails instead. */
    _Static_assert(sizeof routes / sizeof routes[0] <= JR_HTTP_ROUTE_SLOTS,
                   "route table outgrew JR_HTTP_ROUTE_SLOTS");
    for (size_t i = 0; i < sizeof routes / sizeof routes[0]; ++i) {
        esp_err_t err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "diag route registration failed uri=%s err=%s",
                     routes[i].uri, esp_err_to_name(err));
        }
    }
    atomic_store(&s_http_ready, true);
    ESP_LOGI(TAG, "diag http up: voice control, audio taps, display mirror/test");
#if JR_DEV_OPEN_DIAGNOSTICS
    ESP_LOGW(TAG, "************************************************************");
    ESP_LOGW(TAG, "DEV MODE: pairing token NOT required on diagnostic endpoints");
    ESP_LOGW(TAG, "Anything on this LAN can read logs, hear mic taps, drive the");
    ESP_LOGW(TAG, "display and inject input. Set JR_DEV_OPEN_DIAGNOSTICS 0 to");
    ESP_LOGW(TAG, "restore auth before shipping.");
    ESP_LOGW(TAG, "************************************************************");
#endif
}
