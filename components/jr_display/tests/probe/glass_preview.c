/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * glass_preview: the production compositor, played through time on the host.
 *
 * It #includes jr_display.c over the same stubs the frame tests use, starts
 * from one of frame_scenes.inc's complete device states, then plays a script
 * of timed steps: input (swipes, taps, the control shade), state changes
 * (battery, agent rim, mute) and waits. Time is the stub clock, advanced one
 * frame interval per frame; every transition is the production state machine
 * (nav_step, sp_fade_tick, overlay_fade_tick) reacting to that clock and to
 * the input, never an interpolation made here. Each frame is composed in
 * 12-row strips exactly as panel_flush does and appended to the output as raw
 * 466x466 RGB888.
 *
 * What the host cannot do, and this stands in for:
 *   - classic Home uses decoded EAF animation on the device; here the
 *     frames come from firmware/mascot/reactive/preview/rwave_*.png contact
 *     sheets cut by scripts/glass-preview.py into bg=DIR/face*.rgb565.
 *     Auto Home with holo on and Talk render directly in the compositor;
 *   - the six baked dials are decoded EAFs; here they are the
 *     dial_*_preview.png files, as bg=DIR/dial_NAME.rgb565;
 *   - input is not routed through main.c (it does not link on the host). The
 *     verbs below call the same jr_display_nav_* / watch / caption functions
 *     main.c calls, in the order main.c calls them; see docs/reference/
 *     glass-preview.md for the mapping and what it leaves out.
 *
 * Usage: glass_preview SCRIPT out=FILE [bg=DIR] [fps=N] [knob=WORD]
 *   knob=WORD  the perf knob word (perf_knob.h) the whole run uses; absent = 0, the shipped path.
 *              With JR_KNOB_PANEL_DIP (1) the panel dip runs: the brightness chain is pumped in 39
 *              sub-steps of every frame, as panel_flush does (one per strip), the frame is dimmed by
 *              the light the glass had over its scan (the mean of f(dip) at those sub-steps), and
 *              "DIP <frame> <ms> <dip> <sent>" lists every brightness write made inside a frame.
 *   stdout: "F <index> <ms> <hash>" per recorded frame, "NOTE ..." lines,
 *           "MARK <frame> <line>" for every script step. exit 2 on a bad script.
 *
 * Script: one step per line, '#' starts a comment.
 *   scene NAME            hard cut to a frame_scenes.inc state (settles 1.5 s unrecorded)
 *   wait MS               play MS of clock, frames recorded
 *   swipe up|down|left|right     the centre-glass swipe, routed as main.c does
 *   tap X Y               jr_display_hit(); the privacy button toggles mute
 *   open shade | close shade     the BOOT-button door into the shade and the way out
 *   home                  double tap: nav_home
 *   set battery N | set charging on|off | set mute on|off | set agent N | set caption TEXT
 *   set usb on|off        the charger (the rest face needs it for a nightstand)
 *   set rest nightstand|glance|dream|off   the rest face (main.c's companion_update), composed as panel_flush does
 *   set time HH MM | set night on|off   the clock shown, and the night flag of the rest face
 *   set face idle|listening|thinking|speaking|muted|error   leave Talk and clear the voice signal
 *   set talk listening|thinking|speaking|ready [KEY]   e.g. set talk speaking wink
 *   set talk off          release Talk and cancel any reaction. Mute also cancels.
 *   set holo on|off       enable Voice wave on Home
 *   set character NAME  choose the saved Home/Talk character for this run
 *   set preview NAME    open Apps > Character without applying the choice
 *   set apps 0|1|2|off    open a launcher page or close the menu
 *   set space weather     navigate to the Weather screen
 *   set voice PEAK        synthetic syllables, 0..255 amplitude + 16 spectrum bands (0 stops)
 *   set ota idle|preflight|blocked|receiving PCT|verifying|rebooting|probation|valid|failed [PCT]|rollback
 *   set condition TEXT    the weather's condition word ("MAINLY CLEAR")
 *   set card progress [0..100]|success|error|notice|consent [0..100]|choice|off
 *   set card job-shortest|job-longest|job-widest|job-queued|job-failed
 *   set expression NAME [CAPTION]   present a companion gesture, or off to dismiss
 */
#include <stdint.h>
#include "jr_display.c"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "idf_stubs.inc"
#include "frame_scenes.inc"
#include "../job_card_cases.h"

#define PV_PRE_FRAMES 36

static const char *const PV_DIAL_FILE[6] = { "diver", "dress", "pilot", "future", "skeleton", "celestial" };

static uint16_t *s_pv_face;          /* nface frames of 466*466 */
static int s_pv_nface;
static uint16_t *s_pv_dial[6];
static bool s_pv_dial_tried[6];
static int s_pv_fps = 24;
static bool s_pv_note_face, s_pv_note_dial;
static uint16_t *s_pv_black;
static bool s_pv_dip;                /* JR_KNOB_PANEL_DIP: the frames are dimmed by the panel */
static int s_pv_light = 256;         /* the light of the frame being recorded, 0..256 */
static long s_pv_dip_rows;

static int pv_dial_slot(jr_face_t f)
{
    switch (f) {
    case JR_FACE_DIAL_DIVER: return 0;
    case JR_FACE_DIAL_DRESS: return 1;
    case JR_FACE_DIAL_PILOT: return 2;
    case JR_FACE_DIAL_FUTURE: return 3;
    case JR_FACE_DIAL_SKELETON: return 4;
    case JR_FACE_DIAL_CELESTIAL: return 5;
    default: return -1;
    }
}

static uint16_t *pv_load(const char *dir, const char *name, long *bytes)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint16_t *b = n > 0 ? malloc((size_t)n) : NULL;
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    fclose(f);
    if (b) *bytes = n;
    return b;
}

static const char *s_pv_bg;

/* The host gfx stubs only remember the source and segment. Bind the contact
 * sheet pixels as the clip so apply_face controls the same amplitude buckets,
 * decay hold and segment length that the hardware presenter would use. */
