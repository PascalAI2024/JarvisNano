/*
 * SPDX-License-Identifier: Apache-2.0
 * Iris. Two independently shuttered lenses behind a swept glass visor.
 * Coordinates of the curved lid and the little wing tips are in Q4.
 */

/* A luminous ribbon. d is signed distance from its centre along this
 * column. The caller clips the column to the current row. */
static inline void ex_i_stroke(const ex_row_t *r, int x, int d, int half,
                              uint16_t edge, uint16_t core)
{
    const int t = abs(d) - half;
    if (t >= 128 || half <= 0) return;
    uint16_t *px = r->px + x;
    if (t > 8) {
        const int gain = (128 - t) * (128 - t) >> 8;
        if (gain) *px = glass_blend565(*px, edge, gain, r->swap);
    } else if (t > -8) {
        *px = glass_blend565(*px, core, 144 - 13 * t, r->swap);
    } else {
        *px = r->swap ? glass_bswap(core) : core;
    }
}

/* The eyelids supply the clip for the entire optical stack, even the
 * moving highlights. The two bearing races counter-rotate. */
static void ex_i_lens(const ex_row_t *r, const ex_pose_t *p, int x, int y,
                      int rad, uint16_t hue)
{
    if (abs(r->y - y) > rad + 5) return;
    const int dy = r->y - y;
    const int spin = (p->ms * (p->mood == EX_WORKING ? 61u : 11u)) & 65535;
    const uint16_t rim = surface_lerp565(0x50df, hue, 126 + dy * 3);
    ex_oval(r, x, y, rad + 4, rad + 4, 0x0829);
    ex_oval(r, x, y, rad, rad, rim);
    ex_oval(r, x, y, rad - 3, rad - 3, surface_lerp565(0x100b, hue, 98 + dy * 2));
    ex_hud_ring(r, x, y, rad, 3, spin, 22700, 0xdfff, 234);
    ex_hud_ring(r, x, y, rad, 3, spin + 24900, 2200, 0xdfff, 219);
    ex_hud_ring(r, x, y, rad - 6, 2, -spin - 11000, 29300, hue, 252);
    const int pupil = p->mood == EX_OOPS ? 8 : rad - 11;
    ex_oval(r, x, y, pupil, pupil, 0x0005);
    if (p->mood == EX_LOVE) {
        const int size = 7 + p->beat / 128;
        ex_oval(r, x - size + 1, y - 5, size, size, 0xfc9d);
        ex_oval(r, x + size - 1, y - 5, size, size, 0xfc9d);
        if (dy >= -3 && dy < 2 * size)
            ex_span(r, x, (2 * size - dy) * 13, 0xfc9d);
    } else if (p->mood == EX_PARTY || p->mood == EX_SUCCESS) {
        ex_star(r, x, y, 8 + p->twinkle, 0xffff);
    } else if (p->mood == EX_SCANNING || p->mood == EX_WORKING) {
        ex_hud_ring(r, x, y, pupil - 4, 3, spin * 2, 41800, hue, 227);
        ex_oval(r, x, y, 4, 4, 0xe7ff);
    }
    ex_oval(r, x - rad / 2, y - rad / 2, 6, 6, 0xffff);
    ex_oval(r, x - rad / 2 + 10, y - rad / 2 - 4, 2, 2, 0xd7ff);
    ex_oval(r, x + rad / 2, y + rad / 2, 3, 3, 0xafff);
}

