/*
 * SPDX-License-Identifier: Apache-2.0
 * Cyber. A moving reticle, shutter, matrix, visor or pulse in place of the
 * usual pair of eyes. Angles are turns in Q16. No sprite or frame cache.
 */

/* Cyber lenses are complete circles. The left and right pixel centres
 * share a distance, so walk one half of the annulus and compose its glow,
 * antialiased edge and pearl in one pass. The generic arc path would touch
 * the same pixels three times and evict the moving sectors from its cache. */
static inline uint16_t ex_lens_add(uint16_t pixel, unsigned cr, unsigned cg,
                                   unsigned cb, unsigned d, bool swap)
{
    const unsigned u = swap ? glass_bswap(pixel) : pixel;
    unsigned red = (u >> 11) + ((cr + d) >> 3);
    unsigned green = ((u >> 5) & 63u) + ((cg + (d >> 1)) >> 2);
    unsigned blue = (u & 31u) + ((cb + d) >> 3);
    if (red > 31u) red = 31u;
    if (green > 63u) green = 63u;
    if (blue > 31u) blue = 31u;
    const uint16_t out = (uint16_t)((red << 11) | (green << 5) | blue);
    return swap ? glass_bswap(out) : out;
}

static void ex_lens(const ex_row_t *r, int x, int y, int radius, int half,
                    uint16_t light, uint16_t core)
{
    /* Half-pixel coordinates for the bounds, 1/64 px for coverage. */
    const int dy = 2 * (r->y - y) + 1;
    const int outer = 2 * (radius + half + 13);
    if (abs(dy) >= outer) return;
    const int inner = 2 * (radius - half - 13);
    const int first = inner > abs(dy) ? (surface_isqrt(inner*inner - dy*dy) + 1) / 2 : 0;
    const int last = (surface_isqrt(outer*outer - dy*dy) - 1) / 2;
    const unsigned red = light >> 11, green = (light >> 5) & 63u, blue = light & 31u;
    const unsigned r8 = (red << 3) | (red >> 2);
    const unsigned g8 = (green << 2) | (green >> 4);
    const unsigned b8 = (blue << 3) | (blue >> 2);
    /* Same ordered dither as Glass, with the low bit discarded. */
    static const uint8_t dither[16] = {0,4,1,5, 6,2,7,3, 1,5,0,4, 7,3,6,2};
    const uint8_t *d = &dither[(r->y & 3) * 4];
    const uint16_t ink = r->swap ? glass_bswap(light) : light;
    const uint16_t pearl = r->swap ? glass_bswap(core) : core;
    int distance = 0, slope = 0;
    for (int j = first; j <= last; ++j) {
        const int dx = 2*j + 1;
        const int square = (dx*dx + dy*dy) << 10;
        /* Extrapolate the previous step and correct to floor(sqrt).
         * Adjacent slopes differ by a unit or two across most of a row. */
        const int prev = distance;
        if (j == first) {
            distance = surface_isqrt(square);
        } else {
            distance += slope;
            while (distance*distance > square) --distance;
            while ((distance+1)*(distance+1) <= square) ++distance;
        }
        slope = j == first ? (dx << 11) / distance : distance - prev;
        const int delta = distance - radius * 64;
        const int t = abs(delta) - half * 64;
        const int left = x - j - 1, right = x + j;
        const bool l = left >= r->lo && left <= r->hi;
        const bool h = right >= r->lo && right <= r->hi;
        if (t <= -32) {
            uint16_t color = ink;
            if (half > 2 && t < -80) {
                int cov = 128 - (t + 112)*4 - (delta < 0);
                color = cov >= 255 ? pearl : glass_blend565(ink, core, cov, r->swap);
            }
            if (l) r->px[left] = color;
            if (h) r->px[right] = color;
            continue;
        }
        const unsigned glow = 13u * 64u;
        const unsigned u = t <= 0 ? 256u : ((glow - t) * ((256u << 16) / glow)) >> 16;
        const unsigned gain = (94u * u * u) >> 16;
        if (!gain) continue;
        const unsigned cr = (r8 * gain + 127u) / 255u;
        const unsigned cg = (g8 * gain + 127u) / 255u;
        const unsigned cb = (b8 * gain + 127u) / 255u;
        const int cov = 128 - t * 4 - (delta < 0);
        if (l) {
            uint16_t v = ex_lens_add(r->px[left], cr, cg, cb, d[left & 3], r->swap);
            r->px[left] = cov > 0 ? glass_blend565(v, light, cov, r->swap) : v;
        }
        if (h) {
            uint16_t v = ex_lens_add(r->px[right], cr, cg, cb, d[right & 3], r->swap);
            r->px[right] = cov > 0 ? glass_blend565(v, light, cov, r->swap) : v;
        }
    }
}

