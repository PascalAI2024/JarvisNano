// SPDX-License-Identifier: Apache-2.0
#include "app.h"
#include <strings.h>

/* The voice task owns this cursor. No timer moves the glass and a lesson
 * never starts a preset, feeds the fish, changes a dial or touches privacy. */
typedef struct {
    const char *screen;
    const char *tip;
} lesson_t;

static const lesson_t lessons[] = {
    {"home", "Double-tap the centre to come home. Try it now, then say next."},
    {"apps", "Watch, Weather and Reef live here. Tap Character at the top to try a new face. Swipe up for more apps."},
    {"apps2", "Inbox, Codex and Status live here. Hold steady, lower the right edge, then level it to turn the page."},
    {"apps3", "Focus runs 25 minutes and Breathe runs four cycles. Swipe sideways to close Apps."},
    {"watch", "Swipe sideways to try another dial. There are ten. Ask me for Orrery by name."},
    {"weather", "Swipe down through the centre to move to the next screen. Swipe up to go back."},
    {"reef", "Tap to feed the fish. Swipe sideways to change habitat, or down to leave."},
    {"controls", "Pull down from the top edge to open Controls. Volume is on the left and brightness on the right."},
    {"home", "Tour complete. Ask what can I do here on any screen, or name a screen to jump there."}
};
enum { LESSON_COUNT = sizeof lessons / sizeof lessons[0] };
unsigned voice_tour_steps(void) { return LESSON_COUNT; }
static int lesson = -1;
static uint32_t last_lesson_ms;
static const char *const apps_pages[JR_APPS_PAGE_COUNT] = {"apps", "apps2", "apps3", "apps4"};

const char *voice_glass_view(void)
{
    if (app_aquarium_is_active()) return "reef";
    switch (jr_display_nav_overlay()) {
    case JR_DISPLAY_OVERLAY_APPS: {
        const int page = jr_display_apps_page();
        if (page >= JR_APPS_CHARACTER_BASE) return "character";
        return apps_pages[page < 0 ? 0 : page];
    }
    case JR_DISPLAY_OVERLAY_SHADE: return "controls";
    case JR_DISPLAY_OVERLAY_DETAIL: return "details";
    default: return device_glass_space_name(jr_display_nav_space());
    }
}

static const char *screen_tip(const char *screen)
{
    if (!strcmp(screen, "jarvis"))
        return "Swipe down through the centre for the next screen. Tap Apps between turns or ask me to open it.";
    if (!strcmp(screen, "activity"))
        return "This is Inbox. Ask me to list your notes or add one by voice.";
    if (!strcmp(screen, "desk"))
        return "Codex shows connected agent activity. A paired computer can send cards to the glass.";
    if (!strcmp(screen, "status"))
        return "Ask me for battery, Wi-Fi or display performance. Double-tap the centre for Home.";
    if (!strcmp(screen, "details"))
        return "Tap to hear the details, or swipe down to close them.";
    if (!strcmp(screen, "character"))
        return "After this reply, swipe left or right to preview faces. Tap the face to save or swipe down to cancel.";
    if (!strcmp(screen, "apps4"))
        return "Tap Security on the glass to reboot into the radio demo. Swipe sideways to close Apps.";
    for (int i = 0; i < LESSON_COUNT; ++i)
        if (!strcmp(screen, lessons[i].screen)) return lessons[i].tip;
    return "Double-tap the centre for Home.";
}

/* Keep the same precedence as touch. Called with the surface lock held. */
static bool navigation_busy(uint32_t now)
{
    const uint32_t until = atomic_load(&s_pairing_claim_until_ms);
    return atomic_load(&s_voice_privacy_paused) || atomic_load(&s_flip_muted) ||
        atomic_load(&s_ota_active) || operator_mode_active(now) ||
        atomic_load(&s_touch_challenge_active) || atomic_load(&s_touch_challenge_start_requested) ||
        (atomic_load(&s_pairing_claim_code) && (int32_t)(until - now) > 0) ||
        s_tool_consent.active || s_brain_surface.active || s_brain_surface.local_owned ||
        !jr_display_is_ready() || jr_display_update_visible() || jr_display_boot_ignition_active() ||
        jr_display_get_test_pattern() != JR_DISPLAY_TEST_OFF || jr_display_choices_active() ||
        jr_display_surface_is_active() || jr_display_canvas_active() || jr_timer_any_ringing(&s_timers) ||
        s_desk_mode.mode != JR_DESK_NORMAL || jr_display_desk_mode_active() || s_demo_start_ms != 0U;
}

