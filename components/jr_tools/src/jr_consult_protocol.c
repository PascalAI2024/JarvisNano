// SPDX-License-Identifier: Apache-2.0
#include "jr_tools/jr_consult_protocol.h"

#include <ctype.h>
#include <limits.h>
#include <string.h>
#include "cJSON.h"

static const cJSON *field(const cJSON *obj, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(obj, key);
}

static bool useful(const char *text)
{
    return text && text[strspn(text, " \r\n\t")] != '\0';
}

/* Reject common credential markers as a precaution, not as a PII detector. */
static bool sensitive(const char *text)
{
    static const char *const markers[] = {
        "bearer ", "password", "passphrase", "private key", "api key", "api_key",
        "apikey", "access_token", "aiza", "sk-", "ghp_", "github_pat_", "://"
    };
    for (; *text; ++text) {
        for (size_t i = 0; i < sizeof markers / sizeof markers[0]; ++i) {
            const char *m = markers[i];
            size_t j = 0;
            while (m[j] && m[j] == tolower((unsigned char)text[j])) ++j;
            if (!m[j]) return true;
        }
    }
    return false;
}

bool jr_consult_question(const char *args_json, char *out, size_t cap)
{
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (!args_json || strstr(args_json, "\\u0000")) return false;
    cJSON *root = cJSON_ParseWithOpts(args_json, NULL, true);
    const char *q = cJSON_GetStringValue(field(root, "question"));
    const size_t n = q ? strlen(q) : 0;
    const bool valid = cJSON_IsObject(root) && cJSON_GetArraySize(root) == 1 &&
                       useful(q) && n <= 480 && n < cap && !sensitive(q);
    if (valid) memcpy(out, q, n + 1);
    cJSON_Delete(root);
    return valid;
}

const char *jr_consult_setup(void)
{
    return "{\"setup\":{\"model\":\"models/gemini-4-live\","
           "\"generationConfig\":{\"responseModalities\":[\"AUDIO\"],"
           "\"thinkingConfig\":{\"thinkingLevel\":\"MEDIUM\"}},"
           "\"systemInstruction\":{\"parts\":[{\"text\":"
           "\"You are a second opinion for a voice assistant. Solve only the supplied question. Give just the final answer and the decisive check in at most 35 words. No actions, tools, promises, preambles or progress reports. State any uncertainty.\"}]},"
           "\"outputAudioTranscription\":{}}}";
}

char *jr_consult_prompt(const char *question)
{
    if (!useful(question) || strlen(question) > 480) return NULL;
    cJSON *root = cJSON_Parse("{\"clientContent\":{\"turns\":[{\"role\":\"user\","
                              "\"parts\":[{}]}],\"turnComplete\":true}}");
    cJSON *turn = cJSON_GetArrayItem(field(field(root, "clientContent"), "turns"), 0);
    cJSON *part = cJSON_GetArrayItem(field(turn, "parts"), 0);
    char *json = part && cJSON_AddStringToObject(part, "text", question)
        ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    return json;
}

static jr_consult_step_t step(jr_consult_state_t *s, const cJSON *root)
{
    if (!cJSON_IsObject(root) || field(root, "error") || field(root, "goAway") ||
        field(root, "toolCall") || field(root, "toolCallCancellation")) return JR_CONSULT_ERROR;
    const cJSON *body = field(root, "serverContent");
    if (field(root, "setupComplete")) {
        if (s->ready || body || !cJSON_IsObject(field(root, "setupComplete")))
            return JR_CONSULT_ERROR;
        s->ready = true;
        return JR_CONSULT_SEND;
    }
    if (!s->ready) return JR_CONSULT_ERROR;
    if (!body) return JR_CONSULT_WAIT; // usage metadata
    if (!cJSON_IsObject(body) || cJSON_IsTrue(field(body, "interrupted")))
        return JR_CONSULT_ERROR;
    const cJSON *transcript = field(body, "outputTranscription");
    if (transcript) {
        const char *text = cJSON_GetStringValue(field(transcript, "text"));
        if (!text) return JR_CONSULT_ERROR;
        const size_t n = strlen(text);
        if (n >= sizeof s->text - s->used) return JR_CONSULT_ERROR;
        memcpy(s->text + s->used, text, n + 1);
        s->used += n;
    }
    // Gemini 4 can speak a progress turn. Only IDLE ends the interaction.
    const char *status = cJSON_GetStringValue(field(body, "interactionStatus"));
    if (status && strcmp(status, "IDLE") == 0) {
        if (!useful(s->text)) return JR_CONSULT_ERROR;
        s->done = true;
        return JR_CONSULT_DONE;
    }
    if (status && strcmp(status, "IN_PROGRESS") == 0 && cJSON_IsTrue(field(body, "turnComplete"))) {
        s->text[0] = '\0';
        s->used = 0;
    }
    return JR_CONSULT_WAIT;
}

jr_consult_step_t jr_consult_receive(jr_consult_state_t *s, const char *json, size_t len)
{
    if (!s || s->done || s->failed) return JR_CONSULT_ERROR;
    const char *end = NULL;
    cJSON *root = json && len ? cJSON_ParseWithLengthOpts(json, len, &end, false) : NULL;
    if (root) {
        while (end < json + len && isspace((unsigned char)*end)) ++end;
    }
    const jr_consult_step_t result = (root && end == json + len) ? step(s, root) : JR_CONSULT_ERROR;
    cJSON_Delete(root);
    s->failed = result == JR_CONSULT_ERROR;
    return result;
}

bool jr_consult_result(const jr_consult_state_t *s, char *out, size_t cap)
{
    if (!out || !cap || cap > INT_MAX) return false;
    out[0] = '\0';
    if (!s || !s->done || s->failed) return false;
    cJSON *root = cJSON_CreateObject();
    cJSON *result = root ? cJSON_AddObjectToObject(root, "result") : NULL;
    const bool ok = result && cJSON_AddStringToObject(result, "answer", s->text) &&
                    cJSON_AddStringToObject(result, "mode", "medium") &&
                    cJSON_PrintPreallocated(root, out, (int)cap, false);
    cJSON_Delete(root);
    if (!ok) out[0] = '\0';
    return ok;
}