static void ex_hud_ring(const ex_row_t *r, int x, int y, int radius, int width,
                        int start, int sweep, uint16_t ink, int alpha)
{
    if (sweep > 0 && abs(r->y - y) <= radius + 1)
        glass_ring_row(r->px, r->y, r->lo, r->hi, x * 16, y * 16,
                       (radius - width) * 16, radius * 16, start & 65535,
                       sweep, ink, alpha, r->swap);
}

/* The dial is stationary. Two fine sectors chase the gaze, leaving the
 * bottom open when there is a caption. Only Hello and Love carry a grid. */
static void ex_hud_back(const ex_row_t *r, const ex_pose_t *p)
{
    const int cx = HUD_W / 2, cy = p->caption ? 212 : 226;
    const int rad = p->caption ? 179 : 193;
    const int dy = r->y - cy;
    if (abs(dy) > rad + 4 || (p->caption && dy > 130)) return;
    if ((p->mood == EX_HELLO || p->mood == EX_LOVE) && abs(dy) < rad - 5) {
        const int span = surface_isqrt((rad - 5) * (rad - 5) - dy * dy);
        const uint16_t dim = surface_lerp565(0, p->light, 42);
        if (!(dy % 28)) ex_span(r, cx, span * 16, dim);
        else for (int dx = -(span / 28) * 28; dx <= span; dx += 28)
            ex_span(r, cx + dx, 11, dim);
    }
    const int turn = (glass_sin_q15(p->ms * 14u) >> 3) + p->gaze * 128;
    ex_hud_ring(r, cx, cy, rad, 1, 0, 65536, p->light, 71);
    /* The short strokes at the poles never reach the moving side dashes. */
    if (abs(dy) >= rad - 16) {
        ex_hud_ring(r, cx, cy, rad - 5, 2, (dy < 0 ? 32768 : 0) + 13700, 5368, p->light, 108);
    } else if (abs(dy) <= 148) {
        const int offset = (glass_sin_q15(turn) * rad) >> 15;
        const int tip = (glass_sin_q15(turn + 3210) * rad) >> 15;
        for (int s = 1; s >= -1; s -= 2) {
            const int a = s > 0 ? 0 : 32768;
            if (abs(dy - s * offset) <= 53)
                ex_hud_ring(r, cx, cy, rad + 1, 4, a + turn - 2400, 4800, p->light, 235);
            if (abs(dy - s * tip) <= 13)
                ex_hud_ring(r, cx, cy, rad + 1, 4, a + turn + 2900, 620, p->pearl, 215);
        }
    }
}

static void ex_v_heart(const ex_row_t *r, int x, int y, int a, int side, uint16_t c);

