/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * One persistent worker owns all blocking JarvisMCP HTTPS work. The voice
 * owner only submits/polls fixed-size records; it never blocks on network I/O.
 */
#include "jr_tools/jr_tools.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "jr_net/jr_net.h"
#include "jr_tools/jr_consult.h"
#include "jr_tools/jr_consult_protocol.h"
#include "jr_tools/jr_tools_project.h"
#include "jr_tools/jr_weather.h"

static const char *TAG = "jr_tools";
static const char SPOKEN_JOB_NAME[] = "delegate_task";

#define JR_TOOLS_JOB_QUEUE_DEPTH        4U
#define JR_TOOLS_RESULT_QUEUE_DEPTH     4U
#define JR_TOOLS_CANCEL_SLOTS           12U
#define JR_TOOLS_CODE_CAP               4096U  /* the program + args; board_poll is ~3 KB */
#define JR_TOOLS_HTTP_BODY_CAP          32768U /* PSRAM-backed HTTP receive cap */
#define JR_TOOLS_HTTP_BODY_CAP_FALLBACK 8192U  /* fallback if PSRAM alloc fails */
#define JR_TOOLS_HTTP_TIMEOUT_MS        35000
#define JR_TOOLS_KEEPALIVE_IDLE_US   (45LL * 1000LL * 1000LL)
#define JR_TOOLS_IDLE_POLL_MS        5000U
#define JR_TOOLS_TASK_STACK          16384U
#define JR_TOOLS_TASK_PRIORITY       4U

/* A result slot is just over 3 KB. Four result slots plus four owned jobs do
 * not belong in the ESP32-S3's scarce internal heap, especially after the
 * 20 KB voice stack has been reserved. These queues are task-only (never
 * touched by an ISR or DMA), so keep both their control blocks and storage in
 * PSRAM on the device. The ordinary allocator remains the host/non-PSRAM
 * fallback. */
#if defined(CONFIG_FREERTOS_SUPPORT_STATIC_ALLOCATION) && \
    CONFIG_FREERTOS_SUPPORT_STATIC_ALLOCATION && defined(CONFIG_SPIRAM) && \
    CONFIG_SPIRAM
