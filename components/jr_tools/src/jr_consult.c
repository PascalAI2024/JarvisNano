/* SPDX-License-Identifier: Apache-2.0 */
#include "jr_tools/jr_consult.h"
#include "jr_tools/jr_consult_protocol.h"
#include "jr_net/jr_net.h"

#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_transport_ssl.h"
#include "esp_transport_ws.h"
#include "mbedtls/platform_util.h"

#define CONSULT_HOST "generativelanguage.googleapis.com"
#define CONSULT_PATH "/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent"
#define MESSAGE_CAP (96U * 1024U)
#define INTERNAL_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)

typedef struct {
    int64_t deadline_us;
    bool (*cancelled)(void *);
    void *ctx;
    esp_transport_handle_t ws;
    jr_consult_state_t state;
    /* The SDK can read a four-byte frame mask into the supplied buffer. */
    char message[MESSAGE_CAP + 4U];
} consult_t;

/* NVS reads can disable the flash cache. The tools worker's stack lives
 * in PSRAM, so borrow the boot owner's existing header before task start. */
static const char *s_auth_header;

void jr_consult_set_headers(const char *headers)
{
    static const char prefix[] = "x-goog-api-key: ";
    s_auth_header = NULL;
    if (!headers || strncmp(headers, prefix, sizeof prefix - 1U) != 0) return;
    const char *key = headers + sizeof prefix - 1U;
    size_t len = strcspn(key, "\r\n");
    if (!len || len >= JR_CFG_LLM_API_KEY_CAP || strcmp(key + len, "\r\n") != 0)
        return;
    for (size_t i = 0; i < len; ++i) {
        if ((unsigned char)key[i] <= 0x20 || (unsigned char)key[i] >= 0x7f) return;
    }
    s_auth_header = headers;
}

static bool have_headroom(void)
{
    return heap_caps_get_largest_free_block(INTERNAL_CAPS) >= 8192U &&
           heap_caps_get_free_size(INTERNAL_CAPS) >= 16384U;
}

static jr_tool_status_t check_active(const consult_t *c)
{
    if (c->cancelled && c->cancelled(c->ctx)) return JR_TOOL_STATUS_CANCELLED;
    if (esp_timer_get_time() >= c->deadline_us) return JR_TOOL_STATUS_NETWORK_ERROR;
    return JR_TOOL_STATUS_OK;
}

static jr_tool_status_t configure(esp_transport_handle_t ws)
{
    /* IDF 5.5.4 transport_ws logs the entire HTTP upgrade on write failure,
     * even at ERROR. Never allow an authenticated request under that tag. */
    esp_log_level_set("transport_ws", ESP_LOG_NONE);
    if (esp_log_level_get("transport_ws") != ESP_LOG_NONE)
        return JR_TOOL_STATUS_INTERNAL_ERROR;

    const esp_transport_ws_config_t config = {
        .ws_path = CONSULT_PATH,
        .headers = s_auth_header,
    };
    return esp_transport_ws_set_config(ws, &config) == ESP_OK
           ? JR_TOOL_STATUS_OK : JR_TOOL_STATUS_INTERNAL_ERROR;
}

static jr_tool_status_t send_text(consult_t *c, char *text)
{
    size_t length = strlen(text);
    if (!length || length > MESSAGE_CAP || !have_headroom())
        return JR_TOOL_STATUS_INTERNAL_ERROR;
    jr_tool_status_t status = check_active(c);
    if (status != JR_TOOL_STATUS_OK) return status;
    int n = esp_transport_ws_send_raw(c->ws,
        WS_TRANSPORT_OPCODES_TEXT | WS_TRANSPORT_OPCODES_FIN,
        text, (int)length, 1000);
    return n == (int)length ? JR_TOOL_STATUS_OK : JR_TOOL_STATUS_NETWORK_ERROR;
}