static void ex_hud_target(const ex_row_t *r, const ex_pose_t *p, int x, int y)
{
    const int dy = abs(r->y - y);
    if (dy > 84) return;
    const int radius = 52 + p->spring / 40;
    ex_halo(r, x, y, 85, 84, p->light, 99);
    ex_lens(r, x, y, radius, 2, p->light, p->pearl);
    const int a = (int)(p->ms * 13u & 65535);
    for (int i = 0; i < 4; ++i) {
        ex_hud_ring(r, x, y, 41, 3, a + i * 16384, 13200, p->light, 184);
    }
    if (dy <= 2) {
        ex_span(r, x - 51, 278, p->pearl);
        ex_span(r, x + 51, 278, p->pearl);
    }
    if (dy >= 34 && dy <= 68) ex_span(r, x, 35, p->pearl);
    /* Expressions live inside the same lens. Keep its radius, crosshairs
     * and rotating sectors intact even when the pupil closes. */
    if (dy > 34) return;
    switch (p->reaction) {
    case EX_HAPPY: case EX_LAUGHING:
        ex_arc(r, x, y + 10, 22, 5, 36000, 26304, p->light, p->pearl);
        return;
    case EX_SLEEPY:
        ex_arc(r, x, y - 12, 23, 4, 4096, 24576, p->light, p->pearl);
        return;
    case EX_LOVE:
        ex_v_heart(r, x, y, 13 + p->beat / 128, x < p->cx ? -1 : 1, p->light);
        ex_v_heart(r, x, y, 10 + p->beat / 128, x < p->cx ? -1 : 1, p->pearl);
        return;
    case EX_OOPS: case EX_ALERT:
        ex_oval(r, x, y, 12, 14, p->light);
        ex_oval(r, x, y, 8, 10, p->pearl);
        return;
    case EX_PARTY:
        ex_star(r, x, y, 15 + p->twinkle, p->pearl);
        return;
    default: break;
    }
    ex_oval(r, x + p->gaze, y + p->gaze_y, 21 + p->beat / 80, 21 - p->blink / 14, p->light);
    ex_oval(r, x + p->gaze, y + p->gaze_y, 15, 16 - p->blink / 18, p->pearl);
}

/* A six-bladed iris. Each radial seam is the half-line starting at an
 * aperture vertex, clipped to the outer disc. The opening closes on blink. */
static void ex_hud_shutter(const ex_row_t *r, const ex_pose_t *p, int x, int y, int side)
{
    const int dy = r->y - y, rad = 48 + side * 3;
    ex_halo(r, x, y, 86, 85, p->light, 100);
    if (abs(dy) >= rad) return;
    const int hole = 18 + p->gaze / 2 - p->blink / 21;
    const int spin = (glass_sin_q15(p->ms * 26u) >> 2) + p->blink * 38;
    ex_oval(r, x, y, rad, rad, surface_lerp565(p->pearl, p->light, 130 + dy * 3));
    const uint16_t cut = 0x0145;
    const int w = surface_isqrt(rad * rad - dy * dy);
    ex_row_t local = *r;
    if (local.lo < x - w) local.lo = x - w;
    if (local.hi > x + w) local.hi = x + w;
    if (local.lo > local.hi) return;
    for (int i = 0; i < 6; ++i) {
        const int a = spin + i * 10923;
        const int vx = glass_sin_q15(a + 16384) >> 7, vy = glass_sin_q15(a) >> 7;
        const int sx = hole * vx / 256, sy = hole * vy / 256;
        const int dx = glass_sin_q15(a + 16384 - 10923) >> 7;
        const int ty = glass_sin_q15(a - 10923) >> 7;
        const int d = dy - sy;
        if (abs(ty) < 16) {
            if (abs(d) < 2) ex_span(&local, x + sx + (dx < 0 ? -25 : 25), 410, cut);
        } else if (d * ty >= 0) {
            ex_span(&local, x + sx + dx * d / ty, 6400 / abs(ty), cut);
        }
    }
    ex_oval(r, x, y, hole, hole, cut);
}

/* Swept golden visor. The black notch at the bridge and the travelling
 * reflection share the same scanline boundaries. */
static void ex_hud_visor(const ex_row_t *r, const ex_pose_t *p)
{
    const int x = p->cx, y = p->cy - 7, d = r->y - y;
    ex_halo(r, x, y, 174, 92, p->light, 78);
    if (d < -50 || d > 46) return;
    const int shine = (int)((p->ms % 2400u) * 410 / 2400) - 205 - d / 2;
    for (int side = -1; side <= 1; side += 2) {
        int l = d < -16 ? (-16 - d) * 4 : d > 20 ? (d - 20) * 5 / 3 : 0;
        int h = d < -35 ? 135 + (d + 50) / 2 :
                d < 17 ? 143 - (d + 35) / 3 : 126 - (d - 17) * 5 / 2;
        if (l > h) continue;
        const uint16_t base = surface_lerp565(0x5940, p->light, 150 + d * 2);
        for (int u = l; u <= h; ++u) {
            int px = x + side * u;
            if (px < r->lo || px > r->hi) continue;
            int edge = d + 16 + u / 4;
            int band = abs(u * side - shine);
            uint16_t c = (edge < 5 || u > h - 4 || (d > 19 && u < l + 6) || d >= 43)
                       ? p->pearl : edge < 11 ? 0x48e0 :
                         (band < 12 || (band > 18 && band < 24)) ? 0xff12 : base;
            r->px[px] = r->swap ? glass_bswap(c) : c;
        }
    }
}