static const uint16_t *pv_face_frame(jr_display_ctx_t *ctx, jr_face_t face, int64_t us)
{
    static const char *const files[JR_FACE_COUNT] = {
        [JR_FACE_LISTENING] = "face_listen.rgb565", [JR_FACE_THINKING] = "face_think.rgb565",
        [JR_FACE_SPEAKING] = "face_speak.rgb565", [JR_FACE_MUTED] = "face_muted.rgb565",
    };
    static bool tried[JR_FACE_COUNT];
    static int64_t segment_us;
    const size_t frame_px = 466u * 466u;
    jr_display_clip_t *clip = &ctx->clips[face];
    if (s_pv_bg && files[face] && !tried[face]) {
        tried[face] = true;
        long bytes = 0;
        uint16_t *pixels = pv_load(s_pv_bg, files[face], &bytes);
        const size_t stride = frame_px * sizeof *pixels;
        if (pixels && bytes >= (long)(2 * stride) && bytes % stride == 0) {
            clip->data = (uint8_t *)pixels;
            clip->size = (size_t)bytes;
            clip->total_frames = (uint32_t)(bytes / stride);
            clip->last_frame = clip->total_frames - 1u;
            printf("NOTE voice: %s, %u preview frames\n", files[face], clip->total_frames);
        } else {
            free(pixels);
            fprintf(stderr, "preview: missing or incomplete %s, using idle art\n", files[face]);
        }
    }
    if (!clip->data) {
        ctx->active = NULL;
        ctx->shown_face = face;
        if (!s_pv_face) return s_pv_black;
        return s_pv_face + (size_t)(((us / 1000) * 24 / 1000) % s_pv_nface) * frame_px;
    }
    const unsigned before = s_stub_segments;
    if (apply_face(ctx, face, face, (uint8_t)diag_load(&ctx->requested_amplitude), NULL) != ESP_OK) {
        fprintf(stderr, "preview: failed to present %s\n", files[face]);
        exit(2);
    }
    if (s_stub_segments != before) segment_us = us;
    const size_t frame = (size_t)((us - segment_us) * s_stub_segment_fps / 1000000) %
                         (s_stub_segment_end + 1u);
    return (const uint16_t *)clip->data + frame * frame_px;
}

static uint16_t *pv_dial(jr_face_t f)
{
    const int s = pv_dial_slot(f);
    if (s < 0) return NULL;
    if (!s_pv_dial_tried[s]) {
        s_pv_dial_tried[s] = true;
        char name[64];
        long n = 0;
        snprintf(name, sizeof name, "dial_%s.rgb565", PV_DIAL_FILE[s]);
        if (s_pv_bg) s_pv_dial[s] = pv_load(s_pv_bg, name, &n);
        if (s_pv_dial[s] && n != 466L * 466L * 2L) { free(s_pv_dial[s]); s_pv_dial[s] = NULL; }
        if (!s_pv_dial[s]) fprintf(stderr, "preview: no %s, the watch clears its disc instead\n", name);
    }
    return s_pv_dial[s];
}

/* ---- the script ---- */
typedef struct { char verb[16]; char a[96]; int x, y; int line; } pv_step_t;

static int pv_parse(const char *path, pv_step_t **out)
{
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); return -1; }
    pv_step_t *st = calloc(2048, sizeof *st);
    int n = 0, ln = 0;
    char buf[256];
    while (fgets(buf, sizeof buf, f)) {
        ln++;
        char *h = strchr(buf, '#');
        if (h) *h = 0;
        char *p = buf;
        while (*p == ' ' || *p == '\t') p++;
        size_t l = strlen(p);
        while (l && (p[l - 1] == '\n' || p[l - 1] == '\r' || p[l - 1] == ' ' || p[l - 1] == '\t')) p[--l] = 0;
        if (!l) continue;
        pv_step_t *s = &st[n];
        s->line = ln;
        char rest[160] = "";
        if (sscanf(p, "%15s %159[^\n]", s->verb, rest) < 1) continue;
        snprintf(s->a, sizeof s->a, "%s", rest);
        const char *v = s->verb;
        bool ok = false;
        if (!strcmp(v, "scene")) ok = *rest != 0;
        else if (!strcmp(v, "wait")) ok = atoi(rest) > 0;
        else if (!strcmp(v, "swipe")) ok = !strcmp(rest, "up") || !strcmp(rest, "down") || !strcmp(rest, "left") || !strcmp(rest, "right");
        else if (!strcmp(v, "tap")) ok = sscanf(rest, "%d %d", &s->x, &s->y) == 2;
        else if (!strcmp(v, "open") || !strcmp(v, "close")) ok = !strcmp(rest, "shade");
        else if (!strcmp(v, "home")) ok = true;
        else if (!strcmp(v, "tilt")) ok = !strncmp(rest, "orbit ", 6) || sscanf(rest, "%d %d", &s->x, &s->y) == 2;
        else if (!strcmp(v, "set")) ok = strlen(rest) > 2;
        if (!ok) { fprintf(stderr, "%s:%d: bad step '%s'\n", path, ln, p); free(st); fclose(f); return -1; }
        if (++n >= 2048) break;
    }
    fclose(f);
    *out = st;
    return n;
}

/* ---- state the script owns ---- */
static int s_batt = 74;
static bool s_chg = true, s_mute, s_usb = true;
static jr_display_rest_mode_t s_pv_rest = JR_DISPLAY_REST_NONE;
static bool s_pv_peek;                  /* `set peek on`: the clock peek of a non-WATCH screen */
static int s_pv_hh = 10, s_pv_mm = 8;   /* the clock the script shows; `set time HH MM` */
static bool s_pv_night;                 /* `set night on|off`: the rest face's night flag */
static int64_t s_frame;     /* frames played since the first scene, recorded or not */
static FILE *s_outf;
static long s_recorded;

/* Synthetic input only. The real compositor owns all motion, including how
 * it handles a silent pre-roll, phrase breaks and the tail of the last word. */
static uint8_t s_pv_peak;
static int64_t s_pv_voice_ms;
static jr_talk_mode_t s_pv_talk;

static void pv_silence(jr_face_t face)
{
    s_pv_peak = 0;
    jr_display_spectrum_set(NULL);
    display_present_cb(NULL, face, 0);
}