static void ex_i_eye(const ex_row_t *r, const ex_pose_t *p, int side)
{
    const int cx = p->cx + side * 81, cy = p->cy - 5 + p->tilt * side;
    const int dy = r->y - cy;
    if (dy < -100 || dy > 68) return;
    int top = 35, lower = 32, slant = 12, arc = 0, brow = 67, skew = 3;
    int radius = 30, gaze = p->gaze, up = 2;
    uint16_t hue = 0x57bf;
    switch (p->mood) {
    case EX_CURIOUS:
        top += side * 9; brow += side * 12; lower += side * 4;
        radius += side * 4; up = 5; break;
    case EX_THINKING:
        top = 23; lower = 28; brow += side * 9; gaze += 10; up = 11; break;
    case EX_HAPPY: case EX_LAUGHING:
        top = lower = 0; arc = -26 - p->beat / 36; slant = 2; brow = 58; break;
    case EX_PROUD:
        top = 15; lower = 25; skew = 10; brow = 51 + side * 8; up = 5; break;
    case EX_OOPS:
        top = 41; lower = 42; brow = 83; radius = 24; slant = 5; skew = -9; break;
    case EX_SLEEPY:
        top = lower = 0; arc = 17 + p->beat / 46; slant = 2; brow = 40; skew = -8; break;
    case EX_LOVE:
        hue = 0xfb3b; radius = 34; skew = -7; break;
    case EX_LISTENING:
        top = 38; lower = 36; radius += p->beat / 52; break;
    case EX_SCANNING:
        top = 19; lower = 22; gaze *= 2; hue = 0x37f8; brow = 51; break;
    case EX_WINK:
        if (side > 0) { top = lower = 0; arc = -15; brow = 47; }
        break;
    case EX_ALERT:
        slant = 24; top = 18; skew = 23; brow = 53; radius = 23; hue = 0xfe44; break;
    case EX_WORKING: hue = 0xc47f; brow = 62; break;
    case EX_SUCCESS: hue = 0x4ff5; slant = 15; break;
    case EX_PARTY: hue = side > 0 ? 0x4fff : 0xfbbd; break;
    default: break;
    }
    const int open = 256 - p->blink;
    top = top * open / 256;
    lower = lower * open / 256;
    const int row = dy * 16 + 8;
    /* Delicate brow, offset from the optics so one can rise on its own. */
    if (dy < -15) {
        for (int u = -48; u <= 60; ++u) {
            const int x = cx + side * u;
            if (x < r->lo || x > r->hi) continue;
            const int d = row + (brow + p->beat / 58) * 16 + u * skew / 3 - u * u / 13;
            ex_i_stroke(r, x, d, 45 - abs(u + 5) * 2 / 3, 0x789f, 0xb49f);
        }
    }
    if (dy < -65) return;
    ex_halo(r, cx, cy, 100, 65, 0x605f, 31);
    const uint16_t glass = surface_lerp565(0x180c, hue, 77 + dy);
    ex_row_t lens = *r;
    lens.lo = HUD_W;
    lens.hi = -1;
    /* u is positive towards the temple in either eye. Two parabolas
     * meet at u = +/-60. The upper rail peels away into a tapered fin. */
    for (int u = -60; u <= 87; ++u) {
        const int x = cx + side * u;
        if (x < r->lo || x > r->hi) continue;
        const int bow = 3600 - u * u;
        const int axis = -u * slant * 4 / 15;
        const int hi = axis + (arc - top) * bow / 225;
        const int lo = axis + (arc + lower) * bow / 225;
        const int rail = u < 39 ? hi : axis + (arc - top) * 2079 / 225 +
            (u - 39) * (87 - u) / 3 - (u - 39) * 5;
        const int half = u < 39 ? 68 + u : (87 - u) * 107 / 48;
        if (row > hi && row < lo && u <= 60) {
            r->px[x] = r->swap ? glass_bswap(glass) : glass;
            if (row > rail + half && row < lo - 23) {
                if (x < lens.lo) lens.lo = x;
                if (x > lens.hi) lens.hi = x;
            }
        }
        if (u <= 60 && top + lower > 0) {
            ex_i_stroke(r, x, row - lo, 28 - abs(u) / 3, 0x601f, hue);
        }
        ex_i_stroke(r, x, row - rail, half, 0x795f, 0xb75f);
        if (u > 38 && u < 74)
            ex_i_stroke(r, x, row - rail + (u - 38) * 9, (74 - u) * 2, 0x601f, 0xc4ff);
    }
    if (lens.lo <= lens.hi) ex_i_lens(&lens, p, cx + gaze, cy - up, radius, hue);
    if (p->mood == EX_SCANNING && lens.lo <= lens.hi)
        ex_span(&lens, cx + gaze * 2, 23, 0xaffb);
    if (p->mood == EX_WINK && side > 0)
        ex_star(r, cx + 60, cy + 18, p->twinkle + 6, 0xffdc);
}

