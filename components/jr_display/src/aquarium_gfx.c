/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * aquarium_gfx.c — 466x466 Procedural OLED "Nano Reef" Virtual Aquarium
 * Renderer & Fixed-Point Physics Engine.
 *
 * Integer fixed-point only, no per-frame allocations, zero libm,
 * < 400 B stack, 100% strip-invariant across arbitrary [y0, y0 + nrows),
 * strictly clipped inside r <= JR_AQ_R_CLIP (213 < JR_DISPLAY_SHELL_R_MAX 214).
 */
#include "aquarium_gfx.h"

#include <stddef.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

/* ==========================================================================
 * CONSTANTS & PRECOMPUTED .RODATA TABLES
 * ========================================================================== */

#define AQ_BIOME_REEF      0u
#define AQ_BIOME_ABYSS     1u
#define AQ_BIOME_KOI       2u

#define AQ_SP_CLOWN        0u
#define AQ_SP_TANG         1u
#define AQ_SP_TETRA        2u
#define AQ_SP_KOI          3u
#define AQ_SP_MANDARIN     4u
#define AQ_SP_JELLY        5u
#define AQ_SP_MANTA        6u
#define AQ_SP_SEAHORSE     7u

#define AQ_MAX_CORAL_SEGS  48
#define AQ_MAX_POLYPS      44
#define AQ_NUM_KELP         6
#define AQ_KELP_KNOTS      17
#define AQ_COLONIES         8
#define AQ_MAX_SPORES     128
#define AQ_NUM_BEAMS        4
#define AQ_NUM_LILIES       4
#define AQ_DAPPLE_RADIUS   40
#define AQ_DAPPLE_BANDS     5
#define AQ_MAX_WAKES       12
#define AQ_AMBIENT_BUBBLES 16
#define AQ_AIR_END_Y       80  /* gradient is flat from this row onward */

#define AQ_BEAT_MS         42u  /* nominal 24 fps physics step */
#define AQ_PAUSE_MS       500u
#define AQ_RIPPLE_MS      900u
#define AQ_SAVOR_MS      1100u
#define AQ_SHAKE_MS      1200u
#define AQ_TOAST_MS      2200u
#define AQ_TOAST_FADE_MS  400u
#define AQ_WAKE_MS        950u

/* Quarter-wave sine LUT: round(sin(i * pi / 128) * 16384), i = 0..64. */
static const int16_t s_aq_sin_q14[65] = {
        0,   402,   804,  1205,  1606,  2006,  2404,  2801,
     3196,  3590,  3981,  4370,  4756,  5139,  5520,  5897,
     6270,  6639,  7005,  7366,  7723,  8076,  8423,  8765,
     9102,  9434,  9760, 10080, 10394, 10702, 11003, 11297,
    11585, 11866, 12140, 12406, 12665, 12916, 13160, 13395,
    13623, 13842, 14053, 14256, 14449, 14635, 14811, 14978,
    15137, 15286, 15426, 15557, 15679, 15791, 15893, 15986,
    16069, 16143, 16207, 16261, 16305, 16340, 16364, 16379,
    16384,
};

/* Exact floor(sqrt(213^2 - dy^2)) for dy = 0..213 about (233, 233).
 * Guarantees every drawn pixel has r < 214.0 about both (233,233) & (232.5,232.5). */
static const uint8_t s_aq_clip_half[214] = {
    213, 212, 212, 212, 212, 212, 212, 212, 212, 212, 212, 212, 212, 212, 212, 212,
    212, 212, 212, 212, 212, 211, 211, 211, 211, 211, 211, 211, 211, 211, 210, 210,
    210, 210, 210, 210, 209, 209, 209, 209, 209, 209, 208, 208, 208, 208, 207, 207,
    207, 207, 207, 206, 206, 206, 206, 205, 205, 205, 204, 204, 204, 204, 203, 203,
    203, 202, 202, 202, 201, 201, 201, 200, 200, 200, 199, 199, 198, 198, 198, 197,
    197, 196, 196, 196, 195, 195, 194, 194, 193, 193, 193, 192, 192, 191, 191, 190,
    190, 189, 189, 188, 188, 187, 186, 186, 185, 185, 184, 184, 183, 182, 182, 181,
    181, 180, 179, 179, 178, 177, 177, 176, 175, 175, 174, 173, 173, 172, 171, 170,
    170, 169, 168, 167, 167, 166, 165, 164, 163, 163, 162, 161, 160, 159, 158, 157,
    156, 156, 155, 154, 153, 152, 151, 150, 149, 148, 147, 146, 145, 143, 142, 141,
    140, 139, 138, 137, 135, 134, 133, 132, 130, 129, 128, 126, 125, 124, 122, 121,
    119, 118, 116, 115, 113, 112, 110, 108, 107, 105, 103, 101, 100,  98,  96,  94,
     92,  90,  87,  85,  83,  80,  78,  75,  73,  70,  67,  64,  61,  57,  54,  50,
     45,  41,  35,  29,  20,   0,
};

/* Growth stage scales in Q8 (256 = 1.00x). */
static const uint16_t s_aq_stage_scale[4] = { 200u, 260u, 324u, 370u };

/* ==========================================================================
 * PURE INTEGER MATH & RGB565 BLENDING PRIMITIVES
 * ========================================================================== */