static void pv_end_talk(jr_face_t face)
{
    /* Cancel now even when the script starts a new turn before the next wait. */
    s_pv_talk = JR_TALK_OFF;
    jr_display_talk_set(JR_TALK_OFF, false, (uint32_t)(s_fake_us / 1000));
    pv_silence(face);
}

static void pv_voice_tick(jr_face_t face, int64_t ms)
{
    /* Each beat has its own stress and gap. The low, middle and bright
     * spectra alternate like vowels and fricatives, never using a live mic. */
    static const struct { int duration, voiced, stress, tone; } beats[] = {
        {220,180,180,0}, {180,145,135,2}, {355,285,255,1}, {415,175,150,0},
        {175,135,158,1}, {245,220,232,0}, {165,130,110,2}, {305,270,206,1},
        {515,245,142,0},
    };
    static const uint8_t shapes[][16] = {
        {50,137,231,255,197,119,73,106,146,97,56,37,27,17,12,6},
        {25,63,165,239,171,96,80,125,193,242,186,114,67,42,21,12},
        {10,22,48,57,78,65,52,81,110,125,184,225,255,212,137,85},
    };
    if (!s_pv_peak) return;
    if (s_pv_voice_ms < 0) s_pv_voice_ms = ms;
    int cycle = 0;
    for (size_t i = 0; i < sizeof beats / sizeof beats[0]; i++) cycle += beats[i].duration;
    int t = (int)((ms - s_pv_voice_ms) % cycle);
    size_t b = 0;
    while (t >= beats[b].duration) t -= beats[b++].duration;
    const int width = beats[b].voiced;
    /* A short attack, followed by a longer decay and a genuine zero. */
    const int env = t >= width ? 0 : t < 40 ? t * 255 / 40 : (width - t) * 255 / (width - 40);
    const uint8_t amp = (uint8_t)(s_pv_peak * beats[b].stress * env / (255 * 255));
    uint8_t bands[16];
    for (int i = 0; i < 16; i++) bands[i] = (uint8_t)(amp * shapes[beats[b].tone][i] / 255);
    jr_display_spectrum_set(bands);
    display_present_cb(NULL, face, amp);
}

static void pv_env(void)
{
    if (s_mute && s_pv_talk != JR_TALK_OFF) {
        pv_end_talk(JR_FACE_MUTED);
    } else if (s_mute && s_pv_peak) pv_silence((jr_face_t)diag_load(&s_display.requested_face));
    jr_display_set_hud_env((uint8_t)s_batt, s_chg, s_mute, 0.0f, 0.0f);
    if (s_batt == 255) jr_display_power_set(255U, 0U, s_usb, false);
    else jr_display_power_set((uint8_t)s_batt, s_batt < 20 ? 3500U : 4020U, s_usb, s_chg);
}

/* main.c's shell_caption_space: the screen's name, as a label (it times itself out). */
static void pv_caption_space(void)
{
    static const char *const nm[JR_DISPLAY_SPACE_COUNT] = { "JARVIS", "", "WEATHER", "STATUS", "DESK", "ACTIVITY" };
    const jr_display_space_t sp = jr_display_nav_space();
    jr_display_caption_label(sp < JR_DISPLAY_SPACE_COUNT ? nm[sp] : "JARVIS", JR_DISPLAY_LABEL_SCREEN);
}

/* main.c's swipe handler for a centre swipe, in its order (overlay branch, then
 * the ring, the watch style, then the caption chain). */
static void pv_swipe(const char *dir)
{
    const bool up = !strcmp(dir, "up"), down = !strcmp(dir, "down");
    const bool horiz = !up && !down;
    const jr_display_overlay_t overlay = jr_display_nav_overlay();
    const jr_display_space_t space_before = jr_display_nav_space();
    bool style_changed = false;
    if (overlay == JR_DISPLAY_OVERLAY_SHADE) {
        if (!horiz) jr_display_nav_up();           /* either vertical leaves the shade */
        /* left/right on the shade moves the volume in production: not modelled */
    } else if (horiz) {
        if (overlay == JR_DISPLAY_OVERLAY_NONE && jr_display_nav_space() == JR_DISPLAY_SPACE_WATCH) {
            jr_display_watch_style_step(!strcmp(dir, "right") ? 1 : -1);
            style_changed = true;
        }
        /* a peek of any other screen arms a 10 s clock in production: not modelled */
    } else if (down) {
        if (overlay == JR_DISPLAY_OVERLAY_DETAIL) jr_display_nav_down();
        else jr_display_nav_next();
    } else {
        jr_display_nav_prev();
    }
    if (style_changed) {
        char cap[24];
        snprintf(cap, sizeof cap, "WATCH - %s", jr_display_watch_style_name(jr_display_watch_style()));
        jr_display_caption_label(cap, JR_DISPLAY_LABEL_WATCH_STYLE);
    } else if (jr_display_nav_space() == space_before && jr_display_nav_overlay() != overlay) {
        /* a sheet or the shade opened or closed over the same screen: each carries
         * its own hint line, and none lingers (main.c: the same condition) */
    } else if (!horiz) {
        pv_caption_space();
    }
}

/* ---- the scripted tilt (tilt parallax) ----
 * `tilt X Y` holds the sensor at (X, Y) milli-g, the in-plane UP vector in
 * screen axes. `tilt orbit PERIOD_MS AMP_MG` walks ONE circle of radius AMP
 * that starts and ends at the pose it was in (the origin), then holds there.
 * The render task asks for it once a frame, exactly as main.c's source does,
 * and shapes it with the real tilt.h. */
static int     s_pv_tx, s_pv_ty;
static bool    s_pv_orbit;
static int64_t s_pv_orbit_t0_us;
static int     s_pv_orbit_ms, s_pv_orbit_amp;

static bool pv_tilt_source(int *x, int *y)
{
    if (s_pv_orbit) {
        const int64_t el = (s_fake_us - s_pv_orbit_t0_us) / 1000;
        if (el >= s_pv_orbit_ms) {
            s_pv_orbit = false;
            s_pv_tx = s_pv_ty = 0;
        } else {
            const double th = 6.283185307179586 * (double)el / (double)s_pv_orbit_ms;
            s_pv_tx = (int)(s_pv_orbit_amp * (cos(th) - 1.0));
            s_pv_ty = (int)(s_pv_orbit_amp * sin(th));
        }
    }
    *x = s_pv_tx;
    *y = s_pv_ty;
    return true;
}