/* Each lobe starts with two concentric circles. The bottom of each
 * stroke bends into a pointed tail. Coordinates scale with the pulse. */
static void ex_hud_heart(const ex_row_t *r, const ex_pose_t *p)
{
    const int x = p->cx, y = p->cy - 6;
    const int size = 120 + p->beat / 22;
    const int v = (r->y - y) * 120 / size;
    ex_halo(r, x, y, 173, 152, p->light, 76);
    if (v < -98 || v > 120) return;
    const int t = v + 34;
    const int w = abs(t) < 64 ? surface_isqrt(4096 - t * t) : 0;
    const int lo = (t < 0 && w < 56) ? 56 - w : 0;
    const int hi = t < 29 ? 56 + w : (120 - v) * (1000 + v * 3) / 1100;
    const int k = t < 0 && w < 56;
    /* Use the output pixel as the iterator, so magnifying the beat
     * cannot open seams in the grid. */
    const int scale = (120 << 16) / size;
    const int end = hi * size / 120;
    for (int dx = lo * size / 120; dx <= end; ++dx) {
        const int u = (dx * scale + 32768) >> 16;
        int d = hi - u;
        if (k && u - lo < d) d = u - lo;
        if (t < 0 && d > 0) {
            const int radial = (u - 56) * (u - 56) + t * t;
            d = (4096 - radial) / 120;
        }
        const int gx = u * (270 + (v * v >> 7)) >> 8, gy = v + (u * u >> 9);
        const int grid = (gx + 1) % 19 < 2 || (gy + 153) % 19 < 2;
        const uint16_t ink = d < 2 ? p->light : d < 6 ? p->pearl :
                             surface_lerp565(0x3808, p->light, grid ? 125 : d < 16 ? 112 - d * 5 : 37);
        const uint16_t pixel = r->swap ? glass_bswap(ink) : ink;
        if (x - dx >= r->lo && x - dx <= r->hi) r->px[x - dx] = pixel;
        if (x + dx >= r->lo && x + dx <= r->hi) r->px[x + dx] = pixel;
    }
    ex_halo(r, x, y, 38, 38, p->light, 173);
    ex_star(r, x, y, 15 + p->beat / 18, p->pearl);
}

static void ex_hud_matrix(const ex_row_t *r, const ex_pose_t *p, int x, int y, int side)
{
    const int d = r->y - y;
    const int h = 46 - p->blink / 7;
    ex_halo(r, x, y, 76, 82, p->light, 91);
    if (d < -h * 2 / 3 || d >= h || !((d + 84) % 7)) return;
    const int row = d > 0 ? d * 40 / h : 0;
    const int w = surface_isqrt(43 * 43 - row * row);
    const int scan = (int)(p->ms % 900u) / 8 - 50;
    for (int u = -42; u <= 42; u += 7) {
        if (abs(u) > w || (side > 0 && d * 6 < u - 4 * h)) continue;
        const int level = abs(d - scan) < 5 ? 234 : 130 - d * 2;
        ex_span(r, x + u, 43, surface_lerp565(p->shade, p->pearl, level));
    }
}

#include "expression_signals.inc"
#include "expression_emotes.inc"

/* A single luminous trace. Playback opens the smile into a wave, with
 * the lower bands at its centre. The ends stay anchored and the trace
 * settles back into a smile between words, even without an FFT frame. */