static inline int32_t aq_clamp(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline int32_t aq_abs(int32_t v)
{
    return v < 0 ? -v : v;
}

static inline int32_t aq_min(int32_t a, int32_t b)
{
    return a < b ? a : b;
}

static inline int32_t aq_max(int32_t a, int32_t b)
{
    return a > b ? a : b;
}

/* Sine of angle in 0..255 (wraps), returns Q14 in [-16384..+16384]. */
static inline int32_t aq_sin(int32_t a)
{
    const uint32_t idx = (uint32_t)a & 255u;
    if (idx <= 64u) {
        return s_aq_sin_q14[idx];
    }
    if (idx <= 128u) {
        return s_aq_sin_q14[128u - idx];
    }
    if (idx <= 192u) {
        return -s_aq_sin_q14[idx - 128u];
    }
    return -s_aq_sin_q14[256u - idx];
}

static inline int32_t aq_cos(int32_t a)
{
    return aq_sin(a + 64);
}

static uint32_t aq_isqrt(uint32_t n)
{
    if (n == 0u) {
        return 0u;
    }
    uint32_t r = 0u;
    uint32_t bit = 1u << 30;
    while (bit > n) {
        bit >>= 2;
    }
    while (bit != 0u) {
        if (n >= r + bit) {
            n -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return r;
}

static inline uint32_t aq_hash32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

static inline uint16_t aq_bswap(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

static inline uint16_t aq_rgb565(int r, int g, int b)
{
    r = aq_clamp(r, 0, 255);
    g = aq_clamp(g, 0, 255);
    b = aq_clamp(b, 0, 255);
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static inline uint16_t aq_lerp565(uint16_t c0, uint16_t c1, int t)
{
    if (t <= 0) {
        return c0;
    }
    if (t >= 255) {
        return c1;
    }
    const int r0 = (c0 >> 11) & 31, g0 = (c0 >> 5) & 63, b0 = c0 & 31;
    const int r1 = (c1 >> 11) & 31, g1 = (c1 >> 5) & 63, b1 = c1 & 31;
    const int r = r0 + (((r1 - r0) * t) >> 8);
    const int g = g0 + (((g1 - g0) * t) >> 8);
    const int b = b0 + (((b1 - b0) * t) >> 8);
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static inline uint16_t aq_mix64(uint16_t under, uint16_t over, unsigned wo, bool swap)
{
    const uint32_t wu = 64u - wo;
    const uint32_t u = swap ? aq_bswap(under) : under;
    const uint32_t rb = ((u & 0xF81Fu) * wu + (uint32_t)(over & 0xF81Fu) * wo + 0x10020u) >> 6;
    const uint32_t g  = ((u & 0x07E0u) * wu + (uint32_t)(over & 0x07E0u) * wo + (32u << 5)) >> 6;
    const uint16_t out = (uint16_t)((rb & 0xF81Fu) | (g & 0x07E0u));
    return swap ? aq_bswap(out) : out;
}

static inline uint16_t aq_blend565(uint16_t under, uint16_t over, unsigned a, bool swap)
{
    if (a == 0u) return under;
    if (a >= 255u) return swap ? aq_bswap(over) : over;
    return aq_mix64(under, over, (a + 2u) >> 2, swap);
}

static inline uint16_t aq_add565(uint16_t under, uint16_t over, unsigned a, bool swap)
{
    if (a == 0u) {
        return under;
    }
    if (a > 255u) {
        a = 255u;
    }
    const uint32_t u = swap ? aq_bswap(under) : under;
    uint32_t r = ((u >> 11) & 31u) + ((((over >> 11) & 31u) * a + 127u) >> 8);
    uint32_t g = ((u >> 5) & 63u)  + ((((over >> 5) & 63u)  * a + 127u) >> 8);
    uint32_t b = (u & 31u)         + (((over & 31u)         * a + 127u) >> 8);
    if (r > 31u) { r = 31u; }
    if (g > 63u) { g = 63u; }
    if (b > 31u) { b = 31u; }
    const uint16_t out = (uint16_t)((r << 11) | (g << 5) | b);
    return swap ? aq_bswap(out) : out;
}

static inline bool aq_clip_row(int y, int *lo, int *hi)
{
    const int dy = y - JR_AQ_CY;
    const int ady = dy < 0 ? -dy : dy;
    if (ady > JR_AQ_R_CLIP) {
        return false;
    }
    const int half = (int)s_aq_clip_half[ady];
    *lo = JR_AQ_CX - half;
    *hi = JR_AQ_CX + half;
    return true;
}

/* ==========================================================================
 * SIMULATION & PRECOMPUTED FRAME STRUCTURES (STATIC BSS, ZERO HEAP)
 * ========================================================================== */

typedef struct {
    bool     active;
    uint8_t  species;
    uint8_t  stage;
    uint8_t  hunger;
    uint16_t seed;
    uint16_t savor_ms;       /* glide away after a bite, before chasing again */
    int32_t  x_q8, y_q8;
    int32_t  vx_q8, vy_q8;
    int8_t   facing;         /* +1 right, -1 left */
    uint8_t  target;         /* pellet slot + 1, zero when cruising */
    int16_t  heart_y;
    uint32_t last_flip_ms;
    uint16_t tail_q8;        /* one turn = 256 phase units in Q8 */
    uint16_t pulse_q8;       /* jellyfish bell / wing flap phase */
    int32_t  wander_tx_q8, wander_ty_q8;
    uint32_t wander_next_ms;
    uint32_t wake_next_ms;
    /* Per-frame render cache (frozen after step) */
    int16_t  fx, fy;
    int16_t  bx0, bx1, by0, by1;
    uint16_t scale_q8;
    uint16_t inv_scale_q8;
    int16_t  wag_q8;         /* current tail bend coefficient */
    int16_t  pitch_q8;       /* gentle nose tilt */
    int16_t  pulse_q8_val;   /* bell expansion / wing undulation (-128..+128) */
    uint8_t  elder_glow;     /* 0..255 shimmer for stage==3 */
    uint8_t  heart_alpha;
} aq_fish_sim_t;

typedef struct {
    bool     active;
    bool     fresh;
    int32_t  x_q8, y_q8;
    int32_t  vy_q8;
    uint16_t phase;
    uint32_t born_ms;
    int16_t  px, py;
} aq_pellet_t;

typedef struct {
    bool     active;
    bool     fresh;
    int16_t  cx, cy;
    uint32_t born_ms;
    int16_t  r_px;
    uint8_t  alpha;
    uint16_t col;
} aq_ripple_t;

typedef struct {
    bool     active;
    bool     burst;
    int32_t  x_q8, y_q8;
    int32_t  vy_q8;
    uint8_t  rad;
    uint8_t  wobble_amp;
    uint16_t wobble_phase;
    int16_t  px, py;
} aq_bubble_t;

typedef struct {
    bool     active;
    int16_t  cx, cy;
    uint32_t born_ms;
    int16_t  r_px;
    uint8_t  alpha;
} aq_wake_t;

typedef struct {
    int32_t  x_q8, y_q8;
    uint16_t age_ms, spin;
    uint8_t  live[8], prev[8];  /* bit rows, one board per eddy */
    uint8_t  generation;
} aq_colony_t;

typedef struct {
    int16_t  x4, y4;            /* quarter pixels keep a slow drift smooth */
    uint16_t core, halo;
    uint8_t  alpha, radius, next;
    int8_t   lean;
} aq_spore_t;

typedef struct {
    aq_colony_t colonies[AQ_COLONIES];
    aq_spore_t  dots[AQ_MAX_SPORES];
    uint16_t    flow_ms;
    uint8_t     bands[(JR_AQ_H + 7) / 8]; /* 1-based linked lists by centre */
    uint8_t     count;
} aq_plankton_t;

_Static_assert(sizeof(aq_plankton_t) <= 2048, "plankton PSRAM budget");

typedef struct {
    int16_t  x0, y0, x1, y1;
    int16_t  y_min, y_max;
    uint8_t  r0, r1;
    uint16_t col_base;
    uint16_t col_hi;
} aq_coral_seg_t;

typedef struct {
    int16_t  cx, cy;
    uint8_t  rad;
    uint8_t  phase;
    uint16_t col;
    uint8_t  alpha;
} aq_polyp_t;

typedef struct {
    int16_t  y_top, y_bot;
    int16_t  kx[AQ_KELP_KNOTS];
    uint8_t  hw[AQ_KELP_KNOTS];
    uint16_t col_dark;
    uint16_t col_mid;
    uint16_t col_hi;
} aq_kelp_t;

typedef struct {
    int16_t  x_top;
    int16_t  slope_q8;   /* dx per dy in Q8 */
    int16_t  half_w;
    uint16_t col;
    uint8_t  peak_a;
} aq_beam_t;

typedef struct {
    int16_t  cx, cy;
    int16_t  rad;
    int16_t  notch_dir;  /* Q8 angle 0..255 */
    int16_t  ncos, nsin; /* Q14 unit vector of notch bisector */
    bool     has_lotus;
} aq_lily_t;

typedef struct {
    bool     initialized;
    uint32_t now_ms;
    uint32_t prev_ms;
    uint32_t rng;
    int16_t  tilt_x, tilt_y;
    uint8_t  biome;
    uint8_t  last_biome;
    uint8_t  coral_level;
    uint8_t  algae;
    uint8_t  palette_hour_key;  /* hour + 1, zero before the first build */
    uint8_t  fish_count;
    bool     is_night;

    bool     shake_pending;
    uint16_t shake_ms;
    uint32_t toast_start_ms;
    bool     toast_active;

    /* Cached geometry keys */
    uint8_t  built_coral_biome;
    uint8_t  built_coral_level;
    uint8_t  built_terrain_biome;

    aq_fish_sim_t  fish[JR_AQ_MAX_FISH];
    aq_pellet_t    pellets[JR_AQ_MAX_PELLETS];
    aq_ripple_t    ripples[JR_AQ_MAX_RIPPLES];
    aq_bubble_t    bubbles[JR_AQ_MAX_BUBBLES];
    aq_wake_t      wakes[AQ_MAX_WAKES];
    aq_plankton_t  plankton;
    aq_coral_seg_t coral_segs[AQ_MAX_CORAL_SEGS];
    int            coral_seg_count;
    aq_polyp_t     polyps[AQ_MAX_POLYPS];
    int            polyp_count;
    aq_kelp_t      kelp[AQ_NUM_KELP];
    aq_beam_t      beams[AQ_NUM_BEAMS];
    aq_lily_t      lilies[AQ_NUM_LILIES];

    /* Per-frame precomputed row/column caches */
    uint16_t row_water[JR_AQ_H];
    uint16_t row_air[AQ_AIR_END_Y + 1];
    uint16_t koi_rad_lut[2][96];  /* native and panel order */
    uint16_t lily_lut[2][256];    /* two sunlit leaf palettes, native order */
    int8_t dapple_half[AQ_DAPPLE_RADIUS + 1][AQ_DAPPLE_BANDS];
    uint8_t  men_y[JR_AQ_W];    /* 34..128 from the top */
    int16_t  men_y_min;
    int16_t  men_y_max;
    uint16_t men_crest_col;
    uint16_t men_glow_col;
    uint8_t  seabed_back_h[JR_AQ_W];  /* heights from the bottom, <= 140 */
    uint8_t  seabed_front_h[JR_AQ_W];
    int16_t  seabed_y_min;
    uint16_t seabed_back_col;
    uint16_t seabed_front_col;
    uint16_t seabed_rim_col;
    /* Only store the annulus, not a second framebuffer. Rows retain immutable
     * masks until the algae level changes, independent of the water beneath. */
    uint8_t moss_level;
    uint16_t moss_start[JR_AQ_H];
    uint8_t moss_half[JR_AQ_H];
    uint8_t moss[27480]; /* Sum of span widths from the 213 px clip table. */
} aq_ctx_t;

/* Render-task lifetime. The simulation is never read by DMA or an ISR.
 * Keep its storage out of internal SRAM, even if PSRAM is exhausted. */
#ifdef ESP_PLATFORM
static aq_ctx_t *s_aq_ctx;
#define s_aq (*s_aq_ctx)
#else
static aq_ctx_t s_aq;
static aq_ctx_t *const s_aq_ctx = &s_aq;
#endif

JR_AQ_API bool jr_aquarium_ready(bool first_strip, uint32_t now_ms)
{
#ifdef ESP_PLATFORM
    static uint32_t last_attempt;
    static bool attempted;
    if (!s_aq_ctx && first_strip &&
        (!attempted || (uint32_t)(now_ms - last_attempt) >= 1000u)) {
        attempted = true;
        last_attempt = now_ms;
        s_aq_ctx = heap_caps_calloc(1u, sizeof(*s_aq_ctx), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
#else
    (void)first_strip;
    (void)now_ms;
#endif
    return s_aq_ctx != NULL;
}

static inline uint32_t aq_rand(void)
{
    s_aq.rng = s_aq.rng * 1664525u + 1013904223u;
    return s_aq.rng;
}

/* ==========================================================================
 * TERRAIN, CORAL REEF & KELP BUILDERS (CALLED ONCE PER FRAME OR ON CHANGE)
 * ========================================================================== */

static void aq_add_coral_seg(int x0, int y0, int x1, int y1,
                             int r0, int r1, uint16_t col_base, uint16_t col_hi)
{
    if (s_aq.coral_seg_count >= AQ_MAX_CORAL_SEGS) {
        return;
    }
    aq_coral_seg_t *s = &s_aq.coral_segs[s_aq.coral_seg_count++];
    s->x0 = (int16_t)x0;
    s->y0 = (int16_t)y0;
    s->x1 = (int16_t)x1;
    s->y1 = (int16_t)y1;
    s->r0 = (uint8_t)r0;
    s->r1 = (uint8_t)r1;
    const int rmax = r0 > r1 ? r0 : r1;
    s->y_min = (int16_t)(aq_min(y0, y1) - rmax - 1);
    s->y_max = (int16_t)(aq_max(y0, y1) + rmax + 1);
    s->col_base = col_base;
    s->col_hi = col_hi;
}

static void aq_add_polyp(int cx, int cy, int rad, uint16_t col, uint8_t phase)
{
    if (s_aq.polyp_count >= AQ_MAX_POLYPS) {
        return;
    }
    aq_polyp_t *p = &s_aq.polyps[s_aq.polyp_count++];
    p->cx = (int16_t)cx;
    p->cy = (int16_t)cy;
    p->rad = (uint8_t)rad;
    p->col = col;
    p->phase = phase;
    p->alpha = 180u;
}

static void aq_build_terrain(uint8_t biome)
{
    if (s_aq.built_terrain_biome == (uint8_t)(biome + 1u)) {
        return;
    }
    s_aq.built_terrain_biome = (uint8_t)(biome + 1u);

    int ymin = JR_AQ_H;
    for (int x = 0; x < JR_AQ_W; ++x) {
        const int dx = x - JR_AQ_CX;
        /* Gently concave floor curving up slightly at sides to embrace the round bowl */
        const int bowl = (dx * dx) / 720; /* 0 at center, ~62 at edges */
        const int w1 = (aq_sin((x * 3) / 2) * 14) >> 14;
        const int w2 = (aq_sin(x * 3 + 47) * 7) >> 14;
        int yb = 382 - bowl / 3 + w1 + w2;
        int yf = 404 - bowl / 4 + ((aq_sin(x * 2 + 19) * 10) >> 14);
        if (biome == AQ_BIOME_ABYSS) {
            yb += 10;
            yf += 8;
        }
        yb = aq_clamp(yb, 326, 444);
        yf = aq_clamp(yf, yb + 8, 446);
        /* Distant shelf, steep towards the sides. Keep the feeding floor yf. */
        const int ridge = (aq_sin(5*x + 31)*6 + aq_sin(13*x)*3 + aq_cos(29*x)*2) >> 14;
        yb = aq_clamp(yb - 32 - (dx * dx >> 9) + ridge, 218, 380);
        s_aq.seabed_back_h[x] = (uint8_t)(JR_AQ_H - yb);
        s_aq.seabed_front_h[x] = (uint8_t)(JR_AQ_H - yf);
        if (yb < ymin) {
            ymin = yb;
        }
    }
    s_aq.seabed_y_min = (int16_t)ymin;

    /* Reuse the pond's radial gradient for a deep-water shaft of moonlight. */
    for (int i = 0; i < 96; ++i) {
        /* Center r=0 (deep teal-jade), mid r=140 (rich sunlit emerald), rim r=213 (shaded mossy stone) */
        const int r_est = (int)aq_isqrt((uint32_t)i << 9);
        if (biome == AQ_BIOME_ABYSS) {
            const uint16_t glacial = aq_rgb565(28, 118, 174);
            const uint16_t blue = aq_rgb565(14, 43, 102);
            const uint16_t navy = aq_rgb565(12, 14, 54);
            const uint16_t violet = aq_rgb565(54, 26, 94);
            s_aq.koi_rad_lut[0][i] = r_est < 76 ? aq_lerp565(glacial, blue, r_est * 255 / 76)
                : r_est < 148 ? aq_lerp565(blue, navy, (r_est - 76) * 255 / 72)
                : aq_lerp565(navy, violet, (r_est - 148) * 255 / 73);
        } else if (r_est < 135) {
            const int t = (r_est * 255) / 135;
            s_aq.koi_rad_lut[0][i] = aq_lerp565(aq_rgb565(4, 35, 49), aq_rgb565(11, 82, 75), t);
        } else {
            const int t = aq_clamp(((r_est - 135) * 255) / 78, 0, 255);
            s_aq.koi_rad_lut[0][i] = aq_lerp565(aq_rgb565(11, 82, 75), aq_rgb565(4, 29, 34), t);
        }
        s_aq.koi_rad_lut[1][i] = aq_bswap(s_aq.koi_rad_lut[0][i]);
    }
    if (biome == AQ_BIOME_KOI) {
        /* The 44 px light falloff quantises to just five nonzero RGB565
         * increments. Cache their inclusive chord ends for one quadrant. */
        static const uint16_t outer2[AQ_DAPPLE_BANDS] = {1634, 1273, 1092, 550, 68};
        for (int y = 0; y <= AQ_DAPPLE_RADIUS; ++y) {
            for (int i = 0; i < AQ_DAPPLE_BANDS; ++i) {
                const int x2 = outer2[i] - y * y;
                s_aq.dapple_half[y][i] = x2 < 0 ? -1 : (int8_t)aq_isqrt((unsigned)x2);
            }
        }
        const uint16_t shade = aq_rgb565(7, 63, 51);
        for (int i = 0; i < 256; ++i) {
            s_aq.lily_lut[0][i] = aq_lerp565(shade, aq_rgb565(95, 175, 90), i);
            s_aq.lily_lut[1][i] = aq_lerp565(shade, aq_rgb565(146, 187, 84), i);
        }
    }
}

/* The two stationary waves that texture the glass depend on position only.
 * Pack the colour in bit 7 and the exact 6-bit blend weight below it.
 * Count both spans in full, including the thin transparent inside edge. */
static void aq_build_moss(uint8_t level)
{
    if (level <= 15u || level == s_aq.moss_level) return;
    const int strength = ((int)level - 15) * 145 / 85;
    const int inner = 192 * 192;
    size_t pos = 0;
    for (int y = JR_AQ_CY - JR_AQ_R_CLIP; y <= JR_AQ_CY + JR_AQ_R_CLIP; ++y) {
        const int dy = y - JR_AQ_CY;
        const int outer = s_aq_clip_half[aq_abs(dy)];
        const int half = dy*dy < inner ? (int)aq_isqrt((uint32_t)(inner - dy*dy)) : 0;
        s_aq.moss_start[y] = (uint16_t)pos;
        s_aq.moss_half[y] = (uint8_t)half;
        const int n = half ? 2 * (outer - half + 1) : 2 * outer + 1;
        if (pos + n > sizeof s_aq.moss) {
            s_aq.moss_level = 0;
            return;
        }
        for (int i = 0; i < n; ++i) {
            const int dx = half && i >= n/2 ? half + i - n/2 : i - outer;
            const int x = JR_AQ_CX + dx;
            const int w = 136 + ((aq_sin((x + y) * 2) * 58 + aq_cos((x - 2*y) * 3) * 44) >> 14);
            const int fade = aq_clamp((dx*dx + dy*dy - inner) * 255 / (212*212 - inner), 0, 255);
            const unsigned a = (unsigned)(strength * fade * w) >> 16;
            s_aq.moss[pos++] = a <= 2u ? 0u : ((a + 2u) >> 2) | (w > 150 ? 128u : 0u);
        }
    }
    s_aq.moss_level = level;
}

static void aq_add_branch_tree(int bx, int by, int h, int lean,
                               uint16_t cb, uint16_t ch, uint16_t pcol, uint8_t ph)
{
    const int mx = bx + lean / 2 + ph % 11 - 5;
    const int my = by - (h * (40 + ph % 19)) / 100;
    const int tx = bx + lean;
    const int ty = by - h;
    aq_add_coral_seg(bx, by, mx, my, 7, 5, cb, ch);
    aq_add_coral_seg(mx, my, tx, ty, 5, 3, cb, ch);
    aq_add_polyp(tx, ty, 4, pcol, ph);

    const int lx = mx - (h * (21 + ph % 16)) / 100;
    const int ly = my - (h * (22 + ph % 22)) / 100;
    aq_add_coral_seg(mx, my, lx, ly, 4, 2, cb, ch);
    aq_add_polyp(lx, ly, 4, pcol, (uint8_t)(ph + 43u));

    const int rx = mx + (h * (19 + ph % 18)) / 100;
    const int ry = ty + (h * (6 + ph % 15)) / 100;
    aq_add_coral_seg((2*mx + tx)/3, (2*my + ty)/3, rx, ry, 4, 2, cb, ch);
    aq_add_polyp(rx, ry, 3, pcol, (uint8_t)(ph + 91u));
}

static void aq_build_corals(uint8_t biome, uint8_t coral_level)
{
    if (s_aq.built_coral_biome == (uint8_t)(biome + 1u) &&
        s_aq.built_coral_level == coral_level) {
        return;
    }
    s_aq.built_coral_biome = (uint8_t)(biome + 1u);
    s_aq.built_coral_level = coral_level;
    s_aq.coral_seg_count = 0;
    s_aq.polyp_count = 0;

    if (biome == AQ_BIOME_KOI) {
        return;
    }

    const bool abyss = (biome == AQ_BIOME_ABYSS);
    const uint16_t c_rose_b   = abyss ? aq_rgb565(24, 10, 48) : aq_rgb565(138, 36, 74);
    const uint16_t c_rose_h   = abyss ? aq_rgb565(110, 26, 150) : aq_rgb565(235, 96, 138);
    const uint16_t c_teal_b   = abyss ? aq_rgb565(6, 26, 56) : aq_rgb565(16, 98, 108);
    const uint16_t c_teal_h   = abyss ? aq_rgb565(20, 145, 195) : aq_rgb565(56, 206, 196);
    const uint16_t c_amber_b  = abyss ? aq_rgb565(34, 14, 62) : aq_rgb565(152, 76, 26);
    const uint16_t c_amber_h  = abyss ? aq_rgb565(165, 42, 195) : aq_rgb565(246, 158, 56);
    const uint16_t c_plum_b   = abyss ? aq_rgb565(18, 12, 54) : aq_rgb565(74, 34, 114);
    const uint16_t c_plum_h   = abyss ? aq_rgb565(80, 62, 210) : aq_rgb565(154, 88, 214);

    const uint16_t p_cyan    = 0x07FFu;
    const uint16_t p_magenta = 0xF8B8u;
    const uint16_t p_amber   = abyss ? 0xB1FFu : 0xFD40u;
    const uint16_t p_mint    = 0x3FF4u;

    /* Level 1+: 2 foundational reef clusters on left & right */
    aq_add_branch_tree(138, 408, 48, -10, c_rose_b, c_rose_h, p_magenta, 12u);
    aq_add_branch_tree(326, 406, 46,  12, c_teal_b, c_teal_h, p_cyan,    78u);

    /* Level 2+: Center-right coral + brain dome on left */
    if (coral_level >= 2u) {
        aq_add_branch_tree(246, 412, 44, -6, c_amber_b, c_amber_h, p_amber, 134u);
        aq_add_coral_seg(176, 414, 196, 414, 14, 12, c_plum_b, c_plum_h);
        aq_add_polyp(182, 402, 3, p_cyan, 20u);
        aq_add_polyp(194, 404, 3, p_mint, 110u);
    }

    /* Level 3+: Outer twin staghorns + central sea fan */
    if (coral_level >= 3u) {
        aq_add_branch_tree( 94, 392, 44, -14, c_teal_b, c_teal_h, p_cyan,    44u);
        aq_add_branch_tree(372, 390, 44,  14, c_rose_b, c_rose_h, p_magenta, 168u);
        aq_add_branch_tree(212, 416, 52,   8, c_plum_b, c_plum_h, p_mint,    210u);
    }

    /* Level 4+: Tall crown branches & terraced brain corals */
    if (coral_level >= 4u) {
        aq_add_branch_tree(162, 404, 62, -12, c_amber_b, c_amber_h, p_amber,   56u);
        aq_add_branch_tree(296, 408, 58,  10, c_plum_b,  c_plum_h,  p_magenta, 189u);
        aq_add_coral_seg(268, 418, 286, 418, 12, 11, c_teal_b, c_teal_h);
        aq_add_polyp(274, 408, 4, p_cyan, 95u);
    }

    /* Level 5: Full royal coral sanctuary with extra radiant polyps */
    if (coral_level >= 5u) {
        aq_add_branch_tree(120, 398, 58,  -8, c_plum_b,  c_plum_h,  p_cyan,    15u);
        aq_add_branch_tree(348, 398, 56,  10, c_amber_b, c_amber_h, p_mint,    142u);
        aq_add_branch_tree(234, 412, 64,  -4, c_rose_b,  c_rose_h,  p_magenta, 233u);
        aq_add_polyp(152, 376, 5, p_cyan,    66u);
        aq_add_polyp(312, 376, 5, p_amber,   192u);
        aq_add_polyp(234, 348, 5, p_magenta, 31u);
    }
}

static void aq_update_kelp(uint32_t now_ms, int tilt_x, uint8_t biome, bool is_night)
{
    static const int16_t k_root_x[AQ_NUM_KELP] = {  76, 108, 148, 320, 358, 392 };
    static const int16_t k_height[AQ_NUM_KELP] = { 126, 158, 108, 114, 162, 128 };
    static const uint8_t k_phase[AQ_NUM_KELP]  = {   0,  48, 102, 154, 206,  28 };
    static const uint8_t k_width[AQ_NUM_KELP]  = {   6,   8,   6,   6,   8,   6 };

    const bool abyss = (biome == AQ_BIOME_ABYSS);
    const int t_wave = (int)((now_ms / 24u) & 255u);

    for (int i = 0; i < AQ_NUM_KELP; ++i) {
        aq_kelp_t *k = &s_aq.kelp[i];
        const int rx = k_root_x[i];
        const int y_bot = JR_AQ_H - s_aq.seabed_front_h[rx] + 10;
        const int h = k_height[i];
        k->y_bot = (int16_t)aq_min(y_bot, 444);
        k->y_top = (int16_t)aq_max(y_bot - h, 178);

        if (abyss) {
            k->col_dark = aq_rgb565(6, 22, 44);
            k->col_mid  = aq_rgb565(12, 74, 122);
            k->col_hi   = aq_rgb565(42, 232, 252);
        } else if (is_night) {
            k->col_dark = aq_rgb565(4, 34, 30);
            k->col_mid  = aq_rgb565(10, 86, 68);
            k->col_hi   = aq_rgb565(36, 196, 158);
        } else {
            k->col_dark = aq_rgb565(6, 68, 46);
            k->col_mid  = aq_rgb565(18, 142, 86);
            k->col_hi   = aq_rgb565(78, 224, 134);
        }

        for (int s = 0; s < AQ_KELP_KNOTS; ++s) {
            /* s = 0 is root (bottom), s = 16 is tip (top).
             * Gentle underwater sway: max +-18 px at tip + +-32 px IMU gravity lean. */
            const int frac = s; /* 0..16 */
            const int amp1 = (frac * 18) >> 4; /* 0..18 px */
            const int amp2 = (frac * 5) >> 4;  /* 0..5 px  */
            const int sway1 = (aq_sin(t_wave + (int)k_phase[i] - s * 11) * amp1) >> 14;
            const int sway2 = (aq_sin(t_wave * 2 + (int)k_phase[i] * 2 - s * 17) * amp2) >> 14;
            const int lean = (tilt_x * frac * frac) >> 11;
            k->kx[s] = (int16_t)aq_clamp(rx + sway1 + sway2 + lean, 32, JR_AQ_W - 32);

            /* Graceful organic leaf frond width with soft alternating leaf lobes */
            int w = ((int)k_width[i] * (19 - frac)) / 17;
            if ((s & 1) != 0 && s > 1 && s < 15) {
                w += 2;
            }
            if (w < 1) {
                w = 1;
            }
            k->hw[s] = (uint8_t)w;
        }
    }
}

static void aq_update_reef_palette(uint32_t now_ms, uint8_t hour, int tilt_x)
{
    uint16_t air_top, air_bot;
    uint16_t w_top, w_mid, w_deep, w_bot;
    uint16_t beam_col;
    uint8_t  beam_a;

    if (hour >= 5u && hour <= 8u) {
        /* Warm golden dawn */
        s_aq.is_night = false;
        air_top = aq_rgb565(18, 16, 44);
        air_bot = aq_rgb565(72, 42, 66);
        w_top   = aq_rgb565(34, 122, 138);
        w_mid   = aq_rgb565(16, 76, 114);
        w_deep  = aq_rgb565(8, 36, 72);
        w_bot   = aq_rgb565(4, 16, 36);
        s_aq.men_crest_col = aq_rgb565(255, 224, 172);
        s_aq.men_glow_col  = aq_rgb565(132, 206, 212);
        beam_col = aq_rgb565(255, 204, 124);
        beam_a   = 38u;
        s_aq.seabed_back_col  = aq_rgb565(10, 34, 56);
        s_aq.seabed_front_col = aq_rgb565(14, 42, 58);
        s_aq.seabed_rim_col   = aq_rgb565(74, 122, 136);
    } else if (hour >= 9u && hour <= 16u) {
        /* Vibrant sunlit tropical lagoon */
        s_aq.is_night = false;
        air_top = aq_rgb565(8, 28, 46);
        air_bot = aq_rgb565(24, 72, 102);
        w_top   = aq_rgb565(16, 152, 184);
        w_mid   = aq_rgb565(10, 88, 142);
        w_deep  = aq_rgb565(5, 42, 86);
        w_bot   = aq_rgb565(3, 18, 44);
        s_aq.men_crest_col = aq_rgb565(214, 252, 255);
        s_aq.men_glow_col  = aq_rgb565(78, 226, 244);
        beam_col = aq_rgb565(132, 248, 255);
        beam_a   = 44u;
        s_aq.seabed_back_col  = aq_rgb565(8, 38, 66);
        s_aq.seabed_front_col = aq_rgb565(12, 54, 74);
        s_aq.seabed_rim_col   = aq_rgb565(64, 152, 174);
    } else if (hour >= 17u && hour <= 20u) {
        /* Violet-amber tropical sunset */
        s_aq.is_night = false;
        air_top = aq_rgb565(28, 14, 44);
        air_bot = aq_rgb565(94, 40, 62);
        w_top   = aq_rgb565(62, 62, 114);
        w_mid   = aq_rgb565(30, 42, 92);
        w_deep  = aq_rgb565(14, 22, 62);
        w_bot   = aq_rgb565(6, 10, 30);
        s_aq.men_crest_col = aq_rgb565(255, 184, 134);
        s_aq.men_glow_col  = aq_rgb565(188, 112, 168);
        beam_col = aq_rgb565(255, 146, 118);
        beam_a   = 34u;
        s_aq.seabed_back_col  = aq_rgb565(16, 20, 48);
        s_aq.seabed_front_col = aq_rgb565(22, 26, 52);
        s_aq.seabed_rim_col   = aq_rgb565(122, 88, 126);
    } else {
        /* Midnight bioluminescent indigo */
        s_aq.is_night = true;
        air_top = aq_rgb565(2, 4, 12);
        air_bot = aq_rgb565(6, 14, 34);
        w_top   = aq_rgb565(8, 22, 56);
        w_mid   = aq_rgb565(5, 14, 38);
        w_deep  = aq_rgb565(3, 8, 24);
        w_bot   = aq_rgb565(1, 4, 14);
        s_aq.men_crest_col = aq_rgb565(116, 186, 238);
        s_aq.men_glow_col  = aq_rgb565(42, 106, 168);
        beam_col = aq_rgb565(88, 152, 232);
        beam_a   = 20u;
        s_aq.seabed_back_col  = aq_rgb565(4, 10, 26);
        s_aq.seabed_front_col = aq_rgb565(6, 14, 32);
        s_aq.seabed_rim_col   = aq_rgb565(28, 72, 118);
    }

    if (s_aq.biome == AQ_BIOME_ABYSS) {
        s_aq.is_night = true;
        s_aq.seabed_back_col  = aq_rgb565(14, 8, 40);
        s_aq.seabed_front_col = aq_rgb565(12, 8, 37);
        s_aq.seabed_rim_col   = aq_rgb565(84, 78, 165);
    }

    /* Only the reef uses these gradients. Time of day is their sole input. */
    if (s_aq.biome == AQ_BIOME_REEF && s_aq.palette_hour_key != hour + 1u) {
        s_aq.palette_hour_key = hour + 1u;
        for (int y = 0; y <= AQ_AIR_END_Y; ++y) {
            const int ta = aq_clamp(((y - 20) * 255) / (AQ_AIR_END_Y - 20), 0, 255);
            s_aq.row_air[y] = aq_lerp565(air_top, air_bot, ta);
        }
        for (int y = 0; y < JR_AQ_H; ++y) {
            const int u = aq_clamp(((y - 46) * 255) / 396, 0, 255);
            const uint16_t c_hi = aq_lerp565(w_top, w_mid, aq_min(255, (u * 3) / 2));
            const uint16_t c_lo = aq_lerp565(w_deep, w_bot, aq_max(0, (u - 128) * 2));
            const int mix = (u * u) >> 8;
            s_aq.row_water[y] = aq_lerp565(c_hi, c_lo, mix);
        }
    }

    /* Precompute tilted undulating water surface meniscus y per column x */
    const int wph1 = (int)((now_ms / 18u) & 255u);
    const int wph2 = (int)((now_ms / 29u) & 255u);
    const int base_y = 62 + (s_aq.tilt_y >> 5);
    int mmin = JR_AQ_H;
    int mmax = 0;
    for (int x = 0; x < JR_AQ_W; ++x) {
        const int dx = x - JR_AQ_CX;
        const int tilt_off = (tilt_x * dx) >> 10; /* +-50 px at full tilt */
        const int wave1 = (aq_sin((x * 2) + wph1) * 4) >> 14;
        const int wave2 = (aq_sin((x * 3) - wph2) * 2) >> 14;
        const int my = aq_clamp(base_y + tilt_off + wave1 + wave2, 34, 128);
        s_aq.men_y[x] = (uint8_t)my;
        if (my < mmin) { mmin = my; }
        if (my > mmax) { mmax = my; }
    }
    s_aq.men_y_min = (int16_t)mmin;
    s_aq.men_y_max = (int16_t)mmax;

    /* 4 diagonal volumetric sun/moon caustic shafts */
    static const int16_t k_bx[AQ_NUM_BEAMS] = { 126, 202, 278, 348 };
    static const int16_t k_bw[AQ_NUM_BEAMS] = {  26,  34,  28,  22 };
    const int bph = (int)((now_ms / 34u) & 255u);
    for (int i = 0; i < AQ_NUM_BEAMS; ++i) {
        const int sway = (aq_sin(bph + i * 67) * 18) >> 14;
        const int pulse = (aq_sin(bph * 2 + i * 91) * 10) >> 14;
        s_aq.beams[i].x_top = (int16_t)(k_bx[i] + sway);
        s_aq.beams[i].slope_q8 = (int16_t)(54 + i * 10 - (tilt_x >> 3));
        s_aq.beams[i].half_w = k_bw[i];
        s_aq.beams[i].col = beam_col;
        s_aq.beams[i].peak_a = (uint8_t)aq_clamp((int)beam_a + pulse, 8, 64);
    }
}

/* Eight small drifting patches of Conway's Life. Off-board cells are empty.
 * Count three-bit neighbourhoods, subtracting the centre cell once. */
static unsigned aq_life_next(const uint8_t src[8], uint8_t dst[8])
{
    static const uint8_t ones[8] = {0, 1, 1, 2, 1, 2, 2, 3};
    unsigned population = 0;
    for (int y = 0; y < 8; ++y) {
        unsigned top = y ? src[y - 1] << 1 : 0;
        unsigned mid = src[y] << 1;
        unsigned bot = y < 7 ? src[y + 1] << 1 : 0;
        unsigned row = 0;
        for (int x = 0; x < 8; ++x, top >>= 1, mid >>= 1, bot >>= 1) {
            const int alive = (mid >> 1) & 1;
            const int n = ones[top & 7] + ones[mid & 7] + ones[bot & 7] - alive;
            if (n == 3 || (alive && n == 2)) {
                row |= 1u << x;
                ++population;
            }
        }
        dst[y] = (uint8_t)row;
    }
    return population;
}

/* Restore a dwindling or settled patch with wind-borne founders. Never draw
 * from aq_rand(): the feed, fish and bubble sequences are independent. */
static void aq_life_seed(aq_colony_t *c, unsigned kind)
{
    static const uint8_t founders[4][8] = {
        {0, 0, 0x18, 0x0c, 0x08, 0, 0, 0},            /* R-pentomino */
        {0, 0, 0x08, 0x10, 0x1c, 0, 0, 0},            /* glider */
        {0, 0, 0x14, 0x04, 0x24, 0x1c, 0, 0},         /* seven cells */
        {0, 0, 0x08, 0x1c, 0x14, 0, 0, 0},
    };
    memcpy(c->live, founders[kind & 3], sizeof c->live);
}

static void aq_spore(int x4, int y4, int opacity, unsigned id, int phase)
{
    /* Pairs of luminous nucleus / scattered light in native RGB565. */
    static const uint16_t colours[3][4][2] = {
        {{0xcff7,0x16b0}, {0x87fc,0x15f8}, {0xff50,0xfc87}, {0xbffa,0x366c}},
        {{0x8fff,0x025f}, {0xe57f,0x881f}, {0x5ffc,0x0719}, {0xcdff,0x49ff}},
        {{0xff3c,0xe9af}, {0xfe5a,0xf2b2}, {0xff54,0xfca8}, {0xffbe,0xfbab}},
    };
    aq_plankton_t *p = &s_aq.plankton;
    const int x = x4 >> 2, y = y4 >> 2;
    const int dx = x - JR_AQ_CX, dy = y - JR_AQ_CY;
    if (p->count == AQ_MAX_SPORES || dx * dx + dy * dy > 206 * 206 ||
        (s_aq.biome == AQ_BIOME_REEF && y < s_aq.men_y[x] + 5)) return;

    const unsigned depth = (id >> 4) & 3u;
    const int pulse = aq_sin(phase + (int)(id & 255u)) >> 9;
    const int light = 133 + (int)depth * 28 + pulse + (s_aq.is_night ? 24 : 0);
    const int alpha = (aq_min(light, 255) * opacity) >> 8;
    if (alpha < 6) return;
    const uint16_t *ink = colours[s_aq.biome][(id >> 8) & 3u];
    aq_spore_t *m = &p->dots[p->count];
    m->x4 = (int16_t)x4;
    m->y4 = (int16_t)y4;
    m->core = ink[0];
    m->halo = ink[1];
    m->alpha = (uint8_t)alpha;
    m->radius = (uint8_t)(3 + depth + (s_aq.biome == AQ_BIOME_ABYSS));
    m->lean = s_aq.biome == AQ_BIOME_KOI ? (int8_t)(aq_sin(phase / 2 + (int)(id & 127u)) >> 10) : 0;
    m->next = p->bands[y >> 3];
    p->bands[y >> 3] = ++p->count;
}

/* One tick per presented frame. Colonies ride different currents and clocks;
 * only births and deaths fade between states, surviving cells stay luminous. */
static void aq_update_plankton(int dt, bool shake, const aq_ripple_t *tap)
{
    static const int16_t anchor[AQ_COLONIES][2] = {
        {131,132}, {247,125}, {349,168}, {89,234},
        {192,273}, {379,274}, {152,333}, {282,301},
    };
    aq_plankton_t *p = &s_aq.plankton;
    memset(p->bands, 0, sizeof p->bands);
    p->count = 0;
    /* Integrate only active time: no jumps on a long sleep or clock wrap. */
    p->flow_ms = (uint16_t)((p->flow_ms + dt) % (512 * 19));
    const int phase = p->flow_ms / 19;
    /* Reserve first place in the bounded draw list for the feed bloom. */
    for (int i = AQ_COLONIES - 1; i >= 0; --i) {
        aq_colony_t *c = &p->colonies[i];
        const int period = 570 + (i * 107) % 300;
        const int t = phase / 2 + i * 93;
        const int tx = anchor[i][0] * 256 + ((aq_sin(t) * 29) >> 6) + s_aq.tilt_x * (22 + i);
        const int ty = anchor[i][1] * 256 + ((aq_cos(t + i * 29) * 18) >> 6) + s_aq.tilt_y * (17 + i);
        if (!c->x_q8) {
            c->x_q8 = tx;
            c->y_q8 = ty;
            c->age_ms = (uint16_t)((i * 277) % period);
            c->spin = (uint16_t)(i * 10753);
            aq_life_seed(c, (unsigned)i);
            memcpy(c->prev, c->live, sizeof c->prev);
        }
        const bool bloom = tap && i == AQ_COLONIES - 1;
        if (bloom) {
            c->x_q8 = tap->cx * 256;
            c->y_q8 = tap->cy * 256;
        }
        c->age_ms += (uint16_t)dt;
        const bool tick = c->age_ms >= period || bloom || shake;
        if (tick) {
            memcpy(c->prev, c->live, sizeof c->prev);
            c->age_ms = (shake || bloom) ? 0 : (uint16_t)(c->age_ms - period);
            ++c->generation;
            if (bloom || shake || c->generation % 13 == 0 || aq_life_next(c->prev, c->live) < 3) {
                aq_life_seed(c, (unsigned)i + c->generation);
            }
            if (bloom) memset(c->prev, 0, sizeof c->prev);
        }

        /* Follow the wake of the nearest free swimmer. Only its mouth can
         * graze one cell per generation; a pellet chase is never interrupted. */
        int near = 52 * 52, mouth_x = 0, mouth_y = 0;
        const aq_fish_sim_t *visitor = NULL;
        for (int j = 0; j < s_aq.fish_count; ++j) {
            const aq_fish_sim_t *f = &s_aq.fish[j];
            if (f->target || f->savor_ms || f->species == AQ_SP_JELLY) continue;
            const int mx = f->fx + f->facing * ((17 * f->scale_q8) >> 8);
            const int dx = mx - (c->x_q8 >> 8), dy = f->fy - (c->y_q8 >> 8);
            if (dx * dx + dy * dy < near) {
                near = dx * dx + dy * dy;
                visitor = f;
                mouth_x = mx;
                mouth_y = f->fy;
            }
        }
        const int surge = s_aq.shake_ms >> 5;
        const int vx = aq_clamp((tx - c->x_q8) >> 5, -226, 226) + (visitor ? visitor->vx_q8 / 5 : 0);
        const int vy = aq_clamp((ty - c->y_q8) >> 5, -198, 198) + (visitor ? visitor->vy_q8 / 5 : 0);
        c->x_q8 = aq_clamp(c->x_q8 + ((vx + ((aq_sin(t) * surge) >> 10)) * dt) / 42,
                           46 * 256, (JR_AQ_W - 46) * 256);
        c->y_q8 = aq_clamp(c->y_q8 + ((vy + ((aq_cos(t) * surge) >> 10)) * dt) / 42,
                           72 * 256, (JR_AQ_H - 74) * 256);
        c->spin += (uint16_t)(dt * ((i & 1) ? -(3 + surge) : 4 + surge));
        const int sn = aq_sin(c->spin >> 8), cs = aq_cos(c->spin >> 8);
        const int gap = 21 + (i * 7 % 9) + surge / 4;
        const int fade = aq_min(256, c->age_ms * 256 / (period * 2 / 3));
        bool graze = visitor && tick;
        for (int y = 0; y < 8; ++y) {
            unsigned bits = c->live[y] | (fade < 256 ? c->prev[y] : 0);
            while (bits) {
                const int x = __builtin_ctz(bits);
                bits &= bits - 1u;
                const unsigned mask = 1u << x;
                const uint32_t id = aq_hash32((unsigned)(i * 64 + y * 8 + x) + 0xaa19u);
                const int wave = phase + (int)(id & 255u);
                const int u = (2 * x - 7) * gap + (aq_cos(wave) >> 10);
                const int v = (2 * y - 7) * gap + (aq_sin(wave + y * 27) >> 10);
                const int x4 = (c->x_q8 >> 6) + ((cs * u - sn * v) >> 14);
                const int y4 = (c->y_q8 >> 6) + ((sn * u + cs * v) >> 14);
                if (graze && (c->live[y] & mask)) {
                    const int dx = (x4 >> 2) - mouth_x, dy = (y4 >> 2) - mouth_y;
                    if (dx * dx + dy * dy < 10 * 10) {
                        c->live[y] &= (uint8_t)~mask;
                        graze = false;
                        if (!(c->prev[y] & mask)) continue;
                    }
                }
                const int opacity = (c->live[y] & mask) ? ((c->prev[y] & mask) ? 256 : fade)
                                                        : 256 - fade;
                aq_spore(x4, y4, opacity, id, phase);
            }
        }
    }
}

static void aq_update_lilies(uint32_t now_ms)
{
    static const int16_t k_lx[AQ_NUM_LILIES] = { 111, 325,  76, 379 };
    static const int16_t k_ly[AQ_NUM_LILIES] = { 336, 106, 176, 303 };
    static const int16_t k_lr[AQ_NUM_LILIES] = {  45,  32,  22,  36 };
    static const int16_t k_na[AQ_NUM_LILIES] = { 216,  92,  36, 152 };

    const int t = (int)((now_ms / 60u) & 255u);
    for (int i = 0; i < AQ_NUM_LILIES; ++i) {
        aq_lily_t *l = &s_aq.lilies[i];
        const int bob_x = (aq_sin(t + i * 61) * 3) >> 14;
        const int bob_y = (aq_cos(t + i * 83) * 3) >> 14;
        l->cx = (int16_t)(k_lx[i] + bob_x);
        l->cy = (int16_t)(k_ly[i] + bob_y);
        l->rad = k_lr[i];
        l->notch_dir = (int16_t)((k_na[i] + ((aq_sin(t + i * 41) * 4) >> 14)) & 255);
        l->ncos = (int16_t)aq_cos(l->notch_dir);
        l->nsin = (int16_t)aq_sin(l->notch_dir);
        l->has_lotus = (i < 2);
    }
}

/* ==========================================================================
 * BUBBLES, PELLETS, RIPPLES & FISH PHYSICS
 * ========================================================================== */

static void aq_spawn_bubble(int x, int y, uint8_t rad)
{
    /* Keep the ambient stream alive even after repeated feeding and shakes.
     * Recycle the highest burst bubble when all the slots are occupied. */
    int slot = AQ_AMBIENT_BUBBLES;
    for (int i = AQ_AMBIENT_BUBBLES; i < JR_AQ_MAX_BUBBLES; ++i) {
        if (!s_aq.bubbles[i].active) {
            slot = i;
            break;
        }
        if (s_aq.bubbles[i].py < s_aq.bubbles[slot].py) {
            slot = i;
        }
    }
    aq_bubble_t *b = &s_aq.bubbles[slot];
    b->active = true;
    b->burst = true;
    b->x_q8 = x << 8;
    b->y_q8 = y << 8;
    b->rad = rad;
    b->vy_q8 = -(110 + (int32_t)rad * 26 + (int32_t)(aq_rand() % 64u));
    b->wobble_amp = (uint8_t)(2 + (aq_rand() % 4u));
    b->wobble_phase = (uint16_t)(aq_rand() & 255u);
    b->px = (int16_t)x;
    b->py = (int16_t)y;
}

static void aq_init_ambient_bubbles(void)
{
    for (int i = 0; i < AQ_AMBIENT_BUBBLES; ++i) {
        const uint32_t h = aq_hash32((uint32_t)i * 3571u + 17u);
        const int x = 76 + (int)(h % 314u);
        const int y = 100 + (int)((h >> 9) % 290u);
        aq_bubble_t *b = &s_aq.bubbles[i];
        b->active = true;
        b->burst = false;
        b->x_q8 = x << 8;
        b->y_q8 = y << 8;
        b->rad = (uint8_t)(2u + (h % 3u));
        b->vy_q8 = -(95 + (int32_t)b->rad * 22 + (int32_t)((h >> 16) % 48u));
        b->wobble_amp = (uint8_t)(2u + ((h >> 12) & 3u));
        b->wobble_phase = (uint16_t)(h & 255u);
        b->px = (int16_t)x;
        b->py = (int16_t)y;
    }
}

static void aq_seed_fish(int idx, const jr_display_aq_fish_t *src)
{
    aq_fish_sim_t *f = &s_aq.fish[idx];
    memset(f, 0, sizeof *f);
    f->active = true;
    f->species = src->species <= 7u ? src->species : 0u;
    f->stage = src->stage <= 3u ? src->stage : 2u;
    f->hunger = src->hunger <= 100u ? src->hunger : 100u;
    f->seed = src->seed;

    const uint32_t h = aq_hash32(((uint32_t)src->seed << 8) ^ ((uint32_t)idx * 2654435761u) ^
                                 ((uint32_t)f->species * 40503u));
    /* Spread initial positions harmoniously across the round porthole */
    int ix = 118 + (int)((idx * 47 + (int)(h % 53u)) % 230);
    int iy = 128 + (int)((idx * 37 + (int)((h >> 8) % 67u)) % 192);
    if (f->species == AQ_SP_SEAHORSE) {
        ix = (idx & 1) ? 338 : 126;
        iy = 248 + (int)((h >> 8) % 64u);
    } else if (f->species == AQ_SP_JELLY) {
        iy = 135 + (int)((h >> 8) % 120u);
    } else if (f->species == AQ_SP_MANTA) {
        iy = 148 + (int)((h >> 8) % 90u);
    } else if (f->species == AQ_SP_TETRA) {
        iy = 115 + (int)((h >> 8) % 85u);
    }
    /* Clamp inside circular swim arena */
    const int dx = ix - JR_AQ_CX;
    const int dy = iy - JR_AQ_CY;
    if (dx * dx + dy * dy > 148 * 148) {
        ix = JR_AQ_CX + (dx * 3) / 4;
        iy = JR_AQ_CY + (dy * 3) / 4;
    }
    f->x_q8 = ix << 8;
    f->y_q8 = iy << 8;
    f->facing = ((h >> 16) & 1u) ? 1 : -1;
    f->vx_q8 = (int32_t)f->facing * (120 + (int32_t)((h >> 18) % 80u));
    f->vy_q8 = ((int32_t)((h >> 22) % 61u) - 30);
    f->tail_q8 = (h & 255u) << 8;
    f->pulse_q8 = ((h >> 4) & 255u) << 8;
    f->wander_tx_q8 = f->x_q8;
    f->wander_ty_q8 = f->y_q8;
    f->wander_next_ms = s_aq.now_ms + 800u + (h % 1600u);
    f->last_flip_ms = s_aq.now_ms;
    f->wake_next_ms = s_aq.now_ms + 220u + (uint32_t)idx * 60u;
}

static void aq_emit_wake(int cx, int cy, uint32_t now_ms)
{
    int slot = 0;
    uint32_t oldest = UINT32_MAX;
    for (int i = 0; i < AQ_MAX_WAKES; ++i) {
        if (!s_aq.wakes[i].active) {
            slot = i;
            break;
        }
        const uint32_t age = now_ms - s_aq.wakes[i].born_ms;
        if (age > oldest || oldest == UINT32_MAX) {
            oldest = age;
            slot = i;
        }
    }
    s_aq.wakes[slot].active = true;
    s_aq.wakes[slot].cx = (int16_t)cx;
    s_aq.wakes[slot].cy = (int16_t)cy;
    s_aq.wakes[slot].born_ms = now_ms;
    s_aq.wakes[slot].r_px = 4;
    s_aq.wakes[slot].alpha = 88u;
}

JR_AQ_API void jr_aquarium_tap(uint16_t x, uint16_t y)
{
    if (!s_aq_ctx) return;
    int tx = aq_min(x, JR_AQ_W - 1);
    int ty = aq_min(y, JR_AQ_H - 1);
    const int dx = tx - JR_AQ_CX;
    const int dy = ty - JR_AQ_CY;
    const uint32_t d2 = (uint32_t)(dx * dx + dy * dy);
    if (d2 > 180u * 180u) {
        const uint32_t d = aq_isqrt(d2);
        if (d > 0u) {
            tx = JR_AQ_CX + (dx * 176) / (int)d;
            ty = JR_AQ_CY + (dy * 176) / (int)d;
        }
    }
    if (ty < 72) {
        ty = 72;
    }
    if (ty > 365) {
        ty = 365;
    }

    /* Spawn 3 golden sinking food pellets with small natural scatter */
    static const int8_t k_off_x[3] = { 0, -20, 21 };
    static const int8_t k_off_y[3] = { 0, -10, 8 };
    for (int k = 0; k < 3; ++k) {
        int slot = -1;
        uint32_t oldest = 0u;
        int oldest_idx = 0;
        for (int i = 0; i < JR_AQ_MAX_PELLETS; ++i) {
            if (!s_aq.pellets[i].active) {
                slot = i;
                break;
            }
            const uint32_t age = s_aq.now_ms - s_aq.pellets[i].born_ms;
            if (!s_aq.pellets[i].fresh && age >= oldest) {
                oldest = age;
                oldest_idx = i;
            }
        }
        if (slot < 0) {
            slot = oldest_idx;
            for (int i = 0; i < s_aq.fish_count; ++i) {
                if (s_aq.fish[i].target == slot + 1) {
                    s_aq.fish[i].target = 0;
                }
            }
        }
        aq_pellet_t *p = &s_aq.pellets[slot];
        p->active = true;
        p->x_q8 = aq_clamp(tx + k_off_x[k], 54, JR_AQ_W - 54) << 8;
        p->y_q8 = aq_clamp(ty + k_off_y[k], 70, 365) << 8;
        p->vy_q8 = 128 + k * 22;
        p->phase = (uint16_t)((k * 85 + (int)(aq_rand() & 63u)) & 255);
        /* Input is drained just before step, possibly after a long pause. */
        p->born_ms = s_aq.now_ms;
        p->fresh = true;
        p->px = (int16_t)(p->x_q8 >> 8);
        p->py = (int16_t)(p->y_q8 >> 8);
    }

    /* Spawn 1 expanding water ripple ring */
    int rslot = -1;
    uint32_t rold = 0u;
    int rold_idx = 0;
    for (int i = 0; i < JR_AQ_MAX_RIPPLES; ++i) {
        if (!s_aq.ripples[i].active) {
            rslot = i;
            break;
        }
        const uint32_t age = s_aq.now_ms - s_aq.ripples[i].born_ms;
        if (!s_aq.ripples[i].fresh && age >= rold) {
            rold = age;
            rold_idx = i;
        }
    }
    if (rslot < 0) {
        rslot = rold_idx;
    }
    aq_ripple_t *rp = &s_aq.ripples[rslot];
    rp->active = true;
    rp->cx = (int16_t)tx;
    rp->cy = (int16_t)ty;
    rp->born_ms = s_aq.now_ms;
    rp->fresh = true;
    rp->r_px = 6;
    rp->alpha = 215u;
    rp->col = (s_aq.biome == AQ_BIOME_KOI) ? aq_rgb565(178, 252, 232) : 0x7FFFu;
}

JR_AQ_API void jr_aquarium_shake(void)
{
    if (!s_aq_ctx) return;
    if (s_aq.rng == 0u) {
        s_aq.rng = 0x5EED1234u;
    }
    s_aq.shake_pending = true;

    /* +14 playful rising burst air bubbles across the reef floor */
    for (int i = 0; i < 14; ++i) {
        const int bx = 86 + (int)(aq_rand() % 294u);
        const int by = 320 + (int)(aq_rand() % 78u);
        const uint8_t rad = (uint8_t)(2u + (aq_rand() % 4u));
        aq_spawn_bubble(bx, by, rad);
    }

    /* Tangential playful swirl impulse for all active fish */
    for (int i = 0; i < JR_AQ_MAX_FISH; ++i) {
        aq_fish_sim_t *f = &s_aq.fish[i];
        if (!f->active) {
            continue;
        }
        const int32_t dx = (f->x_q8 >> 8) - JR_AQ_CX;
        const int32_t dy = (f->y_q8 >> 8) - JR_AQ_CY;
        const int32_t sign = (i & 1) ? 1 : -1;
        f->vx_q8 += (-dy * sign * 3);
        f->vy_q8 += (dx * sign * 3);
        f->vx_q8 = aq_clamp(f->vx_q8, -760, 760);
        f->vy_q8 = aq_clamp(f->vy_q8, -480, 480);
    }
}

JR_AQ_API const char *jr_aquarium_biome_toast(uint32_t now_ms, uint8_t *out_alpha)
{
    if (!s_aq_ctx || !s_aq.toast_active) {
        if (out_alpha != NULL) {
            *out_alpha = 0u;
        }
        return NULL;
    }
    const uint32_t age = now_ms - s_aq.toast_start_ms;
    if (age >= AQ_TOAST_MS) {
        if (out_alpha != NULL) {
            *out_alpha = 0u;
        }
        return NULL;
    }
    uint8_t a = 255u;
    if (age < 180u) {
        a = (uint8_t)((age * 255u) / 180u);
    } else if (age > AQ_TOAST_MS - AQ_TOAST_FADE_MS) {
        const uint32_t rem = AQ_TOAST_MS - age;
        a = (uint8_t)((rem * 255u) / AQ_TOAST_FADE_MS);
    }
    if (out_alpha != NULL) {
        *out_alpha = a;
    }
    switch (s_aq.biome) {
    case AQ_BIOME_ABYSS: return "DEEP ABYSS";
    case AQ_BIOME_KOI:   return "ZEN KOI POND";
    case AQ_BIOME_REEF:
    default:             return "TROPICAL REEF";
    }
}

/* A pellet gets one visitor. Keep pairs stable as the fish cross paths.
 * At most 12 * 8 distance checks, only for newly available targets. */
static void aq_choose_chasers(uint32_t elapsed_ms)
{
    uint32_t claimed = 0u;
    for (int i = 0; i < s_aq.fish_count; ++i) {
        aq_fish_sim_t *f = &s_aq.fish[i];
        f->savor_ms = elapsed_ms >= f->savor_ms ? 0u : (uint16_t)(f->savor_ms - elapsed_ms);
        if (f->target != 0u && s_aq.pellets[f->target - 1].active) {
            claimed |= 1u << (f->target - 1);
        } else {
            f->target = 0u;
        }
    }
    for (int p = 0; p < JR_AQ_MAX_PELLETS; ++p) {
        const aq_pellet_t *pellet = &s_aq.pellets[p];
        if (!pellet->active || (claimed & (1u << p))) {
            continue;
        }
        int nearest = -1, best_d2 = INT32_MAX;
        for (int i = 0; i < s_aq.fish_count; ++i) {
            const aq_fish_sim_t *f = &s_aq.fish[i];
            if (f->target || f->savor_ms) {
                continue;
            }
            const int dx = pellet->px - (f->x_q8 >> 8);
            const int dy = pellet->py - (f->y_q8 >> 8);
            const int d2 = dx * dx + dy * dy;
            if (d2 < best_d2) {
                best_d2 = d2;
                nearest = i;
            }
        }
        if (nearest < 0) {
            break;
        }
        s_aq.fish[nearest].target = (uint8_t)(p + 1);
    }
}

JR_AQ_API void jr_aquarium_step(uint32_t now_ms, int tilt_x, int tilt_y,
                                const jr_display_aq_state_t *state)
{
    if (!s_aq_ctx) return;
    const uint8_t biome = (state != NULL && state->biome <= 2u) ? state->biome : 0u;
    const uint8_t coral = (state != NULL)
        ? (uint8_t)aq_clamp((int)state->coral_level, 1, 5) : 2u;
    const uint8_t algae = (state != NULL && state->algae <= 100u) ? state->algae : 0u;
    const uint8_t hour  = (state != NULL) ? (uint8_t)(state->hour % 24u) : 13u;
    const uint8_t nfish = (state != NULL && state->fish_count <= JR_AQ_MAX_FISH)
        ? state->fish_count : 0u;

    if (!s_aq.initialized) {
        s_aq.initialized = true;
        s_aq.rng = 0x2468ACE1u ^ (now_ms * 2654435761u);
        s_aq.now_ms = now_ms;
        s_aq.prev_ms = now_ms;
        s_aq.last_biome = biome;
        s_aq.toast_start_ms = now_ms;
        s_aq.toast_active = true;
        aq_init_ambient_bubbles();
    }

    const uint32_t elapsed_ms = now_ms - s_aq.prev_ms;
    /* A busy tank can straddle 125 ms per frame. Hold the same two-beat
     * physics cap throughout a slowdown and restart gently after a pause.
     * Wall-time leases still use the unabridged elapsed_ms below. */
    const uint32_t dt_ms = elapsed_ms > AQ_PAUSE_MS ? AQ_BEAT_MS
                         : elapsed_ms > 2 * AQ_BEAT_MS ? 2 * AQ_BEAT_MS : elapsed_ms;
    s_aq.prev_ms = now_ms;
    s_aq.now_ms = now_ms;

    if (biome != s_aq.last_biome) {
        s_aq.last_biome = biome;
        s_aq.toast_start_ms = now_ms;
        s_aq.toast_active = true;
    }

    s_aq.biome = biome;
    s_aq.coral_level = coral;
    s_aq.algae = algae;
    s_aq.fish_count = nfish;
    s_aq.tilt_x = (int16_t)aq_clamp(tilt_x, -256, 256);
    s_aq.tilt_y = (int16_t)aq_clamp(tilt_y, -256, 256);

    /* Sync fish roster while preserving live motion of unchanged fish */
    for (int i = 0; i < JR_AQ_MAX_FISH; ++i) {
        if (i < (int)nfish && state != NULL) {
            const jr_display_aq_fish_t *sf = &state->fish[i];
            const uint8_t sp = sf->species <= 7u ? sf->species : 0u;
            if (!s_aq.fish[i].active ||
                s_aq.fish[i].seed != sf->seed ||
                s_aq.fish[i].species != sp) {
                aq_seed_fish(i, sf);
            } else {
                s_aq.fish[i].stage = sf->stage <= 3u ? sf->stage : 2u;
                s_aq.fish[i].hunger = sf->hunger <= 100u ? sf->hunger : 100u;
            }
        } else {
            s_aq.fish[i].active = false;
        }
    }

    /* Precompute biome geometry & palettes */
    aq_build_terrain(biome);
    aq_build_moss(algae);
    aq_build_corals(biome, coral);
    if (biome == AQ_BIOME_KOI) {
        s_aq.is_night = false;
        aq_update_lilies(now_ms);
    } else {
        aq_update_reef_palette(now_ms, hour, s_aq.tilt_x);
        aq_update_kelp(now_ms, s_aq.tilt_x, biome, s_aq.is_night);
    }

    /* Scale step factor relative to nominal 42 ms (24 fps) frame, Q8 */
    const int32_t dt_q8 = (int32_t)((dt_ms * 256u) / AQ_BEAT_MS);

    /* ---- Update food pellets --------------------------------------------- */
    for (int i = 0; i < JR_AQ_MAX_PELLETS; ++i) {
        aq_pellet_t *p = &s_aq.pellets[i];
        if (!p->active) {
            continue;
        }
        if (p->fresh) {
            p->born_ms = now_ms;
            p->fresh = false;
        }
        if (dt_q8 > 0) {
            p->phase = (uint16_t)((p->phase + ((dt_q8 * 5) >> 8) + 1) & 255);
            const int32_t drift = (aq_sin((int32_t)p->phase) * 58) >> 14;
            const int32_t grav_x = (s_aq.tilt_x * 48) >> 8;
            p->x_q8 += ((drift + grav_x) * dt_q8) >> 8;
            p->y_q8 += (p->vy_q8 * dt_q8) >> 8;
            /* Let the current carry edge taps into swimming range before
             * any leftovers sink to the seabed. */
            if (now_ms - p->born_ms < 7000u) {
                const int dx = (p->x_q8 >> 8) - JR_AQ_CX;
                const int dy = (p->y_q8 >> 8) - JR_AQ_CY;
                if (dx * dx + dy * dy > 158 * 158) {
                    p->x_q8 -= (dx * dt_q8 * 3) >> 8;
                    p->y_q8 -= (dy * dt_q8 * 3) >> 8;
                } else if (biome != AQ_BIOME_KOI && dy > 102) {
                    p->y_q8 -= ((p->vy_q8 + 128) * dt_q8) >> 8;
                }
            }
        }
        p->px = (int16_t)(p->x_q8 >> 8);
        p->py = (int16_t)(p->y_q8 >> 8);
        const int dx = (int)p->px - JR_AQ_CX;
        const int dy = (int)p->py - JR_AQ_CY;
        const int floor_y = (biome == AQ_BIOME_KOI)
            ? 400
            : JR_AQ_H - s_aq.seabed_front_h[aq_clamp(p->px, 0, JR_AQ_W - 1)] - 6;
        if (p->py >= floor_y || dx * dx + dy * dy > 205 * 205 ||
            (now_ms - p->born_ms) > 14000u) {
            p->active = false;
        }
    }

    /* ---- Update expanding water ripples ---------------------------------- */
    const aq_ripple_t *tap = NULL;
    for (int i = 0; i < JR_AQ_MAX_RIPPLES; ++i) {
        aq_ripple_t *rp = &s_aq.ripples[i];
        if (!rp->active) {
            continue;
        }
        if (rp->fresh) {
            tap = rp;
            rp->born_ms = now_ms;
            rp->fresh = false;
        }
        const uint32_t age = now_ms - rp->born_ms;
        if (age >= AQ_RIPPLE_MS) {
            rp->active = false;
            continue;
        }
        /* Ease-out radius 6 -> 88 px, quadratic alpha fade */
        const uint32_t t = (age * 256u) / AQ_RIPPLE_MS; /* 0..255 */
        const uint32_t inv = 256u - t;
        const uint32_t ease = 256u - ((inv * inv) >> 8);
        rp->r_px = (int16_t)(6u + ((82u * ease) >> 8));
        rp->alpha = (uint8_t)((220u * ((inv * inv) >> 8)) >> 8);
        rp->col = (biome == AQ_BIOME_KOI)
            ? aq_rgb565(178, 252, 232)
            : (biome == AQ_BIOME_ABYSS ? 0x07FFu : 0xAFFFu);
    }

    /* ---- Update Koi trailing swim wakes ---------------------------------- */
    for (int i = 0; i < AQ_MAX_WAKES; ++i) {
        aq_wake_t *wk = &s_aq.wakes[i];
        if (!wk->active) {
            continue;
        }
        const uint32_t age = now_ms - wk->born_ms;
        if (age >= AQ_WAKE_MS || biome != AQ_BIOME_KOI) {
            wk->active = false;
            continue;
        }
        const uint32_t t = (age * 256u) / AQ_WAKE_MS;
        const uint32_t inv = 256u - t;
        wk->r_px = (int16_t)(4u + ((30u * t) >> 8));
        wk->alpha = (uint8_t)((84u * ((inv * inv) >> 8)) >> 8);
    }

    /* ---- Update rising air bubbles --------------------------------------- */
    for (int i = 0; i < JR_AQ_MAX_BUBBLES; ++i) {
        aq_bubble_t *b = &s_aq.bubbles[i];
        if (!b->active) {
            continue;
        }
        if (dt_q8 > 0) {
            b->wobble_phase = (uint16_t)((b->wobble_phase + ((dt_q8 * 7) >> 8) + 1) & 255);
            const int32_t wob = (aq_sin((int32_t)b->wobble_phase) * (int32_t)b->wobble_amp * 22) >> 14;
            /* Bubbles float toward real-world UP (opposite horizontal gravity lean) */
            const int32_t grav_up = (-s_aq.tilt_x * 96) >> 8;
            b->x_q8 += ((wob + grav_up) * dt_q8) >> 8;
            b->y_q8 += (b->vy_q8 * dt_q8) >> 8;
        }
        b->px = (int16_t)(b->x_q8 >> 8);
        b->py = (int16_t)(b->y_q8 >> 8);
        const int cx_clamped = aq_clamp(b->px, 0, JR_AQ_W - 1);
        const int top_lim = (biome == AQ_BIOME_KOI) ? 48 : (int)s_aq.men_y[cx_clamped] + 3;
        const int dx = (int)b->px - JR_AQ_CX;
        const int dy = (int)b->py - JR_AQ_CY;
        if (b->py <= top_lim || dx * dx + dy * dy > 202 * 202) {
            if (b->burst) {
                b->active = false;
            } else {
                /* Respawn ambient bubble cleanly near the seabed */
                const int nx = 78 + (int)(aq_rand() % 310u);
                const int ny = 352 + (int)(aq_rand() % 48u);
                b->x_q8 = nx << 8;
                b->y_q8 = ny << 8;
                b->px = (int16_t)nx;
                b->py = (int16_t)ny;
                b->rad = (uint8_t)(2u + (aq_rand() % 3u));
                b->vy_q8 = -(95 + (int32_t)b->rad * 22 + (int32_t)(aq_rand() % 48u));
            }
        }
    }

    /* ---- Update all active fish physics & render caches ------------------ */
    const bool shake = s_aq.shake_pending;
    if (s_aq.shake_pending) {
        s_aq.shake_ms = AQ_SHAKE_MS;
        s_aq.shake_pending = false;
    } else {
        s_aq.shake_ms = elapsed_ms >= s_aq.shake_ms ? 0u : (uint16_t)(s_aq.shake_ms - elapsed_ms);
    }
    const int y_min_swim = (biome == AQ_BIOME_KOI) ? 72 : 82;
    const int y_max_swim = (biome == AQ_BIOME_KOI) ? 386 : 348;
    aq_choose_chasers(elapsed_ms);

    /* Precompute Neon Tetra school centroid for gentle flocking */
    int32_t tetra_sx = 0, tetra_sy = 0, tetra_svx = 0, tetra_svy = 0;
    int tetra_n = 0;
    for (int i = 0; i < (int)nfish; ++i) {
        if (s_aq.fish[i].active && s_aq.fish[i].species == AQ_SP_TETRA) {
            tetra_sx += s_aq.fish[i].x_q8;
            tetra_sy += s_aq.fish[i].y_q8;
            tetra_svx += s_aq.fish[i].vx_q8;
            tetra_svy += s_aq.fish[i].vy_q8;
            tetra_n++;
        }
    }

    for (int i = 0; i < (int)nfish; ++i) {
        aq_fish_sim_t *f = &s_aq.fish[i];
        if (!f->active) {
            continue;
        }

        int32_t ax = 0, ay = 0;
        int32_t max_spd = 260;

        if (f->target) {
            /* Match the sinking pellet's velocity on approach so a fish can
             * brake without overshooting, even after a long chase. */
            aq_pellet_t *pl = &s_aq.pellets[f->target - 1];
            const int32_t pdx = (pl->x_q8 - f->x_q8) >> 8;
            const int32_t pdy = (pl->y_q8 - f->y_q8) >> 8;
            const int reach = 5 + ((13 * s_aq_stage_scale[f->stage]) >> 8);
            if (pdx * pdx + pdy * pdy < reach * reach && pdx * f->facing >= -5) {
                pl->active = false;
                f->target = 0;
                f->savor_ms = AQ_SAVOR_MS;
                aq_spawn_bubble(pl->px - 3, pl->py, 2u);
                aq_spawn_bubble(pl->px + 3, pl->py - 4, 3u);
                f->vx_q8 = f->facing * 352;
                f->vy_q8 /= 3;
            } else {
                ax = aq_clamp((pdx * 23 - f->vx_q8) / 4, -160, 160);
                ay = aq_clamp((pdy * 23 + pl->vy_q8 - f->vy_q8) / 4, -132, 132);
                max_spd = 820;
            }
        }
        if (f->savor_ms) {
            /* Lift into a short arc and glide clear of the other diners. */
            ay = f->savor_ms > AQ_SAVOR_MS / 2 ? -16 : 8;
            max_spd = 384;
        } else if (!f->target) {
            /* Species-characteristic cruising & wander target */
            if ((int32_t)(now_ms - f->wander_next_ms) >= 0) {
                const uint32_t r = aq_rand();
                int tx = 96 + (int)(r % 274u);
                int ty = 120 + (int)((r >> 10) % 190u);
                if (f->species == AQ_SP_SEAHORSE) {
                    tx = (i & 1) ? (316 + (int)(r % 50u)) : (104 + (int)(r % 50u));
                    ty = 236 + (int)((r >> 10) % 86u);
                } else if (f->species == AQ_SP_MANTA) {
                    tx = (f->x_q8 < (JR_AQ_CX << 8)) ? (315 + (int)(r % 50u)) : (102 + (int)(r % 50u));
                    ty = 124 + (int)((r >> 10) % 120u);
                } else if (f->species == AQ_SP_TETRA) {
                    ty = 104 + (int)((r >> 10) % 105u);
                } else if (f->hunger >= 75u) {
                    /* Hungry fish cruise closer to the surface awaiting food */
                    ty = 102 + (int)((r >> 10) % 90u);
                }
                const int odx = tx - JR_AQ_CX;
                const int ody = ty - JR_AQ_CY;
                if (odx * odx + ody * ody > 148 * 148) {
                    tx = JR_AQ_CX + (odx * 2) / 3;
                    ty = JR_AQ_CY + (ody * 2) / 3;
                }
                f->wander_tx_q8 = tx << 8;
                f->wander_ty_q8 = ty << 8;
                f->wander_next_ms = now_ms + 2200u + (r % 2600u);
            }

            const int32_t wdx = (f->wander_tx_q8 - f->x_q8) >> 8;
            const int32_t wdy = (f->wander_ty_q8 - f->y_q8) >> 8;

            if (f->species == AQ_SP_JELLY) {
                /* Rhythmic vertical bell thrust + slow float down */
                const int32_t ph = (int32_t)((f->pulse_q8 >> 8) & 255u);
                const int32_t thrust = (ph < 96) ? (-(aq_sin((ph * 128) / 96) * 44) >> 14) : 14;
                ax += aq_clamp(wdx / 5, -12, 12);
                ay += thrust + aq_clamp(wdy / 8, -10, 10);
                max_spd = 175;
            } else if (f->species == AQ_SP_SEAHORSE) {
                /* Gentle upright bobbing near kelp */
                const int32_t bob = (aq_sin((int32_t)((f->pulse_q8 >> 8) & 255u)) * 18) >> 14;
                ax += aq_clamp(wdx / 4, -14, 14);
                ay += aq_clamp(wdy / 4, -14, 14) + bob / 2;
                max_spd = 130;
            } else if (f->species == AQ_SP_MANTA) {
                /* Sweeping wide graceful arcs */
                ax += aq_clamp(wdx / 3, -24, 24);
                ay += aq_clamp(wdy / 4, -18, 18);
                max_spd = 310;
            } else if (f->species == AQ_SP_KOI) {
                /* Serene stately glide */
                ax += aq_clamp(wdx / 3, -22, 22);
                ay += aq_clamp(wdy / 3, -18, 18);
                max_spd = 250;
            } else if (f->species == AQ_SP_TETRA) {
                /* Brisk darting + gentle tetra schooling */
                ax += aq_clamp(wdx / 2, -32, 32);
                ay += aq_clamp(wdy / 2, -24, 24);
                if (tetra_n > 1) {
                    const int32_t cx = tetra_sx / tetra_n;
                    const int32_t cy = tetra_sy / tetra_n;
                    ax += aq_clamp((cx - f->x_q8) >> 10, -18, 18);
                    ay += aq_clamp((cy - f->y_q8) >> 10, -14, 14);
                    ax += aq_clamp((tetra_svx / tetra_n - f->vx_q8) >> 5, -14, 14);
                    ay += aq_clamp((tetra_svy / tetra_n - f->vy_q8) >> 5, -10, 10);
                }
                max_spd = 350;
            } else {
                /* Clownfish, Blue Tang, Mandarin: lively reef cruising */
                ax += aq_clamp(wdx / 3, -26, 26);
                ay += aq_clamp(wdy / 3, -20, 20);
                max_spd = (f->species == AQ_SP_TANG) ? 310 : 250;
            }
        }

        /* Soft circular bowl wall, surface/seabed, and fish-to-fish spacing */
        for (int j = 0; j < (int)nfish; ++j) {
            if (j == i || !s_aq.fish[j].active) {
                continue;
            }
            const int32_t sdx = (f->x_q8 - s_aq.fish[j].x_q8) >> 8;
            const int32_t sdy = (f->y_q8 - s_aq.fish[j].y_q8) >> 8;
            const int32_t sd2 = sdx * sdx + sdy * sdy;
            /* Leave room for the tail, but let fish in separate lanes pass.
             * Feeding fish can still converge on the same patch of water. */
            const int span = f->target ? 39 : 60;
            if (sd2 > 0 && sd2 + sdy * sdy < span * span) {
                ax += aq_clamp((sdx * 32) / (sd2 / 18 + 6), -36, 36);
                ay += aq_clamp((sdy * 54) / (sd2 / 18 + 6), -36, 36);
            }
        }
        const int32_t bdx = (f->x_q8 >> 8) - JR_AQ_CX;
        const int32_t bdy = (f->y_q8 >> 8) - JR_AQ_CY;
        const int32_t br2 = bdx * bdx + bdy * bdy;
        if (br2 > 152 * 152) {
            ax -= (bdx * 42) >> 7;
            ay -= (bdy * 42) >> 7;
        }
        const int32_t fy_px = f->y_q8 >> 8;
        if (fy_px < y_min_swim + 16) {
            ay += (y_min_swim + 16 - fy_px) * 3;
        } else if (fy_px > y_max_swim - 16) {
            ay -= (fy_px - (y_max_swim - 16)) * 3;
        }

        if (s_aq.shake_ms) {
            max_spd = 620;
        }

        /* Integrate velocity & position */
        if (dt_q8 > 0) {
            f->vx_q8 += (ax * dt_q8) >> 8;
            f->vy_q8 += (ay * dt_q8) >> 8;
            /* Gentle water drag */
            f->vx_q8 = (f->vx_q8 * 246) >> 8;
            f->vy_q8 = (f->vy_q8 * 244) >> 8;
            /* Enforce minimum gentle swim speed for horizontal swimmers */
            if (f->species != AQ_SP_JELLY && f->species != AQ_SP_SEAHORSE &&
                aq_abs(f->vx_q8) < 42) {
                f->vx_q8 += (int32_t)f->facing * 18;
            }
            f->vx_q8 = aq_clamp(f->vx_q8, -max_spd, max_spd);
            f->vy_q8 = aq_clamp(f->vy_q8, -(max_spd * 3) / 4, (max_spd * 3) / 4);

            f->x_q8 += (f->vx_q8 * dt_q8) >> 8;
            f->y_q8 += (f->vy_q8 * dt_q8) >> 8;

            /* Hard safety clamp strictly inside r <= 178 */
            const int32_t nx = (f->x_q8 >> 8) - JR_AQ_CX;
            const int32_t ny = (f->y_q8 >> 8) - JR_AQ_CY;
            const uint32_t nr2 = (uint32_t)(nx * nx + ny * ny);
            if (nr2 > 176u * 176u) {
                const uint32_t nr = aq_isqrt(nr2);
                if (nr > 0u) {
                    f->x_q8 = (JR_AQ_CX + (nx * 174) / (int32_t)nr) << 8;
                    f->y_q8 = (JR_AQ_CY + (ny * 174) / (int32_t)nr) << 8;
                    f->vx_q8 = -f->vx_q8 / 2;
                    f->vy_q8 = -f->vy_q8 / 2;
                }
            }
            if ((f->y_q8 >> 8) < y_min_swim) {
                f->y_q8 = y_min_swim << 8;
                if (f->vy_q8 < 0) { f->vy_q8 = -f->vy_q8 / 2; }
            }
            if ((f->y_q8 >> 8) > y_max_swim) {
                f->y_q8 = y_max_swim << 8;
                if (f->vy_q8 > 0) { f->vy_q8 = -f->vy_q8 / 2; }
            }

            /* Facing flip hysteresis (never rapid jitter!) */
            if (now_ms - f->last_flip_ms >= (f->target ? 150u : 450u)) {
                if (f->facing < 0 && f->vx_q8 > 28) {
                    f->facing = 1;
                    f->last_flip_ms = now_ms;
                } else if (f->facing > 0 && f->vx_q8 < -28) {
                    f->facing = -1;
                    f->last_flip_ms = now_ms;
                }
            }

            /* Q8 frame delta * phase units/frame is already Q8. Shifting
             * here as well as in the LUT made a bell beat take 9 minutes. */
            const int32_t spd = aq_abs(f->vx_q8) + aq_abs(f->vy_q8);
            const int cruise = f->species == AQ_SP_KOI ? 5 : (f->species == AQ_SP_TETRA ? 13 : 8);
            f->tail_q8 += (uint16_t)((cruise + aq_min(17, spd >> 5)) * dt_q8);
            const uint32_t pulse_rate = (f->species == AQ_SP_JELLY) ? 5u
                                      : (f->species == AQ_SP_SEAHORSE ? 24u : 8u);
            f->pulse_q8 += (uint16_t)(pulse_rate * (uint32_t)dt_q8);

            /* Emit subtle top-down swim wakes in Zen Koi Pond */
            if (biome == AQ_BIOME_KOI && spd > 90 &&
                (int32_t)(now_ms - f->wake_next_ms) >= 0) {
                aq_emit_wake((int)(f->x_q8 >> 8) - (int)f->facing * 14,
                             (int)(f->y_q8 >> 8), now_ms);
                f->wake_next_ms = now_ms + 280u + (uint32_t)(i * 35);
            }
        }

        /* Freeze per-frame render attributes for strip-invariant rendering */
        f->fx = (int16_t)(f->x_q8 >> 8);
        f->fy = (int16_t)(f->y_q8 >> 8);
        f->scale_q8 = s_aq_stage_scale[f->stage];
        f->inv_scale_q8 = (uint16_t)((65536u + (uint32_t)f->scale_q8 / 2u) / (uint32_t)f->scale_q8);
        /* Bound the tip bend to the silhouette even at full feeding speed. */
        const int bend = 40 + aq_min(26, (aq_abs(f->vx_q8) + aq_abs(f->vy_q8)) >> 4);
        f->wag_q8 = (int16_t)((aq_sin(f->tail_q8 >> 8) * bend) >> 14);
        f->pulse_q8_val = (int16_t)((aq_sin((int32_t)((f->pulse_q8 >> 8) & 255u)) * 128) >> 14);
        f->pitch_q8 = (f->species == AQ_SP_JELLY || f->species == AQ_SP_SEAHORSE)
            ? 0 : (int16_t)aq_clamp((f->vy_q8 * 180) / 240, -145, 145);
        f->elder_glow = (f->stage == 3u)
            ? (uint8_t)(120 + ((aq_sin((int32_t)((now_ms / 18u + (uint32_t)i * 41u) & 255u)) * 70) >> 14))
            : 0u;

        /* Nose, tail and height in canonical pixels including elder glow.
         * A koi's long tail needs no matching empty rectangle ahead of it. */
        int nose = 20, tail = 26, ry = 18;
        switch (f->species) {
        case AQ_SP_KOI:      nose = 23; tail = 33; ry = 25; break;
        case AQ_SP_MANTA:    nose = 22; tail = 36; ry = 31; break;
        case AQ_SP_JELLY:    nose = 22; tail = 24; ry = 40; break;
        case AQ_SP_SEAHORSE: nose = 16; tail = 21; ry = 26; break;
        case AQ_SP_TETRA:    nose = 20; tail = 26; ry = 17; break;
        case AQ_SP_MANDARIN: nose = 20; tail = 26; ry = 19; break;
        case AQ_SP_TANG:     nose = 21; tail = 30; ry = 22; break;
        default: break;
        }
        const int front = ((nose * (int)f->scale_q8) >> 8) + 3;
        const int rear = ((tail * (int)f->scale_q8) >> 8) + 3;
        const int sy = ((ry * (int)f->scale_q8) >> 8) + 3;
        f->bx0 = (int16_t)aq_max(f->fx - (f->facing > 0 ? rear : front), 0);
        f->bx1 = (int16_t)aq_min(f->fx + (f->facing > 0 ? front : rear), JR_AQ_W - 1);
        f->by0 = (int16_t)aq_max(f->fy - sy, 0);
        f->by1 = (int16_t)aq_min(f->fy + sy, JR_AQ_H - 1);
        f->heart_alpha = 0u;
        if (f->savor_ms) {
            const int age = AQ_SAVOR_MS - f->savor_ms;
            const int rise = (age * (2 * (int)AQ_SAVOR_MS - age)) >> 16;
            /* Keep the entire arc clear of the clock pill at y=68..92.
             * Choose a side at the bite and keep it while the fish glides. */
            const bool below = age == 0 ? (f->fy < 142 && aq_abs(f->fx - JR_AQ_CX) < 85)
                                        : f->heart_y > f->fy;
            const int gap = sy * 2 / 3 + 9;
            f->heart_y = (int16_t)(f->fy + (below ? gap + 18 : -gap) - rise);
            f->heart_alpha = (uint8_t)aq_min(255, aq_min(96 + age * 2, f->savor_ms));
        }
    }
    aq_update_plankton((int)dt_ms, shake, tap);
}

/* ==========================================================================
 * ROW RENDERERS: BACKDROPS, CORALS, KELP, PLANKTON, LILY PADS, EFFECTS
 * ========================================================================== */

static void aq_render_bg_row(uint16_t *row, int y, int lo, int hi, bool swap)
{
    if (s_aq.biome == AQ_BIOME_ABYSS) {
        /* Elliptical pool of moonlight opening into an indigo trench. Mirror
         * each half row and dither the squared radius, as in the koi pond. */
        const int dy = y + 12;
        const int dx = lo - JR_AQ_CX;
        int r2 = 3 * dx * dx + dy * dy;
        int step = 6 * dx + 3;
        const int parity = (y & 1) * 3;
        const int spread = 440 + 8*y; /* r² spacing grows with depth */
        const int flip = (parity * spread) ^ ((2 ^ parity) * spread);
        int dither = (((lo & 1) * 2) ^ parity) * spread;
        const uint16_t *palette = s_aq.koi_rad_lut[swap];
        for (int x = lo; x <= JR_AQ_CX; ++x) {
            const int index = (r2 + dither) >> 11;
            const uint16_t c = palette[aq_min(index, 95)];
            row[x] = row[2 * JR_AQ_CX - x] = c;
            r2 += step;
            step += 6;
            dither ^= flip;
        }
        if (y < 242) {
            const int phase = (int)((s_aq.now_ms / 47u) & 255u);
            for (int i = 0; i < 3; ++i) {
                const int center = 183 + 52*i + (y * (i - 2) >> 3)
                                 + (aq_sin(phase + i * 63) >> 11) + (s_aq.tilt_x >> 3);
                const int hw = 9 + 9*i + (y >> 4);
                const int gain = ((242 - y) << 5) / hw;
                const int last = aq_min(hi, center + hw);
                for (int x = aq_max(lo, center - hw); x <= last; ++x) {
                    const int a = (hw - aq_abs(x - center)) * gain >> 8;
                    /* Even the brightest moonlit pixel (3,29,21) plus
                     * three shafts of at most (1,4,3) fits RGB565. */
                    const int light = (7*a + 127) >> 8 << 11 |
                                      (36*a + 127) >> 8 << 5 |
                                      (30*a + 127) >> 8;
                    row[x] = swap ? aq_bswap(aq_bswap(row[x]) + light) : row[x] + light;
                }
            }
        }
        return;
    }

    if (s_aq.biome == AQ_BIOME_KOI) {
        /* Walk the two Bayer phases together, starting at odd x = 233.
         * Mirrored samples share both radius and parity. */
        const int dy = y - JR_AQ_CY;
        const int even_x = dy * dy + (y & 1) * 280 - 210;
        const int odd_x = even_x + 140;
        const uint16_t *palette = s_aq.koi_rad_lut[swap];
        uint16_t *centre = row + JR_AQ_CX;
        const int radius = hi - JR_AQ_CX;
        centre[0] = palette[aq_max(0, odd_x) >> 9];
        int d = 1;
        for (; d < radius; d += 2) {
            const uint16_t a = palette[aq_max(0, even_x + d * d) >> 9];
            const uint16_t b = palette[aq_max(0, odd_x + (d + 1) * (d + 1)) >> 9];
            centre[-d] = centre[d] = a;
            centre[-d - 1] = centre[d + 1] = b;
        }
        if (d == radius) centre[-d] = centre[d] = palette[aq_max(0, even_x + d * d) >> 9];
        /* Subtle sunlit dappled water caustics (3 soft slow pools) */
        const int t = (int)((s_aq.now_ms / 48u) & 255u);
        static const int16_t k_cx[3] = { 174, 294, 224 };
        static const int16_t k_cy[3] = { 178, 228, 296 };
        static const uint16_t light[AQ_DAPPLE_BANDS] = {32, 33, 65, 97, 129};
        for (int i = 0; i < 3; ++i) {
            const int cy = k_cy[i] + ((aq_cos(t + i * 87) * 14) >> 14);
            const int dy_abs = aq_abs(y - cy);
            if (dy_abs > AQ_DAPPLE_RADIUS) continue;
            const int cx = k_cx[i] + ((aq_sin(t + i * 73) * 16) >> 14);
            /* Even three overlapping lights only add (0,12,3) to water
             * bounded by (1,20,9). All three pools stay inside the bowl. */
            const int8_t *half = s_aq.dapple_half[dy_abs];
            int x = 0;
            for (int j = AQ_DAPPLE_BANDS - 1; j >= 0; --j) {
                const uint16_t add = light[j];
                for (; x <= half[j]; ++x) {
                    const uint16_t a = row[cx - x], b = row[cx + x];
                    row[cx - x] = swap ? aq_bswap(aq_bswap(a) + add) : a + add;
                    row[cx + x] = swap ? aq_bswap(aq_bswap(b) + add) : b + add;
                }
            }
        }
        return;
    }

    /* BIOME 0: TROPICAL REEF (circadian air dome + tilted meniscus + ocean gradient) */
    const uint16_t air = s_aq.row_air[aq_min(y, AQ_AIR_END_Y)];
    const uint16_t raw_air = swap ? aq_bswap(air) : air;
    const uint16_t raw_water = swap ? aq_bswap(s_aq.row_water[y]) : s_aq.row_water[y];

    if (y < s_aq.men_y_min - 1) {
        for (int x = lo; x <= hi; ++x) {
            row[x] = raw_air;
        }
    } else if (y > s_aq.men_y_max + 24) {
        const uint16_t wn = (y + 1 < JR_AQ_H) ? s_aq.row_water[y + 1] : s_aq.row_water[y];
        const uint16_t raw_next = swap ? aq_bswap(wn) : wn;
        if (raw_next == raw_water) {
            for (int x = lo; x <= hi; ++x) {
                row[x] = raw_water;
            }
        } else {
            for (int x = lo; x <= hi; ++x) {
                row[x] = ((x ^ y) & 1) ? raw_next : raw_water;
            }
        }
    } else {
        const uint16_t crest_raw = swap ? aq_bswap(s_aq.men_crest_col) : s_aq.men_crest_col;
        for (int x = lo; x <= hi; ++x) {
            const int my = (int)s_aq.men_y[x];
            if (y < my) {
                row[x] = raw_air;
            } else if (y <= my + 1) {
                row[x] = crest_raw;
            } else if (y <= my + 5) {
                const unsigned a = (unsigned)((6 - (y - my)) * 42);
                row[x] = aq_blend565(raw_water, s_aq.men_glow_col, a, swap);
            } else if (y <= my + 24) {
                /* Broken secondary reflections of the moving surface. */
                const int fold = (int)s_aq.men_y[aq_min(x + 23, hi)] - my;
                const int d = aq_abs(y - my - 10 - fold);
                row[x] = (fold > -2 && d <= 1)
                    ? aq_blend565(raw_water, s_aq.men_glow_col, d ? 29u : 67u, swap)
                    : raw_water;
            } else {
                row[x] = raw_water;
            }
        }
    }

    /* Nighttime twinkling stars in the air dome above meniscus */
    if (s_aq.is_night && y < s_aq.men_y_max) {
        const int tw_t = (int)((s_aq.now_ms / 32u) & 255u);
        for (int s = 0; s < 14; ++s) {
            const uint32_t h = aq_hash32((uint32_t)s * 6151u + 99u);
            const int sy = 26 + (int)(h % 56u);
            if (sy != y) {
                continue;
            }
            const int sx = 92 + (int)((h >> 8) % 282u);
            if (sx >= lo && sx <= hi && y < (int)s_aq.men_y[sx] - 3) {
                const unsigned a = (unsigned)(120 + ((aq_sin(tw_t + s * 53) * 100) >> 14));
                row[sx] = aq_add565(row[sx], 0xD7FFu, a, swap);
            }
        }
    }

    /* Diagonal volumetric caustic sun/moon shafts strictly below meniscus */
    if (y >= s_aq.men_y_min && y < 388) {
        const int depth_fade = aq_clamp(((390 - y) * 255) / 310, 0, 255);
        for (int i = 0; i < AQ_NUM_BEAMS; ++i) {
            const aq_beam_t *bm = &s_aq.beams[i];
            const int dy = y - 56;
            const int bx = (int)bm->x_top + ((dy * (int)bm->slope_q8) >> 8);
            const int hw = (int)bm->half_w + (dy >> 4);
            const int x0 = aq_max(lo, bx - hw);
            const int x1 = aq_min(hi, bx + hw);
            if (x0 > x1) {
                continue;
            }
            const int peak = ((int)bm->peak_a * depth_fade) >> 8;
            if (peak <= 1) {
                continue;
            }
            /* Rounded-up Q16 slope preserves floor(distance * peak / hw)
             * for hw <= 54. One divide per shaft, instead of per pixel. */
            const int gain_q16 = ((peak << 16) + hw - 1) / hw;
            if (y > s_aq.men_y_max + 24 && x0 == bx - hw && x1 == bx + hw) {
                /* Beneath the surface, both halves see the same dither
                 * unless an earlier shaft has already brightened one. */
                for (int d = 0; d < hw; ++d) {
                    const int core = aq_max(0, (hw >> 1) - 2*d);
                    const unsigned a = (unsigned)(((hw - d + core) * gain_q16) >> 16);
                    if (!a) {
                        break;
                    }
                    const uint16_t left = row[bx - d], right = row[bx + d];
                    const uint16_t lit = aq_add565(left, bm->col, a, swap);
                    row[bx - d] = lit;
                    row[bx + d] = left == right ? lit : aq_add565(right, bm->col, a, swap);
                }
                continue;
            }
            for (int x = x0; x <= x1; ++x) {
                if (y <= (int)s_aq.men_y[x] + 1) {
                    continue;
                }
                const int dist = aq_abs(x - bx);
                const int core = aq_max(0, (hw >> 1) - 2*dist);
                const unsigned a = (unsigned)(((hw - dist + core) * gain_q16) >> 16);
                if (a > 0u) {
                    row[x] = aq_add565(row[x], bm->col, a, swap);
                }
            }
        }
    }
}

static void aq_render_seabed_and_corals_row(uint16_t *row, int y, int lo, int hi, bool swap)
{
    if (s_aq.biome == AQ_BIOME_KOI) {
        return;
    }

    /* Layered back & foreground seabed curves */
    if (y >= s_aq.seabed_y_min) {
        const uint16_t b_raw = swap ? aq_bswap(s_aq.seabed_back_col)  : s_aq.seabed_back_col;
        const uint16_t f_raw = swap ? aq_bswap(s_aq.seabed_front_col) : s_aq.seabed_front_col;
        for (int x = lo; x <= hi; ++x) {
            const int yf = JR_AQ_H - s_aq.seabed_front_h[x];
            const int yb = JR_AQ_H - s_aq.seabed_back_h[x];
            if (y >= yf) {
                const int depth = y - yf;
                const int grain = (x * (y + 19) + 51*y) & 255;
                const int a = aq_max(0, 108 - depth * 6) + (grain < 5 ? 67 : grain >> 4);
                row[x] = aq_blend565(f_raw, s_aq.seabed_rim_col, (unsigned)a, swap);
            } else if (y >= yb) {
                /* A softened distant ridge and a near bank behind the coral. */
                const int bank = (yb + 2 * yf) / 3;
                row[x] = (y < bank) ? aq_blend565(row[x], s_aq.seabed_back_col, 116u, swap)
                                     : b_raw;
            }
        }
    }

    /* Even the tallest level-five staghorn ends at y=340 (including
     * the polyp glow, y=332). Avoid touching the two PSRAM lists above it. */
    if (y < 320) return;

    /* Procedural branching coral segments (bounding-box culled per row) */
    for (int i = 0; i < s_aq.coral_seg_count; ++i) {
        const aq_coral_seg_t *s = &s_aq.coral_segs[i];
        if (y < s->y_min || y > s->y_max) {
            continue;
        }
        const int dx = (int)s->x1 - (int)s->x0;
        const int dy = (int)s->y1 - (int)s->y0;
        const int len2 = dx * dx + dy * dy;
        const int rmax = (int)(s->r0 > s->r1 ? s->r0 : s->r1);
        const int x0 = aq_max(lo, aq_min(s->x0, s->x1) - rmax - 1);
        const int x1 = aq_min(hi, aq_max(s->x0, s->x1) + rmax + 1);
        /* A projection advances by dx each pixel. The rounded-up Q31
         * reciprocal preserves floor(256*dot/len2) for these short branches
         * (len2 < 2048). One divide per intersected row, not per sample. */
        const uint32_t inv = len2 ? ((1u << 31) + len2 - 1u) / len2 : 0;
        int dot = (x0 - s->x0) * dx + (y - s->y0) * dy;
        for (int x = x0; x <= x1; ++x, dot += dx) {
            const int t_q8 = dot <= 0 ? 0 : dot >= len2 ? 256
                           : (int)(((uint32_t)dot * inv) >> 23);
            /* Bow the forks outwards without moving either end of a branch. */
            const int bend = (dy && s->r1 <= 3) ? (t_q8 * (256 - t_q8) * 3 + 8192) >> 14 : 0;
            const int px = (int)s->x0 + ((dx * t_q8) >> 8) + (dx < 0 ? -bend : bend);
            const int py = (int)s->y0 + ((dy * t_q8) >> 8);
            const int rad = (int)s->r0 + ((((int)s->r1 - (int)s->r0) * t_q8) >> 8);
            const int ex = x - px;
            const int ey = y - py;
            const int d2 = ex * ex + ey * ey;
            const int rr = rad * rad;
            if (d2 <= rr + rad * 2) {
                /* Top-left lit coral shading */
                const int ridge = dy ? 0 : aq_abs(((x + (ey * ey >> 4)) & 7) - 4) * 21;
                const int hi_mix = aq_clamp(110 - ex * 18 - ey * 16 + (t_q8 >> 2) - ridge, 0, 255);
                const uint16_t col = aq_lerp565(s->col_base, s->col_hi, hi_mix);
                if (d2 <= rr) {
                    row[x] = swap ? aq_bswap(col) : col;
                } else {
                    const unsigned a = (unsigned)(((rr + rad * 2 - d2) * 220) / (rad * 2 + 1));
                    row[x] = aq_blend565(row[x], col, a, swap);
                }
            }
        }
    }

    /* Bioluminescent glowing coral polyp tips (brighter at night & Abyss!) */
    const int p_t = (int)((s_aq.now_ms / 20u) & 255u);
    const int boost = (s_aq.biome == AQ_BIOME_ABYSS || s_aq.is_night) ? 245 : 145;
    for (int i = 0; i < s_aq.polyp_count; ++i) {
        const aq_polyp_t *p = &s_aq.polyps[i];
        const int gr = (int)p->rad + 4;
        const int dy = y - (int)p->cy;
        if (aq_abs(dy) > gr) {
            continue;
        }
        const int x0 = aq_max(lo, (int)p->cx - gr);
        const int x1 = aq_min(hi, (int)p->cx + gr);
        const int pulse = 180 + ((aq_sin(p_t + (int)p->phase) * 70) >> 14);
        const int peak = (boost * pulse) >> 8;
        const int gr2 = gr * gr;
        const int cr2 = (int)p->rad * (int)p->rad;
        const uint16_t core = aq_lerp565(p->col, 0xFFFFu, 110);
        for (int x = x0; x <= x1; ++x) {
            const int dx = x - (int)p->cx;
            const int d2 = dx * dx + dy * dy;
            if (d2 < gr2) {
                if (d2 <= cr2) {
                    row[x] = aq_add565(row[x], core, (unsigned)peak, swap);
                } else {
                    const unsigned a = (unsigned)(((gr2 - d2) * peak) / (gr2 * 2));
                    row[x] = aq_add565(row[x], p->col, a, swap);
                }
            }
        }
    }
}

static void aq_render_kelp_row(uint16_t *row, int y, int lo, int hi, bool swap)
{
    if (s_aq.biome == AQ_BIOME_KOI) {
        return;
    }
    const bool abyss = (s_aq.biome == AQ_BIOME_ABYSS);
    for (int i = 0; i < AQ_NUM_KELP; ++i) {
        const aq_kelp_t *k = &s_aq.kelp[i];
        if (y < k->y_top || y > k->y_bot) {
            continue;
        }
        const int span = (int)k->y_bot - (int)k->y_top;
        if (span <= 0) {
            continue;
        }
        /* Interpolate knot s in [0..16] from bottom to top */
        const int pos_q8 = (((int)k->y_bot - y) * ((AQ_KELP_KNOTS - 1) << 8)) / span;
        const int s0 = aq_clamp(pos_q8 >> 8, 0, AQ_KELP_KNOTS - 2);
        const int frac = pos_q8 - (s0 << 8);
        const int cx = (int)k->kx[s0] + ((((int)k->kx[s0 + 1] - (int)k->kx[s0]) * frac) >> 8);
        const int hw = (int)k->hw[s0] + ((((int)k->hw[s0 + 1] - (int)k->hw[s0]) * frac) >> 8);
        /* Alternating blade tips follow the same swaying stem as the frond. */
        const int u = pos_q8 & 1023;
        const int side = ((pos_q8 >> 10) + i) & 1 ? 1 : -1;
        const int reach = aq_min(16, (4096 - pos_q8) >> 7);
        const int bulge = (u * (1024 - u) * reach) >> 19;
        const int leaf = cx + side * (((u * reach) >> 10) + bulge);
        const int width = (3*bulge + 2) >> 2;
        if (width) {
            const int end = aq_min(hi, leaf + width);
            for (int x = aq_max(lo, leaf - width); x <= end; ++x) {
                const uint16_t c = x == leaf - width ? k->col_hi
                                 : x <= leaf ? k->col_mid : k->col_dark;
                row[x] = aq_blend565(row[x], c, abyss ? 190u : 213u, swap);
            }
        }
        const int x0 = aq_max(lo, cx - hw - 1);
        const int x1 = aq_min(hi, cx + hw + 1);
        for (int x = x0; x <= x1; ++x) {
            const int dist = aq_abs(x - cx);
            if (dist > hw + 1) {
                continue;
            }
            const uint16_t col = (x <= cx - hw + 1) ? k->col_hi
                               : (x <= cx + (hw >> 2) ? k->col_mid : k->col_dark);
            unsigned a = (dist <= hw) ? (abyss ? 145u : 178u) : 72u;
            if (abyss && x == cx - hw) {
                row[x] = aq_add565(row[x], k->col_hi, 120u, swap);
            } else {
                row[x] = aq_blend565(row[x], col, a, swap);
            }
        }
    }

    /* Overlapping, half-buried basalt stones hide the cut ends of the stems. */
    if (y < 400) return;
    static const int16_t rock[][4] = {
        {143,417,29,14}, {172,422,19,10}, {208,431,33,15}, {249,428,28,14},
        {277,435,33,12}, {318,416,30,15}, {298,421,13,8}, {234,437,19,8}
    };
    for (unsigned i = 0; i < sizeof rock / sizeof rock[0]; ++i) {
        const int dy = y - rock[i][1], h = rock[i][3];
        if (aq_abs(dy) > h) continue;
        const int cx = rock[i][0], w = rock[i][2];
        const int span = (int)aq_isqrt((uint32_t)((h*h - dy*dy) * w*w / (h*h)));
        const int x1 = aq_min(hi, cx + span);
        for (int x = aq_max(lo, cx - span); x <= x1; ++x) {
            const int a = aq_clamp(-dy*5 - (x - cx), 0, 100);
            const uint16_t c = aq_lerp565(abyss ? 0x0843u : 0x00A4u, s_aq.seabed_rim_col, a);
            row[x] = swap ? aq_bswap(c) : c;
        }
    }
}

/* Each glow fits within seven rows of its centre. The band lists are
 * immutable, so a strip can start anywhere, in either order. */
static void aq_render_plankton_row(uint16_t *row, int y, int lo, int hi, bool swap)
{
    static const uint16_t falloff[8] = {0, 0, 0, 455, 256, 164, 114, 84};
    static const uint8_t focus[8] = {0, 0, 0, 11, 8, 6, 4, 3};
    const aq_plankton_t *p = &s_aq.plankton;
    const bool petals = s_aq.biome == AQ_BIOME_KOI;
    /* Clip radius 213 keeps y in [20,446], including both adjacent bins. */
    for (int band = (y - 7) >> 3; band <= (y + 7) >> 3; ++band) {
        for (int n = p->bands[band]; n; ) {
            const aq_spore_t *m = &p->dots[n - 1];
            n = m->next;
            const int r = m->radius, dy = y * 4 - m->y4;
            if (aq_abs(dy) >= 4 * r) continue;
            const int x0 = aq_max(lo, (m->x4 >> 2) - r);
            const int x1 = aq_min(hi, (m->x4 >> 2) + r);
            const int tilt = (dy * m->lean) >> 4;
            for (int x = x0; x <= x1; ++x) {
                const int dx = x * 4 - m->x4;
                const int d2 = dx * dx + dy * dy;
                const int glow = 255 - ((d2 * falloff[r]) >> 8);
                if (glow <= 0) continue;
                const int a = (glow * glow * m->alpha) >> (petals ? 19 : 18);
                uint16_t colour = aq_add565(row[x], m->halo, (unsigned)a, swap);
                const int lens = petals ? ((dx + tilt) * (dx + tilt) + (dy * dy >> 2)) : d2;
                const int light = 315 - lens * focus[r];
                if (light > 0) {
                    const unsigned amount = (unsigned)(aq_min(256, light) * m->alpha) >> 8;
                    const uint16_t ink = petals && dy > 1 ? m->halo : m->core;
                    colour = aq_blend565(colour, ink, amount, swap);
                }
                row[x] = colour;
            }
        }
    }
}

static void aq_render_wakes_row(uint16_t *row, int y, int lo, int hi, bool swap)
{
    if (s_aq.biome != AQ_BIOME_KOI) {
        return;
    }
    const uint16_t wcol = aq_rgb565(132, 224, 198);
    for (int i = 0; i < AQ_MAX_WAKES; ++i) {
        const aq_wake_t *wk = &s_aq.wakes[i];
        if (!wk->active || wk->alpha == 0u) {
            continue;
        }
        const int r = (int)wk->r_px;
        const int dy = y - (int)wk->cy;
        const int ady = aq_abs(dy);
        if (ady > r + 2) {
            continue;
        }
        const int r_out = r + 1;
        const int r_in = r > 2 ? r - 2 : 0;
        const int x0 = aq_max(lo, (int)wk->cx - r_out);
        const int x1 = aq_min(hi, (int)wk->cx + r_out);
        const int r_out2 = r_out * r_out;
        const int r_in2 = r_in * r_in;
        const int dy2 = dy * dy;
        for (int x = x0; x <= x1; ++x) {
            const int dx = x - (int)wk->cx;
            const int d2 = dx * dx + dy2;
            if (d2 <= r_out2 && d2 >= r_in2) {
                row[x] = aq_add565(row[x], wcol, wk->alpha, swap);
            }
        }
    }
}

/* ==========================================================================
 * 8 PROCEDURAL FISH SPECIES RENDERERS (LOCAL Q4 SPACE, ANTI-ALIASED)
 * ========================================================================== */

/* Small details are defined in sixteenths of a body pixel. A dark socket,
 * warm iris and one bright catchlight still read on a juvenile. */
static inline uint16_t aq_eye(uint16_t skin, int dx, int dy, uint16_t iris)
{
    const int d = dx * dx + dy * dy;
    if (d > 40 * 40) return skin;
    if (d > 33 * 33) return aq_lerp565(skin, 0x0843, (1600 - d) >> 1);
    if (d > 28 * 28) return 0x0843;
    if (d > 21 * 21) return iris;
    return (dx - 7) * (dx - 7) + (dy + 9) * (dy + 9) < 12 * 12 ? 0xffff : 0x0002;
}

/* A swept, hinged pectoral fin. Origin at the gill, tip trails the pulse.
 * The moving rays use the same local coordinates as the fin outline. */
static inline uint16_t aq_flipper(uint16_t skin, int x, int y, int pulse,
                                   uint16_t tip, uint16_t base)
{
    if (x < -132 || x > 14 || y < -46 || y > 112) return skin;
    const int v = y + ((x * (120 + pulse / 2)) >> 8);
    const int u = x + 56;
    const int d = u*u + 3*v*v;
    if (d >= 4400) return skin;
    const unsigned ray = (unsigned)(v + (x >> 2) + 128) & 31u;
    const uint16_t fin = aq_lerp565(base, tip, 40 - x + (ray < 8 ? 75 : 0));
    return aq_lerp565(skin, v < -24 ? tip : fin, aq_min(218, (4400 - d) >> 2));
}

/* Dispatch once per intersected row. Keep the starting position and
 * stride in Q8 so even the smallest fish retains fractional motion.
 * Only the pitched species need a per-pixel vertical coordinate. */
typedef struct {
    uint16_t *row;
    int first, last, start, step, y;
    bool swap, abyss;
} aq_span_t;

static inline void aq_put(const aq_span_t *s, int x, uint16_t col,
                          unsigned alpha, bool additive, bool edge_rim)
{
    if (alpha == 0u) return;
    if (additive) {
        s->row[x] = aq_add565(s->row[x], col, alpha, s->swap);
    } else {
        if (s->abyss && edge_rim) col = aq_lerp565(col, 0x07ff, 110);
        s->row[x] = aq_blend565(s->row[x], col, alpha, s->swap);
    }
}

static void aq_clown_row(const aq_span_t *s, const aq_fish_sim_t *f)
{
    const int wag = f->wag_q8;
    const int pulse = f->pulse_q8_val;
    const bool elder = f->stage == 3u;
    const uint16_t aura_col = s->abyss ? 0x07ff : 0xffe8;
    for (int x = s->first, u = s->start; x <= s->last; ++x, u += s->step) {
        const int lx = u >> 4;
        const int ly = s->y - ((lx * f->pitch_q8) >> 10);
        uint16_t col = 0u;
        unsigned alpha = 0u;
        bool additive = false, edge_rim = false;
        /* Articulated tail bend for rear half (lx < 0) */
        const int bend = (lx < 0) ? ((((-lx) * (-lx)) >> 9) * wag) >> 8 : 0;
        const int by = ly + bend;

        /* Deep cheek, tuck in the belly behind the last saddle. */
        const int flank = by + ((by * aq_max(0, 35 - lx)) >> 10);
        const int bdist = (lx * lx) / 265 + (flank * flank) / 110;
        /* Fan caudal tail: lx in [-420..-210] */
        bool in_tail = false;
        int tail_alpha = 0;
        if (lx <= -192 && lx >= -420) {
            const int tw = 48 + ((-lx - 192) * 115) / 228;
            const int ady = aq_abs(by);
            const int end_curve = -414 + ((ady * ady) >> 8);
            if (ady <= tw && lx >= end_curve) {
                in_tail = true;
                tail_alpha = (ady > tw - 16 || lx < end_curve + 16) ? 170 : 245;
            }
        }
        /* Rounded dorsal & ventral fins */
        const bool in_dorsal = (lx >= -160 && lx <= 100 && by <= -118 &&
                                ((lx + 24) * (lx + 24)) / 180 + ((by + 132) * (by + 132)) / 36 <= 115);
        const bool in_ventral = (lx >= -130 && lx <= 60 && by >= 118 &&
                                 ((lx + 30) * (lx + 30)) / 140 + ((by - 126) * (by - 126)) / 30 <= 96);

        if (bdist <= 278) {
            alpha = (bdist <= 240) ? 255u : (unsigned)(((278 - bdist) * 255) / 38);
            edge_rim = (bdist > 215);
            const int shade = 185 - (by >> 1) - (bdist >> 2);
            const int curve = (by * by) >> 9;
            const int b1 = aq_abs(lx - 106 - curve) - 24;
            const int b2 = aq_abs(lx + 36 + curve - (by >> 3)) - (34 - (aq_abs(by) >> 4));
            const int b3 = aq_abs(lx + 198 - (by >> 2)) - 18;
            const int band = aq_min(b1, aq_min(b2, b3));
            if (band < 0) col = aq_lerp565(0x757a, 0xffff, shade + 60);
            else if (band < 18) col = 0x18c5;
            else col = aq_lerp565(0xb8c1, 0xff22, shade);
            if (bdist > 226) col = aq_lerp565(col, 0x3904, (bdist - 226) * 4);
            else if (by < -68 && by > -101 && lx > 130) col = 0xff55;
            col = aq_flipper(col, lx - 73, by - 17, pulse, 0xff11, 0x9a02);
            col = aq_eye(col, lx - 183, by + 30, 0xff35);
            if (lx > 211 && aq_abs(by - 29 - ((lx - 240) >> 2)) < 8) col = 0x5983;
        } else if (in_tail || in_dorsal || in_ventral) {
            alpha = in_tail ? (unsigned)tail_alpha : 230u;
            /* Black-tipped bright orange fins */
            const bool tip = (in_tail && lx < -378 + ((by * by) >> 8)) ||
                             (in_dorsal && by < -172) || (in_ventral && by > 158);
            const int ray = in_tail ? by + ((by * (lx + 360)) >> 8) : lx;
            col = tip ? 0x10a2 : (ray & 32) ? 0xfd02 : 0xfbc0;
            edge_rim = tip;
        } else if (elder && bdist <= 345) {
            additive = true;
            col = aura_col;
            alpha = (unsigned)((((345 - bdist) * (int)f->elder_glow) / 67) >> 1);
        }
        aq_put(s, x, col, alpha, additive, edge_rim);
    }
}

static void aq_tang_row(const aq_span_t *s, const aq_fish_sim_t *f)
{
    const int wag = f->wag_q8;
    const int pulse = f->pulse_q8_val;
    const bool elder = f->stage == 3u;
    const uint16_t aura_col = s->abyss ? 0x07ff : 0xffe8;
    for (int x = s->first, u = s->start; x <= s->last; ++x, u += s->step) {
        const int lx = u >> 4;
        const int ly = s->y - ((lx * f->pitch_q8) >> 10);
        uint16_t col = 0u;
        unsigned alpha = 0u;
        bool additive = false, edge_rim = false;
        /* Surgeonfish. The tail peduncle narrows behind a deep breast.
         * The dark palette continues unbroken into the caudal edging. */
        const int by = ly + (lx < 0 ? (((lx * lx) >> 9) * wag) >> 8 : 0);
        const int flank = by + ((by * aq_max(0, 40 - lx)) >> 10);
        const int bdist = (lx * lx) / 316 + (flank * flank) / 140;
        const int a = aq_abs(by);
        const int tail = aq_min(36 + ((-lx - 220) * 5 >> 3) - a,
                                lx + 372 + ((a * 5) >> 3) - ((a * a) >> 10));
        const int dorsal = by + 236 - (((lx + 47) * (lx + 47)) >> 9);
        if (bdist < 278) {
            alpha = (unsigned)aq_min(255, (278 - bdist) * 7);
            edge_rim = bdist > 230;
            col = by < -65 ? aq_lerp565(0x015b, 0x2eff, aq_min(255, (-by - 65) * 2))
                           : aq_lerp565(0x0137, 0x2fdf, aq_min(255, by + 65));
            const int stripe = by + 70 - ((lx * lx) >> 10);
            const int socket = (lx + 12) * (lx + 12) + 3 * (by + 24) * (by + 24);
            if ((lx < 199 && stripe > -58 && stripe < 45 + ((199 - lx) >> 3)
                 && socket > 6100) || (lx < -126 && a < 51)) col = 0x0846;
            if (lx < -216 && a < 16 + ((-lx - 216) >> 2)) col = 0xff83;
            if (by < -100 && bdist > 213) col = 0x6fff;
            col = aq_flipper(col, lx - 82, by - 23, pulse, 0xffe0, 0x03fc);
            col = aq_eye(col, lx - 202, by + 37, 0xf7fe);
            if (lx > 254 && aq_abs(by - 23 - ((lx - 252) >> 2)) < 7) col = 0x08ac;
        } else if (lx < -215 && tail > 0) {
            alpha = (unsigned)aq_min(255, tail * 17);
            const int rays = (a + ((a * (lx + 390)) >> 8)) & 31;
            col = tail < 23 ? 0x0868 : aq_lerp565(0xfce0, 0xffec,
                    aq_min(255, 85 + ((-lx - 223) >> 1) + (rays < 9 ? 58 : 0)));
            edge_rim = tail < 18;
        } else if (by < -53 && dorsal > 0 && lx > -250 + ((by + 170) >> 1) && lx < 222) {
            alpha = (unsigned)aq_min(235, dorsal * 14);
            col = dorsal < 18 ? 0x369f : ((lx - by / 2) & 32) ? 0x0110 : 0x01b7;
        } else if (elder && bdist <= 345) {
            additive = true;
            col = aura_col;
            alpha = (unsigned)((((345 - bdist) * (int)f->elder_glow) / 67) >> 1);
        }
        aq_put(s, x, col, alpha, additive, edge_rim);
    }
}

static void aq_tetra_row(const aq_span_t *s, const aq_fish_sim_t *f)
{
    const int wag = f->wag_q8;
    const bool elder = f->stage == 3u;
    for (int x = s->first, u = s->start; x <= s->last; ++x, u += s->step) {
        const int lx = u >> 4;
        const int ly = s->y - ((lx * f->pitch_q8) >> 10);
        uint16_t col = 0u;
        unsigned alpha = 0u;
        bool additive = false, edge_rim = false;
        /* A curved neon stripe, chrome belly and translucent split tail. */
        const int by = ly + (lx < 0 ? (((lx * lx) >> 9) * wag) >> 8 : 0);
        const int bdist = (lx * lx) / 260 + (by * by) / 36;
        const int a = aq_abs(by);
        const int tail = aq_min(24 + ((-lx - 210) * 9 >> 4) - a,
                                lx + 294 + ((a * 7) >> 3));
        const int fin = aq_min(144 - a, 75 - aq_abs(lx + (a >> 1) + (by > 0 ? 42 : 0)));
        if (bdist < 278) {
            alpha = (unsigned)aq_min(255, (278 - bdist) * 6);
            edge_rim = bdist > 228;
            const int line = by + 23 - ((lx * lx) >> 11);
            if (line < -27) {
                col = aq_lerp565(0x00cc, 0x55fa, aq_min(255, (-line - 26) * 5));
            } else if (line < 17 && lx > -217) {
                col = line < -14 ? 0x043f : line < 2 ? 0x07ff : 0xafff;
            } else if (lx < 16 + (by >> 1)) {
                col = aq_lerp565(0x9807, 0xff08, aq_clamp(65 + by, 0, 227));
            } else {
                col = aq_lerp565(0xffff, 0x5579, aq_min(255, 2 * a));
            }
            col = aq_eye(col, (lx - 175) * 5 / 4, (by + 16) * 5 / 4, 0xafff);
        } else if (lx < -204 && tail > 0) {
            alpha = (unsigned)aq_min(202, tail * 10);
            col = tail < 17 ? 0xafff : ((a + (lx >> 2)) & 32) ? 0xfaad : 0xfd76;
        } else if (a > 49 && fin > 0) {
            alpha = (unsigned)aq_min(167, fin * 8);
            col = ((lx + (a >> 1)) & 32) ? 0xbdff : 0x4cdd;
        } else if (elder && bdist <= 360) {
            additive = true;
            col = 0x07ff;
            alpha = (unsigned)((((360 - bdist) * (int)f->elder_glow) / 82) >> 1);
        }
        aq_put(s, x, col, alpha, additive, edge_rim);
    }
}

static void aq_koi_row(const aq_span_t *s, const aq_fish_sim_t *f)
{
    const int pulse = f->pulse_q8_val;
    const int seed = f->seed;
    const bool elder = f->stage == 3u;
    for (int x = s->first, u = s->start; x <= s->last; ++x, u += s->step) {
        const int lx = u >> 4;
        const int ly = s->y - ((lx * f->pitch_q8) >> 10);
        uint16_t col = 0u;
        unsigned alpha = 0u;
        bool additive = false, edge_rim = false;
        /* Butterfly koi viewed from above. A travelling wave starts at
         * the shoulder and reaches the two ribbons at different phases. */
        const int wave = aq_sin((int)(f->tail_q8 >> 8) - ((lx + 360) >> 3));
        const int by = ly + ((wave * aq_max(0, 180 - lx)) >> 16);
        const int a = aq_abs(by);
        const int half_h = lx < 0 ? 128 + ((lx * 77) >> 8)
                         : 138 - (((lx - 74) * (lx - 74)) >> 9);
        const int edge = aq_min(half_h - a, 316 - lx - ((a * a) >> 7));
        const int spread = a - 107 + ((lx - 134) * (139 + pulse / 4) >> 8);
        const int fin = 14300 - (lx - 70) * (lx - 70) - 3 * spread * spread;
        if (lx >= -310 && edge > 0) {
            alpha = (unsigned)aq_min(255, edge * 16);
            edge_rim = edge < 19;
            const int shine = aq_clamp(253 - 2 * aq_abs(by + 17), 32, 250);
            col = aq_lerp565(0x8c98, 0xfffe, aq_min(255, shine + 52));
            /* Seed controls the saddles and the position of a sumi mark. */
            const int dx = lx - 74 - (int)(seed & 31u);
            const int dy = by + ((int)((seed >> 5) & 7u) - 4) * 11;
            const int ink = lx + (int)((seed >> 8) & 31u);
            const int dab = (lx + 122) * (lx + 122) + (by - 24) * (by - 24);
            if ((lx - 223) * (lx - 223) + by * by < 3000 ||
                dx * dx + dy * dy < 6500 || (dx + 49) * (dx + 49) + (dy + 48) * (dy + 48) < 3700) {
                col = aq_lerp565(0xa023, 0xfba1, shine);
            } else if (dab < 8150 || (lx + 179) * (lx + 179) + 2 * (by + 12) * (by + 12) < 4380) {
                col = aq_lerp565(0xe940, 0xff27, shine);
            }
            if (ink * ink + (by + 31) * (by + 31) < 1160) col = 0x1926;
            if (lx < 149 && ((lx + ((by & 32) >> 1)) & 31) < 10 && (a & 31) < 15)
                col = aq_lerp565(col, 0xffff, 68);
            if (lx < 87 && lx > -220 && aq_abs(by + 8) < 9) col = aq_lerp565(col, 0xfff6, 88);
            col = aq_eye(col, (lx - 242) * 3 / 2, (a - 64) * 3 / 2, 0xfe23);
        } else if (lx < -274 && lx >= -524) {
            const int reach = -lx - 274;
            const int plume = a - ((reach * (96 + (by < 0 ? pulse : -pulse) / 6)) >> 8);
            const int ribbon = 36 + ((reach * (248 - reach)) >> 9) - aq_abs(plume);
            const int fan = aq_min(ribbon, 240 - reach - ((plume * plume) >> 5));
            if (fan > 0) {
                alpha = (unsigned)aq_min(217, fan * 12);
                col = aq_lerp565(0xfba4, 0xfffe, aq_min(255, 72 + reach + ((plume & 16) ? 50 : 0)));
            }
        } else if (fin > 0 && a >= 80) {
            alpha = (unsigned)aq_min(204, fin >> 3);
            col = aq_lerp565(0xfcc5, 0xffff, aq_min(255, a + ((spread & 16) ? 55 : 0)));
        } else if (elder && lx >= -274 && edge > -44) {
            additive = true;
            col = 0xffe8;
            alpha = (unsigned)(((edge + 44) * (int)f->elder_glow) / 88);
        }
        aq_put(s, x, col, alpha, additive, edge_rim);
    }
}

static void aq_mandarin_row(const aq_span_t *s, const aq_fish_sim_t *f)
{
    const int wag = f->wag_q8;
    const int pulse = f->pulse_q8_val;
    const int seed = f->seed;
    const bool elder = f->stage == 3u;
    for (int x = s->first, u = s->start; x <= s->last; ++x, u += s->step) {
        const int lx = u >> 4;
        const int ly = s->y - ((lx * f->pitch_q8) >> 10);
        uint16_t col = 0u;
        unsigned alpha = 0u;
        bool additive = false, edge_rim = false;
        /* Mandarin dragonet. Turquoise contour bands wind around two
         * orange islands. A separate dorsal sail carries a false eye. */
        const int by = ly + (lx < 0 ? (((lx * lx) >> 9) * wag) >> 8 : 0);
        const int flank = by + ((by * aq_max(0, 96 - lx)) >> 9);
        const int bdist = (lx * lx) / 270 + (flank * flank) / 86;
        const int a = aq_abs(by);
        const int fan = aq_min(38 + ((-lx - 205) * 3 >> 2) - a, lx + 410 - ((a * a) >> 8));
        const int sail = aq_min(266 + by - (((lx + 25) * (lx + 25)) >> 8),
                                154 - aq_abs(lx - (by >> 2)));
        const int vent = 196 - by - (((lx + 35) * (lx + 35)) >> 7);
        if (bdist < 278) {
            alpha = (unsigned)aq_min(255, (278 - bdist) * 7);
            edge_rim = bdist > 222;
            const int xw = lx + ((aq_sin((by >> 1) + (seed & 31u)) * 45) >> 14);
            const int ring = (xw + 89) * (xw + 89) + 2 * (by + 14) * (by + 14);
            const int vein = (xw + 101) & 127;
            col = aq_lerp565(0x0191, 0x51fb, aq_min(255, 80 + a));
            if (ring < 1860 || (ring > 6300 && vein < 46)) col = by < 42 ? 0xfc82 : 0xf9c2;
            if ((ring > 3120 && ring < 5480) || (ring > 7200 && vein > 60 && vein < 92))
                col = 0x07fc;
            if (bdist > 217 && by < 0) col = 0x3ff6;
            col = aq_flipper(col, lx - 93, by - 23, pulse, 0xff23, 0x91b6);
            col = aq_eye(col, lx - 181, by + 42, 0xff04);
        } else if (lx < -195 && fan > 0) {
            alpha = (unsigned)aq_min(234, fan * 16);
            const int ray = (a + ((a * (lx + 349)) >> 7)) & 63;
            col = fan < 18 ? 0x07fd : ray < 18 ? 0xfe04 : ray < 39 ? 0x92df : 0x01b5;
        } else if (by < -55 && sail > 0) {
            alpha = (unsigned)aq_min(242, sail * 14);
            const int spot = (lx + 48) * (lx + 48) + (by + 198) * (by + 198);
            col = spot < 752 ? 0x08a8 : spot < 1940 ? 0xffc4 : sail < 20 ? 0x07fc :
                  ((lx - (by >> 1)) & 32) ? 0x523b : 0x0333;
        } else if (by > 65 && vent > 0) {
            alpha = (unsigned)aq_min(195, vent * 10);
            col = vent < 22 ? 0xfbe4 : 0x557e;
        } else if (elder && bdist <= 345) {
            additive = true;
            col = 0x07f8;
            alpha = (unsigned)((((345 - bdist) * (int)f->elder_glow) / 67) >> 1);
        }
        aq_put(s, x, col, alpha, additive, edge_rim);
    }
}

static void aq_jelly_row(const aq_span_t *s, const aq_fish_sim_t *f)
{
    const int pulse = f->pulse_q8_val;
    const int seed = f->seed;
    const int ly = s->y;
    const int j_rx = 258 + ((pulse * 29) >> 7);
    const int j_ry = 210 - ((pulse * 27) >> 7);
    const uint32_t j_inv_rx2 = (uint32_t)((1u << 24) / (uint32_t)(j_rx * j_rx));
    const uint32_t j_inv_ry2 = (uint32_t)((1u << 24) / (uint32_t)(j_ry * j_ry));
    /* A bell stroke travels down five separate filaments. The jelly never
     * pitches, so solve the wave once for this scanline, even on the tips. */
    int j_drift = 0;
    int16_t j_thread[5] = {0};
    {
        const int reach = ly + 95;
        if (reach < -j_ry - 38 || reach > 690) return;
        if (reach >= 0) {
            const int phase = (int)(f->pulse_q8 >> 8) - (reach >> 2);
            j_drift = ((aq_sin(phase) * reach) >> 17) - (reach >> 4);
            for (int i = 0; i < 5; ++i) {
                j_thread[i] = (int16_t)((i - 2) * 88 + j_drift +
                    ((aq_sin(phase + i * 43 - (reach >> 2)) * 16) >> 14));
            }
        }
    }
    for (int x = s->first, u = s->start; x <= s->last; ++x, u += s->step) {
        const int lx = u >> 4;
        uint16_t col = 0u;
        unsigned alpha = 0u;
        bool additive = false, edge_rim = false;
        /* Moon jelly. A pearl arc, translucent radial canals and a
         * scalloped underside share the same contracting ellipsoid. */
        const bool rose = (seed & 1u) == 0u;
        const int ax = aq_abs(lx);
        if (ly <= 4 && ax < j_rx + 48) {
            const int by = ly + 70;
            const int nx = (int)(((uint32_t)(lx * lx) * j_inv_rx2) >> 16);
            const int norm = nx + (int)(((uint32_t)(by * by) * j_inv_ry2) >> 16);
            const int lip = -30 - (nx >> 3) + ((aq_cos(3 * lx) * 10) >> 14) - ly;
            const int edge = aq_min((256 - norm) >> 1, lip);
            if (edge > -12) {
                const uint16_t silk = rose ? 0xF47Fu : 0x4FDFu;
                const uint16_t heart = rose ? 0x92BCu : 0x53BFu;
                const int arc = aq_abs(norm - 218);
                const int canal = aq_abs(ax + ((by * by) >> 9) - 119);
                const int bud = ax - 53, base = by + 18;
                const int petal = aq_abs(((bud * bud + base * base) >> 5) - 50);
                const int light = aq_max(0, 186 - 2 * arc) + aq_max(0, 98 - 4 * canal)
                                  + aq_max(0, 144 - 3 * petal);
                const int glint = 198 - (((lx + 91) * (lx + 91) +
                    2 * (by + j_ry - 54) * (by + j_ry - 54)) >> 4);
                col = aq_lerp565(heart, silk, light - (by >> 1));
                col = aq_lerp565(col, 0xF7FFu, aq_max(glint,
                    aq_max(241 - 7 * arc, 228 - 10 * aq_abs(lip - 8))));
                const int opacity = aq_min(249, 143 + (light >> 1) + aq_max(0, 92 - 4 * lip));
                alpha = (unsigned)aq_min(opacity, (edge + 12) * 11);
            } else if (edge > -48) {
                additive = true;
                col = rose ? 0xD2FFu : 0x46FFu;
                alpha = (unsigned)(((48 + edge) * (65 + f->elder_glow)) >> 6);
            }
        }
        if (ly >= -95 && alpha < 90u) {
            static const int16_t ends[5] = {383, 525, 592, 468, 340};
            const int i = aq_clamp((lx - j_drift + 220) / 88, 0, 4);
            const int d = aq_abs(lx - j_thread[i]);
            const int fade = aq_clamp((ends[i] - ly) * 3, 0, 235);
            const int width = (i == 2 ? 21 : 15) - ((ly + 95) >> 6);
            const int core = aq_min(fade, (width + 12 - d) * 10);
            if (core > (int)alpha) {
                additive = false;
                alpha = (unsigned)core;
                col = aq_lerp565((i & 1) ? 0xF49Fu : 0x47DFu, 0xF7FFu,
                                 (width - d) * 9);
            } else if (alpha == 0u && d < 39 && fade) {
                additive = true;
                col = rose ? 0xD2FFu : 0x46FFu;
                alpha = (unsigned)(((39 - d) * fade) >> 7);
            }
        }
        aq_put(s, x, col, alpha, additive, edge_rim);
    }
}

static void aq_manta_row(const aq_span_t *s, const aq_fish_sim_t *f)
{
    const int pulse = f->pulse_q8_val;
    const bool elder = f->stage == 3u;
    for (int x = s->first, u = s->start; x <= s->last; ++x, u += s->step) {
        const int lx = u >> 4;
        const int ly = s->y - ((lx * f->pitch_q8) >> 10);
        uint16_t col = 0u;
        unsigned alpha = 0u;
        bool additive = false, edge_rim = false;
        /* Top view. The shoulders hold steady while the thin wingtips
         * bank, foreshorten and sweep aft on a delayed beat. */
        const int v = aq_abs(ly) + ((ly * pulse) >> 11);
        if (v > 440) continue;
        const int bend = ((v * v) >> 8);
        const int mx = lx + ((bend * pulse) >> 10);
        const int front = 200 - ((bend * 5) >> 3);
        const int back = -236 + ((v * 27) >> 4) - bend;
        const int lead = front - mx;
        int edge = aq_min(lead, mx - back);
        /* Rolled cephalic lobes either side of the mouth. */
        const int horn = mx - 176;
        if (horn >= 0 && horn <= 136) {
            const int axis = 63 - ((horn * (191 - horn)) >> 8);
            edge = aq_max(edge, aq_min(125 - horn,
                29 - (horn >> 3) - aq_abs(v - axis)));
        }
        if (edge > -15 && v < 401) {
            alpha = (unsigned)aq_min(255, (edge + 15) * 9);
            /* Ink-blue mantle, strong leading edge, two white shoulder
             * blazes that follow the arc rather than crossing the wings. */
            const int saddle = aq_abs(lead - 87 - (v >> 2));
            const int blaze = aq_min(31 - saddle, aq_min(v - 47, 205 - v));
            col = aq_lerp565(0x18CFu, 0x3479u,
                242 - (v >> 1) - aq_abs(lead - 95) + (pulse >> 2));
            col = aq_lerp565(col, 0x4FDFu, aq_max(244 - 4 * aq_abs(lead), 2 * v - 519));
            col = aq_lerp565(col, 0xEFFFu, (blaze + 11) * 7);
            if (horn >= 0) {
                col = aq_lerp565(col, 0x9FFFu, horn * 2);
            } else if (mx > 96 && v < 123) {
                const int d = (mx - 151) * (mx - 151) + (v - 76) * (v - 76);
                if (d < 25 * 25) col = d < 13 * 13 ? 0x0843u : 0x9FFFu;
            } else if (mx < 0 && v < 115) {
                col = aq_lerp565(col, 0x76DFu, 105 - 3 * v);
            }
            edge_rim = edge < 17;
        } else if (lx < -192 && lx > -572) {
            const int t = -lx - 192;
            const int off = (aq_sin((f->pulse_q8 >> 8) - (t >> 2)) * t) >> 16;
            const int hair = 31 - (t >> 5) - aq_abs(ly - off);
            alpha = (unsigned)aq_clamp(aq_min(hair * 10, (380 - t) * 5), 0, 238);
            col = aq_lerp565(0x3399u, 0x67DFu, t >> 1);
        } else if (elder && edge > -53) {
            additive = true;
            col = 0x2E9Fu;
            alpha = (unsigned)(((edge + 53) * f->elder_glow) >> 7);
        }
        aq_put(s, x, col, alpha, additive, edge_rim);
    }
}

static void aq_seahorse_row(const aq_span_t *s, const aq_fish_sim_t *f)
{
    const int wag = f->wag_q8;
    const int pulse = f->pulse_q8_val;
    const bool elder = f->stage == 3u;
    const int ly = s->y;
    /* Seahorse. A swept neck, plated barrel and tapered stem meet
     * the curl at its tangent, keeping the tail attached as it sways. */
    const int ty = ly - 222;
    const int drift = ((wag * aq_max(0, ly - 98)) >> 9);
    const int neck = aq_clamp(ly, -167, 205);
    const int sx = -51 + ((aq_cos(((neck + 8) * 5) >> 3) * 49) >> 14)
                 + aq_max(0, -ly - 167);
    const int sw = 32 + aq_max(0, 64 - (((ly + 15) * (ly + 15)) >> 8))
                 + aq_max(0, (-ly - 69) >> 2);

    for (int x = s->first, u = s->start; x <= s->last; ++x, u += s->step) {
        const int lx = u >> 4;
        uint16_t col = 0u;
        unsigned alpha = 0u;
        bool additive = false, edge_rim = false;
        const int tx = lx - drift;
        const int side = tx - sx;
        int edge = aq_min(aq_min(ly + 230, -ty), sw - aq_abs(side));
        if (ly >= -141 && ly < 69 && side < 0) {
            const int spine = ((ly + 153) & 63);
            edge += aq_max(0, 20 - aq_abs(spine - 16) * 2);
        }
        if (ty >= -116) {
            /* Two offset half-circles turn inward into a smaller hook. */
            const int a = (ty > 0) ? tx : tx - 25;
            const int r = (ty > 0) ? 100 : 75;
            const int outer = (ty > 0 ? 26 : 20) - (aq_abs(a*a + ty*ty - r*r) >> 7);
            edge = aq_max(edge, outer);
            if (ty >= 0) {
                const int b = tx + 12;
                edge = aq_max(edge, 16 - (aq_abs(b*b + ty*ty - 38*38) >> 6));
            }
        }
        const int hx = lx - 9, hy = ly + 219;
        const int head = (9700 - hx*hx - ((hy * hy * 5) >> 2)) >> 7;
        if (ly < -114) {
            edge = aq_max(edge, head);
            if (lx > 46) {
                const int tube = 23 + aq_max(0, (lx - 171) >> 1);
                edge = aq_max(edge, aq_min(203 - lx,
                    tube - aq_abs(ly + 220 - (lx >> 2))));
            } else if (ly < -220) {
                const int crest = aq_abs(lx - ((ly + 216) >> 1));
                edge = aq_max(edge, aq_min(ly + 354, 32 + ((ly + 257) >> 2) - crest));
                edge = aq_max(edge, aq_min(ly + 315, 19 - aq_abs(lx - ly - 196)));
            }
        }
        if (edge > -12) {
            alpha = (unsigned)aq_min(253, (edge + 12) * 11);
            const int ridge = (ly + (side >> 2) + 512) & 63;
            const int sun = (ly < -141) ? 145 - hy : 156 + side;
            col = aq_lerp565(0xE9C6u, 0xFF6Du, (ty >= -76) ? 157 + edge : sun);
            if (ly > -138 && ly < 145) {
                col = aq_lerp565(col, 0xF382u, 115 - 6 * aq_abs(ridge - 34));
                col = aq_lerp565(col, 0xFFF6u, 170 - 7 * aq_abs(ridge - 14));
            }
            col = aq_lerp565(col, 0xFF59u, 153 - 7 * edge);
            if (head > 0) col = aq_eye(col, lx - 45, ly + 231, 0xFFF0u);
            if (ly >= -120 && ly < 38 && side < -33) {
                const int rib = ly + 29 - (side >> 2);
                col = aq_lerp565(col, 0xFF51u,
                    aq_min(-3 * (side + 33), 192 - 3 * aq_abs(rib)));
            }
        }
        if (ly >= -138 && ly < 80 && side < -44 && edge < 10) {
            /* Fluttering translucent dorsal fan with radiating ribs. */
            const int ray = ly + 29 - (side >> 2);
            const int fin = aq_min(side + 192 + (pulse >> 2) - ((ray * ray) >> 6),
                                   86 - aq_abs(ray));
            if (fin > 0) {
                const uint16_t fan = aq_lerp565(0xFA69u, 0xFFF0u,
                    197 - 6 * aq_abs(((ray + 135) & 31) - 16));
                col = aq_lerp565(fan, col, (int)alpha);
                alpha = (unsigned)aq_max((int)alpha, aq_min(193, fin * 13));
            }
        } else if (!alpha && elder && edge > -42) {
            additive = true;
            col = 0xFE8Au;
            alpha = (unsigned)(((edge + 42) * f->elder_glow) >> 6);
        }
        aq_put(s, x, col, alpha, additive, edge_rim);
    }
}

static void aq_render_fish_row(uint16_t *row, int y, int lo, int hi,
                               const aq_fish_sim_t *f, bool swap)
{
    if (!f->active || y < f->by0 || y > f->by1) {
        return;
    }
    const int x0 = aq_max(lo, (int)f->bx0);
    const int x1 = aq_min(hi, (int)f->bx1);
    if (x0 > x1) {
        return;
    }

    const int inv = f->inv_scale_q8;
    const int frac_x = ((f->x_q8 & 255) * inv) >> 8;
    const int frac_y = ((f->y_q8 & 255) * inv) >> 8;
    const aq_span_t span = {
        .row = row, .first = x0, .last = x1,
        .start = ((x0 - f->fx) * inv - frac_x) * f->facing,
        .step = inv * f->facing,
        .y = ((y - f->fy) * inv - frac_y) >> 4,
        .swap = swap, .abyss = s_aq.biome == AQ_BIOME_ABYSS,
    };
    switch (f->species) {
    case AQ_SP_CLOWN: aq_clown_row(&span, f); break;
    case AQ_SP_TANG:  aq_tang_row(&span, f); break;
    case AQ_SP_TETRA: aq_tetra_row(&span, f); break;
    case AQ_SP_KOI:   aq_koi_row(&span, f); break;
    case AQ_SP_MANDARIN: aq_mandarin_row(&span, f); break;
    case AQ_SP_JELLY: aq_jelly_row(&span, f); break;
    case AQ_SP_MANTA: aq_manta_row(&span, f); break;
    case AQ_SP_SEAHORSE: aq_seahorse_row(&span, f); break;
    }
}

/* Fold into an eighth of a turn, then taper both sides to a petal point. */
static inline bool aq_lotus_petal(int x, int y, int r)
{
    const int a = aq_abs(x), b = aq_abs(y);
    const int diag = ((a + b) * 181) >> 8;
    const int axis = aq_max(a, b);
    const int u = aq_max(diag, axis);
    const int v = diag > axis ? (aq_abs(a - b) * 181 >> 8) : aq_min(a, b);
    return u <= r && 3 * v * v <= u * (r - u);
}

static void aq_render_lilies_row(uint16_t *row, int y, int lo, int hi, bool swap)
{
    if (s_aq.biome != AQ_BIOME_KOI) return;

    for (int i = 0; i < AQ_NUM_LILIES; ++i) {
        const aq_lily_t *l = &s_aq.lilies[i];
        const int r = l->rad, dy = y - l->cy;
        if (dy < -r - 2 || dy > r + 9) continue;
        const int x0 = aq_max(lo, l->cx - r - 2);
        const int x1 = aq_min(hi, l->cx + r + 8);
        const int r2 = r * r;
        const int shadow_y = (dy - 5) * (dy - 5) * 5 >> 2;
        const int base_y = dy * dy * 5 >> 2;
        const uint16_t *palette = s_aq.lily_lut[i & 1];
        /* Advance the rotating slit by addition. Only the exposed crescent
         * and notch need the shadow blend; the rest is opaque leaf. */
        const int ns = l->nsin, nc = l->ncos;
        int dot = (x0 - l->cx) * nc + dy * ns;
        int cross = (x0 - l->cx) * ns - dy * nc;
        for (int x = x0; x <= x1; ++x, dot += nc, cross += ns) {
            const int dx = x - l->cx;
            const int d2 = dx*dx + base_y;
            const int ax = aq_abs(dx), ay = aq_abs(dy);
            const int vein = aq_min(aq_min(ax, ay),
                                    aq_min(aq_abs(2*ax - ay), aq_abs(2*ay - ax)));
            const int edge = r2 - d2 + vein * 8 - r;
            const int slit = (aq_abs(cross) * 5 - dot) >> 14;
            if (d2 > r2 + r || edge < 0 || slit < -5) {
                if ((dx - 4) * (dx - 4) + shadow_y < r2) {
                    row[x] = aq_blend565(row[x], 0x0021u, 138u, swap);
                }
                continue;
            }
            int light = 116 - 2*dy - dx + aq_min(vein * 2, 14);
            if (edge < 2*r || slit < 0) light += dy < 0 ? 70 : 23;
            else if (vein < 1 && d2 > 20 && edge > r*5) light += 34;
            const uint16_t c = palette[aq_clamp(light, 0, 255)];
            row[x] = swap ? aq_bswap(c) : c;
        }

        if (!l->has_lotus) continue;
        const int radius = i ? 17 : 25;
        const int cx = l->cx + (i ? -8 : 7);
        const int v = dy + (i ? -6 : 7);
        if (aq_abs(v) > radius) continue;
        const int end = aq_min(hi, cx + radius);
        for (int x = aq_max(lo, cx - radius); x <= end; ++x) {
            const int u = x - cx;
            const int d2 = u*u + v*v;
            if (d2 > radius * radius) continue;
            uint16_t c;
            if (d2 < (i ? 11 : 22)) {
                c = d2 < 5 ? 0xFFF3u : 0xFE04u;
            } else if (aq_lotus_petal((u*237 + v*98 + 128) >> 8,
                                      (v*237 - u*98 + 128) >> 8, radius*2/3)) {
                c = aq_lerp565(i ? 0xFEF1u : 0xFBB6u, 0xFFFEu, aq_min(255, d2 * (i ? 2 : 1)));
            } else if (aq_lotus_petal(u, v, radius)) {
                c = aq_lerp565(i ? 0xABF1u : 0xA854u, i ? 0xFFFFu : 0xFF9Fu, (d2 * (i ? 7 : 3)) >> 3);
            } else continue;
            row[x] = swap ? aq_bswap(c) : c;
        }
    }
}

static void aq_render_pellets_bubbles_ripples_row(uint16_t *row, int y, int lo, int hi, bool swap)
{
    /* Golden sinking food pellets */
    for (int i = 0; i < JR_AQ_MAX_PELLETS; ++i) {
        const aq_pellet_t *p = &s_aq.pellets[i];
        if (!p->active) {
            continue;
        }
        const int dy = y - (int)p->py;
        if (aq_abs(dy) > 4) {
            continue;
        }
        const int x0 = aq_max(lo, (int)p->px - 4);
        const int x1 = aq_min(hi, (int)p->px + 4);
        for (int x = x0; x <= x1; ++x) {
            const int dx = x - (int)p->px;
            const int d2 = dx * dx + dy * dy;
            if (d2 <= 5) {
                const uint16_t pc = (dx <= 0 && dy <= 0) ? 0xFFF2u : 0xFD20u;
                row[x] = swap ? aq_bswap(pc) : pc;
            } else if (d2 <= 16) {
                row[x] = aq_add565(row[x], 0xFCA0u, (unsigned)((16 - d2) * 11), swap);
            }
        }
    }

    /* Rising glass air bubbles (translucent rim + crisp top-left white specular glint) */
    for (int i = 0; i < JR_AQ_MAX_BUBBLES; ++i) {
        const aq_bubble_t *b = &s_aq.bubbles[i];
        if (!b->active) {
            continue;
        }
        const int r = (int)b->rad;
        const int dy = y - (int)b->py;
        if (aq_abs(dy) > r) {
            continue;
        }
        const int x0 = aq_max(lo, (int)b->px - r);
        const int x1 = aq_min(hi, (int)b->px + r);
        const int r2 = r * r;
        const int ri2 = (r > 2) ? (r - 1) * (r - 1) : 1;
        for (int x = x0; x <= x1; ++x) {
            const int dx = x - (int)b->px;
            const int d2 = dx * dx + dy * dy;
            if (d2 > r2) {
                continue;
            }
            if (dx == -(r / 2) && dy == -(r / 2)) {
                row[x] = aq_add565(row[x], 0xFFFFu, 225u, swap); /* specular glint */
            } else if (d2 >= ri2) {
                row[x] = aq_add565(row[x], 0x9F7Fu, 140u, swap); /* luminous glass rim */
            } else {
                row[x] = aq_add565(row[x], 0x4E5Fu, 42u, swap);  /* translucent glass fill */
            }
        }
    }

    /* Expanding luminous tap water ripples */
    for (int i = 0; i < JR_AQ_MAX_RIPPLES; ++i) {
        const aq_ripple_t *rp = &s_aq.ripples[i];
        if (!rp->active || rp->alpha == 0u) {
            continue;
        }
        const int r = (int)rp->r_px;
        const int dy = y - (int)rp->cy;
        const int ady = aq_abs(dy);
        if (ady > r + 3) {
            continue;
        }
        const int r_out = r + 2;
        const int r_in = r > 3 ? r - 3 : 0;
        const int dy2 = dy * dy;
        const int ro2 = r_out * r_out;
        const int ri2 = r_in * r_in;

        /* Chord-split the ring into at most 2 tight runs per row */
        const int out_half = (ro2 > dy2) ? (int)aq_isqrt((uint32_t)(ro2 - dy2)) + 1 : 0;
        const int in_half  = (ri2 > dy2) ? (int)aq_isqrt((uint32_t)(ri2 - dy2)) : -1;
        const int seg_lo[2] = { aq_max(lo, (int)rp->cx - out_half),
                                aq_max(lo, (int)rp->cx + (in_half >= 0 ? in_half : -out_half)) };
        const int seg_hi[2] = { aq_min(hi, (int)rp->cx - (in_half >= 0 ? in_half : -out_half)),
                                aq_min(hi, (int)rp->cx + out_half) };
        const int nsegs = (in_half >= 0) ? 2 : 1;
        for (int s = 0; s < nsegs; ++s) {
            const int x0 = (nsegs == 1) ? aq_max(lo, (int)rp->cx - out_half) : seg_lo[s];
            const int x1 = (nsegs == 1) ? aq_min(hi, (int)rp->cx + out_half) : seg_hi[s];
            for (int x = x0; x <= x1; ++x) {
                const int dx = x - (int)rp->cx;
                const int d2 = dx * dx + dy2;
                if (d2 >= ri2 && d2 <= ro2) {
                    const int dr = aq_abs(d2 - r * r);
                    const int span = r * 4 + 8;
                    const unsigned a = (unsigned)(((aq_max(0, span - dr)) * (int)rp->alpha) / span);
                    if (a > 0u) {
                        row[x] = aq_add565(row[x], rp->col, a, swap);
                    }
                }
            }
        }
    }
}

/* A short, warm flash above the fish that actually got the pellet. */
static void aq_render_hearts_row(uint16_t *row, int y, int lo, int hi, bool swap)
{
    static const uint8_t half_width[] = { 5, 6, 7, 7, 7, 7, 6, 5, 4, 3, 2, 1, 0 };
    for (int i = 0; i < s_aq.fish_count; ++i) {
        const aq_fish_sim_t *f = &s_aq.fish[i];
        const int dy = y - f->heart_y;
        if (!f->heart_alpha || aq_abs(dy) > 10) {
            continue;
        }
        const int width = aq_abs(dy) <= 6 ? half_width[dy + 6] : -1;
        const uint16_t pink = aq_lerp565(0xFD38u, 0xF829u, aq_clamp((dy + 6) * 21, 0, 255));
        const int x1 = aq_min(hi, f->fx + 10);
        for (int x = aq_max(lo, f->fx - 10); x <= x1; ++x) {
            const int dx = x - f->fx;
            if (aq_abs(dx) <= width && aq_abs(dx) >= -dy - 3) {
                const bool glint = (dx == -4 || dx == -3) && (dy == -4 || dy == -3);
                row[x] = aq_blend565(row[x], glint ? 0xFF9Eu : pink, f->heart_alpha, swap);
            } else {
                const int halo = 100 - dx * dx - dy * dy;
                if (halo > 0) {
                    row[x] = aq_add565(row[x], 0xF90Du, (halo * f->heart_alpha) >> 8, swap);
                }
            }
        }
    }
}

static void aq_render_algae_and_rim_row(uint16_t *row, int y, int lo, int hi, bool swap)
{
    const int dy = y - JR_AQ_CY;
    const int dy2 = dy * dy;

    if (s_aq.algae > 15u && s_aq.moss_level == s_aq.algae) {
        const uint8_t *mask = s_aq.moss + s_aq.moss_start[y];
        const int half = s_aq.moss_half[y];
        for (int span = 0; span < (half ? 2 : 1); ++span) {
            const int first = span ? JR_AQ_CX + half : lo;
            const int last = half && !span ? JR_AQ_CX - half : hi;
            for (int x = first; x <= last; ++x) {
                const unsigned m = *mask++;
                if (!m) continue;
                const uint16_t colour = m & 128u ? aq_rgb565(42, 118, 48) : aq_rgb565(26, 86, 36);
                row[x] = aq_mix64(row[x], colour, m & 63u, swap);
            }
        }
    }

    /* Subtle recessed glass porthole rim bevel right at r in [210..213] */
    const int rim_in2 = 210 * 210;
    const int in_half = (rim_in2 > dy2) ? (int)aq_isqrt((uint32_t)(rim_in2 - dy2)) : -1;
    const int nsegs = (in_half >= 0) ? 2 : 1;
    for (int s = 0; s < nsegs; ++s) {
        const int x0 = (nsegs == 1) ? lo : (s == 0 ? lo : aq_max(lo, JR_AQ_CX + in_half));
        const int x1 = (nsegs == 1) ? hi : (s == 0 ? aq_min(hi, JR_AQ_CX - in_half) : hi);
        for (int x = x0; x <= x1; ++x) {
            const int dx = x - JR_AQ_CX;
            const int d2 = dx * dx + dy2;
            if (d2 < rim_in2) {
                continue;
            }
            /* Upper-left specular glass highlight, lower-right deep bezel recess */
            const bool hi_arc = (dx + dy) < 0;
            const uint16_t bcol = hi_arc
                ? (s_aq.biome == AQ_BIOME_KOI ? aq_rgb565(92, 174, 148)
                                              : aq_rgb565(82, 198, 224))
                : aq_rgb565(8, 20, 38);
            const unsigned a = hi_arc ? 92u : 135u;
            row[x] = aq_blend565(row[x], bcol, a, swap);
        }
    }
}

/* ==========================================================================
 * PUBLIC STRIP-INVARIANT RENDERER ENTRY POINT
 * ========================================================================== */

JR_AQ_API void jr_aquarium_rows(uint16_t *dst, int y0, int nrows, bool swap_bytes)
{
    if (!s_aq_ctx || dst == NULL || nrows <= 0) {
        return;
    }
    if (!s_aq.initialized) {
        jr_display_aq_state_t def = {
            .active = true, .biome = 0u, .coral_level = 2u, .algae = 0u,
            .hour = 13u, .fish_count = 0u,
        };
        jr_aquarium_step(0u, 0, 0, &def);
    }

    const int y_end = aq_min(y0 + nrows, JR_AQ_H);
    const int y_start = aq_max(y0, 0);

    for (int y = y_start; y < y_end; ++y) {
        int lo = 0, hi = JR_AQ_W - 1;
        if (!aq_clip_row(y, &lo, &hi)) {
            continue;
        }
        uint16_t *row = dst + (size_t)(y - y0) * (size_t)JR_AQ_W;

        /* 1. Biome water/void backdrop + meniscus + volumetric sun caustics */
        aq_render_bg_row(row, y, lo, hi, swap_bytes);

        /* 2. Seabed, coral formations (Lv 1..5), glowing polyps, kelp / Koi wakes */
        aq_render_seabed_and_corals_row(row, y, lo, hi, swap_bytes);
        aq_render_kelp_row(row, y, lo, hi, swap_bytes);
        aq_render_wakes_row(row, y, lo, hi, swap_bytes);

        /* 3. Plankton, bioluminescence or drifting petals */
        aq_render_plankton_row(row, y, lo, hi, swap_bytes);

        /* 4. Up to 8 articulated procedural fish (bounding-box culled per row) */
        for (int i = 0; i < (int)s_aq.fish_count; ++i) {
            aq_render_fish_row(row, y, lo, hi, &s_aq.fish[i], swap_bytes);
        }

        /* 5. Floating lotus lily pads & pink lotus flower OVER Koi fish */
        aq_render_lilies_row(row, y, lo, hi, swap_bytes);

        /* 6. Golden food pellets, rising air bubbles & expanding tap ripples */
        aq_render_pellets_bubbles_ripples_row(row, y, lo, hi, swap_bytes);
        aq_render_hearts_row(row, y, lo, hi, swap_bytes);

        /* 7. Rim algae haze (algae > 15) & subtle recessed glass porthole rim */
        aq_render_algae_and_rim_row(row, y, lo, hi, swap_bytes);
    }
}
