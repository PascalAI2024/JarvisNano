/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * jr_transport/gemini_device_ws.c — esp_websocket_client impl of the lower
 * ws_transport seam. This is the ONLY file in the transport that references
 * esp_websocket_client; the host-tested framer/parser (gemini_live.c) sit ABOVE
 * it and are already green. The load-bearing translation it owns: a benign TCP
 * would-block (poll_write==0) maps to JR_WS_TX_WOULD_BLOCK (backpressure) —
 * NEVER a teardown (v4's worst bug: a transient stall aborted the WSS).
 *
 * Config harvested from v4 gl (spec §ws-client): host/path split with the API
 * key as a query param, WEBSOCKET_TRANSPORT_OVER_SSL + crt_bundle, keepalive
 * ping trio, disable_auto_reconnect (the L3 machine owns reconnection). The
 * 16 KB SND_BUF/WND that absorbs RTT spikes is a global lwIP sdkconfig knob
 * (sdkconfig.defaults), not a per-socket setsockopt.
 */
#include "jr_transport/gemini_device_ws.h"

#include <stdatomic.h>
#include <string.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_websocket_client.h"
#include "esp_crt_bundle.h"
#include "ws_rx.h"

static const char *TAG = "jr_ws";

/* 24 was measured full: after a server stall TCP delivers the backlog at
 * once — 121 frames in one four-sentence reply, 24 deep in a few ms — and the
 * overflow was dropped BEFORE parsing, so whole chunks of speech went missing
 * while the parser was never more than 81 ms behind. Entries are 12 bytes of
 * internal RAM; the payloads live in PSRAM. */
#define JR_WS_DEV_RING_DEPTH 96
/* Separate TX locking avoids receive contention. A 20 ms socket wait stays
 * below one 32 ms capture frame while absorbing ordinary Wi-Fi jitter; the
 * two-frame uplink batch halves call pressure without exceeding the TX slot. */
#define JR_WS_DEV_SEND_TO_MS 20
/* Covers multiple delayed ACKs for a setup larger than the TCP send buffer.
 * This is an elapsed budget across voice-loop retries, not a socket wait. */
#define JR_WS_DEV_SETUP_TO_MS 750

/* A reassembled inbound frame handed to recv_frame() (heap, PSRAM-first). */
typedef struct {
    size_t   len;
    char    *data;   /* NUL-terminated, len bytes + '\0' */
    uint32_t at_ms;  /* when the frame was queued: measures parser lag */
} jr_ws_frame_t;

/* RECEIVE-SIDE BURST DIAGNOSTICS. A reply that stutters shows up as playback
 * underruns, but that alone cannot say WHO was late: the network delivering
 * frames in bursts, or the voice task draining the queue too slowly. Two
 * clocks answer it — the gap between successive frame ARRIVALS (network)
 * and how long a frame WAITED in the queue before the parser took it (us).
 * Gaps over 2.5 s are turn boundaries, not stalls, and are not recorded. */
#define JR_WS_RX_GAP_TURN_MS 2500u
static _Atomic uint32_t s_rx_frames;
static _Atomic uint32_t s_rx_max_gap_ms;
static _Atomic uint32_t s_rx_queue_wait_max_ms;
static _Atomic uint32_t s_rx_queue_hwm;
static _Atomic uint32_t s_rx_drops;
static uint32_t         s_rx_last_push_ms;   /* websocket task only */
static uint32_t s_rx_popped_ms, s_rx_popped_wait_ms; /* voice task only */

void jr_gemini_ws_frame_timing(uint32_t *at_ms, uint32_t *wait_ms)
{
    *at_ms = s_rx_popped_ms;
    *wait_ms = s_rx_popped_wait_ms;
}

void jr_gemini_ws_rx_diag(jr_ws_rx_diag_t *out)
{
    if (out == NULL) {
        return;
    }
    out->frames = atomic_load(&s_rx_frames);
    out->max_gap_ms = atomic_load(&s_rx_max_gap_ms);
    out->queue_wait_max_ms = atomic_load(&s_rx_queue_wait_max_ms);
    out->queue_hwm = atomic_load(&s_rx_queue_hwm);
    out->drops = atomic_load(&s_rx_drops);
}

void jr_gemini_ws_rx_diag_reset(void)
{
    atomic_store(&s_rx_frames, 0u);
    atomic_store(&s_rx_max_gap_ms, 0u);
    atomic_store(&s_rx_queue_wait_max_ms, 0u);
    atomic_store(&s_rx_queue_hwm, 0u);
    atomic_store(&s_rx_drops, 0u);
}

static struct {
    esp_websocket_client_handle_t client;
    QueueHandle_t                 rx_ring;      /* of jr_ws_frame_t             */
    char                          url[512];
    char                          headers[400];   /* holds the key; NEVER log */
    volatile jr_ws_state_t        state;
    volatile uint64_t             last_rx_ms;
    uint64_t                      setup_deadline_ms; /* voice task only */

    jr_ws_rx_t rx;       /* partial payload, transferred to the ring on completion */
    bool    inited;
    bool    setup_started;   /* TEXT sent; remaining fragments are CONT */
} s_ws;

static uint64_t now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

static void *rx_alloc(size_t bytes)
{
    void *data = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return data != NULL ? data : malloc(bytes);
}

/* The assembly allocation becomes the queue entry. No second payload
 * allocation or full-size copy when a large audio message completes. */
static void on_data(const esp_websocket_event_data_t *ev)
{
    if (ev->data_len == 0 || s_ws.rx_ring == NULL) {
        return;
    }
    unsigned drops = 0;
    char *data = jr_ws_rx_accept(&s_ws.rx, ev->payload_len, ev->payload_offset,
                                 ev->data_ptr, ev->data_len, rx_alloc, &drops);
    if (drops != 0) {
        atomic_fetch_add(&s_rx_drops, drops);
    }
    if (data == NULL) {
        return;
    }
    jr_ws_frame_t f = {.len = (size_t)ev->payload_len, .data = data};
    f.at_ms = (uint32_t)now_ms();
    if (s_rx_last_push_ms != 0u) {
        const uint32_t gap = f.at_ms - s_rx_last_push_ms;
        if (gap <= JR_WS_RX_GAP_TURN_MS && gap > atomic_load(&s_rx_max_gap_ms)) {
            atomic_store(&s_rx_max_gap_ms, gap);
        }
    }
    s_rx_last_push_ms = f.at_ms;
    if (xQueueSend(s_ws.rx_ring, &f, 0) != pdTRUE) {
        atomic_fetch_add(&s_rx_drops, 1u);
        free(f.data);
        return;
    }
    atomic_fetch_add(&s_rx_frames, 1u);
    const uint32_t waiting = (uint32_t)uxQueueMessagesWaiting(s_ws.rx_ring);
    if (waiting > atomic_load(&s_rx_queue_hwm)) {
        atomic_store(&s_rx_queue_hwm, waiting);
    }
}

static void ws_event_handler(void *arg, esp_event_base_t base,
                             int32_t id, void *data)
{
    (void)arg; (void)base;
    esp_websocket_event_data_t *ev = (esp_websocket_event_data_t *)data;
    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED:
        s_ws.state = JR_WS_OPEN;
        s_ws.last_rx_ms = now_ms();
        ESP_LOGI(TAG, "ws connected");
        break;
    case WEBSOCKET_EVENT_DATA:
        if (ev != NULL) {
            s_ws.last_rx_ms = now_ms();
        }
        if (ev != NULL && (ev->op_code == 0x1 /*TEXT*/ || ev->op_code == 0x2 /*BIN*/)) {
            on_data(ev);
        }
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
        s_ws.state = JR_WS_CLOSED;
        ESP_LOGW(TAG, "ws disconnected");
        break;
    case WEBSOCKET_EVENT_ERROR:
        s_ws.state = JR_WS_ERROR;
        ESP_LOGE(TAG, "ws error");
        break;
    default:
        break;
    }
}

