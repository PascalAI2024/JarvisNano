/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The template vocabulary, pinned. Every string here is what the device
 * will hand the gateway for that tool and those arguments; a change to a
 * template that is not also a change here is a silent change to what the
 * device can do. Rewritten 2026-09-02: the previous file pinned a vocabulary
 * (crypto_price, wikipedia, country_info) that had left the firmware months
 * earlier, so the suite had been red and nobody ran it.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "jr_tools/jr_tools.h"
#include "jr_tools/jr_consult_protocol.h"

static int g_checks;

/* test_weather.c: the Open-Meteo projection, against a real response. */
int weather_tests(int *checks);

/* test_project.c: on-device JSON budget projector. */
int project_tests(int *checks);

#define CHECK(cond, what)                                                     \
    do {                                                                      \
        g_checks++;                                                           \
        if (!(cond)) {                                                        \
            printf("FAIL line %d: %s\n", __LINE__, what);                     \
            return 1;                                                         \
        }                                                                     \
    } while (0)

static char g_out[4096];   /* JR_TOOLS_CODE_CAP: board_poll alone is ~3 KB */
static jr_tool_rejection_t g_rejection;

static jr_tool_template_status_t build(const char *name, const char *args)
{
    memset(g_out, 0, sizeof g_out);
    return jr_tools_build_code(name, args, g_out, sizeof g_out, &g_rejection);
}