/* ---- one frame ---- */
static uint16_t *s_pv_fb;

#ifdef PV_COST
/* Built by hand with -DPV_COST under callgrind (docs/reference/glass-preview.md):
 * every recorded frame's instruction count is dumped on its own, so the worst
 * frame of a transition is read off, not guessed. */
#include <valgrind/callgrind.h>
#endif

/* panel_flush's pump at `us` of the frame: the brightness chain, and the line of the table when
 * it wrote. Returns the light the glass has after it. */
static int pv_pump(int64_t us, bool record)
{
    const unsigned calls = s_stub_brightness_calls;
    const int64_t keep = s_fake_us;
    s_fake_us = us;
    brightness_pump();
    if (record && s_stub_brightness_calls != calls) {
        printf("DIP %ld %lld %d %u\n", s_recorded, (long long)(us / 1000), s_dip,
               (unsigned)s_stub_panel_brightness);
        s_pv_dip_rows++;
    }
    s_fake_us = keep;
    return dip_light(s_dip);
}

static void pv_frame(int64_t t_us, bool record, uint16_t *fb)
{
    jr_display_ctx_t *ctx = &s_display;
    const int64_t ms = t_us / 1000;
    s_fake_us = t_us;

    jr_display_sun_set(6 * 60 + 30, 18 * 60 + 40);       /* a November day */
    jr_display_clock_set_date(2, 10, 10);                 /* TUE 10 */
    const bool watch = jr_display_nav_space() == JR_DISPLAY_SPACE_WATCH;
    if (watch || s_pv_peek || s_pv_rest != JR_DISPLAY_REST_NONE) jr_display_clock_set(true, s_pv_hh, s_pv_mm, (int)((ms / 1000) % 60));
    else jr_display_clock_set(false, 0, 0, 0);
#ifdef PV_COST
    if (record) CALLGRIND_ZERO_STATS;
#endif

    /* the presenter binds the dial the compositor asked for on its last frame
     * (watch_publish, via watch_dial_face): one frame of latency, no more */
    const jr_face_t dial = watch_dial_face();
    /* No presenter task on the host. Complete the mailbox handoff before
     * the frame latch so the HUD sees the face main.c requested. */
    const jr_face_t requested = (jr_face_t)diag_load(&ctx->requested_face);
    pv_voice_tick(requested, ms);
    /* A reaction can expire during a wait, just as it does in the voice loop. */
    if (s_pv_talk != JR_TALK_OFF) jr_display_talk_set(s_pv_talk, true, (uint32_t)ms);
    jr_display_rest_voice_busy_set(requested == JR_FACE_LISTENING && s_pv_peak != 0);
    diag_store(&ctx->applied_face, dial == JR_FACE_COUNT ? requested : dial);
    uint16_t *dbuf = dial != JR_FACE_COUNT ? pv_dial(dial) : NULL;
    const uint16_t *face;
    if (dbuf) {
        s_dial_frame = dbuf;
        s_dial_frame_face = dial;
        s_dial_blit = true;
        face = pv_face_frame(ctx, JR_FACE_IDLE, t_us);
        ctx->shown_face = dial;
        s_pv_note_dial = true;
    } else {
        s_dial_blit = false;
        face = pv_face_frame(ctx, requested, t_us);
    }
    s_parked = !s_dial_blit && __atomic_load_n(&s_park_want, __ATOMIC_ACQUIRE) != 0;

    int light_sum = 0, light_n = 0;
    if (s_pv_dip) {
        light_sum += pv_pump(t_us, record);        /* panel_flush: the pump, then the frame-start latch */
        light_n++;
    }
    overlay_fade_tick();

    if (s_parked) face = s_pv_black;
    if (!s_pv_face) s_pv_note_face = true;
    s_watch_still = watch_rest_day(ctx);       /* panel_flush latches it once a frame */
    for (int y = 0; y < 466; y += 12) {
        const int y2 = y + 12 > 466 ? 466 : y + 12;
        uint16_t *p = fb + (size_t)y * 466;
        if (s_pv_dip && y > 0) {
            light_sum += pv_pump(t_us + (int64_t)(1000000LL / s_pv_fps) * (y / 12) / 39, record);
            light_n++;
        }
        memcpy(p, face + (size_t)y * 466, (size_t)(y2 - y) * 466u * sizeof(uint16_t));
        /* panel_flush: exclusive foregrounds take precedence over rest and Home. */
        if (apply_foreground_screen(ctx, y, y2, p)) continue;
        const jr_display_rest_mode_t rest = rest_eligible(ctx);
        if (rest == JR_DISPLAY_REST_DREAM) {
            apply_dream_overlay(ctx, y, y2, p);
        } else if (rest != JR_DISPLAY_REST_NONE) {
            (void)apply_companion_overlay(ctx, y, y2, p, rest);
        } else {
            apply_dial(ctx, 0, y, 466, y2, p);
            apply_hud_overlay(ctx, 0, y, 466, y2, p);
            apply_shell_overlay(ctx, 0, y, 466, y2, p);
        }
    }
    if (s_pv_dip) {
        dip_frame_done();                /* panel_flush: the last strip of the frame is submitted */
        s_pv_light = light_n > 0 ? light_sum / light_n : 256;
        static uint32_t last_hold;
        if (record && s_dip_hold_ms != last_hold) {
            printf("HOLD %ld %u\n", s_recorded, (unsigned)s_dip_hold_ms);   /* the dark's length, as dip_hold_ms reports it */
            last_hold = s_dip_hold_ms;
        }
    }
    s_frame++;
    if (!record) return;
#ifdef PV_COST
    {
        char nm[32];
        snprintf(nm, sizeof nm, "f%ld", s_recorded);
        CALLGRIND_DUMP_STATS_AT(nm);
    }
#endif
    static unsigned char *rgb;
    if (!rgb) rgb = malloc(466u * 466u * 3u);
    for (int i = 0; i < 466 * 466; i++) {
        const uint16_t v = fb[i];
        rgb[i * 3 + 0] = (unsigned char)((((v >> 11) & 31) * 255 / 31) * s_pv_light / 256);
        rgb[i * 3 + 1] = (unsigned char)((((v >> 5) & 63) * 255 / 63) * s_pv_light / 256);
        rgb[i * 3 + 2] = (unsigned char)(((v & 31) * 255 / 31) * s_pv_light / 256);
    }
    fwrite(rgb, 1, 466u * 466u * 3u, s_outf);
    printf("F %ld %lld %016llx %d\n", s_recorded, (long long)ms, (unsigned long long)fc_hash(fb), s_pv_light);
    s_recorded++;
}

