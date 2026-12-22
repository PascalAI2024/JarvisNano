/* SPDX-License-Identifier: Apache-2.0 */
#include "jr_tools/jr_tools.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

typedef struct {
    const char *name;
    const char *arg;
    size_t max_len;
    bool optional;
    const char *prefix;
    const char *suffix;
    /* A board template: the program starts with `const PJ=<project id>;`
     * so the same bytes address whichever board the device is paired to. */
    bool board;
} template_desc_t;

static char s_board_project[JR_TOOLS_BOARD_PROJECT_CAP] =
    JR_TOOLS_BOARD_PROJECT_DEFAULT;

static size_t board_id_length(const char *id, size_t cap)
{
    if (id == NULL) return 0U;
    const size_t len = strnlen(id, cap);
    if (len >= cap) return 0U;
    for (size_t i = 0; i < len; ++i) {
        const unsigned char ch = (unsigned char)id[i];
        if (!isalnum(ch) && ch != '.' && ch != '_' && ch != '-') return 0U;
    }
    return len;
}

bool jr_tools_set_board_project(const char *project_id)
{
    if (project_id == NULL || project_id[0] == '\0') {
        strcpy(s_board_project, JR_TOOLS_BOARD_PROJECT_DEFAULT);
        return true;
    }
    const size_t len = board_id_length(project_id, sizeof s_board_project);
    if (len == 0U) return false;
    memcpy(s_board_project, project_id, len + 1U);
    return true;
}

const char *jr_tools_board_project(void)
{
    return s_board_project;
}

/* Fixed programs available through the ordinary template builder. There is
 * no `code` tool and model text is only copied inside quoted literals. */