static void ex_hud_voice(const ex_row_t *r, const ex_pose_t *p)
{
    const bool compact = p->style != EX_CYBER;
    const int cx = compact ? HUD_W / 2 : p->cx;
    const int y = compact ? 321 : p->cy + 78;
    if (abs(r->y - y) > (compact ? 16 : 38)) return;
    const int half = compact ? 64 : 29 + ((p->amp * 35 + 128) >> 8);
    const int smile = compact ? 0 : 11 - (p->amp >> 5);
    const int row = (r->y - y) * 16 + 8;
    int left = cx - half, start = 0;
    /* Interpolate 32 short spans in sixteenths of a pixel. The parabolic
     * envelope also fixes the last point at zero, outside the 16 bands. */
    for (int k = -15; k <= 16; ++k) {
        const int right = cx + ((k * half + 8) >> 4);
        int end = 0;
        if (k < 16) {
            const int height = (p->amp * (320 + p->bands[abs(k)])) >> (compact ? 10 : 9);
            const int wave = (glass_sin_q15(k * 4096 - p->ms * 116u) * height) >> 15;
            end = ((smile * 16 + wave) * (256 - k*k)) >> 8;
        }
        const int step = (end - start) / (right - left);
        const int width = (compact ? 32 : 56) + abs(step) / 2;
        for (int x = left; x < right; ++x) {
            if (x < r->lo || x > r->hi) continue;
            const int d = abs(row - start - step * (x - left) - step / 2) - width;
            if (d >= 144) continue;
            const int alpha = d <= 0 ? 255 : d < 16 ? 255 - 12*d :
                              ((144 - d) * (144 - d)) >> 8;
            const uint16_t ink = d < 0 ? surface_lerp565(p->light, p->pearl, -d * 8) : p->light;
            r->px[x] = glass_blend565(r->px[x], ink, alpha, r->swap);
        }
        left = right;
        start = end;
    }
    for (int s = -1; s <= 1; s += 2) {
        ex_oval(r, cx + s * half, y, 4, 4, p->light);
        ex_oval(r, cx + s * half, y, 2, 2, p->pearl);
    }
}

/* Keep requested accents above the lenses, clear of the voice trace,
 * the level meter and the phase label. */
static void ex_cyber_accent(const ex_row_t *r, const ex_pose_t *p)
{
    const int x = p->cx, y = p->cy - 101;
    if (abs(r->y - y) > 42) return;
    const uint16_t a = p->light, b = p->pearl;
    const int bob = p->twinkle - 12;
    switch (p->reaction) {
    case EX_CURIOUS:
        ex_arc(r, x + 88, y - 9 + bob, 13, 3, 35500, 45500, a, b);
        if (abs(r->y - y - 8 - bob) <= 5) ex_span(r, x + 88, 48, b);
        ex_oval(r, x + 88, y + 22 + bob, 4, 4, b);
        break;
    case EX_LISTENING:
        for (int s = -1; s <= 1; s += 2)
            ex_arc(r, x + s * 78, y + 64, 54 + p->amp / 48, 3, 43000, 12304, a, b);
        break;
    case EX_SUCCESS:
        ex_em_angle(r, p, x - 5, y + 17, -17, -17, 30, -33);
        break;
    case EX_WORKING:
        for (int i = 0; i < 3; ++i)
            ex_hud_ring(r, x, y, 21, 5, (p->ms * 43u + i * 21845) & 65535, 15500, a, 255);
        break;
    case EX_ALERT: case EX_OOPS:
        if (abs(r->y - y + 7) < 14) ex_span(r, x, 68, b);
        ex_oval(r, x, y + 17, 5, 5, a);
        break;
    case EX_SLEEPY:
        for (int i = 0; i < 2; ++i) {
            const int u = x + 45 + i * 31, d = r->y - y - 9 + 21 * i - bob, h = 9 + i * 4;
            if (abs(d) <= h) ex_span(r, abs(d) >= h - 3 ? u : u - d,
                                      abs(d) >= h - 3 ? h * 16 : 48, b);
        }
        break;
    case EX_SCANNING: {
        const int u = x + p->gaze * 9;
        for (int i = -4; i <= 4; ++i)
            ex_oval(r, x + 18 * i, y, 3, abs(x + 18 * i - u) <= 10 ? 13 : 5, a);
        break;
    }
    case EX_PROUD: case EX_PARTY:
        for (int s = -1; s <= 1; s += 2) {
            ex_star(r, x + s * 92, y + 6, 19 + s * bob, b);
            ex_star(r, x + s * 63, y - 11, 10 - s * bob, a);
        }
        break;
    case EX_LAUGHING:
        ex_star(r, x + 81, y, 18 + bob, b);
        ex_star(r, x - 81, y, 18 - bob, b);
        break;
    default: break;
    }
}

