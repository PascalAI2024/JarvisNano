/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Companion reactions. All styles share one clock.
 * The clock and optional voice snapshot stay fixed for a whole scan
 * so the eyes and mouth never jump between strips.
 * Included by jr_display.c for the surface text and clipping helpers.
 */
#include "jr_ports/expression.h"

typedef struct {
    uint16_t *px;
    int y, lo, hi;
    bool swap;
} ex_row_t;

typedef struct {
    ex_mood_t mood;
    ex_style_t style;
    bool caption, listening, speaking, home, companion;
    ex_mood_t reaction; /* Cyber Talk accents. Gallery poses leave this at Hello. */
    int8_t gaze_y;
    uint8_t amp, bands[16];  /* Smoothed once per scan. Zero on standalone cards. */
    uint16_t light, shade, pearl;
    int cx, cy, gaze, tilt, blink, spring, beat, twinkle;
    uint32_t ms;
} ex_pose_t;

/* Smooth attack, hold, slower release. All gesture envelopes are Q8. */
static int ex_pulse(int t, int start, int attack, int hold, int release)
{
    t -= start;
    if (t < 0 || t >= attack + hold + release) return 0;
    if (t < attack) return fade_smoothstep(t * 256 / attack);
    t -= attack + hold;
    return t <= 0 ? 256 : 256 - fade_smoothstep(t * 256 / release);
}

/* Legacy bare mood keys stay valid. The wire accepts one optional,
 * case-sensitive namespace and never passes user text to the drawing code. */
static void ex_palette(int idx, ex_pose_t *pose)
{
    static const struct { uint16_t light, shade; } palette[JR_EX_MOODS] = {
        [EX_HELLO] = {0x07ff, 0x025f},
        [EX_CURIOUS] = {0x3ff8, 0x0537},
        [EX_THINKING] = {0xc53f, 0x409f},
        [EX_HAPPY] = {0x5fea, 0x052a},
        [EX_PROUD] = {0xff66, 0xf9c0},
        [EX_OOPS] = {0xfb09, 0xd883},
        [EX_SLEEPY] = {0x759f, 0x3019},
        [EX_LOVE] = {0xfb74, 0xb015},
        [EX_LISTENING] = {0x2fff, 0x04fa},
        [EX_SCANNING] = {0x47f4, 0x02d3},
        [EX_WINK] = {0xfec4, 0xeac0},
        [EX_LAUGHING] = {0xfd23, 0xf922},
        [EX_ALERT] = {0xfe21, 0xe960},
        [EX_WORKING] = {0xb45f, 0x591f},
        [EX_SUCCESS] = {0x9fed, 0x0528},
        [EX_PARTY] = {0xfadd, 0x8819},
    };
    pose->style = (ex_style_t)(idx / JR_EX_MOODS);
    pose->mood = (ex_mood_t)(idx % JR_EX_MOODS);
    pose->light = palette[pose->mood].light;
    pose->shade = palette[pose->mood].shade;
}

bool jr_display_expression_valid(const char *name)
{
    return jr_expression_index(name) >= 0;
}

/* Key poses in 10 ms units. The first eight rows use animation_timings.json.
 * Original timings for the second eight fit each gesture's own rhythm.
 * Hold each accent for its authored duration. Between accents the pose
 * eases in and out. Only the first cycle has a full entrance bounce. */
static int ex_act(ex_mood_t mood, uint32_t ms, int *nod)
{
    static const uint8_t timing[][8] = {
        [EX_HELLO]    = {15, 12, 10, 28, 26, 18, 14, 15},
        [EX_CURIOUS]  = {15, 14, 12, 32, 30, 20, 15, 15},
        [EX_THINKING] = {15, 16, 15, 35, 38, 22, 16, 15},
        [EX_HAPPY]    = {12, 10,  9, 26, 26, 18, 13, 12},
        [EX_PROUD]    = {15, 14, 12, 32, 34, 20, 15, 15},
        [EX_OOPS]     = {10,  8,  7, 24, 26, 22, 16, 12},
        [EX_SLEEPY]   = {20, 25, 25, 40, 45, 30, 25, 20},
        [EX_LOVE]     = {15, 12, 11, 30, 32, 20, 15, 15},
        [EX_LISTENING] = {16, 10, 11, 30, 27, 21, 17, 14},
        [EX_SCANNING]  = {13, 16, 18, 40, 40, 24, 18, 14},
        [EX_WINK]      = {12,  9,  9, 18, 12, 11, 15, 24},
        [EX_LAUGHING]  = { 8,  7,  8, 13,  8, 13, 11, 12},
        [EX_ALERT]     = {12,  7,  7, 18, 18, 14,  9, 13},
        [EX_WORKING]   = {11, 12, 13, 28, 26, 16, 14, 12},
        [EX_SUCCESS]   = {10, 10, 11, 29, 39, 20, 14, 16},
        [EX_PARTY]     = {10,  8,  8, 14, 14, 12, 14, 10},
    };
    const uint8_t *row = timing[mood];
    int total = 0;
    for (int i = 0; i < 8; ++i) total += row[i] * 10;
    int t = ms % total;
    static const int motion[] = {0, 0, -64, 256, 256, 220, 30, 0, 0};
    for (int i = 0; i < 8; ++i) {
        int dt = 10 * row[i];
        if (t < dt) {
            int q = fade_smoothstep(t * 256 / dt);
            *nod = i == 4 ? q : i == 5 ? 256 - q : 0;
            return motion[i] + ((motion[i + 1] - motion[i]) * q >> 8);
        }
        t -= dt;
    }
    *nod = 0;
    return 0;
}