static int starts(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

static int test_fixed_templates(void)
{
    CHECK(build("recall_memory", "{\"query\":\"release plan\"}") == JR_TOOL_TEMPLATE_OK,
          "recall_memory builds");
    CHECK(starts(g_out, "const r=await jarvis.memory.search({query:\"release plan\",area:\"all\",limit:5});"),
          "recall_memory searches all areas, five hits");
    CHECK(strstr(g_out, ".slice(0,200)") != NULL, "recall_memory projects 200 chars of snippet");

    CHECK(build("remember", "{\"note\":\"Pascal's tea, (green & hot)\"}") == JR_TOOL_TEMPLATE_OK,
          "remember builds");
    CHECK(strcmp(g_out,
                 "const b=\"Pascal's tea, (green & hot)\";"
                 "return await jarvis.memory.capture({type:\"note\","
                 "title:b.slice(0,60),body:b,"
                 "tags:[\"jarvisnano\",\"voice\"],source:\"jarvisnano\","
                 "confidence:\"confirmed\"})") == 0,
          "remember is one capture event");

    CHECK(build("current_time", "{}") == JR_TOOL_TEMPLATE_OK, "current_time builds");
    CHECK(strcmp(g_out, "return await jarvis.time(\"America/New_York\")") == 0,
          "current_time defaults to the owner's zone");
    CHECK(build("current_time", "{\"timezone\":\"Europe/London\"}") == JR_TOOL_TEMPLATE_OK,
          "current_time with a zone builds");
    CHECK(strcmp(g_out, "return await jarvis.time(\"Europe/London\")") == 0,
          "current_time passes the zone");

    CHECK(build("weather_glance", "{}") == JR_TOOL_TEMPLATE_OK, "weather_glance builds");
    CHECK(starts(g_out, "const w=await jarvis.weather(26.1224,-80.1373);"),
          "weather_glance is Fort Lauderdale in code");
    CHECK(strstr(g_out, "api.open-meteo.com/v1/forecast?latitude=26.1224&longitude=-80.1373"
                        "&daily=sunrise,sunset&hourly=precipitation_probability") != NULL,
          "weather_glance asks Open-Meteo for the sun and the hours");
    CHECK(strstr(g_out, "try{") != NULL && strstr(g_out, "}catch(e){}") != NULL,
          "the extra fetch cannot fail the glance");
    CHECK(strstr(g_out, "v==null?255:") != NULL,
          "a missing hour reads 255, never 0");
    CHECK(strstr(g_out, ".slice(0,36)") != NULL, "36 hours from today's midnight");

    CHECK(build("search_tools", "{\"query\":\"read calendar events\"}") == JR_TOOL_TEMPLATE_OK,
          "search_tools builds");
    CHECK(starts(g_out, "const r=await jarvis.meta.search(\"read calendar events\",{limit:8,detail:\"compact\"});"),
          "search_tools asks for eight compact matches");
    return 0;
}

static int test_lookup_question(void)
{
    const char *question = "Who said \"on air\"? \\ \xf0\x9f\x8e\x99\nAnd when?";
    cJSON *arg = cJSON_CreateObject();
    cJSON_AddStringToObject(arg, "question", question);
    char *args = cJSON_PrintUnformatted(arg);
    CHECK(args && build("look_up", args) == JR_TOOL_TEMPLATE_OK, "plain question builds");
    free(args);
    cJSON_Delete(arg);

    const char *after = NULL;
    CHECK(starts(g_out, "const q="), "question is a data literal");
    cJSON *literal = cJSON_ParseWithOpts(g_out + strlen("const q="), &after, false);
    CHECK(cJSON_IsString(literal) && strcmp(literal->valuestring, question) == 0 &&
          after && *after == ';', "quotes, backslash, emoji and newline survive as data");
    cJSON_Delete(literal);

    static const char *const empty[] = {"{}", "{\"question\":\"\"}", "{\"question\":\" \\n\\t\"}"};
    for (size_t i = 0; i < sizeof empty / sizeof empty[0]; ++i) {
        CHECK(build("look_up", empty[i]) != JR_TOOL_TEMPLATE_OK &&
              g_rejection == JR_TOOL_REJECT_BAD_VALUE, "empty or missing lookup question is refused");
    }
    char text[257], json[280];
    memset(text, 'q', sizeof text - 1);
    text[sizeof text - 1] = '\0';
    snprintf(json, sizeof json, "{\"question\":\"%.255s\"}", text);
    CHECK(build("look_up", json) == JR_TOOL_TEMPLATE_OK, "255-byte question fits");
    snprintf(json, sizeof json, "{\"question\":\"%s\"}", text);
    CHECK(build("look_up", json) != JR_TOOL_TEMPLATE_OK &&
          g_rejection == JR_TOOL_REJECT_TOO_LONG, "256 bytes is too long, not malformed");
    puts("look_up questions: quoted UTF-8 round-trip, missing/empty/blank refused, 255/256 byte boundary");
    return 0;
}

static int test_execute_tool_policy(void)
{
    CHECK(build("execute_tool",
                "{\"tool\":\"websearch\",\"args_json\":\"{\\\"query\\\":\\\"esp32\\\"}\"}") ==
              JR_TOOL_TEMPLATE_OK,
          "execute_tool websearch builds");
    CHECK(starts(g_out, "const P=[\"websearch\"];let A={\"query\":\"esp32\"};"),
          "path is an array, args a re-printed literal");

    CHECK(build("execute_tool", "{\"tool\":\"coordination.listWorkItems\",\"args_json\":\"{}\"}") ==
              JR_TOOL_TEMPLATE_OK && g_rejection == JR_TOOL_REJECT_NONE,
          "the board can be read");
    CHECK(build("execute_tool", "{\"tool\":\"dokploy.project.all\",\"args_json\":\"{}\"}") ==
              JR_TOOL_TEMPLATE_OK,
          "an unlisted service builds");
    CHECK(strcmp(g_out, "return {error:\"that tool is not permitted from the device\"}") == 0,
          "and is refused");

    CHECK(build("execute_tool",
                "{\"tool\":\"calendar.list_events;globalThis.pwned=true\",\"args_json\":\"{}\"}") ==
              JR_TOOL_TEMPLATE_INVALID_ARGS,
          "a name with code in it is invalid");
    CHECK(build("execute_tool", "{\"tool\":\"websearch\",\"args_json\":\"[]\"}") ==
              JR_TOOL_TEMPLATE_INVALID_ARGS,
          "args must be an object");
    CHECK(build("execute_tool",
                "{\"tool\":\"websearch\",\"args_json\":\"{}\",\"code\":\"return 1\"}") ==
              JR_TOOL_TEMPLATE_INVALID_ARGS,
          "a third field is invalid");
    return 0;
}

static int test_execute_equivalent_shapes(void)
{
    static const char *const args[][2] = {
        {"{\"tool\":\"websearch\",\"args_json\":\"{\\\"query\\\":\\\"scores\\\"}\"}",
         "{\"tool\":\"websearch\",\"args_json\":\"{\\\"query\\\":\\\"scores\\\"}\"}"},
        {"{\"tool\":\"websearch\",\"args_json\":{\"query\":\"scores\"}}",
         "{\"tool\":\"websearch\",\"args_json\":\"{\\\"query\\\":\\\"scores\\\"}\"}"},
        {"{\"tool\":\"websearch\",\"query\":\"scores\"}",
         "{\"tool\":\"websearch\",\"args_json\":\"{\\\"query\\\":\\\"scores\\\"}\"}"},
        {"{\"tool\":\"websearch\"}", "{\"tool\":\"websearch\",\"args_json\":\"{}\"}"},
        {"{\"tool\":\"websearch\",\"args_json\":null}", "{\"tool\":\"websearch\",\"args_json\":\"{}\"}"},
        {"{\"tool\":\"websearch\",\"args_json\":\"\"}", "{\"tool\":\"websearch\",\"args_json\":\"{}\"}"},
    };
    for (size_t i = 0; i < sizeof args / sizeof args[0]; ++i) {
        CHECK(build("execute_tool", args[i][1]) == JR_TOOL_TEMPLATE_OK, "reference call");
        char correct[sizeof g_out];
        strcpy(correct, g_out);
        CHECK(build("execute_tool", args[i][0]) == JR_TOOL_TEMPLATE_OK &&
              g_rejection == JR_TOOL_REJECT_NONE &&
              strcmp(correct, g_out) == 0, "shape builds the same executable call");
        cJSON *actual = jr_tools_execute_args(args[i][0]);
        cJSON *expected = jr_tools_execute_args(args[i][1]);
        CHECK(actual && expected && cJSON_Compare(actual, expected, true),
              "typed route gets the same arguments");
        cJSON_Delete(actual);
        cJSON_Delete(expected);
    }
    return 0;
}

static int test_execute_policy_by_shape(void)
{
    static const char *const shapes[] = {
        "{\"tool\":\"%s\",\"args_json\":\"{}\"}",
        "{\"tool\":\"%s\",\"args_json\":{}}",
        "{\"tool\":\"%s\",\"query\":\"scores\"}",
        "{\"tool\":\"%s\"}",
        "{\"tool\":\"%s\",\"args_json\":null}",
        "{\"tool\":\"%s\",\"args_json\":\"\"}",
    };
    static const char *const reads[] = {
        "listProjects", "listWorkItems", "projectBoard", "portfolio",
        "listWorkstreams", "workstreamBoard", "listEvents", "coordinatorBriefing",
    };
    /* Coordination catalogue: each non-allowlisted method, not just writes
     * with obvious prefixes. Also check lookalike paths and future methods. */
    static const char *const refused[] = {
        "createProject", "createWorkstream", "updateProject", "archiveProject",
        "createWorkItem", "updateWorkItem", "moveWorkItems", "deleteWorkItem",
        "assignWorkItem", "claimWorkItem", "nextWorkItem", "recoverWorkItem",
        "heartbeatWorkItem", "reportProgress", "checkpointWorkItem",
        "resumeWorkItem", "completeWorkItem", "blockWorkItem", "failWorkItem",
        "releaseWorkItem", "dropWorkItem", "unblockWorkItem", "applyWorkItemOps",
        "sendMessage", "listMessages", "ackMessage", "listWorkItems.future",
        "ListWorkItems", "listWorkItemsExtra", "futureRead", "",
    };
    static const char *const targets[] = {"dokploy.project.all", "delegate_task", "websearch;value"};
    char json[160];
    for (size_t i = 0; i < sizeof shapes / sizeof shapes[0]; ++i) {
        for (size_t j = 0; j < sizeof reads / sizeof reads[0]; ++j) {
            char name[80];
            snprintf(name, sizeof name, "coordination.%s", reads[j]);
            snprintf(json, sizeof json, shapes[i], name);
            CHECK(build("execute_tool", json) == JR_TOOL_TEMPLATE_OK &&
                  g_rejection == JR_TOOL_REJECT_NONE && strstr(g_out, reads[j]),
                  "allowed exact name reaches the legacy program");
            cJSON *typed = jr_tools_execute_args(json);
            CHECK(typed != NULL, "allowed exact name reaches the typed route");
            cJSON_Delete(typed);
        }
        for (size_t j = 0; j < sizeof refused / sizeof refused[0]; ++j) {
            char name[80];
            snprintf(name, sizeof name, "coordination%s%s", refused[j][0] ? "." : "", refused[j]);
            snprintf(json, sizeof json, shapes[i], name);
            CHECK(build("execute_tool", json) == JR_TOOL_TEMPLATE_OK &&
                  g_rejection == JR_TOOL_REJECT_BOARD_READ_ONLY &&
                  strstr(g_out, "the board is read-only") && !strstr(g_out, "jarvis"),
                  "board guard must refuse every non-allowlisted name");
            CHECK(jr_tools_execute_args(json) == NULL, "typed route refuses the same board name");
        }
        for (size_t j = 0; j < sizeof targets / sizeof targets[0]; ++j) {
            snprintf(json, sizeof json, shapes[i], targets[j]);
            build("execute_tool", json);
            CHECK(g_rejection == (j == 2 ? JR_TOOL_REJECT_BAD_NAME : JR_TOOL_REJECT_NOT_PERMITTED),
                  "normalization does not bypass name/policy checks");
            CHECK(jr_tools_execute_args(json) == NULL, "typed route refuses the same name");
        }
    }
    static const char *const arrays[] = {
        "{\"tool\":\"websearch\",\"args_json\":\"[]\"}",
        "{\"tool\":\"websearch\",\"args_json\":[]}",
        "[{\"tool\":\"websearch\",\"query\":\"scores\"}]",
        "[{\"tool\":\"websearch\"}]",
        "[{\"tool\":\"websearch\",\"args_json\":null}]",
        "[{\"tool\":\"websearch\",\"args_json\":\"\"}]",
    };
    for (size_t i = 0; i < sizeof arrays / sizeof arrays[0]; ++i) {
        CHECK(build("execute_tool", arrays[i]) == JR_TOOL_TEMPLATE_INVALID_ARGS &&
              g_rejection == JR_TOOL_REJECT_NOT_OBJECT, "no shape accepts an array instead of an object");
        CHECK(jr_tools_execute_args(arrays[i]) == NULL, "typed route refuses arrays");
    }
    return 0;
}

static int test_execute_refusal_details(void)
{
    static const struct {
        const char *args;
        jr_tool_rejection_t reason;
        const char *message_part;
    } cases[] = {
        {"{broken", JR_TOOL_REJECT_BAD_JSON, "valid JSON"},
        {"{\"tool\":\"websearch\",\"args_json\":\"{} trailing\"}", JR_TOOL_REJECT_BAD_JSON, "valid JSON"},
        {"{\"args_json\":{}}", JR_TOOL_REJECT_NO_NAME, "non-empty tool name"},
        {"{\"tool\":\"bad name\"}", JR_TOOL_REJECT_BAD_NAME, "letters, digits"},
        {"{\"tool\":\"websearch\",\"args_json\":42}", JR_TOOL_REJECT_NOT_OBJECT, "JSON object"},
        {"{\"tool\":\"websearch\",\"args_json\":null,\"query\":\"privateMarker\"}",
         JR_TOOL_REJECT_UNEXPECTED_FIELD, "do not mix"},
        {"{\"tool\":\"websearch\",\"tool\":\"wiki\"}", JR_TOOL_REJECT_UNEXPECTED_FIELD, "once"},
        {"{\"tool\":\"websearch\",\"args_json\":{},\"args_json\":null}", JR_TOOL_REJECT_UNEXPECTED_FIELD, "once"},
        {"{\"tool\":\"websearch.this.name.is.longer.than.the.device.limit\"}",
         JR_TOOL_REJECT_TOO_LONG, "too long"},
        {"{\"tool\":\"coordination.wipeProject\"}", JR_TOOL_REJECT_BOARD_READ_ONLY, "read-only"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        build("execute_tool", cases[i].args);
        CHECK(g_rejection == cases[i].reason, "refusal reason matches the bad input");
        CHECK(strstr(jr_tools_rejection_message(g_rejection, false), cases[i].message_part),
              "model gets a specific correction");
    }

    char large[JR_TOOLS_ARGS_CAP + 30U];
    memset(large, 'x', sizeof large - 1U);
    large[sizeof large - 1U] = '\0';
    CHECK(build("execute_tool", large) == JR_TOOL_TEMPLATE_TOO_LARGE &&
          g_rejection == JR_TOOL_REJECT_TOO_LONG, "oversize is classified before parsing");
    char tiny[16];
    CHECK(jr_tools_build_code("execute_tool", "{\"tool\":\"websearch\"}", tiny, sizeof tiny,
                              &g_rejection) == JR_TOOL_TEMPLATE_TOO_LARGE &&
          g_rejection == JR_TOOL_REJECT_TOO_LONG, "program overflow also says too long");

    char line[160];
    const char *input = "{\"tool\":\"privateMarker\",\"args_json\":null,\"privateMarker\":true}";
    jr_tools_describe_rejection(line, sizeof line, "execute_tool", input, JR_TOOL_REJECT_UNEXPECTED_FIELD);
    CHECK(strstr(line, "unexpected_field") && strstr(line, "tool:string") &&
          strstr(line, "args_json:null") && strstr(line, "other:boolean") &&
          !strstr(line, "privateMarker"), "refusal log contains only defined keys and JSON types");

    jr_tool_refusals_t refusals = {0};
    const uint64_t a = jr_tools_call_key("execute_tool", input);
    const uint64_t b = jr_tools_call_key("execute_tool", cases[0].args);
    CHECK(!jr_tools_refusal_seen(&refusals, 1, 1, a), "first refusal offers a correction");
    CHECK(!jr_tools_refusal_seen(&refusals, 1, 1, b), "distinct call can still be corrected");
    const bool repeated = jr_tools_refusal_seen(&refusals, 1, 1, a);
    CHECK(repeated && strstr(jr_tools_rejection_message(JR_TOOL_REJECT_UNEXPECTED_FIELD, repeated),
                             "answer without the tool"), "same turn's repeat tells the model to stop");
    CHECK(!jr_tools_refusal_seen(&refusals, 1, 2, a), "new turn can try again");
    CHECK(!jr_tools_refusal_seen(&refusals, 2, 2, a), "new session can try again");
    return 0;
}

static int test_invalid_arguments(void)
{
    CHECK(build("remember", "{\"note\":\"x\\\");globalThis.pwned=true;//\"}") ==
              JR_TOOL_TEMPLATE_INVALID_ARGS,
          "a note with code in it is invalid");
    CHECK(build("remember", "{\"note\":\"save caf\xc3\xa9\"}") == JR_TOOL_TEMPLATE_INVALID_ARGS,
          "a note outside the panel charset is invalid");
    CHECK(build("ask_jarvis", "{\"code\":\"return 1\"}") == JR_TOOL_TEMPLATE_UNKNOWN_TOOL,
          "there is no code tool");
    CHECK(build("remember", "[]") == JR_TOOL_TEMPLATE_INVALID_ARGS, "args must be an object");
    CHECK(build("remember", "{}") == JR_TOOL_TEMPLATE_INVALID_ARGS, "a required arg is required");
    CHECK(build("recall_memory", "{broken") == JR_TOOL_TEMPLATE_INVALID_ARGS, "broken JSON");
    CHECK(build("recall_memory", "{\"query\":\"Ada\"} trailing") == JR_TOOL_TEMPLATE_INVALID_ARGS,
          "trailing bytes");
    CHECK(build("recall_memory", "{\"query\":\"Ada\",\"code\":\"return 1\"}") ==
              JR_TOOL_TEMPLATE_INVALID_ARGS,
          "an extra field");
    CHECK(build("remember", "{\"note\":\"approved\",\"note\":\"swapped\"}") ==
              JR_TOOL_TEMPLATE_INVALID_ARGS,
          "a duplicate field");

    char tiny[8];
    CHECK(jr_tools_build_code("current_time", "{}", tiny, sizeof tiny, NULL) ==
              JR_TOOL_TEMPLATE_TOO_LARGE,
          "a small buffer is reported, not overrun");
    return 0;
}

/* ---- hands elsewhere ---------------------------------------------------- */

static int test_delegate_task_requires_physical_path(void)
{
    CHECK(build("delegate_task", "{\"goal\":\"Compare options\","
                                  "\"physical_confirmed\":true}") ==
              JR_TOOL_TEMPLATE_UNKNOWN_TOOL && g_out[0] == '\0',
          "the generic builder cannot submit a spoken job even with synthetic approval");

    const char *id = "nano-example-001";
    const char *goal = "Compare options";
    CHECK(jr_tools_build_spoken_job_code("test-board", goal, "id\";x=1",
                                          g_out, sizeof g_out) ==
              JR_TOOL_TEMPLATE_INVALID_ARGS && g_out[0] == '\0',
          "an invalid work item id cannot change the program");
    CHECK(jr_tools_build_spoken_job_code("bad\"board", goal, id,
                                          g_out, sizeof g_out) ==
              JR_TOOL_TEMPLATE_INVALID_ARGS && g_out[0] == '\0',
          "an invalid project id cannot change the program");

    char too_long[JR_TOOLS_SPOKEN_GOAL_CAP + 1U];
    memset(too_long, 'g', sizeof too_long - 1U);
    too_long[sizeof too_long - 1U] = '\0';
    CHECK(jr_tools_build_spoken_job_code("test-board", too_long, id,
                                          g_out, sizeof g_out) ==
              JR_TOOL_TEMPLATE_TOO_LARGE && g_out[0] == '\0',
          "an oversized job is refused instead of being clipped");

    char tiny[8];
    CHECK(jr_tools_build_spoken_job_code("test-board", goal, id, tiny, sizeof tiny) ==
              JR_TOOL_TEMPLATE_TOO_LARGE && tiny[0] == '\0',
          "a clipped program is never sent");
    return 0;
}

static int test_delegated_tasks_and_poll_are_projected(void)
{
    jr_tools_set_board_project(NULL);
    CHECK(build("delegated_tasks", "{}") == JR_TOOL_TEMPLATE_OK, "delegated_tasks builds");
    CHECK(starts(g_out, "const PJ=\"jarvisnano-desk\";"
                        "const L=await jarvis.coordination.listWorkItems({projectId:PJ,detail:\"summary\"});"),
          "it lists the paired project in summary");
    CHECK(strstr(g_out, "a.slice(0,6)") != NULL, "six items");
    CHECK(strstr(g_out, "title:String(w.title||\"\").slice(0,60)") != NULL, "60 of title");
    CHECK(strstr(g_out, ".slice(0,120)})),total:a.length}") != NULL, "120 of result, and a total");
    CHECK(strstr(g_out, "id:String(w.id||\"\").slice(0,12)") != NULL, "a short id");
    CHECK(build("delegated_tasks", "{\"query\":\"\"}") == JR_TOOL_TEMPLATE_OK, "an empty query is fine");
    CHECK(build("delegated_tasks", "{\"status\":\"done\"}") == JR_TOOL_TEMPLATE_INVALID_ARGS,
          "no filter argument exists");

    CHECK(build("board_poll", "{}") == JR_TOOL_TEMPLATE_OK, "board_poll builds");
    CHECK(strstr(g_out, "return {d:did,t:a.slice(0,6).map(w=>({i:String(w.id||\"\").slice(0,40),"
                        "s:String(w.status||\"\").slice(0,12),n:String(w.title||\"\").slice(0,48),") != NULL,
          "the poll is {i,s,n,r} with a 40-glyph id the ring can dedupe on");
    /* The poll is also the worker: one item claimed, worked, settled, in
     * the gateway, in the same call. Pin the four verbs so a "simplification"
     * that drops the work cannot stay green. */
    CHECK(strstr(g_out, "C.claimWorkItem({...B,workItemId:id,leaseSeconds:180})") != NULL,
          "the poll claims one eligible item");
    CHECK(strstr(g_out, "jarvis.sandboxes.workerSubmit({idempotencyKey:\"jn-\"+id,kind:\"pi\",delivery:\"branch\"") != NULL,
          "a repo goal goes to the managed sandbox worker as a branch");
    CHECK(strstr(g_out, "jarvis.research((ctx?") != NULL &&
          strstr(g_out, "jarvis.memory.search(goal,{limit:3})") != NULL,
          "anything else is researched with the owner's notes as context");
    CHECK(strstr(g_out, "C.completeWorkItem({...B,workItemId:id,result:{summary:ans.slice(0,300)") != NULL &&
          strstr(g_out, "C.blockWorkItem({...B,workItemId:id,reason:String(e&&e.message||e).slice(0,160)})") != NULL,
          "success completes with a 300-char summary, any error blocks with the reason");
    CHECK(strlen(g_out) < 4096U - 256U, "the poll program leaves 256 B of headroom under the 4 KB code cap");
    /* Worst case on the wire: six of {i:40,s:12,n:48,r:120} + keys and
     * quotes = 6 * (220 + 34) < 1.6 KB, under the 3 KB response slot. */
    CHECK(6U * (40U + 12U + 48U + 120U + 34U) < 1600U, "worst-case poll under 1.6 KB");
    return 0;
}

static int test_board_project_is_a_literal_not_a_program(void)
{
    CHECK(jr_tools_set_board_project("igd.ops-2026_q3"), "letters, digits, . _ - accepted");
    CHECK(strcmp(jr_tools_board_project(), "igd.ops-2026_q3") == 0, "and stored");
    CHECK(build("delegated_tasks", "{}") == JR_TOOL_TEMPLATE_OK, "builds with it");
    CHECK(starts(g_out, "const PJ=\"igd.ops-2026_q3\";"), "the prelude carries the paired project");

    CHECK(!jr_tools_set_board_project("desk\";globalThis.x=1;//"), "a quote is refused");
    CHECK(!jr_tools_set_board_project("two words"), "a space is refused");
    CHECK(strcmp(jr_tools_board_project(), "igd.ops-2026_q3") == 0, "a refusal keeps the old value");
    char longid[60];
    memset(longid, 'a', sizeof longid - 1U);
    longid[sizeof longid - 1U] = '\0';
    CHECK(!jr_tools_set_board_project(longid), "49+ is refused");
    longid[48] = '\0';
    CHECK(jr_tools_set_board_project(longid), "48 is the cap");

    CHECK(jr_tools_set_board_project(""), "empty restores the default");
    CHECK(strcmp(jr_tools_board_project(), "jarvisnano-desk") == 0, "which is jarvisnano-desk");
    CHECK(build("recall_memory", "{\"query\":\"x\"}") == JR_TOOL_TEMPLATE_OK, "a non-board tool builds");
    CHECK(!starts(g_out, "const PJ="), "and carries no prelude");
    return 0;
}

/* ---- the byte budget and the oversize body ------------------------------ */

static int test_exec_program_budget(void)
{
    /* The largest call the device can carry: a 47-byte target (20 path
     * segments) and a 767-byte args_json, the job's 768-byte slot less its
     * terminator. The generated program must still fit the 4 KB code slot. */
    char target[48] = "websearch";
    while (strlen(target) + 2U < 48U) {
        strcat(target, ".x");
    }
    CHECK(strlen(target) == 47U, "the longest target is 47 bytes");
    char args[768];
    int n = snprintf(args, sizeof args,
                     "{\"tool\":\"%s\",\"args_json\":\"{\\\"q\\\":\\\"", target);
    memset(args + n, 'x', 682U);
    n += 682;
    n += snprintf(args + n, sizeof args - (size_t)n, "\\\"}\"}");
    CHECK(n == 767, "the largest args_json is 767 bytes");
    CHECK(build("execute_tool", args) == JR_TOOL_TEMPLATE_OK, "the largest call builds");
    CHECK(strlen(g_out) < 4096U, "and fits the code slot");
    CHECK(starts(g_out, "const P=[\"websearch\",\"x\",\"x\""), "with its whole path");
    CHECK(strstr(g_out, "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx") != NULL,
          "and its whole args");

    /* The program carries a byte budget derived from the response slot:
     * {"result":<value>} plus the terminator must fit, with room for cJSON. */
    CHECK(build("execute_tool", "{\"tool\":\"websearch\",\"args_json\":\"{}\"}") == JR_TOOL_TEMPLATE_OK,
          "websearch builds");
    const char *max = strstr(g_out, "const MAX=");
    CHECK(max != NULL, "the program states its budget");
    unsigned budget = (unsigned)strtoul(max + strlen("const MAX="), NULL, 10);
    CHECK(budget + 12U <= JR_TOOLS_RESPONSE_CAP, "the budget plus the envelope fits the response slot");
    CHECK(budget >= 2500U, "and is not needlessly small");
    CHECK(strstr(g_out, "truncated:true") != NULL && strstr(g_out, "hint:HINT") != NULL,
          "a cut result says so and says how to narrow it");
    CHECK(strstr(g_out, "total:r.length") != NULL, "a cut list keeps its total");
    CHECK(strstr(g_out, "\"coordination.portfolio\"") != NULL &&
          strstr(g_out, ".slice(0,8)") != NULL,
          "coordination.portfolio projects up to 8 compact projects");
    return 0;
}

static int test_oversize_body_is_a_bounded_answer(void)
{
    char out[64];
    CHECK(jr_tools_target_name("execute_tool",
                               "{\"tool\":\"memory.search\",\"args_json\":"
                               "\"{\\\"query\\\":\\\"SECRETWORD\\\"}\"}",
                               out, sizeof out) &&
              strcmp(out, "memory.search") == 0,
          "execute_tool is named by its target");
    CHECK(strstr(out, "SECRETWORD") == NULL, "never by its arguments");
    CHECK(jr_tools_target_name("delegated_tasks", "{}", out, sizeof out) &&
              strcmp(out, "delegated_tasks") == 0,
          "any other tool is named by itself");
    CHECK(!jr_tools_target_name("execute_tool", "{\"tool\":\"a b;c\",\"args_json\":\"{}\"}",
                                out, sizeof out) &&
              strcmp(out, "?") == 0,
          "a target outside the charset reads ?");
    CHECK(!jr_tools_target_name("execute_tool", "{}", out, sizeof out) && strcmp(out, "?") == 0,
          "a missing target reads ?");
    CHECK(!jr_tools_target_name("execute_tool", NULL, out, sizeof out) && strcmp(out, "?") == 0,
          "missing args read ?");
    CHECK(!jr_tools_target_name(NULL, NULL, out, sizeof out) && strcmp(out, "?") == 0,
          "a missing tool reads ?");
    char small[4];
    CHECK(!jr_tools_target_name("delegated_tasks", "{}", small, sizeof small) &&
              small[0] == '?' && small[1] == '\0',
          "a name that does not fit is not cut mid-way");

    char line[160];
    int len = jr_tools_describe_oversize(line, sizeof line, "execute_tool", "memory.search",
                                         9000, 0U, 8192U);
    CHECK(len > 0 && (size_t)len < sizeof line, "the log line fits");
    CHECK(strcmp(line,
                 "result over body cap: tool=execute_tool target=memory.search "
                 "announced=9000 read=0 cap=8192") == 0,
          "the log line names the tool, the target and the sizes");
    jr_tools_describe_oversize(line, sizeof line, "recall_memory", "recall_memory", -1, 8193U, 8192U);
    CHECK(strstr(line, "announced=-1 read=8193 cap=8192") != NULL, "an unannounced body reads -1");

    char json[JR_TOOLS_RESPONSE_CAP];
    CHECK(jr_tools_oversize_result(json, sizeof json, 9000, 0U), "an oversize answer is produced");
    cJSON *root = cJSON_Parse(json);
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(root, "result");
    CHECK(cJSON_IsObject(r), "it is a result object, not an error");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "truncated")), "it says truncated");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "too_large")), "and too large");
    const cJSON *bytes = cJSON_GetObjectItemCaseSensitive(r, "bytes");
    CHECK(cJSON_IsNumber(bytes) && (int)bytes->valuedouble == 9000, "with the announced size");
    const cJSON *note = cJSON_GetObjectItemCaseSensitive(r, "note");
    CHECK(cJSON_IsString(note) && strstr(note->valuestring, "narrower question") != NULL,
          "and tells the model to narrow the request");
    CHECK(strlen(json) < 400U, "in a few hundred bytes");
    cJSON_Delete(root);

    CHECK(jr_tools_oversize_result(json, sizeof json, -1, 8193U), "an unannounced body is handled");
    root = cJSON_Parse(json);
    bytes = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "result"), "bytes");
    CHECK(cJSON_IsNumber(bytes) && (int)bytes->valuedouble == 8193, "with the bytes read instead");
    cJSON_Delete(root);

    char tiny[16];
    CHECK(!jr_tools_oversize_result(tiny, sizeof tiny, 9000, 0U) && tiny[0] == '\0',
          "a buffer too small is reported, not overrun");
    return 0;
}