static int64_t pv_t_of(int64_t frame) { return frame * 1000000LL / s_pv_fps; }

/* Stable sample stock, routed through the actual snapshot and touch APIs. */
static void pv_reef(int biome)
{
    const jr_display_aq_state_t tank = {
        .active = true, .biome = (uint8_t)biome, .hour = 14, .coral_level = 5,
        .fish_count = 6, .fish = {{0, 2, 35, 18}, {1, 2, 45, 102}, {2, 2, 39, 72},
                                  {3, 3, 71, 32}, {5, 3, 12, 13}, {6, 2, 54, 92}},
    };
    jr_display_aquarium_set(&tank);
}

static void pv_scene(const char *name)
{
    const fc_scene_t *sc = NULL;
    for (int i = 0; i < FC_NSCENES; i++) if (!strcmp(FC_SCENES[i].name, name)) sc = &FC_SCENES[i];
    if (!sc) { fprintf(stderr, "unknown scene %s (probe frame list shows them)\n", name); exit(2); }
    const int64_t keep = s_fake_us;
    fc_setup(sc);
    s_fake_us = keep;
    s_fade_prev_ms = (uint32_t)(keep / 1000);
    s_batt = sc->batt;
    s_chg = sc->charging;
    s_mute = sc->muted;
    pv_end_talk(JR_FACE_IDLE);
    s_pv_rest = JR_DISPLAY_REST_NONE;
    s_pv_peek = false;
    s_usb = true;
    jr_display_rest_set(JR_DISPLAY_REST_NONE, true, false);
    pv_env();
    s_pv_dip = s_dip_on;
    if (s_pv_dip) {                      /* the mood at full light, the panel at rest */
        jr_display_set_brightness(100U);
        atomic_store(&s_brightness_shown, 100);
        atomic_store(&s_brightness_have, 100U);
        s_stub_panel_brightness = 100U;
    }
    s_pv_light = 256;
    for (int i = 0; i < PV_PRE_FRAMES; i++) pv_frame(pv_t_of(s_frame), false, s_pv_fb);
}

/* Synthetic states, through the same setters the two demo boots use. */
static bool pv_security(const char *state)
{
    jr_display_security_room_phase_t room = JR_DISPLAY_SECURITY_ROOM_OFF;
    jr_display_security_wifi_t wifi = {0};
    uint16_t counts[JR_DISPLAY_SECURITY_ROOM_CATEGORIES] = {0};
    bool limited = false;
    if (!strcmp(state, "scan-starting")) room = JR_DISPLAY_SECURITY_ROOM_STARTING;
    else if (!strcmp(state, "switching")) room = JR_DISPLAY_SECURITY_ROOM_SWITCHING;
    else if (!strcmp(state, "wifi-starting")) wifi.phase = JR_DISPLAY_SECURITY_WIFI_STARTING;
    else if (!strcmp(state, "room-empty") || !strcmp(state, "room-live") || !strcmp(state, "room-full")) {
        room = JR_DISPLAY_SECURITY_ROOM_LIVE;
        if (strcmp(state, "room-empty")) {
            const uint16_t observed[] = {3, 9, 7, 4, 11};
            memcpy(counts, observed, sizeof counts);
        }
        if (!strcmp(state, "room-full")) {
            counts[4] = 97;
            limited = true;
        }
    } else if (!strcmp(state, "wifi-waiting") || !strcmp(state, "wifi-long-name") ||
               !strcmp(state, "wifi-joined") || !strcmp(state, "wifi-page")) {
        const bool long_name = !strcmp(state, "wifi-long-name");
        wifi.phase = long_name || !strcmp(state, "wifi-waiting") ?
            JR_DISPLAY_SECURITY_WIFI_WAITING : JR_DISPLAY_SECURITY_WIFI_JOINED;
        strcpy(wifi.ssid, long_name ? "JARVIS-WWWWWWWWWWWWWWWWWWWW-DEMO" : "JARVIS-SECURITY-DEMO");
        strcpy(wifi.key, "LABKEY234XYZ");
        strcpy(wifi.host, "192.0.2.1");
        if (wifi.phase == JR_DISPLAY_SECURITY_WIFI_JOINED) strcpy(wifi.hostname, "EXAMPLE-DEVICE");
        if (!strcmp(state, "wifi-page")) {
            wifi.opened = true;
            wifi.system = "Android";
            wifi.browser = "Chrome";
            strcpy(wifi.language, "en-GB");
        }
    } else if (strcmp(state, "off")) return false;
    jr_display_security_room_set(room, counts, limited);
    jr_display_security_wifi_set(&wifi);
    return true;
}

/* A staged update from slot 0 to slot 1. Only publish display facts. Leave
 * the underlying surface, caption and voice state intact to test occlusion. */