static ex_pose_t ex_pose_index(int idx, bool caption, uint32_t ms)
{
    ex_pose_t p = {.caption = caption};
    ex_palette(idx, &p);
    if (p.style == EX_CLAY) ms -= ms % 100u;
    /* Ruby leans into the beat. Vega takes a little longer to react. */
    if (p.style == EX_RUBY) ms += ms / 8u;
    if (p.style == EX_VEGA) ms -= ms / 6u;
    p.ms = ms;
    p.pearl = p.style == EX_IRIS ? 0xd69f : surface_lerp565(p.light, 0xffff, 163);
    const int t = (int)(ms % 4300u);
    int nod;
    const int act = ex_act(p.mood, ms, &nod);
    const int glance = glass_sin_q15(ms * 15u) * act >> 15;
    p.beat = act > 0 ? act : 0;
    p.twinkle = 12 + (glass_sin_q15(ms * 65u) >> 13);
    p.blink = ex_pulse(t, 1510, 65, 45, 125) + ex_pulse(t, 3840, 65, 30, 115);
    p.spring = ms < 1100u ? act : act / 3;
    p.gaze = glance / 38;
    p.cx = HUD_W / 2 + glance / 48;
    p.cy = (caption ? 195 : 222) - p.spring / 20 + (glass_sin_q15(ms * 24u) >> 13);
    p.tilt = glass_sin_q15(ms * 17u) >> 14;
    switch (p.mood) {
    case EX_HELLO:    p.tilt += glance / 30; p.cy += nod / 31; break;
    case EX_CURIOUS:  p.tilt -= 11 + glance / 30; p.cy += nod / 42; break;
    case EX_THINKING: p.gaze = 4 + glance / 61; p.tilt = -5; break;
    case EX_HAPPY:    p.cy -= p.beat / 16; p.tilt += glass_sin_q15(ms * 43u) >> 13; break;
    case EX_PROUD:    p.tilt -= 7; p.cy += 9 + nod / 18; break;
    case EX_OOPS:     p.cx += (glass_sin_q15(ms * 116u) * p.spring) >> 20; break;
    case EX_SLEEPY:   p.cy += 14 + (glass_sin_q15(ms * 16u) >> 12); p.tilt += 10; break;
    case EX_LISTENING:p.tilt += glance / 34; break;
    case EX_SCANNING: p.gaze = glass_sin_q15(ms * 35u) >> 12; break;
    case EX_WINK:     p.tilt -= p.beat / 25; break;
    case EX_LAUGHING: p.cy += glass_sin_q15(ms * 176u) * p.beat >> 20; break;
    case EX_ALERT:    p.tilt = 0; break;
    case EX_WORKING:  p.cy += nod / 38; break;
    case EX_SUCCESS:  p.tilt += 6; p.cy -= p.beat / 38; break;
    case EX_PARTY:    p.tilt += glass_sin_q15(ms * 65u) >> 12; break;
    case EX_LOVE:     p.tilt += glass_sin_q15(ms * 31u) >> 13; break;
    }
    return p;
}

static ex_pose_t ex_pose(const char *name, bool caption, uint32_t ms)
{
    const int idx = jr_expression_index(name);
    return ex_pose_index(idx < 0 ? EX_HELLO : idx, caption, ms);
}

/* Home and Talk share one character, one blink clock and one palette.
 * Gallery cards still have their own entrances, staging and colours. */
static ex_pose_t ex_character_pose(int idx, uint32_t ms, uint32_t age, bool home)
{
    static const uint16_t lights[JR_EX_STYLES] = {
        0x07ff, 0xff56, 0x57bf, 0x47ff, 0xfe90, 0xd49f, 0xac1f
    };
    const int style = idx / JR_EX_MOODS;
    const ex_mood_t mood = (ex_mood_t)(idx % JR_EX_MOODS);
    ex_pose_t p = ex_pose_index(style * JR_EX_MOODS + EX_HELLO, true, ms);
    p.home = home;
    p.companion = true;
    p.cy = (style == EX_CYBER ? 200 : 188) + (glass_sin_q15(p.ms * 24u) >> 13);
    if (style == EX_CYBER && !home) {
        p.reaction = mood;
    } else {
        p.mood = mood;
        p.light = lights[style];
        p.pearl = surface_lerp565(p.light, 0xffff, 163);
    }
    if (mood == EX_THINKING || mood == EX_CURIOUS) {
        const int ease = age < 200u ? fade_smoothstep((int)age * 256 / 200) : 256;
        p.gaze += ((8 - p.gaze) * ease) >> 8;
        p.gaze_y = -(8 * ease >> 8);
    } else if (mood == EX_SCANNING) p.gaze = glass_sin_q15(p.ms * 32u) >> 12;
    else if (mood == EX_PROUD) p.gaze_y = -7;
    return p;
}