static jr_consult_step_t receive(jr_consult_state_t *s, const char *text)
{
    return jr_consult_receive(s, text, strlen(text));
}

static int test_consult(void)
{
    char question[481], out[1024];
    CHECK(jr_consult_question("{\"question\":\"2 + \\\"3\\\"?\"}", question, sizeof question), "one question");
    char *prompt = jr_consult_prompt(question);
    cJSON *root = cJSON_Parse(prompt);
    CHECK(root && strstr(prompt, "\\\"3\\\"") && strstr(prompt, "\"turnComplete\":true"), "one escaped turn");
    cJSON_Delete(root);
    free(prompt);
    const char *bad[] = {"{}", "{\"question\":\"  \"}", "{\"question\":2}",
        "{\"question\":\"a\",\"question\":\"b\"}", "{\"question\":\"foo\",\"extra\":1}",
        "{\"question\":\"test\\u0000\"}", "{\"question\":\"test\"} trailing",
        "{\"question\":\"PassWord: abc\"}", "{\"question\":\"BEARER test\"}"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) {
        CHECK(!jr_consult_question(bad[i], question, sizeof question) && !question[0], "invalid input");
    }
    char large[821];
    memset(large, 'z', 820);
    large[820] = 0;
    snprintf(out, sizeof out, "{\"question\":\"%s\"}", large);
    CHECK(!jr_consult_question(out, question, sizeof question), "length cap");
    const char *setup = jr_consult_setup();
    root = cJSON_Parse(setup);
    CHECK(root && strstr(setup, "gemini-4-live") && strstr(setup, "\"MEDIUM\"") &&
          !strstr(setup, "\"tools\"") && !strstr(setup, "inputAudio"), "no tools or audio input");
    cJSON_Delete(root);
    const char *ack = "{\"setupComplete\":{}}";
    const char *end = "{\"serverContent\":{\"turnComplete\":true,\"interactionStatus\":\"IDLE\"}}";
    jr_consult_state_t s = {0};
    CHECK(receive(&s, ack) == JR_CONSULT_SEND, "ready");
    CHECK(receive(&s, "{\"serverContent\":{\"outputTranscription\":{\"text\":\"One moment.\"},"
        "\"turnComplete\":true,\"interactionStatus\":\"IN_PROGRESS\"}}") == JR_CONSULT_WAIT && !s.used,
        "discard progress");
    CHECK(receive(&s, "{\"serverContent\":{\"modelTurn\":{\"parts\":[]}}}") == JR_CONSULT_WAIT, "discard audio");
    CHECK(receive(&s, "{\"serverContent\":{\"outputTranscription\":{\"text\":\"Three \"}}}") ==
          JR_CONSULT_WAIT, "partial");
    CHECK(receive(&s, "{\"serverContent\":{\"generationComplete\":true}}") == JR_CONSULT_WAIT &&
          !jr_consult_result(&s, out, sizeof out), "not final");
    CHECK(receive(&s, "{\"serverContent\":{\"outputTranscription\":{\"text\":\"stations.\"}}}") ==
          JR_CONSULT_WAIT, "late transcript");
    CHECK(receive(&s, end) == JR_CONSULT_DONE && jr_consult_result(&s, out, sizeof out) &&
          strcmp(out, "{\"result\":{\"answer\":\"Three stations.\",\"mode\":\"medium\"}}") == 0, "final only");
    CHECK(!jr_consult_result(&s, out, 10) && !out[0], "no truncated result");
    snprintf(out, sizeof out, "{\"serverContent\":{\"outputTranscription\":{\"text\":\"%s\"}}}", large);
    const char *errors[] = {ack, end, out, "{", "{}{}", "{\"goAway\":{}}", "{\"error\":{}}",
        "{\"toolCall\":{}}", "{\"serverContent\":{\"interrupted\":true}}"};
    for (size_t i = 0; i < sizeof errors / sizeof *errors; ++i) {
        jr_consult_state_t t = {0};
        CHECK(receive(&t, ack) == JR_CONSULT_SEND && receive(&t, errors[i]) == JR_CONSULT_ERROR &&
              receive(&t, end) == JR_CONSULT_ERROR, "fail closed");
    }
    return 0;
}