static void ex_cyber(const ex_row_t *r, const ex_pose_t *p)
{
    const int x = p->cx, y = p->cy;
    const uint16_t a = p->light, b = p->pearl;
    ex_hud_back(r, p);
    switch (p->mood) {
    case EX_LISTENING: case EX_SCANNING: case EX_ALERT: case EX_WORKING:
        ex_signals(r, p);
        return;
    case EX_WINK: case EX_LAUGHING: case EX_SUCCESS: case EX_PARTY:
        ex_emotes(r, p);
        return;
    default: break;
    }
    if (p->mood == EX_LOVE) {
        ex_hud_heart(r, p);
        ex_star(r, x - 105, y - 89, p->twinkle, b);
        ex_star(r, x + 108, y + 67, 24 - p->twinkle, b);
        return;
    }
    if (p->mood == EX_PROUD) {
        ex_hud_visor(r, p);
        ex_star(r, x + 119, y - 72, 13 + p->twinkle, b);
        ex_arc(r, x + 1, y + 34, 45, 5, 6500, 15600, a, b);
        return;
    }
    for (int s = -1; s <= 1; s += 2) {
        const int u = x + s * 78, v = y + s * p->tilt;
        switch (p->mood) {
        case EX_HELLO:
            if (p->reaction == EX_WINK && s > 0) {
                ex_halo(r, u, v, 76, 44, a, 90);
                ex_arc(r, u, v + 39, 52, 6, 38800, 20704, a, b);
                ex_star(r, u + 46, v - 64, 8 + p->twinkle, b);
                ex_star(r, u + 16, v - 80, 20 - p->twinkle, a);
            } else {
                ex_hud_target(r, p, u, v);
            }
            break;
        case EX_CURIOUS:
            ex_hud_shutter(r, p, u, v, s);
            if (s > 0) ex_arc(r, u, v - 24, 51, 4, 41800, 13600, a, b);
            else ex_arc(r, u - 23, v - 125, 61, 4, 6200, 11900, a, b);
            break;
        case EX_THINKING:
            ex_hud_matrix(r, p, u, v, s);
            if (s > 0) ex_arc(r, u + 9, v + 1, 69, 5, 39400, 12500, a, b);
            else if (abs(r->y - v + 52) < 5) ex_span(r, u, 576, b);
            break;
        case EX_HAPPY:
            ex_arc(r, u, v + 18, 44, 8, 37252, 23800, a, b);
            if (abs(r->y - v - 40) <= 3) ex_span(r, u + s * 40, 184, a);
            break;
        case EX_OOPS: {
            const int spin = s * (int)(p->ms * 9u & 65535);
            ex_halo(r, u, v, 78, 78, a, 95);
            for (int i = 0; i < 8; ++i)
                ex_hud_ring(r, u, v, 50, 12, i * 8192 + spin, 7500, a, 255);
            ex_hud_ring(r, u, v, 37, 2, 0, 65536, b, 204);
            for (int i = 0; i < 3; ++i)
                ex_hud_ring(r, u, v, 57, 3, i * 21845 - spin, 15000, b, 255);
            break;
        }
        case EX_SLEEPY:
            ex_arc(r, u, v - 40, 55, 6, 7430, 17908, a, b);
            break;
        default: break;
        }
    }
    switch (p->mood) {
    case EX_HELLO:
        ex_cyber_accent(r, p);
        if (p->reaction == EX_THINKING && r->y < y - 74 && r->y > y - 132) {
            /* The gaze leads the three lights across the brow. */
            for (int i = 0; i < 3; ++i) {
                const int lift = (32768 + glass_sin_q15(p->ms * 53u - i * 12000u)) >> 13;
                const int u = x + 44 + 22 * i, v = y - 92 - lift - 5 * i;
                ex_halo(r, u, v, 16, 16, a, 48 + lift * 12);
                ex_oval(r, u, v, 4 + lift / 2, 4 + lift / 2, lift >= 5 ? b : a);
            }
        }
        if (p->listening || (p->reaction == EX_LISTENING && !p->speaking))
            ex_listen_bars(r, p, true);
        if (p->speaking) {
            ex_hud_voice(r, p);
            break;
        }
        if (p->reaction == EX_OOPS) {
            ex_hud_ring(r, x, y + 81, 14 + p->beat / 80, 6, 0, 65536, b, 255);
            break;
        }
        if (p->reaction == EX_HAPPY || p->reaction == EX_LAUGHING || p->reaction == EX_PARTY) {
            ex_arc(r, x, y + 38, 56, p->reaction == EX_LAUGHING ? 9 : 5,
                   6200, 20368, a, b);
            break;
        }
        /* Both endpoints of the smile sit 30 px below its centre.
         * Even the 13 px glow around the rounded tips misses upper rows. */
        if (r->y >= y + 56) ex_arc(r, x, y + 48, 41, 4, 8500, 15768, a, b);
        break;
    case EX_CURIOUS: {
        const int qx = x + 126, qy = y - 98 + p->tilt / 2;
        ex_arc(r, qx, qy, 13, 3, 35500, 45500, a, b);
        if (r->y >= qy + 12 && r->y < qy + 22) ex_span(r, qx, 48, b);
        ex_oval(r, qx, qy + 31, 4, 4, b);
        ex_arc(r, x + 19, y + 113, 39, 4, 37500, 12800, a, b);
        break;
    }
    case EX_THINKING:
        for (int i = 0; i < 3; ++i) {
            const int bob = glass_sin_q15(p->ms * 55u - i * 9200u) >> 13;
            const int w = 5 + i * 3 + bob / 2;
            ex_oval(r, x + 98 + i * 13, y - 40 - i * 22 - bob, w, w, b);
        }
        ex_arc(r, x + 4, y + 115, 39, 4, 40300, 11100, a, b);
        break;
    case EX_HAPPY:
        for (int i = 0; i < 3; ++i) {
            const int d = r->y - y - 58 - i * 15 + p->beat / 27;
            if (d < 0 || d > 24) continue;
            const uint16_t c = surface_lerp565(0, b, 246 - i * 66);
            const int cut = d > 15 ? 24 - d : d;
            const int half = cut > 9 ? 9 : cut;
            const int off = (d < 9 ? d : d > 15 ? 21 : 2 * d - 9);
            ex_span(r, x - off, 16 * half, c);
            ex_span(r, x + off, 16 * half, c);
        }
        break;
    case EX_OOPS: {
        const int d = r->y - y + 116;
        if (d >= 0 && d <= 35) ex_span(r, x, 10 * d, a);
        if ((d >= 10 && d <= 21) || (d >= 26 && d <= 29)) ex_span(r, x, 38, 0x4001);
        ex_oval(r, x, y + 77, 15, 19 + p->spring / 50, b);
        ex_oval(r, x, y + 77, 8, 12 + p->spring / 50, p->shade);
        break;
    }
    case EX_SLEEPY:
        /* Home reserves the brow for the microphone privacy label. */
        for (int i = 0; !p->home && i < 3; ++i) {
            const int h = 10 + i * 3, bob = glass_sin_q15(p->ms * 26u - i * 5400u) >> 13;
            const int dx = x + 26 + 27 * i, dy = r->y - (y - 57 - 32 * i + bob);
            if (abs(dy) < h) {
                if (abs(dy) >= h - 5) ex_span(r, dx, h * 15, b);
                else ex_span(r, dx - dy, 56, a);
            }
        }
        ex_arc(r, x, y + 105, 39, 4, 43000, 12304, a, b);
        break;
    default: break;
    }
}