/* ------------------------------ port impl ------------------------------- */

static void dev_close(void *ctx)
{
    (void)ctx;
    if (s_ws.client != NULL) {
        esp_websocket_client_stop(s_ws.client);
        esp_websocket_client_destroy(s_ws.client);
        s_ws.client = NULL;
    }
    s_ws.state = JR_WS_CLOSED;
    /* stop/destroy has joined the producer. Do this only at an explicit
     * session boundary, never in a disconnect callback while the consumer
     * may still be taking the last queued audio. */
    jr_ws_rx_reset(&s_ws.rx);
    s_rx_last_push_ms = 0;
    s_ws.last_rx_ms = 0;
    s_ws.setup_deadline_ms = 0;
    s_ws.setup_started = false;
    if (s_ws.rx_ring != NULL) {
        jr_ws_frame_t f;
        while (xQueueReceive(s_ws.rx_ring, &f, 0) == pdTRUE) {
            free(f.data);
        }
    }
}

static jr_err_t dev_connect(void *ctx, const char *url)
{
    const char *use = (url != NULL && url[0] != '\0') ? url : s_ws.url;
    if (use == NULL || use[0] == '\0') {
        ESP_LOGE(TAG, "connect: no URL");
        return JR_ERR_INVALID;
    }

    dev_close(ctx);  /* also covers reconnect without an intervening close */

    esp_websocket_client_config_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.uri                    = use;   /* full wss URL incl. ?key= (overrides host/path) */
    cfg.transport              = WEBSOCKET_TRANSPORT_OVER_SSL;
    cfg.buffer_size            = 4096;
    /* Measured peak 3,596 B over full voice turns; 6144 leaves 2,548 B margin.
     * Was 8192. Internal RAM is the binding resource — see the budget table in
     * docs/JARVISNANO_OS_PLAN.md. Re-measure /api/diag/tasks after any change to
     * frame sizes or buffer_size above. */
    cfg.task_stack             = 6144;
    cfg.task_prio              = 5;
    cfg.network_timeout_ms     = 10000;
    cfg.reconnect_timeout_ms   = 5000;
    cfg.disable_auto_reconnect = true;   /* the L3 machine owns reconnection */
    cfg.ping_interval_sec      = 20;
    cfg.pingpong_timeout_sec   = 20;
    cfg.keep_alive_enable      = true;
    cfg.crt_bundle_attach      = esp_crt_bundle_attach;
    if (s_ws.headers[0] != '\0') {
        cfg.headers = s_ws.headers;   /* auth header; keeps the key off cfg.uri */
    }

    s_ws.client = esp_websocket_client_init(&cfg);
    if (s_ws.client == NULL) {
        s_ws.state = JR_WS_ERROR;
        return JR_ERR_NO_MEM;
    }
    esp_websocket_register_events(s_ws.client, WEBSOCKET_EVENT_ANY,
                                  ws_event_handler, NULL);
    s_ws.state = JR_WS_CONNECTING;
    esp_err_t e = esp_websocket_client_start(s_ws.client);
    if (e != ESP_OK) {
        s_ws.state = JR_WS_ERROR;
        return JR_ERR_FAIL;
    }
    return JR_OK;   /* async: CONNECTED arrives via the event handler */
}