static const template_desc_t s_templates[] = {
    /* PROJECTED: five raw hits ran to 3.6 KB against the 3 KB slot and were
     * cut mid-JSON, so the model read a broken answer and said it remembered
     * nothing. Title, date, and 200 characters of snippet is what a voice
     * answer needs. */
    {"recall_memory", "query", 255U, false,
     "const r=await jarvis.memory.search({query:", ",area:\"all\",limit:5});"
     "return {hits:(r.results||[]).slice(0,5).map(h=>({title:h.title||h.path,"
     "when:h.updated||h.date||\"\",text:String(h.snippet||h.body||\"\")"
     ".replace(/^---[\\s\\S]*?---\\s*/,\"\").slice(0,200)})),"
     "total:r.total_scanned||0}", false},
    /* 200 characters now: the note is no longer shown for a tap, so the
     * panel's 47-glyph limit no longer applies; the character whitelist
     * stays, it is what keeps the note a string and not a program. The
     * title is the note's own first words, readable in the vault. */
    {"remember", "note", 200U, false,
     "const b=", ";"
     "return await jarvis.memory.capture({type:\"note\","
     "title:b.slice(0,60),body:b,"
     "tags:[\"jarvisnano\",\"voice\"],source:\"jarvisnano\","
     "confidence:\"confirmed\"})", false},
    {"current_time", "timezone", 79U, true,
     "return await jarvis.time(", ")", false},
    /* The WEATHER screen's own fetch: no model, no arguments, the city in
     * code (Fort Lauderdale) per the repo rule that only endpoints and keys
     * live in NVS. Projected to what the glass shows, nothing more. Metric
     * in, converted on the device. */
    {"weather_glance", "query", 1U, true,
     "const w=await jarvis.weather(26.1224,-80.1373);const c=w.current||{};"
     "const d=(w.daily||[])[0]||{};"
     /* The gateway's weather has no sun and no hours, so the same call asks
      * Open-Meteo for today's sunrise/sunset (minutes past local midnight)
      * and 36 hourly rain probabilities from today's midnight — 226 bytes
      * all told, measured 2026-09-05. Its own try: a glance never fails
      * because the extra did, and a missing hour reads 255, never 0. */
     "let x={};try{const m=await jarvis.fetch(\"https://api.open-meteo.com/v1/forecast"
     "?latitude=26.1224&longitude=-80.1373&daily=sunrise,sunset"
     "&hourly=precipitation_probability&forecast_days=2&timezone=America%2FNew_York\");"
     "const b=m.body||{};const mm=s=>{const t=String(s||\"\").slice(11,16).split(\":\");"
     "return t.length===2?(+t[0])*60+(+t[1]):-1};"
     "x={sr:mm(((b.daily||{}).sunrise||[])[0]),ss:mm(((b.daily||{}).sunset||[])[0]),"
     "pp:(((b.hourly||{}).precipitation_probability)||[]).slice(0,36)"
     ".map(v=>v==null?255:Math.round(v))}}catch(e){}"
     "return {t:c.temperature,f:c.feelsLike,"
     "h:c.humidity,c:String(c.condition||\"\"),ws:c.windSpeed,hi:d.tempMax,"
     "lo:d.tempMin,r:d.precipitation,dc:String(d.condition||\"\"),...x}", "", false},
    /* BEGIN LOOK_UP GENERATED: scripts/gen-exec-js.py */
    {"look_up", "question", 255U, false,
     "const q=", ";const day=new Date().toLocaleDateString(\"en-US\",{timeZone:\"America/New_York\",weekday:\"long\",year:\"numeric\",month:\"long\",day:\"numeric\"});const clean=(x,n)=>String(x||\"\").replace(/[#*_`>|]+/g,\"\").replace(/\\s+/g,\" \").trim().slice(0,n).replace(/[\\uD800-\\uDBFF]$/,\"\");let timer;const timeout=new Promise(resolve=>{timer=setTimeout(()=>resolve([]),8000)});const search=async text=>{try {const r=await jarvis.websearch(text);return Array.isArray(r?.results)?r.results:[];} catch (_) {return []}};let plain,dated;try {[plain,dated]=await Promise.all([Promise.race([search(q),timeout]),Promise.race([search(q+\" \"+day.replace(/^\\w+, /,\"\")),timeout])]);} finally {clearTimeout(timer)}const seen=new Set(),results=[];for(let i=0;i<8 && results.length<7;i++)for(const list of [plain,dated]){const h=list[i],key=h&&(h.link||h.title);if(!key||seen.has(key)||results.length===7)continue;const text=clean(h.snippet,300);if(!text)continue;seen.add(key);results.push({title:clean(h.title,70),text,date:clean(h.date,14)});}if(!results.length)return {error:\"nothing found; say so, do not guess\"};const body={today:day,results},encoder=new TextEncoder();while(encoder.encode(JSON.stringify(body)).length>2996)results.pop();return body;", false},
    /* END LOOK_UP GENERATED */
    /* PROJECTED, not raw: three raw matches were 4-5 KB against a 3 KB
     * device budget and were cut mid-JSON, so Gemini read a broken answer.
     * Eight matches projected to {tool, what, params} are ~1.6 KB, and the
     * three basics are pinned so a web question never depends on ranking. */
    {"search_tools", "query", 191U, false,
     "const r=await jarvis.meta.search(",
     ",{limit:8,detail:\"compact\"});"
     "const seen=new Set();const out=[];"
     "for(const m of (r.matches||[])){const t=m.method&&m.method.startsWith(m.service+\".\")?m.method:(m.service===m.method?m.method:m.service+\".\"+m.method);"
     "if(seen.has(t))continue;seen.add(t);"
     "out.push({tool:t,what:String(m.description||\"\").replace(/\\[[^\\]]*\\]\\s*/,\"\").slice(0,140),"
     "params:Object.keys(m.parameters||{}).join(\",\")})}"
     "for(const b of [[\"websearch\",\"Search the live web; returns titles, links, snippets\",\"query\"],"
     "[\"weather\",\"Current weather + forecast for coordinates\",\"latitude,longitude\"],"
     "[\"wiki\",\"Wikipedia summary\",\"query\"]]){if(!seen.has(b[0]))out.push({tool:b[0],what:b[1],params:b[2]})}"
     "return {tools:out,has_more:!!(r.page&&r.page.hasMore),note:\"call execute_tool with tool and args_json keyed by params, in that order\"}", false},
    /* The board as a voice answer: six items, newest first, 60 glyphs of
     * title and 120 of result. Nothing raw crosses the 3 KB response. */
    {"delegated_tasks", "query", 1U, true,
     "const L=await jarvis.coordination.listWorkItems({projectId:PJ,detail:\"summary\"});"
     "const a=(Array.isArray(L)?L:(L&&(L.items||L.workItems))||[]).slice();"
     "const k=w=>String(w.updatedAt||w.completedAt||w.lastProgressAt||w.createdAt||\"\");"
     "a.sort((x,y)=>k(y).localeCompare(k(x)));"
     "return {tasks:a.slice(0,6).map(w=>({id:String(w.id||\"\").slice(0,12),"
     "title:String(w.title||\"\").slice(0,60),status:String(w.status||\"\"),"
     "result:String(w.resultSummary||w.blockReason||w.blockedReason||w.reason||w.decisionNeeded||\"\").slice(0,120)})),"
     "total:a.length}", "", true},
    /* The maximum cursor reads the current head without replaying history.
     * On a retention gap, snapshot the terminal items and finish reading the
     * feed afterwards so concurrent outcomes overlap rather than disappear. */
    {"board_poll", "cursor", 33U, false, "const K=",
     ";const seed=K==='seed',parts=K.split(':'),ok=x=>Number.isSafeInteger(x)&&x>=0;"
     "if(!seed&&(parts.length!==2||parts.some(x=>!ok(+x)||String(+x)!==x)))throw Error('invalid board cursor');"
     "const C=jarvis.coordination,B={projectId:PJ},bad=()=>{throw Error('invalid board briefing')};"
     "const time=x=>typeof x==='number'?x:Date.parse(x),old=seed?0:+parts[1];"
     "const clean=(x,n)=>{const t=String(x||'').replace(/[\\uD800-\\uDFFF]/gu,'\\uFFFD')"
     ".replace(/[\\u0000-\\u001f\\u007f\\s]+/g,' ').trim();"
     "if(t.length<=n)return t;const a=t.slice(0,n+1),e=a.slice(0,n).match(/^.*[.!?](?=\\s)/);"
     "return (e?e[0]:a.lastIndexOf(' ')>0?a.slice(0,a.lastIndexOf(' ')):a.slice(0,n)).replace(/[\\uD800-\\uDBFF]$/,'')};"
     "let q=seed?Number.MAX_SAFE_INTEGER:+parts[0],m=old,c=0,d=0,w=null,items=null,read=0;"
     "const seen=new Set(),key=(id,s,t)=>JSON.stringify([id,s,t]);"
     "const add=(id,s,t,r,n)=>{c++;if(s==='completed')d++;"
     "if(!w||t>=w.t)w={id,s,t,r,n}};"
     "for(let page=0;page<6;page++){"
     "const b=await C.coordinatorBriefing({...B,afterSequence:q,limit:200});"
     "if(!ok(b?.nextCursor)||!Array.isArray(b.entries)||b.entries.length>200||typeof b.hasMore!=='boolean')bad();"
     "const now=time(b.generatedAt);if(!ok(now)||(read+=b.entries.length)>1000)bad();m=Math.max(m,now);"
     "if(seed){if(b.hasMore||b.entries.length)bad();q=b.nextCursor;break}"
     "if(b.nextCursor<q||(b.hasMore&&b.nextCursor===q))bad();"
     "let prev=q;for(const e of b.entries){"
     "const seq=e.sequence;if(!ok(seq)||seq<=prev||seq>b.nextCursor)bad();prev=seq;"
     "const s=e.type==='work_item.completed'?'completed':e.type==='work_item.blocked'?'blocked':'';"
     "if(!s)continue;const t=time(e.at),id=e.workItemId,a=e.details;"
     "if(!ok(t)||typeof id!=='string'||!id)bad();"
     "seen.add(key(id,s,t));add(id,s,t,s==='completed'?a?.result?.summary:a?.reason)}"
     "if(b.hasMore&&prev!==b.nextCursor)bad();q=b.nextCursor;"
     "if(b.cursorGap){if(items!==null||page===5)bad();"
     "items=await C.listWorkItems({...B,detail:'summary',status:['completed','blocked']});"
     "if(!Array.isArray(items))bad();continue}"
     "if(!b.hasMore)break;if(page===5)bad()}"
     "if(items)for(const a of items){const s=a.status,id=a.id;"
     "if(s!=='completed'&&s!=='blocked')continue;"
     "const t=time(s==='completed'?a.completedAt:a.blockedAt);"
     "if(!ok(t)||t<=old||t>m||seen.has(key(id,s,t)))continue;"
     "add(id,s,t,s==='completed'?a.resultSummary:a.blockReason||a.decisionNeeded,a.title)}"
     "let n=w?.n;if(w&&n==null){const a=await C.listWorkItems({...B,workItemId:w.id,detail:'summary'});"
     "if(!Array.isArray(a))bad();n=a[0]?.title}"
     "return {p:PJ,q,m,c,d,s:w?.s||'',n:clean(n,56),r:clean(w?.r,160)}", true},
};