static bool go_to_screen(const char *dest, const char *style)
{
    jr_display_space_t space;
    jr_watch_style_t dial = jr_display_watch_style();
    if (style && !device_parse_watch_style(style, &dial)) return false;
    if (!strcasecmp(dest, "inbox")) dest = "activity";
    if (!strcasecmp(dest, "codex")) dest = "desk";
    const bool ring = device_parse_glass_screen(dest, &space);
    if (style && !ring) return false;
    const bool next = !strcasecmp(dest, "next"), prev = !strcasecmp(dest, "previous");
    const bool back = !strcasecmp(dest, "back"), reef_view = !strcasecmp(dest, "reef");
    const bool character = !strcasecmp(dest, "character");
    const int current = jr_display_apps_page();
    const bool preview = current >= JR_APPS_CHARACTER_BASE;
    const bool controls = !strcasecmp(dest, "controls"), details = !strcasecmp(dest, "details");
    const int step = !strcasecmp(dest, "next_dial") ? 1 : !strcasecmp(dest, "prev_dial") ? -1 : 0;
    int page = -1;
    for (int p = 0; p < JR_APPS_PAGE_COUNT; ++p) {
        if (!strcasecmp(dest, apps_pages[p])) {
            page = p;
            break;
        }
    }
    if (!ring && !next && !prev && !back && !reef_view && !controls && !details &&
        !character && !step && page < 0)
        return false;
    if ((next || prev) && current >= 0 && !preview) {
        page = current + (next ? 1 : -1);
        if (page < 0 || page >= JR_APPS_PAGE_COUNT) return false;
    }

    /* No side effects before the whole request has been validated. */
    const bool in_reef = app_aquarium_is_active();
    if (in_reef && !reef_view) app_aquarium_set_active(false);
    jr_display_gist_dismiss();
    jr_display_caption_clear();
    s_glance_until_ms = 0;
    if (ring) {
        if (style && dial != jr_display_watch_style()) jr_display_watch_style_set(dial);
        jr_display_nav_set(space);
    } else if (step) {
        jr_display_watch_style_step(step);
        jr_display_nav_set(JR_DISPLAY_SPACE_WATCH);
    } else if (preview && (next || prev || back)) {
        jr_display_nav_character_step(next ? 1 : prev ? -1 : 0);
    } else if (character) {
        if (jr_display_nav_space() != JR_DISPLAY_SPACE_JARVIS) jr_display_nav_home();
        if (!preview) jr_display_nav_character_preview(jr_display_character());
    } else if (page >= 0) {
        if (jr_display_nav_space() != JR_DISPLAY_SPACE_JARVIS) jr_display_nav_home();
        jr_display_nav_apps(page);
    } else if (reef_view) {
        jr_display_nav_set(jr_display_nav_space());
        if (!in_reef) app_aquarium_set_active(true);
    } else if (controls) {
        jr_display_nav_shade(true);
    } else if (details) {
        jr_display_nav_set(jr_display_nav_space());
        jr_display_nav_up();
    } else if (back) {
        if (in_reef || jr_display_nav_overlay() != JR_DISPLAY_OVERLAY_NONE)
            jr_display_nav_set(jr_display_nav_space());
        else jr_display_nav_home();
    } else if (next) jr_display_nav_next();
    else jr_display_nav_prev();
    return true;
}