static bool pv_ota(const char *args)
{
    static const struct {
        const char *name;
        jr_display_ota_state_t state;
        uint8_t percent, active;
    } stages[] = {
        {"idle",       JR_DISPLAY_OTA_IDLE,          0, 0},
        {"preflight",  JR_DISPLAY_OTA_PREFLIGHT,     0, 0},
        {"blocked",    JR_DISPLAY_OTA_BLOCKED,       0, 0},
        {"receiving",  JR_DISPLAY_OTA_RECEIVING,     0, 0},
        {"verifying",  JR_DISPLAY_OTA_VERIFYING,   100, 0},
        {"rebooting",  JR_DISPLAY_OTA_REBOOTING,   100, 0},
        {"probation",  JR_DISPLAY_OTA_PROBATION,     0, 1},
        {"valid",      JR_DISPLAY_OTA_VALID,       100, 1},
        {"failed",     JR_DISPLAY_OTA_FAILED,        0, 0},
        {"rollback",   JR_DISPLAY_OTA_ROLLED_BACK, 100, 0},
    };
    char name[16];
    int pos = 0;
    if (sscanf(args, "%15s %n", name, &pos) != 1) return false;
    const char *value = args + pos;
    for (size_t i = 0; i < sizeof stages / sizeof stages[0]; i++) {
        if (strcmp(name, stages[i].name)) continue;
        const jr_display_ota_state_t state = stages[i].state;
        const uint8_t active = stages[i].active;
        uint8_t percent = stages[i].percent;
        if (*value) {
            if (state != JR_DISPLAY_OTA_RECEIVING && state != JR_DISPLAY_OTA_FAILED) return false;
            if (strspn(value, "0123456789") != strlen(value)) return false;
            const long pct = strtol(value, NULL, 10);
            if (pct > 100) return false;
            percent = (uint8_t)pct;
        } else if (state == JR_DISPLAY_OTA_RECEIVING) {
            return false;
        }
        jr_display_ota_set(state, percent, active, 1u - active, state != JR_DISPLAY_OTA_BLOCKED);
        printf("NOTE ota %s %u%% slot %u frame %ld\n", name, percent, active, s_recorded);
        return true;
    }
    return false;
}

/* Drive the real Talk mailbox and voice lane. Issuing a reaction during
 * speech leaves the current syllable (and any explicit set voice) intact. */
static bool pv_talk(const char *args)
{
    if (!strcmp(args, "off")) {
        pv_end_talk(s_mute ? JR_FACE_MUTED : JR_FACE_LISTENING);
        return true;
    }
    static const struct {
        const char *phase;
        jr_talk_mode_t mode;
        jr_face_t face;
        uint8_t peak;
    } phases[] = {
        {"ready",     JR_TALK_READY,     JR_FACE_LISTENING, 0},
        {"listening", JR_TALK_LISTENING, JR_FACE_LISTENING, 170},
        {"thinking",  JR_TALK_THINKING,  JR_FACE_THINKING,  0},
        {"speaking",  JR_TALK_SPEAKING,  JR_FACE_SPEAKING,  235},
    };
    char phase[16], key[32], extra;
    const int n = sscanf(args, "%15s %31s %c", phase, key, &extra);
    if (s_mute || n < 1 || n > 2) return false;
    for (size_t i = 0; i < sizeof phases / sizeof phases[0]; ++i) {
        if (strcmp(phase, phases[i].phase)) continue;
        const jr_talk_mode_t mode = phases[i].mode;
        const uint32_t ms = (uint32_t)(pv_t_of(s_frame) / 1000);
        if (n == 2 && !jr_display_talk_react(key, ms, 5000U)) return false;
        if (mode != s_pv_talk) {
            pv_silence(phases[i].face);
            s_pv_peak = phases[i].peak;
            s_pv_voice_ms = -1;
        }
        s_pv_talk = mode;
        return true;
    }
    return false;
}

static bool pv_expression(const char *args)
{
    if (!strcmp(args, "off")) {
        jr_display_surface_dismiss();
        return true;
    }
    jr_display_surface_t surface = { .kind = JR_DISPLAY_SURFACE_EXPRESSION };
    const size_t n = strcspn(args, " \t");
    const char *caption = args + n;
    caption += strspn(caption, " \t");
    if (!n || n >= sizeof surface.title || strlen(caption) >= JR_DISPLAY_EXPRESSION_CAP) return false;
    memcpy(surface.title, args, n);
    memcpy(surface.body, caption, strlen(caption) + 1);
    return jr_display_surface_present(&surface) == ESP_OK;
}

static bool pv_card(const char *args)
{
    char kind[16], extra;
    int pct = 0;
    const int n = sscanf(args, "%15s %d %c", kind, &pct, &extra);
    if (n < 1 || n > 2 || pct < 0 || pct > 100) return false;
    jr_display_surface_t card;
    if (!strcmp(kind, "progress")) {
        card = (jr_display_surface_t){ .kind = JR_DISPLAY_SURFACE_PROGRESS,
            .title = "Firmware build", .body = "Compiling display drivers" };
        if (n == 2) snprintf(card.body, sizeof card.body, "%d%% Compiling display drivers", pct);
    } else if (!strcmp(kind, "consent")) {
        card = (jr_display_surface_t){ .kind = JR_DISPLAY_SURFACE_CONSENT,
            .title = "Apply changes?", .body = "Update the display driver and restart the device",
            .action_count = 2, .action_labels = {"Deny", "Allow"} };
    } else if (n != 1) {
        return false;
    } else if (!strcmp(kind, "job-shortest")) {
        return jr_display_job_approval_present(job_shortest) == ESP_OK;
    } else if (!strcmp(kind, "job-longest")) {
        return jr_display_job_approval_present(job_longest) == ESP_OK;
    } else if (!strcmp(kind, "job-widest")) {
        char goal[JR_DISPLAY_JOB_GOAL_CAP];
        job_widest(goal);
        return jr_display_job_approval_present(goal) == ESP_OK;
    } else if (!strcmp(kind, "job-queued")) {
        return jr_display_surface_present(&job_queued) == ESP_OK;
    } else if (!strcmp(kind, "job-failed")) {
        return jr_display_surface_present(&job_failed) == ESP_OK;
    } else if (!strcmp(kind, "choice")) {
        card = (jr_display_surface_t){ .kind = JR_DISPLAY_SURFACE_CHOICE,
            .title = "Pick a profile", .body = "How should the screen behave on battery?",
            .action_count = 3, .action_labels = {"Bright", "Balanced", "Low power"} };
    } else if (!strcmp(kind, "success")) {
        card = (jr_display_surface_t){ .kind = JR_DISPLAY_SURFACE_RESULT,
            .title = "Build passed", .body = "All checks passed in 42 seconds" };
    } else if (!strcmp(kind, "error")) {
        card = (jr_display_surface_t){ .kind = JR_DISPLAY_SURFACE_RESULT,
            .title = "Failed build", .body = "Display tests timed out" };
    } else if (!strcmp(kind, "notice")) {
        card = (jr_display_surface_t){ .kind = JR_DISPLAY_SURFACE_NOTICE,
            .title = "Review ready", .body = "Open the report on your desktop" };
    } else if (!strcmp(kind, "off")) {
        jr_display_surface_dismiss();
        return true;
    } else {
        return false;
    }
    if (jr_display_surface_present(&card) != ESP_OK) return false;
    if (card.kind == JR_DISPLAY_SURFACE_CONSENT) jr_display_surface_hold_set((uint8_t)pct);
    return true;
}