/* The execute_tool program, generated from components/jr_tools/js/exec_tool.js
 * by scripts/gen-exec-js.py: %s twice (the path array, then the args object),
 * the policy for positional order, and the byte budget on what it returns. */
/* BEGIN GENERATED: scripts/gen-exec-js.py from components/jr_tools/js/exec_tool.js */
#define JR_TOOLS_EXEC_JS \
    "const P=%s;let A=%s;const ORD={websearch:\"query\",weather:\"latitude,longitude\",wiki:\"query\",time:\"timezone\",crypto:\"coin,currency\",exchange:\"base,targets\",country:\"name\",geocode:\"query\",translate:\"text,target,source\",hackernews:\"type,count\",research:\"question\",\"stocks.quote\":\"symbols\",\"reddit.search\":\"query\",\"memory.search\":\"query\",\"holidays.list\":\"country,year\"};const nm=P.join(\".\"),isA=Array.isArray,sl=(x,n)=>String(x||\"\").slice(0,n),J=JSON.stringify;let o=jarvis;for(const k of P.slice(0,-1)){o=o[k];if(o==null)return{error:\"unknown tool\"}}const f=o[P[P.length-1]];if(typeof f!==\"function\")return{error:\"unknown tool\"};const B=P[0]===\"coordination\",M=nm===\"memory.capture\";if(B){const i=A.input||A;if(!i.identity)i.identity={runtime:\"pi\",agentId:\"jarvisnano\",hostId:\"jarvisnano\",sessionId:new Date().toISOString().slice(0,10)};A=i}if(M){const i=A.input||A;i.type=i.type||\"note\";i.source=i.source||\"jarvisnano\";i.title=i.title||sl(i.body,60);A=i}const nd=P.length>=3||B||M,od=ORD[nm],v=od?od.split(\",\").map(k=>A[k]):Object.values(A),a1=nd?[A]:v,a2=nd?v:[A];let r;try{r=await f.call(o,...a1)}catch(e1){try{r=await f.call(o,...a2)}catch(e2){return{error:sl(e1&&e1.message||e1,200)}}}const MAX=2996;const HINT=\"cut to fit the device; ask for fewer items or a narrower question\",F={truncated:true,hint:HINT};const u=s=>{let n=0;for(let i=0;i<s.length;i++){const c=s.charCodeAt(i);n+=c<128?1:c<2048?2:c>=55296&&c<56320?(i++,4):3}return n};const z=x=>{try{const s=J(x);return s===undefined?0:u(s)}catch(e){return 1e9}};if(nm===\"coordination.portfolio\"){const L=isA(r)?r:(r&&(r.projects||r.items));if(isA(L)){r={total:L.length,projects:L.slice(0,8).map(p=>{p=p||{};const c=p.counts||p.summary||p.stats||p;return{id:sl(p.id||p.projectId,24),name:sl(p.name||p.title,40),open:+c.open||0,inProgress:+(c.inProgress||c.in_progress)||0,blocked:+c.blocked||0,completed:+(c.completed||c.done)||0}})};if(z(r)<=MAX)return r}}else if(B){const L=isA(r)?r:(r&&(r.workItems||r.items));if(isA(L))r={total:L.length,items:L.slice(0,6).map(w=>({id:sl(w.id,12),title:sl(w.title,60),status:w.status,result:sl(w.resultSummary,120)}))}}let N,S,K,D,cut;const T=(x,d)=>{if(typeof x===\"string\"){if(x.length>S){cut=true;return x.slice(0,S)+\"\\u2026\"}return x}if(typeof x===\"bigint\")return String(x);if(isA(x)){if(d>=D){cut=true;return\"[\\u2026]\"}if(x.length>N)cut=true;return x.slice(0,N).map(y=>T(y,d+1))}if(x&&typeof x===\"object\"){if(d>=D){cut=true;return\"{\\u2026}\"}const e=Object.entries(x);if(e.length>K)cut=true;const q={};for(const[k,y]of e.slice(0,K)){q[k.length>40?k.slice(0,40):k]=T(y,d+1);if(isA(y)&&y.length>N)q[k.slice(0,36)+\"_total\"]=y.length}return q}return x};const W=(w,c)=>!c?w:isA(w)?{items:w,total:r.length,...F}:w&&typeof w===\"object\"?Object.assign(w,F):typeof w===\"string\"?{text:w,total_chars:r.length,...F}:w;const big=z(r)>MAX,TIERS=[[6,320,24,4],[6,160,16,3],[4,100,12,3],[3,60,8,2],[2,40,6,2],[1,24,4,2]];for(let i=0;i<TIERS.length;i++){[N,S,K,D]=TIERS[i];cut=false;const w=W(T(r,0),cut&&(big||i>0));if(z(w)<=MAX)return w}let s;try{s=J(r)}catch(e){s=String(r)}if(s===undefined)s=\"null\";let n=1200;for(;;){const w={text:s.slice(0,n),total_chars:s.length,...F};if(n<=16||z(w)<=MAX)return w;n=n>>1}"