static bool navigate_request(const char *screen, const char *style, uint32_t now,
                             char *out, size_t cap)
{
    if (!screen && !style) return false;
    if (!screen) screen = "watch";
    if (lesson >= 0 && now - last_lesson_ms >= 180000U) lesson = -1;
    const bool help = !strcasecmp(screen, "help");
    const bool stop = !strcasecmp(screen, "stop");
    const char *dest = screen;
    int target = -1;
    if (!strcasecmp(screen, "tour")) target = 0;
    else if (lesson >= 0 && jr_display_apps_page() < JR_APPS_CHARACTER_BASE) {
        if (!strcasecmp(screen, "next")) target = lesson + 1;
        if (!strcasecmp(screen, "previous") || !strcasecmp(screen, "back"))
            target = lesson > 0 ? lesson - 1 : 0;
        if (!strcasecmp(screen, "repeat")) target = lesson;
    }
    if ((help || stop || target >= 0) && style) return false;
    if (target >= 0) dest = lessons[target].screen;
    if (!help && !stop && !go_to_screen(dest, style)) return false;
    if (!help) lesson = target == LESSON_COUNT - 1 ? -1 : target;
    if (lesson >= 0) last_lesson_ms = now;
    const char *view = voice_glass_view();
    const char *tip = stop ? "Tour stopped." : target >= 0 ? lessons[target].tip : screen_tip(view);
    const int index = jr_display_apps_page() - JR_APPS_CHARACTER_BASE;
    snprintf(out, cap, "{\"ok\":true,\"screen\":\"%s\",\"watch_style\":\"%s\","
             "\"character\":\"%s\",\"preview\":\"%s\","
             "\"step\":%d,\"steps\":%d,\"wait\":%s,\"tip\":\"%s\"}",
             view, jr_display_watch_style_name(jr_display_watch_style()),
             jr_display_character_name(jr_display_character()),
             index >= 0 ? jr_display_character_name((uint8_t)index) : "",
             target >= 0 ? target + 1 : lesson + 1, LESSON_COUNT,
             lesson >= 0 ? "true" : "false", tip);
    return true;
}

void device_navigate(const jr_command_t *cmd, local_tool_result_t *slot, uint32_t now_ms)
{
    char *out = slot->response_json;
    const size_t cap = sizeof slot->response_json;
    if (jr_session_gen_is_stale(s_app.orch.session.session_gen, cmd->session_gen)) {
        slot->status = JR_TOOL_STATUS_STALE;
        snprintf(out, cap, "{\"error\":{\"code\":\"stale_session\"}}");
        return;
    }
    cJSON *args = cJSON_ParseWithOpts(cmd->tool_args ? cmd->tool_args : "{}", NULL, true);
    const cJSON *screen = cJSON_GetObjectItemCaseSensitive(args, "screen");
    const cJSON *style = cJSON_GetObjectItemCaseSensitive(args, "watch_style");
    bool valid = cJSON_IsObject(args) && (screen || style) &&
        cJSON_GetArraySize(args) == (screen != NULL) + (style != NULL) &&
        (!screen || cJSON_IsString(screen)) && (!style || cJSON_IsString(style));
    bool busy = false;
    const jr_watch_style_t before = jr_display_watch_style();
    if (valid) {
        busy = !s_brain_lock || xSemaphoreTake(s_brain_lock, 0) != pdTRUE;
        if (!busy) {
            busy = navigation_busy(now_ms);
            if (!busy) valid = navigate_request(cJSON_GetStringValue(screen), cJSON_GetStringValue(style),
                                                now_ms, out, cap);
            xSemaphoreGive(s_brain_lock);
        }
    }
    cJSON_Delete(args);
    if (busy) {
        slot->status = JR_TOOL_STATUS_UNAVAILABLE;
        snprintf(out, cap, "{\"error\":{\"code\":\"screen_busy\",\"message\":\"Do not retry this turn.\"}}");
    } else if (!valid) {
        slot->status = JR_TOOL_STATUS_INVALID_ARGS;
        snprintf(out, cap, "{\"error\":{\"code\":\"invalid_glass\",\"message\":\"Choose a listed screen, valid page or watch style.\"}}");
    } else {
        const jr_watch_style_t after = jr_display_watch_style();
        if (after != before) persist_watch_style((uint8_t)after);
        jr_mood_poke_awake(&s_mood, now_ms);
        atomic_store(&s_glass_poke_req, true);
    }
}