static jr_ws_send_result_t dev_send_setup(const uint8_t *buf, size_t len)
{
    if (s_ws.state != JR_WS_OPEN) {
        return (jr_ws_send_result_t){ JR_WS_TX_CLOSED, 0 };
    }
    if (s_ws.setup_deadline_ms == 0) {
        s_ws.setup_deadline_ms = now_ms() + JR_WS_DEV_SETUP_TO_MS;
    }
    size_t sent = 0;
    while (now_ms() < s_ws.setup_deadline_ms) {
        int n = esp_websocket_client_try_send_text_fragment(
            s_ws.client, (const char *)buf + sent, (int)(len - sent),
            !s_ws.setup_started);
        if (n == 0) {
            /* No part of this fragment was written. Let the voice loop run
             * input, privacy, and UI before polling the socket again. */
            return sent ? (jr_ws_send_result_t){ JR_WS_TX_PARTIAL, sent }
                        : (jr_ws_send_result_t){ JR_WS_TX_WOULD_BLOCK, 0 };
        }
        if (n < 0) { break; }
        sent += (size_t)n;
        if (sent == len) {
            s_ws.setup_deadline_ms = 0;
            s_ws.setup_started = false;
            return (jr_ws_send_result_t){ JR_WS_TX_OK, sent };
        }
        s_ws.setup_started = true;
    }
    /* A truncated WS message can't be retried on this socket. The voice
     * owner observes ERROR and closes/reconnects through its usual path. */
    s_ws.state = JR_WS_ERROR;
    return (jr_ws_send_result_t){ JR_WS_TX_CLOSED, 0 };
}

