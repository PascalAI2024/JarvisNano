/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * jr_tools — bounded asynchronous JarvisMCP function-tool worker.
 *
 * This component is deliberately narrower than a generic code executor. The
 * typed device route accepts only allowlisted tool names and JSON arguments;
 * legacy /act compatibility uses fixed, locally-owned templates. Model-supplied
 * code never crosses either path.
 */
#ifndef JR_TOOLS_JR_TOOLS_H
#define JR_TOOLS_JR_TOOLS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "jr_core/consult_policy.h"

#ifdef __cplusplus
extern "C" {
#endif

#define JR_TOOLS_CALL_ID_TEXT_CAP  96U
#define JR_TOOLS_NAME_CAP          48U
#define JR_TOOLS_ARGS_CAP          768U
#define JR_TOOLS_REQUEST_ID_CAP    97U
/* Leaves bounded headroom for Gemini's toolResponse envelope inside the
 * transport's 4096-byte TX slot, even when the original call id needs JSON
 * escaping. */
#define JR_TOOLS_RESPONSE_CAP      3072U

typedef enum {
    JR_TOOL_STATUS_OK = 0,
    JR_TOOL_STATUS_UNKNOWN_TOOL,
    JR_TOOL_STATUS_INVALID_ARGS,
    JR_TOOL_STATUS_NOT_CONFIGURED,
    JR_TOOL_STATUS_CANCELLED,
    JR_TOOL_STATUS_STALE,
    JR_TOOL_STATUS_NETWORK_ERROR,
    JR_TOOL_STATUS_HTTP_ERROR,
    JR_TOOL_STATUS_BAD_RESPONSE,
    JR_TOOL_STATUS_INTERNAL_ERROR,
    JR_TOOL_STATUS_UNAVAILABLE,
    JR_TOOL_STATUS_RATE_LIMITED,
    JR_TOOL_STATUS_BOARD_UNREACHABLE,
    JR_TOOL_STATUS_BOARD_NOT_FOUND,
    JR_TOOL_STATUS_BOARD_ARCHIVED,
} jr_tool_status_t;

typedef struct {
    uint32_t call_id;
    const char *call_id_text; /* Gemini's original id; never substitute hash. */
    const char *name;
    const char *args_json;    /* JSON object; NULL is normalized to {}. */
    uint32_t session_gen;
    uint32_t turn;           /* Voice reply epoch, scoped to session_gen. */
    /* Set only after an on-device physical approval. This is carried outside
     * model-provided args so Gemini cannot forge a confirmation field. */
    bool physical_confirmed;
    /* Optional firmware callback, valid for the worker's lifetime. Only a
     * second_opinion job uses it and a missing callback denies the request. */
    bool (*consult_allowed)(void);
} jr_tool_job_t;

typedef struct {
    uint32_t call_id;
    char call_id_text[JR_TOOLS_CALL_ID_TEXT_CAP];
    char name[JR_TOOLS_NAME_CAP];
    uint32_t session_gen;
    jr_tool_status_t status;
    uint32_t duration_ms;
    int http_status; /* 0 unless an HTTP response was received. */
    /* Always a complete JSON object. Errors use
     * {"error":{"code":"...","message":"..."}}. */
    char response_json[JR_TOOLS_RESPONSE_CAP];
} jr_tool_result_t;

typedef struct {
    /* NULL fields are loaded from jr_net typed internal config during init.
     * Empty strings explicitly keep the bridge unconfigured. All values are
     * copied; callers may release their storage after jr_tools_init(). */
    const char *mcp_url;
    const char *mcp_key;
    uint32_t initial_session_gen;
} jr_tools_config_t;

/* Creates the fixed queues and copies/loads configuration. Idempotent. It is
 * valid for the endpoint to be unconfigured; submitted calls then receive a
 * structured JR_TOOL_STATUS_NOT_CONFIGURED result. */
esp_err_t jr_tools_init(const jr_tools_config_t *config);

/* Starts the single persistent worker task. Idempotent and nonblocking. */
esp_err_t jr_tools_start(void);

/* Reload endpoint/key from jr_net internal config. Safe while the worker is
 * running; the worker takes a private snapshot for each HTTPS request. */
esp_err_t jr_tools_reload_config(void);
bool jr_tools_is_configured(void);

/* Nonblocking queue API. ESP_ERR_TIMEOUT means the fixed job queue is full.
 * Strings are deep-copied. The optional firmware callback is copied by value.
 * delegate_task is not accepted here, regardless of physical_confirmed. */
esp_err_t jr_tools_submit(const jr_tool_job_t *job);

#define JR_TOOLS_SPOKEN_GOAL_CAP  481U /* 480 UTF-8 bytes plus NUL */
#define JR_TOOLS_WORK_ITEM_ID_CAP JR_TOOLS_REQUEST_ID_CAP

/* ONLY the trusted physical START action may call this. Copies the exact
 * glass-validated goal and the device-generated id for this card. The job's
 * call id and session_gen route the result; neither cancellation nor session
 * turnover revokes the approved write. Results are named delegate_task. */
esp_err_t jr_tools_submit_spoken_job(const jr_tool_job_t *job, const char *goal,
                                     const char *work_item_id);

/* session_gen for a job the DEVICE owns (a weather glance, a status probe):
 * never stale, whatever Gemini session is or is not open. A job tagged with
 * the orchestrator's generation is dropped once that session closes, which
 * is right for a model's tool call and wrong for the glass's own fetch —
 * the weather could not refresh on an idle device until this existed. */
#define JR_TOOLS_SESSION_ANY 0xFFFFFFFFu

/* Marks a queued or in-flight session-bound call cancelled. Matching prefers
 * the original Gemini id when supplied, avoiding hash-collision ambiguity.
 * The blocking HTTPS operation is not killed cross-task; its result is
 * suppressed and a CANCELLED result is published when the worker regains
 * control. Approved spoken jobs do not observe these cancellations. */
esp_err_t jr_tools_cancel(uint32_t call_id, const char *call_id_text);

/* Advancing the generation makes older session-bound jobs stale. */
void jr_tools_set_session_generation(uint32_t session_gen);

/* Returns true and copies one owned result, or false immediately when empty. */
bool jr_tools_poll(jr_tool_result_t *out);

const char *jr_tools_status_name(jr_tool_status_t status);

/* Pure allowlist/template seam for the legacy /act compatibility path. This is
 * public for isolated host tests and diagnostics; it never accepts
 * caller-supplied code. */
typedef enum {
    JR_TOOL_TEMPLATE_OK = 0,
    JR_TOOL_TEMPLATE_UNKNOWN_TOOL,
    JR_TOOL_TEMPLATE_INVALID_ARGS,
    JR_TOOL_TEMPLATE_TOO_LARGE,
    JR_TOOL_TEMPLATE_INTERNAL_ERROR,
} jr_tool_template_status_t;

typedef enum {
    JR_TOOL_REJECT_NONE = 0,
    JR_TOOL_REJECT_BAD_JSON,
    JR_TOOL_REJECT_NO_NAME,
    JR_TOOL_REJECT_BAD_NAME,
    JR_TOOL_REJECT_NOT_OBJECT,
    JR_TOOL_REJECT_UNEXPECTED_FIELD,
    JR_TOOL_REJECT_TOO_LONG,
    JR_TOOL_REJECT_NOT_PERMITTED,
    JR_TOOL_REJECT_BAD_VALUE,
    JR_TOOL_REJECT_BOARD_READ_ONLY,
} jr_tool_rejection_t;

/* An internal, non-JSON marker for args discarded by the voice inbox. */
#define JR_TOOLS_CLIPPED_ARGS "!"

jr_tool_template_status_t jr_tools_build_code(const char *name,
                                              const char *args_json,
                                              char *out, size_t out_cap,
                                              jr_tool_rejection_t *rejection);

/* Fixed legacy program for an already approved job, separate from the generic
 * model/diagnostic template vocabulary. goal is validated on the glass. */
#define JR_TOOLS_JOB_TAGS_CAP 64U
jr_tool_template_status_t jr_tools_build_spoken_job_code(const char *project_id,
                                                         const char *goal,
                                                         const char *work_item_id,
                                                         const char *job_tags,
                                                         char *out, size_t out_cap);

/* The typed endpoint uses the same normalization and policy as /act. Returns
 * an owned {"tool": ..., "args": {...}} object, or NULL on rejection. */
struct cJSON;
struct cJSON *jr_tools_execute_args(const char *args_json);

const char *jr_tools_rejection_message(jr_tool_rejection_t reason, bool repeated);
void jr_tools_describe_rejection(char *out, size_t cap, const char *name,
                                 const char *args_json, jr_tool_rejection_t reason);

typedef struct {
    uint32_t session_gen;
    uint32_t turn;
    unsigned next;
    uint64_t keys[16];
} jr_tool_refusals_t;
uint64_t jr_tools_call_key(const char *name, const char *args_json);
bool jr_tools_refusal_seen(jr_tool_refusals_t *refusals, uint32_t session_gen,
                            uint32_t turn, uint64_t key);

/* The coordination project for spoken jobs, delegated_tasks and board_poll.
 * Not a secret. NULL or "" restores the default; anything outside
 * [A-Za-z0-9._-] or longer than 48 is refused and the previous value stays.
 * The read templates copy it unlocked; it changes only on configuration. */
#define JR_TOOLS_BOARD_PROJECT_CAP     49U
#define JR_TOOLS_BOARD_PROJECT_DEFAULT "jarvisnano-desk"
bool jr_tools_set_board_project(const char *project_id);
const char *jr_tools_board_project(void);
/* Snapshot for the voice task; coherent with tool configuration reload. */
void jr_tools_copy_board_project(char out[JR_TOOLS_BOARD_PROJECT_CAP]);

/* A gateway body larger than the device can hold. The HTTP half lives in
 * jr_tools.c; these are the pure parts, host-tested. jr_tools_target_name
 * yields the method name only (for execute_tool its `tool` member), never an
 * argument, or "?" and false when the name is missing or outside
 * [A-Za-z0-9._-]. jr_tools_describe_oversize formats the one log line.
 * jr_tools_oversize_result writes the bounded answer the model gets instead
 * of bad_response: {"result":{"truncated":true,"too_large":true,...}}. */
bool jr_tools_target_name(const char *tool, const char *args_json,
                          char *out, size_t out_cap);
int jr_tools_describe_oversize(char *out, size_t out_cap, const char *tool,
                               const char *target, int64_t announced,
                               size_t bytes_read, size_t cap);
bool jr_tools_oversize_result(char *out, size_t out_cap, int64_t announced,
                              size_t bytes_read);

/* Counted by the worker, read by the cockpit: bodies that outgrew the device,
 * and the name of the last method a job addressed (see jr_tools_target_name).
 * `out` always ends up NUL-terminated; it reads "" before the first job. */
uint32_t jr_tools_oversize_count(void);
void jr_tools_last_target(char *out, size_t out_cap);

/* Snapshot of the local consult budget. Either output may be NULL.
 * A wait of UINT32_MAX means a request is still in flight. */
void jr_tools_consult_stats(jr_consult_policy_t *out, uint32_t *wait_ms);

/* Stable idempotency key for physically confirmed mutations. The boot/session
 * namespace prevents provider-local ids (for example, "call_1") from
 * colliding across sessions while retries of the same job remain identical.
 * The output always satisfies [A-Za-z0-9][A-Za-z0-9._:-]{0,95}. */
bool jr_tools_build_request_id(uint32_t boot_nonce, uint32_t session_gen,
                               uint32_t call_id, const char *call_id_text,
                               char *out, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* JR_TOOLS_JR_TOOLS_H */