/* END GENERATED */

/* `const PJ="<project>";` for board templates, "" for the rest. The id
 * passed jr_tools_set_board_project's charset, so it needs no escaping. */
static const char *board_prelude(const template_desc_t *desc)
{
    static char prelude[16U + JR_TOOLS_BOARD_PROJECT_CAP];
    if (!desc->board) {
        return "";
    }
    snprintf(prelude, sizeof prelude, "const PJ=\"%s\";", s_board_project);
    return prelude;
}

static const template_desc_t *find_template(const char *name)
{
    if (name == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < sizeof(s_templates) / sizeof(s_templates[0]); ++i) {
        if (strcmp(name, s_templates[i].name) == 0) {
            return &s_templates[i];
        }
    }
    return NULL;
}


static bool valid_panel_note(const char *value)
{
    for (const unsigned char *p = (const unsigned char *)value; *p; ++p) {
        if (isalnum(*p) || *p == ' ' || *p == '-' || *p == '_' ||
            *p == '.' || *p == ':' || *p == '/' || *p == '?' ||
            *p == '!' || *p == '+' || *p == ',' || *p == '\'' ||
            *p == '(' || *p == ')' || *p == '&') {
            continue;
        }
        return false;
    }
    return true;
}

bool jr_tools_build_request_id(uint32_t boot_nonce, uint32_t session_gen,
                               uint32_t call_id, const char *call_id_text,
                               char *out, size_t out_cap)
{
    if (out == NULL || out_cap < 29U || boot_nonce == 0U ||
        (call_id == 0U && (call_id_text == NULL || call_id_text[0] == '\0'))) {
        return false;
    }
    uint32_t stable = call_id;
    if (stable == 0U) {
        stable = 2166136261U;
        for (const unsigned char *p = (const unsigned char *)call_id_text;
             *p != '\0'; ++p) {
            stable = (stable ^ *p) * 16777619U;
        }
        if (stable == 0U) stable = 1U;
    }
    int prefix = snprintf(out, out_cap, "g:%08lx:%08lx:%08lx",
                          (unsigned long)boot_nonce,
                          (unsigned long)session_gen,
                          (unsigned long)stable);
    if (prefix < 0 || (size_t)prefix >= out_cap) {
        if (out_cap > 0U) out[0] = '\0';
        return false;
    }
    if (call_id_text == NULL || call_id_text[0] == '\0') {
        return true;
    }

    size_t used = (size_t)prefix;
    if (used + 1U >= out_cap || used + 1U >= JR_TOOLS_REQUEST_ID_CAP) {
        return true;
    }
    out[used++] = ':';
    for (const unsigned char *p = (const unsigned char *)call_id_text;
         *p != '\0' && used + 1U < out_cap &&
         used + 1U < JR_TOOLS_REQUEST_ID_CAP; ++p) {
        out[used++] = (isalnum(*p) || *p == '.' || *p == '_' ||
                       *p == ':' || *p == '-') ? (char)*p : '_';
    }
    out[used] = '\0';
    return true;
}

static jr_tool_template_status_t json_string_literal(const char *value,
                                                      char **out)
{
    cJSON *item = cJSON_CreateString(value);
    if (item == NULL) {
        return JR_TOOL_TEMPLATE_INTERNAL_ERROR;
    }
    *out = cJSON_PrintUnformatted(item);
    cJSON_Delete(item);
    return *out != NULL ? JR_TOOL_TEMPLATE_OK : JR_TOOL_TEMPLATE_INTERNAL_ERROR;
}

jr_tool_template_status_t jr_tools_build_spoken_job_code(const char *project_id,
                                                         const char *goal,
                                                         const char *work_item_id,
                                                         const char *job_tags,
                                                         char *out, size_t out_cap)
{
    if (!out || !out_cap) return JR_TOOL_TEMPLATE_INVALID_ARGS;
    out[0] = '\0';
    if (!goal || !*goal ||
        !board_id_length(project_id, JR_TOOLS_BOARD_PROJECT_CAP) ||
        !board_id_length(work_item_id, JR_TOOLS_WORK_ITEM_ID_CAP)) {
        return JR_TOOL_TEMPLATE_INVALID_ARGS;
    }
    if (strnlen(goal, JR_TOOLS_SPOKEN_GOAL_CAP) >= JR_TOOLS_SPOKEN_GOAL_CAP ||
        (job_tags && strnlen(job_tags, JR_TOOLS_JOB_TAGS_CAP) >= JR_TOOLS_JOB_TAGS_CAP)) {
        return JR_TOOL_TEMPLATE_TOO_LARGE;
    }

    char *goal_json = NULL;
    const jr_tool_template_status_t status = json_string_literal(goal, &goal_json);
    if (status != JR_TOOL_TEMPLATE_OK) return status;
    char *tags_json = NULL;
    if (job_tags && *job_tags &&
        json_string_literal(job_tags, &tags_json) != JR_TOOL_TEMPLATE_OK) {
        free(goal_json);
        return JR_TOOL_TEMPLATE_INTERNAL_ERROR;
    }
    /* The input, including the identity tuple, stays the same even if a
     * retry crosses midnight. Both ids are fixed before the first POST. */
    const int n = snprintf(out, out_cap,
        "const g=%s,id=\"%s\",projectId=\"%s\",t=%s,C=jarvis.coordination;"
        "const unavailable=async()=>{try{"
        "const a=await C.listProjects({includeArchived:true});"
        "if(!Array.isArray(a))return \"unreachable\";"
        "const p=a.find(x=>x.id===projectId);"
        "return !p?\"unknown_project\":p.archivedAt||p.lifecycleState===\"archived\"?\"archived_project\":\"\";"
        "}catch(e){return \"unreachable\"}};"
        "const state=await unavailable();if(state)return {state};"
        "const item={projectId,"
        "title:g.match(/^.{1,80}/su)[0],"
        "description:g+\"\\n\\nAsked by voice on the JarvisNano and started by a tap on the device.\","
        "priority:\"normal\",workItemId:id,requestId:id,"
        "identity:{runtime:\"pi\",agentId:\"jarvisnano\",hostId:\"jarvisnano\",sessionId:id}};"
        "if(t)item.skills=t.split(\",\");let r;try{r=await C.createWorkItem(item)}catch(e){}"
        "return r&&!r.error&&(r.id===id||r.workItemId===id)"
        "?{id,status:\"queued\"}:{state:(await unavailable())||\"not_confirmed\"};",
        goal_json, work_item_id, project_id, tags_json ? tags_json : "\"\"");
    free(tags_json);
    free(goal_json);
    if (n < 0 || (size_t)n >= out_cap) {
        out[0] = '\0';
        return JR_TOOL_TEMPLATE_TOO_LARGE;
    }
    return JR_TOOL_TEMPLATE_OK;
}