static jr_ws_send_result_t dev_send_bytes(void *ctx, const uint8_t *buf, size_t len,
                                          bool setup)
{
    (void)ctx;
    jr_ws_send_result_t r = { JR_WS_TX_CLOSED, 0 };
    if (s_ws.client == NULL) {
        return r;
    }
    if (setup) {
        return dev_send_setup(buf, len);
    }
    int sent = esp_websocket_client_send_text(s_ws.client, (const char *)buf,
                                              (int)len, pdMS_TO_TICKS(JR_WS_DEV_SEND_TO_MS));
    if (sent == (int)len) {
        r.kind = JR_WS_TX_OK;
        r.sent = (size_t)sent;
    } else if (sent > 0) {
        /* esp_websocket_client_send_text is a message API, not a resumable
         * byte stream. A short send cannot be continued with another text
         * opcode without corrupting JSON framing; reconnect cleanly. */
        s_ws.state = JR_WS_ERROR;
        r.kind = JR_WS_TX_CLOSED;
    } else if (sent == 0) {
        /* poll_write timed out with the socket still up: BACKPRESSURE, not a
         * teardown. THE fix — never abort here. */
        r.kind = JR_WS_TX_WOULD_BLOCK;
    } else if (esp_websocket_client_is_connected(s_ws.client)) {
        r.kind = JR_WS_TX_SOFT_FAIL;   /* error but socket open -> dead-uplink count */
    } else {
        r.kind = JR_WS_TX_CLOSED;      /* the death path */
    }
    return r;
}

static int dev_recv_frame(void *ctx, char *buf, size_t cap)
{
    (void)ctx;
    if (s_ws.rx_ring == NULL || buf == NULL || cap == 0) {
        return 0;
    }
    jr_ws_frame_t f;
    if (xQueueReceive(s_ws.rx_ring, &f, 0) != pdTRUE) {
        return 0;   /* nothing available now */
    }
    s_rx_popped_ms = f.at_ms;
    s_rx_popped_wait_ms = (uint32_t)now_ms() - f.at_ms;
    size_t n = (f.len < cap - 1) ? f.len : (cap - 1);
    memcpy(buf, f.data, n);
    buf[n] = '\0';
    free(f.data);
    /* Dequeuing old audio is not new wire traffic. Keep the heartbeat
     * timestamp owned by the websocket task (including its PONGs). */
    const uint32_t waited = (uint32_t)now_ms() - f.at_ms;
    if (waited > atomic_load(&s_rx_queue_wait_max_ms)) {
        atomic_store(&s_rx_queue_wait_max_ms, waited);
    }
    return (int)n;
}

static jr_ws_state_t dev_state(void *ctx)
{
    (void)ctx;
    return s_ws.client ? s_ws.state : JR_WS_CLOSED;
}

static uint64_t dev_last_rx_ms(void *ctx)
{
    (void)ctx;
    return s_ws.last_rx_ms;
}

void jr_gemini_ws_set_headers(const char *headers_crlf)
{
    if (headers_crlf == NULL) {
        s_ws.headers[0] = '\0';
        return;
    }
    strlcpy(s_ws.headers, headers_crlf, sizeof s_ws.headers);
}

esp_err_t jr_gemini_ws_init(const char *url)
{
    if (!s_ws.inited) {
        s_ws.rx_ring = xQueueCreate(JR_WS_DEV_RING_DEPTH, sizeof(jr_ws_frame_t));
        if (s_ws.rx_ring == NULL) {
            return ESP_ERR_NO_MEM;
        }
        s_ws.state = JR_WS_CLOSED;
        s_ws.inited = true;
    }
    if (url != NULL) {
        strlcpy(s_ws.url, url, sizeof s_ws.url);
    }
    return ESP_OK;
}

jr_ws_transport_t jr_gemini_ws(void)
{
    jr_ws_transport_t t;
    t.ctx        = &s_ws;
    t.connect    = dev_connect;
    t.send_bytes = dev_send_bytes;
    t.recv_frame = dev_recv_frame;
    t.state      = dev_state;
    t.last_rx_ms = dev_last_rx_ms;
    t.close      = dev_close;
    return t;
}