int main(int argc, char **argv)
{
    const char *script = argc > 1 ? argv[1] : NULL;
    const char *outp = NULL;
    for (int i = 2; i < argc; i++) {
        if (!strncmp(argv[i], "out=", 4)) outp = argv[i] + 4;
        else if (!strncmp(argv[i], "bg=", 3)) s_pv_bg = argv[i] + 3;
        else if (!strncmp(argv[i], "fps=", 4)) s_pv_fps = atoi(argv[i] + 4);
        else if (!strncmp(argv[i], "knob=", 5)) fc_knob_extra = (uint32_t)strtoul(argv[i] + 5, NULL, 0);
    }
    if (!script || !outp || s_pv_fps < 2 || s_pv_fps > 24) {
        fprintf(stderr, "usage: glass_preview SCRIPT out=FILE [bg=DIR] [fps=2..24] [knob=WORD]\n");
        return 2;
    }
    pv_step_t *st;
    const int n = pv_parse(script, &st);
    if (n < 0) return 2;
    if (n == 0 || strcmp(st[0].verb, "scene") != 0) { fprintf(stderr, "a script starts with 'scene NAME'\n"); return 2; }

    jr_display_set_tilt_source(pv_tilt_source);
    s_pv_black = calloc(466u * 466u, sizeof(uint16_t));
    s_pv_fb = malloc(466u * 466u * sizeof(uint16_t));
    if (s_pv_bg) {
        long bytes = 0;
        s_pv_face = pv_load(s_pv_bg, "face.rgb565", &bytes);
        if (s_pv_face) s_pv_nface = (int)(bytes / (466L * 466L * 2L));
        if (s_pv_nface < 1) { free(s_pv_face); s_pv_face = NULL; }
    }
    if (!s_pv_face) fprintf(stderr, "preview: no face.rgb565, classic EAF background is black\n");
    s_outf = fopen(outp, "wb");
    if (!s_outf) { fprintf(stderr, "cannot write %s\n", outp); return 2; }

    int64_t frames_left_carry = 0;
    (void)frames_left_carry;
    for (int i = 0; i < n; i++) {
        const pv_step_t *s = &st[i];
        printf("MARK %ld %d\n", s_recorded, s->line);
        if (!strcmp(s->verb, "scene")) {
            pv_scene(s->a);
        } else if (!strcmp(s->verb, "wait")) {
            const int ms = atoi(s->a);
            const int64_t t0 = pv_t_of(s_frame);
            /* frames whose clock falls inside [t0, t0 + ms) */
            while (pv_t_of(s_frame) < t0 + (int64_t)ms * 1000) pv_frame(pv_t_of(s_frame), true, s_pv_fb);
        } else if (!strcmp(s->verb, "swipe")) {
            pv_swipe(s->a);
            printf("NOTE swipe %s -> space %d overlay %d style %d\n", s->a, (int)jr_display_nav_space(),
                   (int)jr_display_nav_overlay(), (int)jr_display_watch_style());
        } else if (!strcmp(s->verb, "tap")) {
            jr_display_ripple(s->x, s->y);
            const jr_display_action_t a = jr_display_hit(s->x, s->y);
            if (jr_display_aquarium_active() && jr_display_nav_overlay() == JR_DISPLAY_OVERLAY_NONE) {
                jr_display_aquarium_tap((uint16_t)s->x, (uint16_t)s->y);
                printf("NOTE feed %d %d\n", s->x, s->y);
            } else if (a == JR_DISPLAY_ACT_AQUARIUM) {
                jr_display_nav_shade(false);
                pv_reef(0);
            } else if (a == JR_DISPLAY_ACT_PRIVACY_TOGGLE) {
                s_mute = !s_mute;
                pv_env();
            }
            printf("NOTE tap %d %d -> action %d\n", s->x, s->y, (int)a);
        } else if (!strcmp(s->verb, "open")) {
            jr_display_nav_shade(true);
        } else if (!strcmp(s->verb, "close")) {
            jr_display_nav_shade(false);
        } else if (!strcmp(s->verb, "home")) {
            jr_display_nav_home();
            pv_caption_space();
        } else if (!strcmp(s->verb, "tilt")) {
            if (!strncmp(s->a, "orbit ", 6)) {
                sscanf(s->a + 6, "%d %d", &s_pv_orbit_ms, &s_pv_orbit_amp);
                s_pv_orbit_t0_us = s_fake_us;
                s_pv_orbit = s_pv_orbit_ms > 0;
                s_pv_tx = s_pv_ty = 0;
            } else {
                s_pv_orbit = false;
                s_pv_tx = s->x;
                s_pv_ty = s->y;
            }
            printf("NOTE tilt %s\n", s->a);
        } else if (!strcmp(s->verb, "set")) {
            char k[24] = "", v[96] = "";
            sscanf(s->a, "%23s %95[^\n]", k, v);
            if (!strcmp(k, "battery")) { s_batt = atoi(v); pv_env(); }
            else if (!strcmp(k, "card") && pv_card(v)) continue;
            else if (!strcmp(k, "talk")) {
                if (!pv_talk(v)) {
                    fprintf(stderr, "%s:%d: Talk requires an unmuted phase [expression key] or off\n", script, s->line);
                    return 2;
                }
            }
            else if (!strcmp(k, "expression")) {
                if (!pv_expression(v)) {
                    fprintf(stderr, "%s:%d: invalid expression or caption\n", script, s->line);
                    return 2;
                }
            }
            else if (!strcmp(k, "security")) {
                if (!pv_security(v)) {
                    fprintf(stderr, "%s:%d: invalid Security Demo state: %s\n", script, s->line, v);
                    return 2;
                }
            }
            else if (!strcmp(k, "ota")) {
                if (!pv_ota(v)) {
                    fprintf(stderr, "%s:%d: invalid OTA stage or percent: %s\n", script, s->line, v);
                    return 2;
                }
            }
            else if (!strcmp(k, "glass") && !strcmp(v, "auto")) jr_display_glass3_set(JR_GLASS3_AUTO);
            else if (!strcmp(k, "glass") && !strcmp(v, "classic")) jr_display_glass3_set(JR_GLASS3_CLASSIC);
            else if (!strcmp(k, "character") || !strcmp(k, "preview")) {
                const int style = jr_display_character_index(v);
                if (style < 0) {
                    fprintf(stderr, "%s:%d: unknown character: %s\n", script, s->line, v);
                    return 2;
                }
                if (!strcmp(k, "character")) jr_display_character_set((uint8_t)style);
                else jr_display_nav_character_preview((uint8_t)style);
            }
            else if (!strcmp(k, "apps") && !strcmp(v, "off")) jr_display_nav_apps(-1);
            else if (!strcmp(k, "apps") && strlen(v) == 1 && v[0] >= '0' &&
                     v[0] < '0' + JR_APPS_PAGE_COUNT) jr_display_nav_apps(v[0] - '0');
            else if (!strcmp(k, "space") && !strcmp(v, "weather")) jr_display_nav_set(JR_DISPLAY_SPACE_WEATHER);
            else if (!strcmp(k, "holo") && (!strcmp(v, "on") || !strcmp(v, "off"))) jr_display_holo_set(!strcmp(v, "on"));
            else if (!strcmp(k, "voice")) {
                char *end;
                const long peak = strtol(v, &end, 10);
                const jr_face_t face = (jr_face_t)diag_load(&s_display.requested_face);
                if (v == end || *end || peak < 0 || peak > 255 ||
                    (peak && (s_mute || (face != JR_FACE_LISTENING && face != JR_FACE_SPEAKING)))) {
                    fprintf(stderr, "%s:%d: voice needs 0 or 1..255 while listening or speaking unmuted\n", script, s->line);
                    return 2;
                }
                pv_silence(face);
                s_pv_peak = (uint8_t)peak;
                s_pv_voice_ms = -1;
            }
            else if (!strcmp(k, "reef") && !strcmp(v, "off")) jr_display_aquarium_set(NULL);
            else if (!strcmp(k, "reef") && !strcmp(v, "shake")) jr_display_aquarium_shake();
            else if (!strcmp(k, "reef") && strlen(v) == 1 && v[0] >= '0' && v[0] <= '2') pv_reef(v[0] - '0');
            else if (!strcmp(k, "charging")) { s_chg = !strcmp(v, "on"); pv_env(); }
            else if (!strcmp(k, "mute")) { s_mute = !strcmp(v, "on"); pv_env(); }
            else if (!strcmp(k, "usb")) { s_usb = !strcmp(v, "on"); pv_env(); }
            else if (!strcmp(k, "rest")) {
                s_pv_rest = !strcmp(v, "nightstand") ? JR_DISPLAY_REST_NIGHTSTAND
                          : !strcmp(v, "glance") ? JR_DISPLAY_REST_GLANCE
                          : !strcmp(v, "dream") ? JR_DISPLAY_REST_DREAM : JR_DISPLAY_REST_NONE;
                jr_display_rest_set(s_pv_rest, s_usb, s_pv_night);
            }
            else if (!strcmp(k, "peek")) { s_pv_peek = !strcmp(v, "on"); }
            else if (!strcmp(k, "night")) {
                s_pv_night = !strcmp(v, "on");
                jr_display_rest_set(s_pv_rest, s_usb, s_pv_night);
            }
            else if (!strcmp(k, "time")) {
                sscanf(v, "%d %d", &s_pv_hh, &s_pv_mm);
            }
            else if (!strcmp(k, "face")) {
                const jr_face_t f = !strcmp(v, "listening") ? JR_FACE_LISTENING
                                  : !strcmp(v, "thinking") ? JR_FACE_THINKING
                                  : !strcmp(v, "speaking") ? JR_FACE_SPEAKING
                                  : !strcmp(v, "muted") ? JR_FACE_MUTED
                                  : !strcmp(v, "error") ? JR_FACE_ERROR : JR_FACE_IDLE;
                pv_end_talk(f);
            }
            else if (!strcmp(k, "condition")) {
                jr_display_weather_t w = s_weather[__atomic_load_n(&s_weather_slot, __ATOMIC_ACQUIRE) & 1u];
                snprintf(w.condition, sizeof w.condition, "%s", v);
                jr_display_weather_set(&w);
            }
            else if (!strcmp(k, "agent")) {
                const int a = atoi(v);
                s_display.shell_word = a > 0
                    ? (JR_DISPLAY_SHELL_AGENT |
                       ((uint32_t)JR_DISPLAY_AGENT_WORKING << JR_DISPLAY_SHELL_STATE_SHIFT) | (uint32_t)a)
                    : 0U;
            } else if (!strcmp(k, "caption")) jr_display_caption_set(v);
            else { fprintf(stderr, "%s:%d: unknown 'set %s'\n", script, s->line, k); return 2; }
        }
    }
    fclose(s_outf);
    printf("MARK %ld 0\n", s_recorded);
    if (s_pv_note_face || !s_pv_face)
        printf("NOTE face: black EAF background (no face.rgb565), procedural screens unaffected\n");
    else
        printf("NOTE face: contact sheets (%d idle frames), no EAF decode or binding delay\n", s_pv_nface);
    if (s_pv_note_dial)
        printf("NOTE dials: stand-in, the dial_*_preview.png art, not the decoded EAF, hands drawn by the real compositor\n");
    if (s_pv_dip)
        printf("NOTE panel dip: %ld brightness writes inside recorded frames; frames are dimmed by the mean light over their scan, not by what the CO5300 does with a 0x51 write in mid-scan\n", s_pv_dip_rows);
    printf("DONE frames=%ld fps=%d\n", s_recorded, s_pv_fps);
    return 0;
}