static jr_tool_rejection_t parse_execute_call(cJSON *outer, cJSON **tool,
                                              cJSON **payload)
{
    if (!outer) return JR_TOOL_REJECT_BAD_JSON;
    if (!cJSON_IsObject(outer)) return JR_TOOL_REJECT_NOT_OBJECT;

    cJSON *target = cJSON_GetObjectItemCaseSensitive(outer, "tool");
    if (!target || cJSON_IsNull(target)) return JR_TOOL_REJECT_NO_NAME;
    if (!cJSON_IsString(target)) return JR_TOOL_REJECT_BAD_NAME;
    const char *name = target->valuestring;
    const size_t len = strnlen(name, JR_TOOLS_NAME_CAP);
    if (len == 0U) return JR_TOOL_REJECT_NO_NAME;
    if (len >= JR_TOOLS_NAME_CAP) return JR_TOOL_REJECT_TOO_LONG;
    for (size_t i = 0; i < len; ++i) {
        const unsigned char ch = (unsigned char)name[i];
        if (!isalnum(ch) && ch != '.' && ch != '_' && ch != '-') {
            return JR_TOOL_REJECT_BAD_NAME;
        }
    }

    cJSON *nested = cJSON_GetObjectItemCaseSensitive(outer, "args_json");
    for (const cJSON *item = outer->child; item; item = item->next) {
        if (item == target || item == nested) continue;
        if (nested || strcmp(item->string, "tool") == 0) {
            return JR_TOOL_REJECT_UNEXPECTED_FIELD;
        }
    }
    if (cJSON_IsObject(nested)) {
        *payload = cJSON_DetachItemViaPointer(outer, nested);
    } else if (cJSON_IsString(nested) && nested->valuestring[0] != '\0') {
        *payload = cJSON_ParseWithOpts(nested->valuestring, NULL, true);
        if (!*payload) return JR_TOOL_REJECT_BAD_JSON;
        if (!cJSON_IsObject(*payload)) return JR_TOOL_REJECT_NOT_OBJECT;
    } else if (nested && !cJSON_IsNull(nested) && !cJSON_IsString(nested)) {
        return JR_TOOL_REJECT_NOT_OBJECT;
    } else {
        if (nested) cJSON_Delete(cJSON_DetachItemViaPointer(outer, nested));
        *payload = outer;
    }
    *tool = cJSON_DetachItemViaPointer(outer, target);
    return JR_TOOL_REJECT_NONE;
}

static bool coordination_service(const char *name)
{
    static const char service[] = "coordination";
    const size_t n = sizeof service - 1U;
    return strncmp(name, service, n) == 0 && (name[n] == '\0' || name[n] == '.');
}

static bool coordination_read(const char *name)
{
    static const char *const board_reads[] = {
        "coordination.listProjects", "coordination.listWorkItems",
        "coordination.projectBoard", "coordination.portfolio",
        "coordination.listWorkstreams", "coordination.workstreamBoard",
        "coordination.listEvents", "coordination.coordinatorBriefing",
    };
    for (size_t i = 0; i < sizeof board_reads / sizeof board_reads[0]; ++i) {
        if (strcmp(name, board_reads[i]) == 0) return true;
    }
    return false;
}

static bool execute_allowed(const char *name)
{
    /* Legacy /act uses a gateway bearer. Enforce the device's allowlist on
     * both routes before a model-supplied method can reach the gateway. */
    static const char *const allow[] = {
        "websearch", "research", "fetch", "wiki", "weather", "geocode",
        "country", "crypto", "exchange", "stocks", "massive", "time",
        "holidays", "hackernews", "reddit", "rss", "gdelt", "polymarket",
        "arxiv", "pubmed", "scholar", "openalex", "edgar", "openfda",
        "translate", "dns", "whois", "ipgeo", "cve", "pkg", "vuln",
        "npmsearch", "dockerhub", "context7", "memory.search",
        "memory.list", "memory.read", "meta.search", "meta.help",
        "assets.search",
        /* Servers gate writes in these services; the device also denies
         * destructive method prefixes regardless of the server policy. */
        "memory.capture", "butlercrm", "overwatch",
    };
    static const char *const deny_prefix[] = {
        "delete", "remove", "destroy", "purge", "wipe", "archive",
    };
    bool allowed = false;
    for (size_t i = 0; i < sizeof allow / sizeof allow[0]; ++i) {
        const size_t n = strlen(allow[i]);
        if (strncmp(name, allow[i], n) == 0 && (name[n] == '\0' || name[n] == '.')) {
            allowed = true;
            break;
        }
    }
    if (!allowed) return false;
    const char *last = strrchr(name, '.');
    last = last ? last + 1 : name;
    for (size_t i = 0; i < sizeof deny_prefix / sizeof deny_prefix[0]; ++i) {
        if (strncasecmp(last, deny_prefix[i], strlen(deny_prefix[i])) == 0) return false;
    }
    return true;
}