/* Anti-aliased horizontal span. A solid run takes one panel-order store
 * per pixel. Only the two fractional edges need alpha blending. */
static void ex_span(const ex_row_t *r, int cx, int half16, uint16_t color)
{
    if (half16 <= 0) return;
    int left = cx - (half16 >> 4), right = cx + (half16 >> 4);
    const unsigned edge = (half16 & 15) * 16;
    if (edge && left > r->lo && left - 1 <= r->hi)
        r->px[left - 1] = glass_blend565(r->px[left - 1], color, edge, r->swap);
    if (edge && right >= r->lo && right <= r->hi)
        r->px[right] = glass_blend565(r->px[right], color, edge, r->swap);
    if (left < r->lo) left = r->lo;
    if (right > r->hi + 1) right = r->hi + 1;
    const uint16_t ink = r->swap ? glass_bswap(color) : color;
    for (int x = left; x < right; ++x) r->px[x] = ink;
}

static void ex_oval(const ex_row_t *r, int x, int y, int w, int h, uint16_t ink)
{
    const int dy = (r->y - y) * 16 + 8;
    if (abs(dy) >= h * 16) return;
    ex_span(r, x, surface_isqrt(256 * h * h - dy * dy) * w / h, ink);
}

/* Soft light behind a lens. Use squared distances, with a fixed reciprocal
 * per row. The falloff reaches zero before the clipping boundary. */
static void ex_halo(const ex_row_t *r, int x, int y, int w, int h, uint16_t ink, int peak)
{
    if (abs(r->y - y) >= h) return;
    const int dy = (r->y - y) * 256 / h;
    const int span = 65536 - dy * dy;
    const int rad = (surface_isqrt(span) * w) >> 8;
    const int start = x - rad < r->lo ? r->lo : x - rad;
    const int end = x + rad > r->hi ? r->hi : x + rad;
    const int step = 65536 / w;
    int u = (start - x) * step;
    for (int i = start; i <= end; ++i, u += step) {
        const int dx = u >> 8;
        const int a = (span - dx * dx) >> 8;
        const int gain = (a * a * peak) >> 16;
        if (gain) r->px[i] = glass_blend565(r->px[i], ink, gain, r->swap);
    }
}

/* Circular strokes with a cold white core and a coloured penumbra. */
static void ex_arc(const ex_row_t *r, int x, int y, int rad, int half,
                   int start, int sweep, uint16_t light, uint16_t core)
{
    const int ri = (rad - half) * 16, ro = (rad + half) * 16;
    if (abs(r->y - y) > rad + half + 14) return;
    glass_glow_row(r->px, r->y, r->lo, r->hi, x * 16, y * 16, ri, ro,
                   start, sweep, true, 13 * 16, 94, light, 255, r->swap);
    glass_arc_row(r->px, r->y, r->lo, r->hi, x * 16, y * 16, ri, ro,
                  start, sweep, light, 255, r->swap);
    if (half > 2)
        glass_arc_row(r->px, r->y, r->lo, r->hi, x * 16, y * 16, ri + 28, ro - 28,
                      start, sweep, core, 255, r->swap);
}

static void ex_star(const ex_row_t *r, int x, int y, int size, uint16_t color)
{
    const int d = abs((r->y - y) * 2 + 1);
    if (d >= 2 * size) return;
    const int h = 2 * size - d;
    ex_span(r, x, 6 + h * h * h / (size * size) * 3 / 2, color);
}

#include "expression_cyber.inc"
#include "expression_vintage.inc"
#include "expression_clay.inc"
#include "expression_crew.inc"
#include "expression_iris.inc"

static void draw_expression(jr_display_ctx_t *ctx, int y1, int y2, uint16_t *pixels,
                            const ex_pose_t *pose, const char *caption)
{
    surface_text_t label = {0};
    if (pose->caption && y2 > 325 && y1 < 401)
        surface_layout(&label, caption, HUD_W / 2, 357, 302, 2, GLASS_FONT_VALUE);
    void (*const render)(const ex_row_t *, const ex_pose_t *) =
        pose->style == EX_IRIS ? ex_iris : pose->style >= EX_NOVA ? ex_crew :
        pose->style == EX_VINTAGE ? ex_vintage : pose->style == EX_CLAY ? ex_clay : ex_cyber;
    ex_row_t r = {.px = pixels, .swap = ctx->board.swap_color_bytes};
    for (r.y = y1; r.y < y2; ++r.y, r.px += HUD_W) {
        if (!surface_clip_x(r.y, &r.lo, &r.hi)) continue;
        render(&r, pose);
        if (label.n) surface_lines_row(r.px, r.y, r.lo, r.hi, r.swap, &label,
                                       pose->style == EX_VINTAGE ? 0xff56 : pose->pearl);
    }
}