static void ex_i_mouth(const ex_row_t *r, const ex_pose_t *p)
{
    const int cx = p->cx, cy = p->cy + 72, dy = r->y - cy;
    if (abs(dy) > 45) return;
    const uint16_t ice = 0xb75f;
    if (p->speaking && p->amp > 8) {
        const int h = 3 + (p->amp >> 4);
        ex_oval(r, cx, cy, 32, h + 3, ice);
        ex_oval(r, cx, cy, 29, h, 0x3812);
        return;
    }
    switch (p->mood) {
    case EX_THINKING: case EX_WORKING:
        for (int i = -1; i <= 1; ++i) {
            const int wave = glass_sin_q15(p->ms * 45u - (uint32_t)i * 11500u) >> 13;
            ex_oval(r, cx + 21 * i, cy - wave, 5, 5, wave > 0 ? ice : 0x915f);
        }
        return;
    case EX_LISTENING:
        if (p->companion) break;
        for (int i = -5; i <= 5; ++i) {
            const int amp = 5 + ((glass_sin_q15(p->ms * 100u + (uint32_t)i * 14900u) + 32768)
                                 * (23 - abs(i) * 4) >> 16);
            ex_oval(r, cx + 9 * i, cy, 3, amp, abs(i) > 2 ? 0xab1f : ice);
        }
        return;
    case EX_OOPS:
        ex_lens(r, cx, cy + 4, 13 + p->beat / 80, 3, 0x7b3f, ice);
        return;
    case EX_LAUGHING:
        /* A crescent between two curves with the same upturned tips. */
        for (int u = -47; u <= 47; ++u) {
            const int x = cx + u;
            if (x < r->lo || x > r->hi) continue;
            const int bow = 2209 - u * u;
            const int high = -320 + bow / 13;
            const int low = -320 + (38 + p->beat / 32) * bow / 138;
            const int d = dy * 16 + 8;
            if (d > high && d < low) {
                const uint16_t c = d > 70 + u * u / 5 ? 0xfbbc : 0x3812;
                r->px[x] = r->swap ? glass_bswap(c) : c;
            }
            ex_i_stroke(r, x, d - high, 62 - abs(u), 0x601f, ice);
            ex_i_stroke(r, x, d - low, 23, 0x601f, 0xc47f);
        }
        return;
    case EX_SCANNING: case EX_ALERT:
        if (abs(dy) <= 2) ex_span(r, cx, 430, p->mood == EX_ALERT ? 0xff0a : ice);
        return;
    default: break;
    }
    const int half = p->mood == EX_HAPPY || p->mood == EX_PARTY ? 48 : 33;
    const int lean = p->mood == EX_PROUD || p->mood == EX_WINK ? 6 : 1;
    for (int u = -half; u <= half; ++u) {
        const int x = cx + u;
        if (x < r->lo || x > r->hi) continue;
        const int d = dy * 16 - 79 + u * u / 6 + u * lean;
        ex_i_stroke(r, x, d, 48 - abs(u), 0x805f, ice);
    }
}

static void ex_iris(const ex_row_t *r, const ex_pose_t *p)
{
    const int x = HUD_W / 2, y = p->caption ? 195 : 222;
    const int dy = r->y - y;
    if (dy < -165 || dy > (p->caption ? 146 : 155)) return;
    for (int s = -1; s <= 1; s += 2) {
        const int a = s > 0 ? 0 : 32768;
        ex_hud_ring(r, x, y, 201, 2, a - 8200, 16400, 0x907f, 135);
        if (abs(dy) < 84)
            ex_hud_ring(r, x, y, 195, 2, a - 4400, 8800, 0x737f, 158);
        if (abs(dy) < 34)
            ex_hud_ring(r, x, y, 200, 5, a - 980 + p->gaze * 80, 1960, 0x8ebf, 204);
        ex_i_eye(r, p, s);
    }
    ex_i_mouth(r, p);
}