static jr_tool_rejection_t execute_call(const char *json, cJSON **tool, cJSON **payload)
{
    if (strnlen(json, JR_TOOLS_ARGS_CAP) >= JR_TOOLS_ARGS_CAP ||
        strcmp(json, JR_TOOLS_CLIPPED_ARGS) == 0) return JR_TOOL_REJECT_TOO_LONG;
    cJSON *outer = cJSON_ParseWithOpts(json, NULL, true);
    jr_tool_rejection_t reason = parse_execute_call(outer, tool, payload);
    if (*payload != outer) cJSON_Delete(outer);
    if (reason == JR_TOOL_REJECT_NONE) {
        const char *name = (*tool)->valuestring;
        if (coordination_service(name)) {
            if (!coordination_read(name)) reason = JR_TOOL_REJECT_BOARD_READ_ONLY;
        } else if (!execute_allowed(name)) {
            reason = JR_TOOL_REJECT_NOT_PERMITTED;
        }
    }
    return reason;
}

cJSON *jr_tools_execute_args(const char *args_json)
{
    cJSON *tool = NULL, *payload = NULL;
    cJSON *result = NULL;
    if (execute_call(args_json && *args_json ? args_json : "{}", &tool, &payload)
        == JR_TOOL_REJECT_NONE) {
        result = cJSON_CreateObject();
        if (result && cJSON_AddItemToObjectCS(result, "tool", tool)) {
            tool = NULL;
            if (cJSON_AddItemToObjectCS(result, "args", payload)) return result;
        }
    }
    cJSON_Delete(result);
    cJSON_Delete(tool);
    cJSON_Delete(payload);
    return NULL;
}

static jr_tool_template_status_t reject(jr_tool_rejection_t *out,
                                        jr_tool_rejection_t reason)
{
    if (out) *out = reason;
    return reason == JR_TOOL_REJECT_TOO_LONG ? JR_TOOL_TEMPLATE_TOO_LARGE
                                           : JR_TOOL_TEMPLATE_INVALID_ARGS;
}

static bool valid_board_cursor(const char *value)
{
    static const char max_safe[] = "9007199254740991";
    if (strcmp(value, "seed") == 0) return true;
    for (unsigned i = 0; i < 2U; ++i) {
        const size_t n = strspn(value, "0123456789");
        if (n == 0U || n >= sizeof max_safe || (n > 1U && *value == '0') ||
            (n == sizeof max_safe - 1U && strncmp(value, max_safe, n) > 0) ||
            value[n] != (i == 0U ? ':' : '\0')) return false;
        if (i == 0U) value += n + 1U;
    }
    return true;
}