int main(void)
{
    char request_id[JR_TOOLS_REQUEST_ID_CAP];
    CHECK(jr_tools_build_request_id(0xa1b2c3d4U, 0x10203040U, 0x1234abcdU,
                                    "call/with spaces", request_id, sizeof request_id),
          "request id builds");
    CHECK(strcmp(request_id, "g:a1b2c3d4:10203040:1234abcd:call_with_spaces") == 0,
          "request id shape");
    CHECK(!jr_tools_build_request_id(0U, 7U, 1U, "call-1", request_id, sizeof request_id),
          "a zero nonce is refused");

    if (test_consult() || test_fixed_templates() || test_lookup_question() ||
        test_execute_tool_policy() ||
        test_execute_equivalent_shapes() || test_execute_policy_by_shape() ||
        test_execute_refusal_details() || test_invalid_arguments() ||
        test_delegate_task_requires_physical_path() || test_delegated_tasks_and_poll_are_projected() ||
        test_board_project_is_a_literal_not_a_program() || test_exec_program_budget() ||
        test_oversize_body_is_a_bounded_answer() || weather_tests(&g_checks) ||
        project_tests(&g_checks)) {
        return 1;
    }
    printf("jr_tools template tests passed (%d checks)\n", g_checks);
    return 0;
}