#define JR_TOOLS_QUEUE_WITH_CAPS 1
static QueueHandle_t tools_queue_create(UBaseType_t depth,
                                        UBaseType_t item_size)
{
    return xQueueCreateWithCaps(depth, item_size,
                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static void tools_queue_delete(QueueHandle_t queue)
{
    if (queue != NULL) {
        vQueueDeleteWithCaps(queue);
    }
}
#else
#define JR_TOOLS_QUEUE_WITH_CAPS 0
static QueueHandle_t tools_queue_create(UBaseType_t depth,
                                        UBaseType_t item_size)
{
    return xQueueCreate(depth, item_size);
}

static void tools_queue_delete(QueueHandle_t queue)
{
    if (queue != NULL) {
        vQueueDelete(queue);
    }
}
#endif

typedef struct {
    uint32_t call_id;
    char call_id_text[JR_TOOLS_CALL_ID_TEXT_CAP];
    char name[JR_TOOLS_NAME_CAP];
    union {
        char args_json[JR_TOOLS_ARGS_CAP]; /* redacted shape when oversize_key is set */
        struct {
            char goal[JR_TOOLS_SPOKEN_GOAL_CAP];
            char work_item_id[JR_TOOLS_WORK_ITEM_ID_CAP];
            char project_id[JR_TOOLS_BOARD_PROJECT_CAP];
            uint32_t config_gen;
        } spoken;
    };
    uint64_t oversize_key;
    uint32_t session_gen;
    uint32_t turn;
    bool physical_confirmed;
    bool spoken_approved;
    bool (*consult_allowed)(void);
} owned_job_t;

/* Keep the 16 KiB worker stack available for TLS and JSON. The sole worker
 * owns this PSRAM scratch for its lifetime, including on allocation failures
 * later in a job. A discarded queue item and a gateway template never overlap. */
typedef struct {
    owned_job_t job;
    jr_tool_result_t result;
    union {
        char code[JR_TOOLS_CODE_CAP];
        jr_tool_result_t discarded;
    };
} worker_storage_t;

typedef struct {
    bool used;
    uint32_t call_id;
    char call_id_text[JR_TOOLS_CALL_ID_TEXT_CAP];
} cancel_entry_t;

static struct {
    QueueHandle_t jobs;
    QueueHandle_t results;
    TaskHandle_t task;
    portMUX_TYPE lock;
    bool initialized;
    uint32_t boot_nonce;
    uint32_t session_gen;
    uint32_t config_gen;
    uint8_t cancel_cursor;
    uint32_t oversize;                 /* bodies past JR_TOOLS_HTTP_BODY_CAP */
    jr_consult_policy_t consult;
    char last_target[JR_TOOLS_NAME_CAP]; /* method the last job addressed */
    cancel_entry_t cancelled[JR_TOOLS_CANCEL_SLOTS];
    char mcp_url[JR_CFG_MCP_URL_CAP];
    char mcp_key[JR_CFG_MCP_KEY_CAP];
    char job_tags[JR_CFG_JOB_TAGS_CAP];
} s_tools = {
    .lock = portMUX_INITIALIZER_UNLOCKED,
};

static void secure_zero(void *ptr, size_t len)
{
    volatile unsigned char *p = (volatile unsigned char *)ptr;
    while (len-- > 0U) {
        *p++ = 0U;
    }
}

static bool copy_bounded(char *dst, size_t cap, const char *src)
{
    if (dst == NULL || cap == 0U || src == NULL) {
        return false;
    }
    size_t len = strnlen(src, cap);
    if (len >= cap) {
        dst[0] = '\0';
        return false;
    }
    memcpy(dst, src, len + 1U);
    return true;
}

static bool cancellation_matches(const cancel_entry_t *entry,
                                 const owned_job_t *job)
{
    if (!entry->used) {
        return false;
    }
    if (entry->call_id_text[0] != '\0' && job->call_id_text[0] != '\0') {
        return strcmp(entry->call_id_text, job->call_id_text) == 0;
    }
    return entry->call_id != 0U && entry->call_id == job->call_id;
}

static bool job_cancelled(const owned_job_t *job, bool consume)
{
    if (job->spoken_approved) return false;
    bool found = false;
    taskENTER_CRITICAL(&s_tools.lock);
    for (size_t i = 0; i < JR_TOOLS_CANCEL_SLOTS; ++i) {
        if (cancellation_matches(&s_tools.cancelled[i], job)) {
            found = true;
            if (consume) {
                memset(&s_tools.cancelled[i], 0, sizeof(s_tools.cancelled[i]));
            }
            break;
        }
    }
    taskEXIT_CRITICAL(&s_tools.lock);
    return found;
}

static bool job_stale(const owned_job_t *job)
{
    if (job->spoken_approved) return false;
    uint32_t current;
    taskENTER_CRITICAL(&s_tools.lock);
    current = s_tools.session_gen;
    taskEXIT_CRITICAL(&s_tools.lock);
    /* Generation zero means the composition root has not enabled filtering;
     * SESSION_ANY marks a job the device owns, which no session can orphan. */
    return current != 0U && job->session_gen != JR_TOOLS_SESSION_ANY &&
           job->session_gen != current;
}

static void set_error_json(jr_tool_result_t *result, jr_tool_status_t status)
{
    const char *code = "internal_error";
    const char *message = "Tool execution failed";
    switch (status) {
    case JR_TOOL_STATUS_UNKNOWN_TOOL:
        code = "unknown_tool"; message = "Tool is not allowlisted"; break;
    case JR_TOOL_STATUS_INVALID_ARGS:
        code = "invalid_args"; message = "Tool arguments are invalid"; break;
    case JR_TOOL_STATUS_NOT_CONFIGURED:
        code = "not_configured"; message = "JarvisMCP is not configured"; break;
    case JR_TOOL_STATUS_CANCELLED:
        code = "cancelled"; message = "Tool call was cancelled"; break;
    case JR_TOOL_STATUS_STALE:
        code = "stale_session"; message = "Tool call belongs to an old session"; break;
    case JR_TOOL_STATUS_NETWORK_ERROR:
        code = "network_error"; message = "JarvisMCP request failed"; break;
    case JR_TOOL_STATUS_HTTP_ERROR:
        code = "http_error"; message = "JarvisMCP rejected the request"; break;
    case JR_TOOL_STATUS_BAD_RESPONSE:
        code = "bad_response"; message = "JarvisMCP returned an invalid response"; break;
    case JR_TOOL_STATUS_UNAVAILABLE:
        code = "unavailable";
        message = strcmp(result->name, SPOKEN_JOB_NAME) == 0
            ? "This gateway route does not support starting spoken jobs"
            : "Tool unavailable";
        break;
    case JR_TOOL_STATUS_RATE_LIMITED:
        code = "rate_limited"; message = "Tool is cooling down"; break;
    case JR_TOOL_STATUS_BOARD_UNREACHABLE:
        code = "board_unreachable"; message = "The board could not be reached"; break;
    case JR_TOOL_STATUS_BOARD_NOT_FOUND:
        code = "board_not_found"; message = "The configured board project does not exist"; break;
    case JR_TOOL_STATUS_BOARD_ARCHIVED:
        code = "board_archived"; message = "The configured board project is archived"; break;
    case JR_TOOL_STATUS_INTERNAL_ERROR:
    case JR_TOOL_STATUS_OK:
    default:
        break;
    }
    result->status = status;
    if (strcmp(result->name, "second_opinion") == 0) {
        /* An interrupted result may already contain a complete answer. */
        secure_zero(result->response_json, sizeof(result->response_json));
        const char *reason = status == JR_TOOL_STATUS_RATE_LIMITED ? "Consult cooling down"
                           : status == JR_TOOL_STATUS_INVALID_ARGS ? "Invalid consult question"
                           : "Second opinion unavailable";
        (void)snprintf(result->response_json, sizeof(result->response_json),
                       "{\"error\":{\"code\":\"%s\",\"message\":\"%s. "
                       "Answer directly without retrying.\",\"retryable\":false}}",
                       code, reason);
        return;
    }
    (void)snprintf(result->response_json, sizeof(result->response_json),
                   "{\"error\":{\"code\":\"%s\",\"message\":\"%s\"}}",
                   code, message);
}

static void init_result(const owned_job_t *job, jr_tool_result_t *result)
{
    memset(result, 0, sizeof(*result));
    result->call_id = job->call_id;
    result->session_gen = job->session_gen;
    (void)copy_bounded(result->call_id_text, sizeof(result->call_id_text),
                       job->call_id_text);
    (void)copy_bounded(result->name, sizeof(result->name), job->name);
    set_error_json(result, JR_TOOL_STATUS_INTERNAL_ERROR);
}

static void publish_result(const jr_tool_result_t *result, jr_tool_result_t *discarded)
{
    if (xQueueSend(s_tools.results, result, 0) == pdTRUE) {
        return;
    }
    /* A stalled owner cannot pin unbounded memory. Preserve the newest result,
     * which is the one most likely to belong to the current session. */
    (void)xQueueReceive(s_tools.results, discarded, 0);
    (void)xQueueSend(s_tools.results, result, 0);
}

static bool snapshot_config(char *url, size_t url_cap, char *key, size_t key_cap,
                            uint32_t *out_gen, char *job_tags)
{
    bool copied;
    uint32_t gen;
    taskENTER_CRITICAL(&s_tools.lock);
    copied = copy_bounded(url, url_cap, s_tools.mcp_url) &&
             copy_bounded(key, key_cap, s_tools.mcp_key);
    gen = s_tools.config_gen;
    if (job_tags != NULL) strcpy(job_tags, s_tools.job_tags);
    taskEXIT_CRITICAL(&s_tools.lock);
    if (out_gen != NULL) {
        *out_gen = gen;
    }
    return copied && strncmp(url, "https://", 8U) == 0 && url[8] != '\0' &&
           key[0] != '\0';
}

static uint32_t current_config_gen(void)
{
    taskENTER_CRITICAL(&s_tools.lock);
    const uint32_t gen = s_tools.config_gen;
    taskEXIT_CRITICAL(&s_tools.lock);
    return gen;
}

/* A gateway body larger than JR_TOOLS_HTTP_BODY_CAP. It used to end as a
 * silent bad_response on an HTTP 200; now one log line names the method (never
 * its arguments) and the sizes, the counter moves, and the model gets a
 * bounded answer that says the result was too large and to narrow the
 * request. */
static void note_oversize(const char *tool, const char *args_json,
                          int64_t announced, size_t bytes_read, size_t cap,
                          jr_tool_result_t *result)
{
    char target[JR_TOOLS_NAME_CAP];
    char line[160];
    (void)jr_tools_target_name(tool, args_json, target, sizeof target);
    (void)jr_tools_describe_oversize(line, sizeof line, tool, target, announced,
                                     bytes_read, cap);
    ESP_LOGW(TAG, "%s", line);
    (void)jr_tools_oversize_result(result->response_json,
                                   sizeof(result->response_json), announced,
                                   bytes_read);
    taskENTER_CRITICAL(&s_tools.lock);
    s_tools.oversize++;
    taskEXIT_CRITICAL(&s_tools.lock);
}

static void record_target(const char *tool, const char *args_json)
{
    char target[JR_TOOLS_NAME_CAP];
    (void)jr_tools_target_name(tool, args_json, target, sizeof target);
    taskENTER_CRITICAL(&s_tools.lock);
    memcpy(s_tools.last_target, target, sizeof s_tools.last_target);
    taskEXIT_CRITICAL(&s_tools.lock);
}

uint32_t jr_tools_oversize_count(void)
{
    taskENTER_CRITICAL(&s_tools.lock);
    const uint32_t count = s_tools.oversize;
    taskEXIT_CRITICAL(&s_tools.lock);
    return count;
}

void jr_tools_last_target(char *out, size_t out_cap)
{
    if (out == NULL || out_cap == 0U) {
        return;
    }
    taskENTER_CRITICAL(&s_tools.lock);
    strncpy(out, s_tools.last_target, out_cap - 1U);
    taskEXIT_CRITICAL(&s_tools.lock);
    out[out_cap - 1U] = '\0';
}

static uint32_t consult_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

void jr_tools_consult_stats(jr_consult_policy_t *out, uint32_t *wait_ms)
{
    taskENTER_CRITICAL(&s_tools.lock);
    const jr_consult_policy_t snapshot = s_tools.consult;
    const uint32_t now = consult_now_ms();
    taskEXIT_CRITICAL(&s_tools.lock);
    if (out) *out = snapshot;
    if (wait_ms) *wait_ms = jr_consult_wait_ms(&snapshot, now);
}

static bool response_from_mcp(const char *raw, jr_tool_result_t *result)
{
    /* Diagnostic, added because every tool call was returning bad_response on
     * an HTTP 200 and nothing said why. Three distinct failures all collapsed
     * into one status: unparseable JSON, a non-object root, and a normalized
     * result too large for the 3072-byte response buffer. The upstream payload
     * measured only ~1.7 KB, so "too big" was a guess — this replaces the
     * guess with the number. Body is tool output, not credentials, and it is
     * capped hard at 160 characters. */
    const size_t raw_len = raw ? strlen(raw) : 0U;
    cJSON *root = cJSON_Parse(raw);
    if (root == NULL || !cJSON_IsObject(root)) {
        ESP_LOGE(TAG, "mcp parse failed: %s len=%u head=\"%.160s\"",
                 root == NULL ? "not JSON" : "root not an object",
                 (unsigned)raw_len, raw ? raw : "");
        cJSON_Delete(root);
        return false;
    }
    cJSON *upstream = cJSON_GetObjectItemCaseSensitive(root, "result");
    /* Typed gateways historically wrapped payloads in {"result":...}; the
     * current device endpoint may return the bounded result object directly.
     * Normalize both shapes for Gemini instead of treating HTTP 200 as a
     * transport failure. */
    if (upstream == NULL) {
        upstream = root;
    }

    jr_tools_project_info_t info = {0};
    bool ok = jr_tools_project_json(upstream, result->response_json,
                                    sizeof(result->response_json), &info);
    if (ok && info.truncated) {
        ESP_LOGW(TAG,
                 "mcp result projected on device: raw=%u out=%u cap=%u tier=%d fallback=%d",
                 (unsigned)raw_len, (unsigned)strlen(result->response_json),
                 (unsigned)sizeof(result->response_json), info.tier_index,
                 info.used_fallback ? 1 : 0);
    } else if (!ok) {
        ESP_LOGE(TAG, "mcp result projection failed: raw=%u cap=%u",
                 (unsigned)raw_len, (unsigned)sizeof(result->response_json));
    }
    cJSON_Delete(root);
    return ok;
}

/* A 2xx or a projected/truncated response is not evidence of an approved
 * mutation. Only the fixed program's explicit acknowledgement will do. */
static jr_tool_status_t receive_mcp_body(char *raw, size_t len,
                                        const char *work_item_id,
                                        jr_tool_result_t *result)
{
    raw[len] = '\0';
    if (work_item_id == NULL) {
        return response_from_mcp(raw, result) ? JR_TOOL_STATUS_OK
                                             : JR_TOOL_STATUS_BAD_RESPONSE;
    }

    cJSON *root = cJSON_ParseWithOpts(raw, NULL, true);
    const cJSON *payload = cJSON_GetObjectItemCaseSensitive(root, "result");
    if (payload == NULL) payload = root;
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(payload, "id");
    const cJSON *status = cJSON_GetObjectItemCaseSensitive(payload, "status");
    const cJSON *state = cJSON_GetObjectItemCaseSensitive(payload, "state");
    const bool valid = !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(root, "ok")) &&
        !cJSON_GetObjectItemCaseSensitive(root, "error") &&
        !cJSON_GetObjectItemCaseSensitive(payload, "error");
    const bool queued = valid && cJSON_IsString(id) && strcmp(id->valuestring, work_item_id) == 0 &&
        cJSON_IsString(status) && strcmp(status->valuestring, "queued") == 0;
    jr_tool_status_t failure = JR_TOOL_STATUS_BAD_RESPONSE;
    if (valid && cJSON_IsString(state)) {
        if (strcmp(state->valuestring, "unreachable") == 0) failure = JR_TOOL_STATUS_BOARD_UNREACHABLE;
        else if (strcmp(state->valuestring, "unknown_project") == 0) failure = JR_TOOL_STATUS_BOARD_NOT_FOUND;
        else if (strcmp(state->valuestring, "archived_project") == 0) failure = JR_TOOL_STATUS_BOARD_ARCHIVED;
    }
    cJSON_Delete(root);
    if (!queued) return failure;
    (void)snprintf(result->response_json, sizeof result->response_json,
                   "{\"result\":{\"id\":\"%s\",\"status\":\"queued\"}}", work_item_id);
    return JR_TOOL_STATUS_OK;
}

static char *build_request_body(bool typed, const char *tool_name,
                                const char *args_json, const char *code,
                                bool physical_confirmed,
                                const char *request_id)
{
    cJSON *request = cJSON_CreateObject();
    if (request == NULL) {
        return NULL;
    }
    if (typed) {
        cJSON *args = strcmp(tool_name, "execute_tool") == 0
            ? jr_tools_execute_args(args_json)
            : cJSON_Parse(args_json != NULL ? args_json : "{}");
        if (!cJSON_IsObject(args) ||
            !cJSON_AddStringToObject(request, "tool", tool_name)) {
            cJSON_Delete(args);
            cJSON_Delete(request);
            return NULL;
        }
        cJSON_AddItemToObject(request, "args", args);
        if (physical_confirmed) {
            if (request_id == NULL || request_id[0] == '\0' ||
                !cJSON_AddStringToObject(request, "request_id", request_id)) {
                cJSON_Delete(request);
                return NULL;
            }
            cJSON *confirmation = cJSON_AddObjectToObject(request,
                                                          "confirmation");
            if (confirmation == NULL ||
                !cJSON_AddBoolToObject(confirmation, "approved", true) ||
                !cJSON_AddStringToObject(confirmation, "source", "touch")) {
                cJSON_Delete(request);
                return NULL;
            }
        }
    } else if (!cJSON_AddStringToObject(request, "code", code)) {
        cJSON_Delete(request);
        return NULL;
    }
    char *body = cJSON_PrintUnformatted(request);
    cJSON_Delete(request);
    return body;
}

/* One tools_task-owned persistent HTTPS client for JarvisMCP keep-alive.
 * Never touched from any other task; auto-invalidated on config reload,
 * transport/HTTP error, or 45 s idle so TLS RAM is released during rest. */
static esp_http_client_handle_t s_mcp_client;
static uint32_t s_mcp_client_gen;
static int64_t  s_mcp_client_last_used_us;

static void mcp_client_close(void)
{
    if (s_mcp_client != NULL) {
        esp_http_client_cleanup(s_mcp_client);
        s_mcp_client = NULL;
        s_mcp_client_gen = 0U;
        s_mcp_client_last_used_us = 0;
    }
}

static void mcp_client_maybe_expire(void)
{
    if (s_mcp_client == NULL) {
        return;
    }
    const uint32_t gen = current_config_gen();
    const int64_t now_us = esp_timer_get_time();
    if (gen != s_mcp_client_gen ||
        (now_us - s_mcp_client_last_used_us) >= JR_TOOLS_KEEPALIVE_IDLE_US) {
        ESP_LOGI(TAG, "closing idle/stale mcp keep-alive handle (cfg_changed=%d)",
                 gen != s_mcp_client_gen ? 1 : 0);
        mcp_client_close();
    }
}

static jr_tool_status_t post_tool(const owned_job_t *job, char *code,
                                  size_t code_cap, const char *request_id,
                                  jr_tool_result_t *result)
{
    const bool spoken = job->spoken_approved;
    const char *tool_name = job->name;
    const char *args_json = spoken ? NULL : job->args_json;
    const char *work_item_id = spoken ? job->spoken.work_item_id : NULL;
    char url[JR_CFG_MCP_URL_CAP] = {0};
    char key[JR_CFG_MCP_KEY_CAP] = {0};
    char auth[JR_CFG_MCP_KEY_CAP + 8U] = {0};
    uint32_t cfg_gen = 0U;
    char job_tags[JR_CFG_JOB_TAGS_CAP];
    _Static_assert(JR_CFG_JOB_TAGS_CAP == JR_TOOLS_JOB_TAGS_CAP, "job tags must fit the program");
    if (!snapshot_config(url, sizeof(url), key, sizeof(key), &cfg_gen,
                         spoken ? job_tags : NULL)) {
        secure_zero(key, sizeof(key));
        mcp_client_close();
        return JR_TOOL_STATUS_NOT_CONFIGURED;
    }

    const bool typed = strstr(url, "/device/v1/invoke") != NULL;
    if (typed && strcmp(tool_name, "board_poll") == 0) {
        /* Enforce the local read-only poll; do not invoke a server-owned
         * tool with the old scheduler's name. */
        secure_zero(key, sizeof key);
        return JR_TOOL_STATUS_UNAVAILABLE;
    }
    if (spoken) {
        /* The typed device route takes no JS and does not advertise an
         * approved spoken-job mutation. Never switch routes or credentials. */
        const size_t len = strlen(url);
        if (typed || len < 4U || strcmp(url + len - 4U, "/act") != 0) {
            secure_zero(key, sizeof key);
            return JR_TOOL_STATUS_UNAVAILABLE;
        }
        if (cfg_gen != job->spoken.config_gen) {
            secure_zero(key, sizeof key);
            return JR_TOOL_STATUS_NOT_CONFIGURED;
        }
        if (jr_tools_build_spoken_job_code(job->spoken.project_id,
                                          job->spoken.goal, work_item_id,
                                          job_tags, code, code_cap) != JR_TOOL_TEMPLATE_OK) {
            secure_zero(key, sizeof key);
            return JR_TOOL_STATUS_INTERNAL_ERROR;
        }
    }
    char *body = build_request_body(typed, tool_name, args_json, code,
                                    job->physical_confirmed, request_id);
    if (body == NULL) {
        secure_zero(key, sizeof(key));
        return JR_TOOL_STATUS_INTERNAL_ERROR;
    }

    /* Drop any cached handle whose config changed or whose idle budget elapsed. */
    mcp_client_maybe_expire();
    if (s_mcp_client != NULL && s_mcp_client_gen != cfg_gen) {
        mcp_client_close();
    }

    (void)snprintf(auth, sizeof(auth), "Bearer %s", key);
    secure_zero(key, sizeof(key));

    jr_tool_status_t outcome = JR_TOOL_STATUS_NETWORK_ERROR;
    const size_t body_len = strlen(body);

    for (int attempt = 0; attempt < 2; ++attempt) {
        const bool reused = (s_mcp_client != NULL);
        if (s_mcp_client == NULL) {
            esp_http_client_config_t config = {
                .url = url,
                .method = HTTP_METHOD_POST,
                .crt_bundle_attach = esp_crt_bundle_attach,
                .timeout_ms = JR_TOOLS_HTTP_TIMEOUT_MS,
                .disable_auto_redirect = true,
                .keep_alive_enable = true,
                .keep_alive_idle = 30,
                .keep_alive_interval = 5,
                .keep_alive_count = 3,
                .buffer_size = 1024,
                .buffer_size_tx = 1024,
            };
            s_mcp_client = esp_http_client_init(&config);
            if (s_mcp_client == NULL) {
                outcome = JR_TOOL_STATUS_INTERNAL_ERROR;
                break;
            }
            s_mcp_client_gen = cfg_gen;
            esp_err_t header_err = esp_http_client_set_header(
                s_mcp_client, "Content-Type", "application/json");
            if (header_err == ESP_OK) {
                header_err = esp_http_client_set_header(
                    s_mcp_client, "Authorization", auth);
            }
            if (header_err != ESP_OK) {
                mcp_client_close();
                outcome = JR_TOOL_STATUS_NETWORK_ERROR;
                break;
            }
        }

        esp_http_client_handle_t client = s_mcp_client;
        result->http_status = 0;
        outcome = JR_TOOL_STATUS_NETWORK_ERROR;
        bool keep_conn = false;

        esp_err_t err = esp_http_client_open(client, (int)body_len);
        size_t sent = 0U;
        if (err == ESP_OK) {
            while (sent < body_len) {
                int written = esp_http_client_write(client, body + sent,
                                                    (int)(body_len - sent));
                if (written <= 0) {
                    break;
                }
                sent += (size_t)written;
            }
        }
        int64_t announced = -1;
        if (err == ESP_OK && sent == body_len) {
            announced = esp_http_client_fetch_headers(client);
            result->http_status = esp_http_client_get_status_code(client);
        }

        /* A stale keep-alive socket commonly surfaces as open/write failure or
         * immediate EOF (announced < 0, http_status == 0) on the reused handle.
         * Tear it down and reconnect once cleanly. */
        if (!spoken && reused && attempt == 0 &&
            (err != ESP_OK || sent < body_len ||
             (announced < 0 && result->http_status == 0))) {
            ESP_LOGI(TAG, "mcp keep-alive stale (err=%d sent=%u/%u status=%d), reconnecting",
                     (int)err, (unsigned)sent, (unsigned)body_len,
                     result->http_status);
            mcp_client_close();
            continue;
        }

        if (err == ESP_OK && sent == body_len &&
            (result->http_status > 0 || (!spoken && announced >= 0))) {
            if (result->http_status < 200 || result->http_status >= 300) {
                outcome = JR_TOOL_STATUS_HTTP_ERROR;
            } else if (announced > (int64_t)JR_TOOLS_HTTP_BODY_CAP) {
                note_oversize(tool_name, args_json, announced, 0U,
                              JR_TOOLS_HTTP_BODY_CAP, result);
                outcome = spoken ? JR_TOOL_STATUS_BAD_RESPONSE : JR_TOOL_STATUS_OK;
            } else {
                /* Prefer 32 KB strictly in PSRAM (0 B internal SRAM). If PSRAM
                 * allocation fails, fall back cleanly to the 8 KB cap. */
                size_t body_cap = JR_TOOLS_HTTP_BODY_CAP;
                char *raw = (char *)heap_caps_malloc(
                    body_cap + 1U,
                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                bool fallback_oversize = false;
                if (raw == NULL) {
                    body_cap = JR_TOOLS_HTTP_BODY_CAP_FALLBACK;
                    if (announced > (int64_t)body_cap) {
                        fallback_oversize = true;
                    } else {
                        raw = (char *)malloc(body_cap + 1U);
                    }
                }
                if (fallback_oversize) {
                    note_oversize(tool_name, args_json, announced, 0U,
                                  body_cap, result);
                    outcome = spoken ? JR_TOOL_STATUS_BAD_RESPONSE : JR_TOOL_STATUS_OK;
                } else if (raw == NULL) {
                    outcome = JR_TOOL_STATUS_INTERNAL_ERROR;
                } else {
                    size_t have = 0U;
                    bool overflow = false;
                    for (;;) {
                        /* Never ask for more bytes than announced: on a
                         * keep-alive socket, reading past Content-Length waits
                         * out the full HTTP timeout. */
                        if ((announced > 0 && have >= (size_t)announced) ||
                            (announced == 0 && have == 0U &&
                             esp_http_client_is_complete_data_received(client))) {
                            outcome = receive_mcp_body(raw, have, work_item_id, result);
                            break;
                        }
                        size_t room = body_cap - have;
                        if (announced > 0 && (size_t)announced - have < room) {
                            room = (size_t)announced - have;
                        }
                        if (room == 0U) {
                            char extra;
                            int got = esp_http_client_read(client, &extra, 1);
                            if (got > 0) {
                                overflow = true;
                            } else if (got == 0 &&
                                       (!spoken ||
                                        esp_http_client_is_complete_data_received(client))) {
                                outcome = receive_mcp_body(raw, have, work_item_id, result);
                            }
                            break;
                        }
                        int got = esp_http_client_read(client, raw + have, (int)room);
                        if (got < 0) {
                            outcome = JR_TOOL_STATUS_NETWORK_ERROR;
                            break;
                        }
                        if (got == 0) {
                            if (!spoken || esp_http_client_is_complete_data_received(client)) {
                                outcome = receive_mcp_body(raw, have, work_item_id, result);
                            }
                            break;
                        }
                        have += (size_t)got;
                        if (esp_http_client_is_complete_data_received(client)) {
                            outcome = receive_mcp_body(raw, have, work_item_id, result);
                            break;
                        }
                    }
                    if (overflow) {
                        note_oversize(tool_name, args_json, announced,
                                      body_cap + 1U, body_cap, result);
                        outcome = spoken ? JR_TOOL_STATUS_BAD_RESPONSE : JR_TOOL_STATUS_OK;
                    } else if (outcome == JR_TOOL_STATUS_OK &&
                               esp_http_client_is_complete_data_received(client)) {
                        keep_conn = true;
                    }
                    secure_zero(raw, have < body_cap ? have + 1U : body_cap + 1U);
                    free(raw);
                }
            }
        }

        if (keep_conn) {
            s_mcp_client_last_used_us = esp_timer_get_time();
        } else {
            mcp_client_close();
        }
        /* A missing response may mean the create already committed. Retry
         * only a transport error, once, with the same serialized body. */
        if (!spoken || outcome != JR_TOOL_STATUS_NETWORK_ERROR) break;
    }

    secure_zero(auth, sizeof(auth));
    secure_zero(body, body_len);
    free(body);
    return outcome;
}

/* The weather glance does not go through the gateway: Open-Meteo is public and
 * keyless, so one direct HTTPS GET serves it, with no Authorization header and
 * no gateway configuration. The body (bounded, measured ~2 KB) is projected to
 * the compact JSON weather_apply_result reads. Same TLS bundle, same timeout,
 * same single worker as post_tool. */
static jr_tool_status_t fetch_weather(jr_tool_result_t *result)
{
    esp_http_client_config_t config = {
        .url = JR_WEATHER_URL,
        .method = HTTP_METHOD_GET,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = JR_TOOLS_HTTP_TIMEOUT_MS,
        .disable_auto_redirect = true,
        .buffer_size = 1024,
        .buffer_size_tx = 1024,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        return JR_TOOL_STATUS_INTERNAL_ERROR;
    }
    /* Off the task stack, and off internal RAM when PSRAM exists: the TLS
     * session is what needs the contiguous internal block. */
    char *raw = (char *)heap_caps_malloc(JR_WEATHER_BODY_CAP + 1U,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (raw == NULL) {
        raw = (char *)malloc(JR_WEATHER_BODY_CAP + 1U);
    }
    jr_tool_status_t outcome = JR_TOOL_STATUS_NETWORK_ERROR;
    size_t have = 0U;
    if (raw == NULL) {
        outcome = JR_TOOL_STATUS_INTERNAL_ERROR;
    } else if (esp_http_client_open(client, 0) == ESP_OK) {
        const int64_t announced = esp_http_client_fetch_headers(client);
        result->http_status = esp_http_client_get_status_code(client);
        if (result->http_status < 200 || result->http_status >= 300) {
            outcome = JR_TOOL_STATUS_HTTP_ERROR;
        } else if (announced > (int64_t)JR_WEATHER_BODY_CAP) {
            ESP_LOGE(TAG, "weather: body too large announced=%lld cap=%u",
                     (long long)announced, (unsigned)JR_WEATHER_BODY_CAP);
            outcome = JR_TOOL_STATUS_BAD_RESPONSE;
        } else {
            for (;;) {
                /* One byte past the cap is read to tell "exactly full" from
                 * "too big"; a body that does not fit is rejected. Never ask
                 * for more than the server announced: on a keep-alive
                 * connection a read past the body waits out the whole 35 s
                 * timeout (measured on the device: a 2 KB answer took 36.8 s). */
                size_t want = JR_WEATHER_BODY_CAP + 1U - have;
                if (announced > 0 && (size_t)announced - have < want) {
                    want = (size_t)announced - have;
                }
                const int got = want == 0U ? 0 : esp_http_client_read(
                    client, raw + have, (int)want);
                if (got < 0) {
                    outcome = JR_TOOL_STATUS_NETWORK_ERROR;
                    break;
                }
                have += (size_t)got;
                if (have > JR_WEATHER_BODY_CAP) {
                    ESP_LOGE(TAG, "weather: body too large read=%u cap=%u",
                             (unsigned)have, (unsigned)JR_WEATHER_BODY_CAP);
                    outcome = JR_TOOL_STATUS_BAD_RESPONSE;
                    break;
                }
                if (got == 0 || (announced > 0 && have >= (size_t)announced) ||
                    esp_http_client_is_complete_data_received(client)) {
                    const jr_weather_status_t ws = jr_weather_project(
                        raw, have, result->response_json,
                        sizeof(result->response_json));
                    if (ws != JR_WEATHER_OK) {
                        ESP_LOGE(TAG, "weather: projection failed (%d) bytes=%u",
                                 (int)ws, (unsigned)have);
                    }
                    outcome = ws == JR_WEATHER_OK ? JR_TOOL_STATUS_OK
                                                  : JR_TOOL_STATUS_BAD_RESPONSE;
                    break;
                }
            }
        }
    }
    esp_http_client_cleanup(client);
    free(raw);
    ESP_LOGI(TAG, "weather: open-meteo http=%d bytes=%u stack_free=%u",
             result->http_status, (unsigned)have,
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    return outcome;
}

/* For session-bound work cancellation and generation changes win races with
 * a completed request. A physical START commits even if Gemini leaves. */
static void settle_job(const owned_job_t *job, jr_tool_result_t *result,
                       jr_tool_status_t status)
{
    if (job_stale(job)) {
        set_error_json(result, JR_TOOL_STATUS_STALE);
    } else if (job_cancelled(job, true)) {
        set_error_json(result, JR_TOOL_STATUS_CANCELLED);
    } else if (status != JR_TOOL_STATUS_OK) {
        set_error_json(result, status);
    } else {
        result->status = JR_TOOL_STATUS_OK;
    }
}

/* The callback runs on the worker only, outside the tools lock. Cancellation
 * entries are consumed by settle_job so a late cancellation still wins. */
static bool consult_interrupted(void *ctx)
{
    const owned_job_t *job = ctx;
    return job_stale(job) || job_cancelled(job, false) ||
           !job->consult_allowed || !job->consult_allowed();
}

static void execute_consult(owned_job_t *job, jr_tool_result_t *result)
{
    char question[481] = {0};
    jr_tool_status_t status = JR_TOOL_STATUS_UNAVAILABLE;
    bool started = false;
    if (consult_interrupted(job)) goto done;
    if (!jr_consult_question(job->args_json, question, sizeof question)) {
        status = JR_TOOL_STATUS_INVALID_ARGS;
        goto done;
    }
    taskENTER_CRITICAL(&s_tools.lock);
    started = jr_consult_begin(&s_tools.consult, consult_now_ms());
    taskEXIT_CRITICAL(&s_tools.lock);
    if (!started) {
        status = JR_TOOL_STATUS_RATE_LIMITED;
        goto done;
    }

    /* Release idle gateway TLS state before opening the temporary socket. */
    mcp_client_close();
    status = jr_consult_run(question, result, consult_interrupted, job);
    /* An application gate closing alone must still resolve the model's call.
     * A real cancellation or stale generation is suppressed by settle_job. */
    if (status == JR_TOOL_STATUS_CANCELLED || consult_interrupted(job)) {
        status = JR_TOOL_STATUS_UNAVAILABLE;
    }
done:
    secure_zero(question, sizeof question);
    settle_job(job, result, status);
    if (started) {
        taskENTER_CRITICAL(&s_tools.lock);
        if (result->status == JR_TOOL_STATUS_CANCELLED ||
            result->status == JR_TOOL_STATUS_STALE ||
            result->status == JR_TOOL_STATUS_UNAVAILABLE) {
            jr_consult_cancel(&s_tools.consult);
        } else {
            jr_consult_finish(&s_tools.consult, consult_now_ms(),
                              result->status == JR_TOOL_STATUS_OK);
        }
        taskEXIT_CRITICAL(&s_tools.lock);
    }
}

static void reject_job(worker_storage_t *worker, jr_tool_refusals_t *refusals,
                       jr_tool_rejection_t reason)
{
    const owned_job_t *job = &worker->job;
    jr_tool_result_t *result = &worker->result;
    const char *line = job->args_json;
    if (!job->oversize_key) {
        jr_tools_describe_rejection(worker->code, sizeof worker->code, job->name,
                                    job->args_json, reason);
        line = worker->code;
    }
    const bool policy_denied = reason == JR_TOOL_REJECT_NOT_PERMITTED ||
                               reason == JR_TOOL_REJECT_BOARD_READ_ONLY;
    const char *code = reason == JR_TOOL_REJECT_BOARD_READ_ONLY ? "board_read_only"
                     : policy_denied ? "unknown_tool"
                     : reason == JR_TOOL_REJECT_TOO_LONG ? "args_too_long" : "invalid_args";
    result->status = policy_denied ? JR_TOOL_STATUS_UNKNOWN_TOOL : JR_TOOL_STATUS_INVALID_ARGS;
    const uint64_t key = job->oversize_key ? job->oversize_key
        : jr_tools_call_key(job->name, job->args_json);
    const bool repeated = jr_tools_refusal_seen(refusals, job->session_gen, job->turn, key);
    const char *message = jr_tools_rejection_message(reason,
        repeated && reason != JR_TOOL_REJECT_BOARD_READ_ONLY);
    (void)snprintf(result->response_json, sizeof result->response_json,
                   "{\"error\":{\"code\":\"%s\",\"message\":\"%s\",\"retryable\":%s}}",
                   code, message, repeated || reason == JR_TOOL_REJECT_BOARD_READ_ONLY
                       ? "false" : "true");
    ESP_LOGW(TAG, "%s", line);
}

static void execute_job(worker_storage_t *worker, jr_tool_refusals_t *refusals)
{
    owned_job_t *job = &worker->job;
    jr_tool_result_t *result = &worker->result;
    if (job_stale(job)) {
        set_error_json(result, JR_TOOL_STATUS_STALE);
        return;
    }
    if (job_cancelled(job, true)) {
        set_error_json(result, JR_TOOL_STATUS_CANCELLED);
        return;
    }
    if (job->spoken_approved) {
        record_target("coordination.createWorkItem", NULL);
        settle_job(job, result, post_tool(job, worker->code, sizeof worker->code,
                                         NULL, result));
        return;
    }
    if (job->oversize_key) {
        reject_job(worker, refusals, JR_TOOL_REJECT_TOO_LONG);
        return;
    }
    if (strcmp(job->name, "second_opinion") == 0) {
        record_target(job->name, job->args_json);
        execute_consult(job, result);
        return;
    }
    if (strcmp(job->name, JR_WEATHER_JOB_NAME) == 0) {
        record_target(job->name, job->args_json);
        settle_job(job, result, fetch_weather(result));
        return;
    }

    jr_tool_rejection_t rejection;
    jr_tool_template_status_t template_status =
        jr_tools_build_code(job->name, job->args_json, worker->code,
                            sizeof worker->code, &rejection);
    if (rejection != JR_TOOL_REJECT_NONE) {
        reject_job(worker, refusals, rejection);
        return;
    }
    if (template_status != JR_TOOL_TEMPLATE_OK) {
        set_error_json(result, template_status == JR_TOOL_TEMPLATE_UNKNOWN_TOOL
                                    ? JR_TOOL_STATUS_UNKNOWN_TOOL
                                    : JR_TOOL_STATUS_INTERNAL_ERROR);
        return;
    }
    record_target(job->name, job->args_json);

    char request_id[JR_TOOLS_REQUEST_ID_CAP] = {0};
    if (job->physical_confirmed &&
        !jr_tools_build_request_id(s_tools.boot_nonce, job->session_gen,
                                   job->call_id, job->call_id_text,
                                   request_id, sizeof(request_id))) {
        set_error_json(result, JR_TOOL_STATUS_INTERNAL_ERROR);
        return;
    }
    jr_tool_status_t status = post_tool(job, worker->code, sizeof worker->code,
                                       request_id[0] != '\0' ? request_id : NULL,
                                       result);
    secure_zero(request_id, sizeof(request_id));

    /* The old payload must never be sent into a new model session. */
    settle_job(job, result, status);
}

static void tools_task(void *arg)
{
    worker_storage_t *worker = arg;
    owned_job_t *job = &worker->job;
    jr_tool_result_t *result = &worker->result;
    jr_tool_refusals_t refusals = {0};
    for (;;) {
        const TickType_t wait = (s_mcp_client != NULL)
                                    ? pdMS_TO_TICKS(JR_TOOLS_IDLE_POLL_MS)
                                    : portMAX_DELAY;
        if (xQueueReceive(s_tools.jobs, job, wait) != pdTRUE) {
            mcp_client_maybe_expire();
            continue;
        }
        init_result(job, result);
        int64_t started_us = esp_timer_get_time();
        execute_job(worker, &refusals);
        int64_t elapsed_us = esp_timer_get_time() - started_us;
        result->duration_ms = elapsed_us > 0 ? (uint32_t)(elapsed_us / 1000) : 0U;
        publish_result(result, &worker->discarded);
        const char *safe_name = result->status == JR_TOOL_STATUS_UNKNOWN_TOOL ||
                                result->status == JR_TOOL_STATUS_INVALID_ARGS
                                    ? "refused" : job->name;
        ESP_LOGI(TAG, "tool=%s status=%s duration_ms=%lu http_status=%d",
                 safe_name, jr_tools_status_name(result->status),
                 (unsigned long)result->duration_ms, result->http_status);
        secure_zero(worker, sizeof *worker);
    }
}

static esp_err_t apply_config(const char *url, const char *key,
                              const char *project_id, const char *job_tags)
{
    char next_url[JR_CFG_MCP_URL_CAP] = {0};
    char next_key[JR_CFG_MCP_KEY_CAP] = {0};
    if (!copy_bounded(next_url, sizeof(next_url), url ? url : "") ||
        !copy_bounded(next_key, sizeof(next_key), key ? key : "")) {
        secure_zero(next_key, sizeof(next_key));
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t err = jr_cfg_validate(JR_CFG_JARVIS_MCP_URL, next_url);
    if (err == ESP_OK) {
        err = jr_cfg_validate(JR_CFG_JARVIS_MCP_KEY, next_key);
    }
    if (err == ESP_OK && job_tags != NULL) {
        err = jr_cfg_validate(JR_CFG_JOB_TAGS, job_tags);
    }
    if (err != ESP_OK) {
        secure_zero(next_key, sizeof(next_key));
        return err;
    }
    taskENTER_CRITICAL(&s_tools.lock);
    const char *project = project_id && !*project_id ? JR_TOOLS_BOARD_PROJECT_DEFAULT : project_id;
    if (strcmp(s_tools.mcp_url, next_url) != 0 || strcmp(s_tools.mcp_key, next_key) != 0 ||
        (project != NULL && strcmp(jr_tools_board_project(), project) != 0)) {
        memcpy(s_tools.mcp_url, next_url, sizeof next_url);
        secure_zero(s_tools.mcp_key, sizeof s_tools.mcp_key);
        memcpy(s_tools.mcp_key, next_key, sizeof next_key);
        if (project != NULL) (void)jr_tools_set_board_project(project);
        s_tools.config_gen++;
    }
    /* Tags are read at send time. A tags-only update neither drops an already
     * approved queue entry nor changes a request already being retried. */
    if (job_tags != NULL) strcpy(s_tools.job_tags, job_tags);
    taskEXIT_CRITICAL(&s_tools.lock);
    secure_zero(next_key, sizeof(next_key));
    return ESP_OK;
}

esp_err_t jr_tools_init(const jr_tools_config_t *config)
{
    if (s_tools.initialized) {
        return ESP_OK;
    }

    jr_net_config_t stored = {0};
    bool need_stored = config == NULL || config->mcp_url == NULL ||
                       config->mcp_key == NULL;
    if (need_stored) {
        /* Absence is a supported state. Never log or expose the loaded values. */
        (void)jr_cfg_load(&stored, JR_CFG_VIEW_INTERNAL);
    }
    const char *url = (config != NULL && config->mcp_url != NULL)
                          ? config->mcp_url : stored.jarvis_mcp_url;
    const char *key = (config != NULL && config->mcp_key != NULL)
                          ? config->mcp_key : stored.jarvis_mcp_key;

    s_tools.jobs = tools_queue_create(JR_TOOLS_JOB_QUEUE_DEPTH,
                                      sizeof(owned_job_t));
    s_tools.results = tools_queue_create(JR_TOOLS_RESULT_QUEUE_DEPTH,
                                         sizeof(jr_tool_result_t));
    if (s_tools.jobs == NULL || s_tools.results == NULL) {
        tools_queue_delete(s_tools.jobs);
        tools_queue_delete(s_tools.results);
        s_tools.jobs = NULL;
        s_tools.results = NULL;
        secure_zero(&stored, sizeof(stored));
        ESP_LOGE(TAG,
                 "queue allocation failed (psram=%d internal_free=%u psram_free=%u)",
                 JR_TOOLS_QUEUE_WITH_CAPS,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = apply_config(url, key, need_stored ? stored.board_project : NULL,
                                 need_stored ? stored.job_tags : NULL);
    if (err != ESP_OK) {
        tools_queue_delete(s_tools.jobs);
        tools_queue_delete(s_tools.results);
        s_tools.jobs = NULL;
        s_tools.results = NULL;
        secure_zero(&stored, sizeof(stored));
        return err;
    }
    s_tools.boot_nonce = esp_random();
    if (s_tools.boot_nonce == 0U) {
        s_tools.boot_nonce = esp_random() ^ (uint32_t)esp_timer_get_time();
    }
    if (s_tools.boot_nonce == 0U) {
        /* Zero is reserved as an invalid namespace. This fallback is only for
         * the vanishingly unlikely all-zero RNG/timer result. */
        s_tools.boot_nonce = 0x4a524e35U;
    }
    s_tools.session_gen = config != NULL ? config->initial_session_gen : 0U;
    s_tools.initialized = true;
    secure_zero(&stored, sizeof(stored));
    ESP_LOGI(TAG, "initialized (configured=%d)", jr_tools_is_configured());
    return ESP_OK;
}

esp_err_t jr_tools_start(void)
{
    if (!s_tools.initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_tools.task != NULL) {
        return ESP_OK;
    }
#if defined(CONFIG_SPIRAM) && CONFIG_SPIRAM
    worker_storage_t *worker = heap_caps_calloc(1, sizeof *worker,
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    worker_storage_t *worker = calloc(1, sizeof *worker);
#endif
    if (!worker) return ESP_ERR_NO_MEM;
    BaseType_t ok;
#if defined(CONFIG_FREERTOS_SUPPORT_STATIC_ALLOCATION) && \
    CONFIG_FREERTOS_SUPPORT_STATIC_ALLOCATION && \
    defined(CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM) && \
    CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM && defined(CONFIG_SPIRAM) && \
    CONFIG_SPIRAM
    ok = xTaskCreateWithCaps(tools_task, "jr_tools", JR_TOOLS_TASK_STACK,
                             worker, JR_TOOLS_TASK_PRIORITY, &s_tools.task,
                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
        s_tools.task = NULL;
        ok = xTaskCreate(tools_task, "jr_tools", JR_TOOLS_TASK_STACK, worker,
                         JR_TOOLS_TASK_PRIORITY, &s_tools.task);
    }
#else
    ok = xTaskCreate(tools_task, "jr_tools", JR_TOOLS_TASK_STACK, worker,
                     JR_TOOLS_TASK_PRIORITY, &s_tools.task);
#endif
    if (ok != pdPASS) {
        s_tools.task = NULL;
        free(worker);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t jr_tools_reload_config(void)
{
    if (!s_tools.initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    jr_net_config_t stored = {0};
    esp_err_t err = jr_cfg_load(&stored, JR_CFG_VIEW_INTERNAL);
    if (err == ESP_OK) {
        err = apply_config(stored.jarvis_mcp_url, stored.jarvis_mcp_key,
                           stored.board_project, stored.job_tags);
    }
    secure_zero(&stored, sizeof(stored));
    return err;
}

void jr_tools_copy_board_project(char out[JR_TOOLS_BOARD_PROJECT_CAP])
{
    taskENTER_CRITICAL(&s_tools.lock);
    strcpy(out, jr_tools_board_project());
    taskEXIT_CRITICAL(&s_tools.lock);
}

bool jr_tools_is_configured(void)
{
    char url[JR_CFG_MCP_URL_CAP];
    char key[JR_CFG_MCP_KEY_CAP];
    bool configured = snapshot_config(url, sizeof(url), key, sizeof(key), NULL, NULL);
    secure_zero(key, sizeof(key));
    return configured;
}

static esp_err_t prepare_job(owned_job_t *owned, const jr_tool_job_t *job,
                             const char *name)
{
    if (!s_tools.initialized || s_tools.task == NULL) return ESP_ERR_INVALID_STATE;
    if (job == NULL || name == NULL || name[0] == '\0' ||
        ((job->call_id_text == NULL || job->call_id_text[0] == '\0') &&
         job->call_id == 0U)) {
        return ESP_ERR_INVALID_ARG;
    }

    const char *id_text = job->call_id_text ? job->call_id_text : "";
    if (!copy_bounded(owned->call_id_text, sizeof owned->call_id_text, id_text) ||
        !copy_bounded(owned->name, sizeof owned->name, name)) {
        secure_zero(owned, sizeof *owned);
        return ESP_ERR_INVALID_SIZE;
    }
    owned->call_id = job->call_id;
    owned->session_gen = job->session_gen;
    owned->turn = job->turn;
    return ESP_OK;
}

static esp_err_t enqueue_job(owned_job_t *owned)
{
    BaseType_t queued = xQueueSend(s_tools.jobs, owned, 0);
    secure_zero(owned, sizeof *owned);
    return queued == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t jr_tools_submit(const jr_tool_job_t *job)
{
    const char *name = job != NULL ? job->name : NULL;
    if (name != NULL && strcmp(name, SPOKEN_JOB_NAME) == 0) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    owned_job_t owned = {0};
    const esp_err_t err = prepare_job(&owned, job, name);
    if (err != ESP_OK) return err;

    owned.physical_confirmed = job->physical_confirmed;
    owned.consult_allowed = job->consult_allowed;
    const char *args = (job->args_json && job->args_json[0]) ? job->args_json : "{}";
    if (args[0] == JR_TOOLS_CLIPPED_ARGS[0] ||
        !copy_bounded(owned.args_json, sizeof owned.args_json, args)) {
        owned.oversize_key = jr_tools_call_key(name, args);
        jr_tools_describe_rejection(owned.args_json, sizeof owned.args_json,
                                    name, args, JR_TOOL_REJECT_TOO_LONG);
    }
    return enqueue_job(&owned);
}

esp_err_t jr_tools_submit_spoken_job(const jr_tool_job_t *job, const char *goal,
                                     const char *work_item_id)
{
    if (!goal || !*goal || !work_item_id || !*work_item_id) return ESP_ERR_INVALID_ARG;
    owned_job_t owned = {0};
    const esp_err_t err = prepare_job(&owned, job, SPOKEN_JOB_NAME);
    if (err != ESP_OK) return err;

    if (!copy_bounded(owned.spoken.goal, sizeof owned.spoken.goal, goal) ||
        !copy_bounded(owned.spoken.work_item_id, sizeof owned.spoken.work_item_id,
                      work_item_id)) {
        secure_zero(&owned, sizeof owned);
        return ESP_ERR_INVALID_SIZE;
    }
    taskENTER_CRITICAL(&s_tools.lock);
    strcpy(owned.spoken.project_id, jr_tools_board_project());
    owned.spoken.config_gen = s_tools.config_gen;
    taskEXIT_CRITICAL(&s_tools.lock);
    owned.spoken_approved = true;
    return enqueue_job(&owned);
}

esp_err_t jr_tools_cancel(uint32_t call_id, const char *call_id_text)
{
    if (!s_tools.initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    const char *text = call_id_text ? call_id_text : "";
    size_t text_len = strnlen(text, JR_TOOLS_CALL_ID_TEXT_CAP);
    if ((call_id == 0U && text_len == 0U) ||
        text_len >= JR_TOOLS_CALL_ID_TEXT_CAP) {
        return text_len >= JR_TOOLS_CALL_ID_TEXT_CAP
                   ? ESP_ERR_INVALID_SIZE : ESP_ERR_INVALID_ARG;
    }

    taskENTER_CRITICAL(&s_tools.lock);
    size_t slot = JR_TOOLS_CANCEL_SLOTS;
    for (size_t i = 0; i < JR_TOOLS_CANCEL_SLOTS; ++i) {
        bool same_text = text_len > 0U && s_tools.cancelled[i].used &&
                         strcmp(s_tools.cancelled[i].call_id_text, text) == 0;
        bool same_number = text_len == 0U && call_id != 0U &&
                           s_tools.cancelled[i].used &&
                           s_tools.cancelled[i].call_id == call_id;
        if (same_text || same_number) {
            slot = i;
            break;
        }
        if (!s_tools.cancelled[i].used && slot == JR_TOOLS_CANCEL_SLOTS) {
            slot = i;
        }
    }
    if (slot == JR_TOOLS_CANCEL_SLOTS) {
        slot = s_tools.cancel_cursor++ % JR_TOOLS_CANCEL_SLOTS;
    }
    cancel_entry_t *entry = &s_tools.cancelled[slot];
    memset(entry, 0, sizeof(*entry));
    entry->used = true;
    entry->call_id = call_id;
    if (text_len > 0U) {
        memcpy(entry->call_id_text, text, text_len + 1U);
    }
    taskEXIT_CRITICAL(&s_tools.lock);
    return ESP_OK;
}

void jr_tools_set_session_generation(uint32_t session_gen)
{
    taskENTER_CRITICAL(&s_tools.lock);
    if (s_tools.session_gen != session_gen) {
        s_tools.session_gen = session_gen;
        memset(s_tools.cancelled, 0, sizeof(s_tools.cancelled));
        s_tools.cancel_cursor = 0U;
    }
    taskEXIT_CRITICAL(&s_tools.lock);
}

bool jr_tools_poll(jr_tool_result_t *out)
{
    return out != NULL && s_tools.results != NULL &&
           xQueueReceive(s_tools.results, out, 0) == pdTRUE;
}

const char *jr_tools_status_name(jr_tool_status_t status)
{
    static const char *const names[] = {
        [JR_TOOL_STATUS_OK] = "ok",
        [JR_TOOL_STATUS_UNKNOWN_TOOL] = "unknown_tool",
        [JR_TOOL_STATUS_INVALID_ARGS] = "invalid_args",
        [JR_TOOL_STATUS_NOT_CONFIGURED] = "not_configured",
        [JR_TOOL_STATUS_CANCELLED] = "cancelled",
        [JR_TOOL_STATUS_STALE] = "stale",
        [JR_TOOL_STATUS_NETWORK_ERROR] = "network_error",
        [JR_TOOL_STATUS_HTTP_ERROR] = "http_error",
        [JR_TOOL_STATUS_BAD_RESPONSE] = "bad_response",
        [JR_TOOL_STATUS_INTERNAL_ERROR] = "internal_error",
        [JR_TOOL_STATUS_UNAVAILABLE] = "unavailable",
        [JR_TOOL_STATUS_RATE_LIMITED] = "rate_limited",
        [JR_TOOL_STATUS_BOARD_UNREACHABLE] = "board_unreachable",
        [JR_TOOL_STATUS_BOARD_NOT_FOUND] = "board_not_found",
        [JR_TOOL_STATUS_BOARD_ARCHIVED] = "board_archived",
    };
    return status >= 0 && (size_t)status < sizeof(names) / sizeof(names[0]) &&
           names[status] != NULL ? names[status] : "unknown";
}