jr_tool_template_status_t jr_tools_build_code(const char *name,
                                              const char *args_json,
                                              char *out, size_t out_cap,
                                              jr_tool_rejection_t *rejection)
{
    if (rejection) *rejection = JR_TOOL_REJECT_NONE;
    if (!out || !out_cap) return JR_TOOL_TEMPLATE_INVALID_ARGS;
    out[0] = '\0';
    const char *json = args_json && *args_json ? args_json : "{}";
    if (name && strcmp(name, "execute_tool") == 0) {
        cJSON *tool = NULL, *nested = NULL;
        const jr_tool_rejection_t reason = execute_call(json, &tool, &nested);
        if (reason != JR_TOOL_REJECT_NONE) {
            cJSON_Delete(tool);
            cJSON_Delete(nested);
            if (reason == JR_TOOL_REJECT_NOT_PERMITTED || reason == JR_TOOL_REJECT_BOARD_READ_ONLY) {
                /* The worker returns this locally on either gateway route. */
                const char *program = reason == JR_TOOL_REJECT_BOARD_READ_ONLY
                    ? "return {error:\"the board is read-only from execute_tool; use delegate_task and tap START\"}"
                    : "return {error:\"that tool is not permitted from the device\"}";
                int n = snprintf(out, out_cap, "%s", program);
                if (n >= 0 && (size_t)n < out_cap) {
                    if (rejection) *rejection = reason;
                    return JR_TOOL_TEMPLATE_OK;
                }
                out[0] = '\0';
            }
            return reject(rejection, reason);
        }
        /* Path as a JSON array of segments, resolved with bracket access on
         * the gateway, so a name can never read as an expression. Args are
         * re-printed by cJSON: a JSON literal, never code. Positional first
         * (most jarvis tools are), named on failure. */
        cJSON *path = cJSON_CreateArray();
        char seg[JR_TOOLS_NAME_CAP];
        size_t si = 0;
        for (const char *p = tool->valuestring; path; ++p) {
            const char ch = *p;
            if (ch == '.' || ch == '\0') {
                seg[si] = '\0';
                cJSON *segment = cJSON_CreateString(seg);
                if (!segment || !cJSON_AddItemToArray(path, segment)) {
                    cJSON_Delete(segment);
                    cJSON_Delete(path);
                    path = NULL;
                    break;
                }
                if (ch == '\0') break;
                si = 0;
            } else {
                seg[si++] = ch;
            }
        }
        char *path_json = path ? cJSON_PrintUnformatted(path) : NULL;
        char *args_out = cJSON_PrintUnformatted(nested);
        cJSON_Delete(path);
        cJSON_Delete(nested);
        cJSON_Delete(tool);
        if (path_json == NULL || args_out == NULL) {
            free(path_json);
            free(args_out);
            return JR_TOOL_TEMPLATE_INTERNAL_ERROR;
        }
        int written = snprintf(out, out_cap, JR_TOOLS_EXEC_JS, path_json, args_out);
        free(path_json);
        free(args_out);
        if (written < 0 || (size_t)written >= out_cap) {
            out[0] = '\0';
            return reject(rejection, JR_TOOL_REJECT_TOO_LONG);
        }
        return JR_TOOL_TEMPLATE_OK;
    }

    const template_desc_t *desc = find_template(name);
    if (desc == NULL) {
        return JR_TOOL_TEMPLATE_UNKNOWN_TOOL;
    }

    if (strnlen(json, JR_TOOLS_ARGS_CAP) >= JR_TOOLS_ARGS_CAP ||
        strcmp(json, JR_TOOLS_CLIPPED_ARGS) == 0) {
        return reject(rejection, JR_TOOL_REJECT_TOO_LONG);
    }
    cJSON *args = cJSON_ParseWithOpts(json, NULL, true);
    if (!args) return reject(rejection, JR_TOOL_REJECT_BAD_JSON);
    if (!cJSON_IsObject(args)) {
        cJSON_Delete(args);
        return reject(rejection, JR_TOOL_REJECT_NOT_OBJECT);
    }

    cJSON *arg = cJSON_GetObjectItemCaseSensitive(args, desc->arg);
    bool saw_arg = false;
    for (const cJSON *item = args->child; item != NULL; item = item->next) {
        if (item->string == NULL || strcmp(item->string, desc->arg) != 0 ||
            saw_arg) {
            cJSON_Delete(args);
            return reject(rejection, JR_TOOL_REJECT_UNEXPECTED_FIELD);
        }
        saw_arg = true;
    }
    const char *value = NULL;
    if (arg != NULL) {
        if (!cJSON_IsString(arg) || arg->valuestring == NULL) {
            cJSON_Delete(args);
            return reject(rejection, JR_TOOL_REJECT_BAD_VALUE);
        }
        value = arg->valuestring;
    } else if (!desc->optional) {
        cJSON_Delete(args);
        return reject(rejection, JR_TOOL_REJECT_BAD_VALUE);
    }

    /* The legacy /act path needs an explicit timezone because jarvis.time()
     * with no argument lists zones rather than returning the current time. The
     * typed gateway applies its own configured device timezone to the original
     * empty args object. */
    if (value == NULL || value[0] == '\0') {
        if (strcmp(desc->name, "current_time") == 0) {
            value = "America/New_York";
        } else if (desc->optional) {
            int n = snprintf(out, out_cap, "%s%s%s", board_prelude(desc),
                             desc->prefix, desc->suffix);
            cJSON_Delete(args);
            return (n >= 0 && (size_t)n < out_cap)
                       ? JR_TOOL_TEMPLATE_OK : reject(rejection, JR_TOOL_REJECT_TOO_LONG);
        } else {
            cJSON_Delete(args);
            return reject(rejection, JR_TOOL_REJECT_BAD_VALUE);
        }
    }

    if (strcmp(desc->name, "look_up") == 0 && value[strspn(value, " \t\r\n\v\f")] == '\0') {
        cJSON_Delete(args);
        return reject(rejection, JR_TOOL_REJECT_BAD_VALUE);
    }

    size_t value_len = strnlen(value, desc->max_len + 1U);
    if (value_len > desc->max_len) {
        cJSON_Delete(args);
        if (rejection) *rejection = JR_TOOL_REJECT_TOO_LONG;
        return JR_TOOL_TEMPLATE_INVALID_ARGS;
    }
    if (strcmp(desc->name, "remember") == 0 && !valid_panel_note(value)) {
        cJSON_Delete(args);
        return reject(rejection, JR_TOOL_REJECT_BAD_VALUE);
    }

    /* cJSON exposes NUL-terminated strings; reject a JSON NUL rather than
     * accepting a cursor or parameter name truncated at the escape. */
    if (strcmp(desc->name, "board_poll") == 0 &&
        (!valid_board_cursor(value) || strstr(json, "\\u0000") != NULL)) {
        cJSON_Delete(args);
        return reject(rejection, JR_TOOL_REJECT_BAD_VALUE);
    }

    /* cJSON produces a JSON double-quoted string literal. JSON string syntax
     * is also valid JavaScript string syntax, so quotes, slashes, and control
     * characters stay data rather than executable source. */
    char *literal = NULL;
    jr_tool_template_status_t status = json_string_literal(value, &literal);
    if (status == JR_TOOL_TEMPLATE_OK) {
        int n = snprintf(out, out_cap, "%s%s%s%s", board_prelude(desc),
                         desc->prefix, literal, desc->suffix);
        if (n < 0 || (size_t)n >= out_cap) {
            out[0] = '\0';
            status = reject(rejection, JR_TOOL_REJECT_TOO_LONG);
        }
    }
    free(literal);
    cJSON_Delete(args);
    return status;
}

static const struct {
    const char *tag;
    const char *message;
} rejection_text[] = {
    [JR_TOOL_REJECT_BAD_JSON] = {"bad_json", "Send valid JSON for the tool arguments."},
    [JR_TOOL_REJECT_NO_NAME] = {"no_tool_name", "Send a non-empty tool name in the tool field."},
    [JR_TOOL_REJECT_BAD_NAME] = {"bad_tool_name", "Use only letters, digits, dots, underscores or hyphens in the tool name."},
    [JR_TOOL_REJECT_NOT_OBJECT] = {"not_object", "Send arguments as a JSON object, not an array or scalar."},
    [JR_TOOL_REJECT_UNEXPECTED_FIELD] = {"unexpected_field", "Send each declared field once and do not mix args_json with inline arguments."},
    [JR_TOOL_REJECT_TOO_LONG] = {"too_long", "The tool call is too long; shorten the name or arguments."},
    [JR_TOOL_REJECT_NOT_PERMITTED] = {"not_permitted", "That tool is not permitted from the device; use an allowed tool."},
    [JR_TOOL_REJECT_BAD_VALUE] = {"bad_value", "Send a non-empty string matching the declared argument."},
    [JR_TOOL_REJECT_BOARD_READ_ONLY] = {"board_read_only", "The board is read-only from execute_tool. To queue a job, use delegate_task and tap START."},
};

const char *jr_tools_rejection_message(jr_tool_rejection_t reason, bool repeated)
{
    return repeated ? "Stop retrying this call and answer without the tool."
                    : rejection_text[reason].message;
}