static jr_tool_status_t exchange(consult_t *c, const char *question, jr_tool_result_t *out)
{
    /* IDF masks outbound frames in place, including const-qualified inputs. */
    const char *setup = jr_consult_setup();
    if (!setup || strlen(setup) > MESSAGE_CAP) return JR_TOOL_STATUS_INTERNAL_ERROR;
    memcpy(c->message, setup, strlen(setup) + 1U);
    jr_tool_status_t status = send_text(c, c->message);
    if (status != JR_TOOL_STATUS_OK) return status;

    bool sent = false;
    size_t used = 0, frame_bytes = 0;
    for (;;) {
        status = check_active(c);
        if (status != JR_TOOL_STATUS_OK) return status;
        /* Poll between reads. A timeout inside the IDF payload reader drops
         * frame state, so distinguish idle from a stalled partial frame. */
        int ready = esp_transport_poll_read(c->ws, 200);
        if (ready < 0) return JR_TOOL_STATUS_NETWORK_ERROR;
        if (ready == 0) continue;
        size_t room = MESSAGE_CAP - used;
        if (!room) return JR_TOOL_STATUS_BAD_RESPONSE;
        int n = esp_transport_read(c->ws, c->message + used,
                                   (int)(room < 4096U ? room : 4096U), 1000);
        if (n < 0) return JR_TOOL_STATUS_NETWORK_ERROR;
        ws_transport_opcodes_t op = esp_transport_ws_get_read_opcode(c->ws);
        if (op == WS_TRANSPORT_OPCODES_CLOSE) return JR_TOOL_STATUS_NETWORK_ERROR;
        if (n == 0 && (op == WS_TRANSPORT_OPCODES_NONE ||
                       op == WS_TRANSPORT_OPCODES_PING ||
                       op == WS_TRANSPORT_OPCODES_PONG)) continue;
        int payload = esp_transport_ws_get_read_payload_len(c->ws);
        if (payload < 0 || (size_t)payload > room + frame_bytes ||
            (n == 0 && payload > 0)) return JR_TOOL_STATUS_BAD_RESPONSE;
        if (!frame_bytes && (used ? op != WS_TRANSPORT_OPCODES_CONT :
            (op != WS_TRANSPORT_OPCODES_TEXT && op != WS_TRANSPORT_OPCODES_BINARY)))
            return JR_TOOL_STATUS_BAD_RESPONSE;
        used += (size_t)n;
        frame_bytes += (size_t)n;
        if (frame_bytes < (size_t)payload) continue;
        if (frame_bytes != (size_t)payload) return JR_TOOL_STATUS_BAD_RESPONSE;
        frame_bytes = 0;
        if (!esp_transport_ws_get_fin_flag(c->ws)) continue;

        c->message[used] = '\0';
        jr_consult_step_t step = jr_consult_receive(&c->state, c->message, used);
        used = 0;
        status = check_active(c);
        if (status != JR_TOOL_STATUS_OK) return status;
        if (step == JR_CONSULT_WAIT) continue;
        if (step == JR_CONSULT_DONE && sent) {
            return jr_consult_result(&c->state, out->response_json, sizeof out->response_json)
                   ? JR_TOOL_STATUS_OK : JR_TOOL_STATUS_BAD_RESPONSE;
        }
        if (step != JR_CONSULT_SEND || sent) return JR_TOOL_STATUS_BAD_RESPONSE;
        char *prompt = jr_consult_prompt(question);
        if (!prompt) return JR_TOOL_STATUS_INTERNAL_ERROR;
        size_t len = strlen(prompt);
        status = send_text(c, prompt);
        mbedtls_platform_zeroize(prompt, len);
        free(prompt);
        if (status != JR_TOOL_STATUS_OK) return status;
        sent = true;
    }
}

jr_tool_status_t jr_consult_run(const char *question, jr_tool_result_t *out,
                               bool (*cancelled)(void *), void *ctx)
{
    if (!question || !*question || !out) return JR_TOOL_STATUS_INVALID_ARGS;
    if (cancelled && cancelled(ctx)) return JR_TOOL_STATUS_CANCELLED;
    if (!s_auth_header) return JR_TOOL_STATUS_NOT_CONFIGURED;
    if (!have_headroom()) return JR_TOOL_STATUS_INTERNAL_ERROR;
    const int64_t deadline = esp_timer_get_time() + 25000000LL;
    consult_t *c = heap_caps_calloc(1, sizeof *c, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!c) return JR_TOOL_STATUS_INTERNAL_ERROR;
    c->deadline_us = deadline;
    c->cancelled = cancelled;
    c->ctx = ctx;

    jr_tool_status_t status = JR_TOOL_STATUS_INTERNAL_ERROR;
    esp_transport_handle_t tls = esp_transport_ssl_init();
    if (!tls) goto cleanup;
    esp_transport_ssl_crt_bundle_attach(tls, esp_crt_bundle_attach);
    c->ws = esp_transport_ws_init(tls);
    if (!c->ws) goto cleanup;
    status = configure(c->ws);
    if (status != JR_TOOL_STATUS_OK) goto cleanup;
    status = check_active(c);
    if (status != JR_TOOL_STATUS_OK) goto cleanup;
    int rc = esp_transport_connect(c->ws, CONSULT_HOST, 443, 6000);
    int http = esp_transport_ws_get_upgrade_request_status(c->ws);
    out->http_status = http > 0 ? http : 0;
    /* No redirects, retries, session resumption or sharing the voice socket. */
    if (rc != 0 || http != 101) {
        status = http > 0 && http != 101 ? JR_TOOL_STATUS_HTTP_ERROR
                                          : JR_TOOL_STATUS_NETWORK_ERROR;
        goto cleanup;
    }
    status = exchange(c, question, out);
cleanup:
    if (c->ws) esp_transport_destroy(c->ws);
    if (tls) esp_transport_destroy(tls); /* SSL destroy closes its connection. */
    if (status == JR_TOOL_STATUS_OK) status = check_active(c);
    mbedtls_platform_zeroize(c, sizeof *c);
    heap_caps_free(c);
    return status;
}