static const char *json_type(const cJSON *item)
{
    if (cJSON_IsObject(item)) return "object";
    if (cJSON_IsArray(item)) return "array";
    if (cJSON_IsString(item)) return "string";
    if (cJSON_IsNumber(item)) return "number";
    if (cJSON_IsBool(item)) return "boolean";
    if (cJSON_IsNull(item)) return "null";
    return "unavailable";
}

void jr_tools_describe_rejection(char *out, size_t cap, const char *name,
                                 const char *args_json, jr_tool_rejection_t reason)
{
    const bool execute = name && strcmp(name, "execute_tool") == 0;
    const template_desc_t *desc = execute ? NULL : find_template(name);
    cJSON *root = cJSON_ParseWithOpts(args_json && *args_json ? args_json : "{}", NULL, true);
    const int n = snprintf(out, cap, "refused reason=%s shape=%s",
                           rejection_text[reason].tag, json_type(root));
    size_t used = n >= 0 ? (size_t)n : cap;
    if (cJSON_IsObject(root)) {
        for (const cJSON *item = root->child; item && used < cap; item = item->next) {
            const char *label = "other";
            if (execute && strcmp(item->string, "tool") == 0) label = "tool";
            else if (execute && strcmp(item->string, "args_json") == 0) label = "args_json";
            else if (desc && strcmp(item->string, desc->arg) == 0) label = desc->arg;
            const int m = snprintf(out + used, cap - used, " %s:%s", label, json_type(item));
            used += m >= 0 ? (size_t)m : cap;
        }
    }
    cJSON_Delete(root);
}

/* Local equality hint, never stored in logs or sent to the model. */
uint64_t jr_tools_call_key(const char *name, const char *args_json)
{
    uint64_t key = UINT64_C(14695981039346656037);
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        key = (key ^ *p) * UINT64_C(1099511628211);
    }
    key *= UINT64_C(1099511628211); /* name/args separator */
    for (const unsigned char *p = (const unsigned char *)args_json; *p; ++p) {
        key = (key ^ *p) * UINT64_C(1099511628211);
    }
    return key ? key : 1U;
}

bool jr_tools_refusal_seen(jr_tool_refusals_t *refusals, uint32_t session_gen,
                            uint32_t turn, uint64_t key)
{
    if (refusals->session_gen != session_gen || refusals->turn != turn) {
        *refusals = (jr_tool_refusals_t){.session_gen = session_gen, .turn = turn};
    }
    for (size_t i = 0; i < sizeof refusals->keys / sizeof refusals->keys[0]; ++i) {
        if (refusals->keys[i] == key) return true;
    }
    const size_t cap = sizeof refusals->keys / sizeof refusals->keys[0];
    refusals->keys[refusals->next] = key;
    refusals->next = (refusals->next + 1U) % cap;
    return false;
}

/* ---- A body larger than the device can hold --------------------------------
 * A gateway answer past JR_TOOLS_HTTP_BODY_CAP used to become bad_response
 * with nothing in the log, so the model heard only "invalid response" and the
 * owner had no way to learn which method had outgrown the device. These
 * helpers are the pure half of the fix (the HTTP half is in jr_tools.c): the
 * name of what was called, the log line, and the bounded answer the model
 * gets instead. */

/* Method name only, never an argument: a template name as is, or for
 * execute_tool the `tool` member of its args, under the same charset the
 * program builder enforces. Anything else reads "?". */
bool jr_tools_target_name(const char *tool, const char *args_json,
                          char *out, size_t out_cap)
{
    if (out == NULL || out_cap == 0U) {
        return false;
    }
    out[0] = '\0';
    const char *name = tool;
    cJSON *args = NULL;
    if (tool != NULL && strcmp(tool, "execute_tool") == 0) {
        args = cJSON_Parse(args_json != NULL ? args_json : "{}");
        const cJSON *target = cJSON_GetObjectItemCaseSensitive(args, "tool");
        name = cJSON_IsString(target) ? target->valuestring : NULL;
    }
    size_t len = name != NULL ? strnlen(name, JR_TOOLS_NAME_CAP) : 0U;
    bool ok = len > 0U && len < JR_TOOLS_NAME_CAP && len < out_cap;
    for (size_t i = 0; ok && i < len; ++i) {
        const unsigned char ch = (unsigned char)name[i];
        ok = isalnum(ch) || ch == '.' || ch == '_' || ch == '-';
    }
    if (ok) {
        memcpy(out, name, len);
        out[len] = '\0';
    } else {
        snprintf(out, out_cap, "?");
    }
    cJSON_Delete(args);
    return ok;
}

/* The one log line for an oversize body. `announced` is the Content-Length
 * (-1 when the server did not say), `bytes_read` how much was taken before
 * giving up, `cap` the device's body cap. */
int jr_tools_describe_oversize(char *out, size_t out_cap, const char *tool,
                               const char *target, int64_t announced,
                               size_t bytes_read, size_t cap)
{
    return snprintf(out, out_cap,
                    "result over body cap: tool=%s target=%s announced=%lld "
                    "read=%u cap=%u",
                    tool != NULL ? tool : "?", target != NULL ? target : "?",
                    (long long)announced, (unsigned)bytes_read, (unsigned)cap);
}

/* What the model receives for an oversize body: a normal, bounded result that
 * says so, in place of an error it cannot act on. */
bool jr_tools_oversize_result(char *out, size_t out_cap, int64_t announced,
                              size_t bytes_read)
{
    if (out == NULL || out_cap == 0U) {
        return false;
    }
    const long long size = announced > 0 ? (long long)announced
                                         : (long long)bytes_read;
    int n = snprintf(out, out_cap,
                     "{\"result\":{\"truncated\":true,\"too_large\":true,"
                     "\"bytes\":%lld,\"note\":\"the answer was too large for "
                     "this device and was not read; ask for fewer items or a "
                     "narrower question\"}}",
                     size);
    if (n < 0 || (size_t)n >= out_cap) {
        out[0] = '\0';
        return false;
    }
    return true;
}
