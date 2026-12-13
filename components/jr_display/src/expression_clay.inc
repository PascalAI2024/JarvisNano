/* SPDX-License-Identifier: Apache-2.0
 * Stop-motion clay. Each piece has its own relief, lit from above left.
 * The ramps are built by the compiler, including the warm waxy highlights.
 */
#define EX_C_TINT(c,i) ((i) < 18 ? (c) * (i + 10) / 28 : (c) + (255 - (c)) * ((i) - 18) / 22)
#define EX_C_INK(r,g,b,i) (((EX_C_TINT(r,i) >> 3) << 11) | ((EX_C_TINT(g,i) >> 2) << 5) | (EX_C_TINT(b,i) >> 3))
#define EX_C_FOUR(r,g,b,i) EX_C_INK(r,g,b,i), EX_C_INK(r,g,b,i+1), EX_C_INK(r,g,b,i+2), EX_C_INK(r,g,b,i+3)
#define EX_C_RAMP(r,g,b) { EX_C_FOUR(r,g,b,0), EX_C_FOUR(r,g,b,4), EX_C_FOUR(r,g,b,8), EX_C_FOUR(r,g,b,12), \
                           EX_C_FOUR(r,g,b,16),EX_C_FOUR(r,g,b,20),EX_C_FOUR(r,g,b,24),EX_C_FOUR(r,g,b,28) }
typedef enum {
    EX_C_SKY, EX_C_SEA, EX_C_LILAC, EX_C_PLUM, EX_C_LIME, EX_C_GOLD,
    EX_C_HONEY, EX_C_CORAL, EX_C_BLUE, EX_C_ROSE, EX_C_PEARL, EX_C_PEACH
} ex_c_pigment_t;
static const uint16_t ex_c_inks[][32] = {
    EX_C_RAMP(58,189,225),  EX_C_RAMP(60,195,177), EX_C_RAMP(191,149,215),
    EX_C_RAMP(71,52,90),    EX_C_RAMP(163,211,74), EX_C_RAMP(255,191,74),
    EX_C_RAMP(243,154,44),  EX_C_RAMP(253,117,88), EX_C_RAMP(105,151,212),
    EX_C_RAMP(250,103,132), EX_C_RAMP(255,248,223),EX_C_RAMP(255,147,110)
};
#undef EX_C_RAMP
#undef EX_C_FOUR
#undef EX_C_INK
#undef EX_C_TINT

/* Fixed stipple follows the set. Break up the broad planes with a second,
 * coarser grain so that the clay still reads on a small panel. */
static inline unsigned ex_c_grain(int x, int y)
{
    uint32_t n = (uint32_t)x * 0x82a5b7c3u + (uint32_t)y * 0x315a92d9u;
    return (n ^ (n >> 11) ^ (n >> 17)) & 255u;
}

static void ex_c_set(const ex_row_t *r, bool caption)
{
    static const uint16_t charcoal[] = {
        0, 0x0020, 0x0821, 0x0841, 0x1062, 0x1082, 0x18a3,
        0x20e4, 0x2104, 0x2925, 0x2945, 0x3166, 0x3186, 0x39a7
    };
    int y = r->y - HUD_W / 2;
    int light = 170 - (y * y >> 8);
    if (caption && r->y > 303) light -= (r->y - 303) * 3;
    if (light < -22) return;
    for (int x = r->lo; x <= r->hi; ++x) {
        int dx = x - HUD_W / 2;
        int noise = (int)(ex_c_grain(x, r->y) >> 3);
        int level = (light - (dx * dx >> 8) + noise - 16) >> 4;
        if (level <= 0) continue;
        uint16_t c = charcoal[level];
        r->px[x] = r->swap ? glass_bswap(c) : c;
    }
}

/* u,v are the local tangent-plane normal scaled by 64. The squared radius
 * also controls the rolled rim and the blurred contact shadow beneath it. */
static inline void ex_c_wax(const ex_row_t *r, int x, ex_c_pigment_t ink,
                            int u, int v, int d)
{
    if (d > 4096) {
        if (d > 9600) return;
        int shadow = 4840 + u * 13 + v * 31 - d;
        if (shadow > 0) {
            int a = shadow >> 4;
            r->px[x] = glass_blend565(r->px[x], 0, a > 188 ? 188 : a, r->swap);
        }
        return;
    }
    int shine = 6 - (((u + 23) * (u + 23) + (v + 35) * (v + 35)) >> 7);
    int grain = (int)(ex_c_grain(x, r->y) >> 6) + (int)(ex_c_grain(x >> 2, r->y >> 2) >> 7) - 2;
    int level = 18 - ((u * 7 + v * 11) >> 6) - (d * d >> 20) + grain;
    if (shine > 0) level += shine;
    if (level < 0) level = 0;
    if (level > 31) level = 31;
    uint16_t c = ex_c_inks[ink][level];
    r->px[x] = r->swap ? glass_bswap(c) : c;
}

typedef enum {
    EX_C_BEAD, EX_C_RING, EX_C_HEART, EX_C_LID, EX_C_BLOCK, EX_C_STAR, EX_C_BAND
} ex_c_shape_t;

/* Pressed forms. Shear in both axes approximates a small rotation. */
static void ex_c_press(const ex_row_t *r, int x, int y, int w, int h,
                       ex_c_pigment_t ink, ex_c_shape_t shape, int lean)
{
    int dy = r->y - y;
    if (abs(dy) > h + h / 2) return;
    int span = w + w / 2;
    int lo = x - span < r->lo ? r->lo : x - span;
    int hi = x + span > r->hi ? r->hi : x + span;
    int step = 65536 / w, vy = dy * 64 / h;
    for (int i = lo; i <= hi; ++i) {
        int ux = ((i - x) * step + 512) >> 10;
        int u = ux + ((vy * lean) >> 6), v = vy - ((ux * lean) >> 6);
        int d = u * u + v * v;
        if (shape == EX_C_RING || shape == EX_C_BAND) {
            int q = shape == EX_C_RING ? ((d - 2720) * 3) >> 6 : (d - 3584) >> 3;
            if (abs(q) > 96) continue;
            u = (u * q * 5) >> 8;
            v = (v * q * 5) >> 8;
            d = q * q;
        } else if (shape == EX_C_HEART) {
            int a = abs(u), b = v + 18;
            if (b < 0) {
                int lobe = (a - 28) * 16 / 9;
                int blend = b < -24 ? 64 : (-b * 8) / 3;
                v = (b * 11) >> 3;
                d = v * v + ((lobe * lobe * blend + a * a * (64 - blend)) >> 6);
                u += (((u < 0 ? -lobe : lobe) - u) * blend) >> 6;
            } else {
                d = u * u + ((b * b * (40 + a)) >> 6);
                v = (b * 3) >> 2;
            }
        } else if (shape == EX_C_LID || shape == EX_C_BLOCK) {
            int cut = shape == EX_C_LID ? 16 : -12;
            int edge = 64 + (cut - v) * 4;
            if (shape == EX_C_BLOCK && lean && v > 25) edge = 64 + (v - 46) * 4;
            if (edge > 0) {
                d += (edge * edge * 3) >> 2;
                v = v > 25 ? edge : -edge;
            }
        } else if (shape == EX_C_STAR) {
            d += abs(u * v) * 11;
            if (abs(u) < abs(v)) u *= 4;
            else v *= 4;
        }
        ex_c_wax(r, i, ink, u, v, d);
    }
}

static void ex_c_bead(const ex_row_t *r, int x, int y, int w, int h, ex_c_pigment_t ink)
{
    ex_c_press(r, x, y, w, h, ink, EX_C_BEAD, 0);
}

/* Roll a rope of clay along a short path. Accumulate the nearest offset
 * along this scanline only, so the joins share a single continuous bevel. */
typedef struct { int8_t x, y; } ex_c_point_t;
static void ex_c_roll(const ex_row_t *r, int x, int y, int radius, ex_c_pigment_t ink,
                      const ex_c_point_t *path, int count)
{
    int dy = r->y - y, margin = radius + radius / 2;
    if (abs(dy) > 64 + margin) return;
    int lo = x - 82 < r->lo ? r->lo : x - 82;
    int hi = x + 82 > r->hi ? r->hi : x + 82;
    if (lo > hi) return;
    ex_c_point_t nearest[165];
    memset(nearest, 0x7f, (size_t)(hi - lo + 1) * sizeof(nearest[0]));
    for (int j = 1; j < count; ++j) {
        int ax = path[j-1].x, ay = path[j-1].y, bx = path[j].x, by = path[j].y;
        if (dy < (ay < by ? ay : by) - margin || dy > (ay > by ? ay : by) + margin) continue;
        int dx = bx - ax, sy = by - ay, inv = 65536 / (dx * dx + sy * sy);
        int start = x + (ax < bx ? ax : bx) - margin, end = x + (ax > bx ? ax : bx) + margin;
        if (start < lo) start = lo;
        if (end > hi) end = hi;
        for (int i = start; i <= end; ++i) {
            int a = i - x - ax, b = dy - ay;
            int t = (a * dx + b * sy) * inv;
            if (t < 0) t = 0;
            if (t > 65536) t = 65536;
            a -= (t * dx + 32768) >> 16;
            b -= (t * sy + 32768) >> 16;
            ex_c_point_t *n = &nearest[i - lo];
            if (a * a + b * b < n->x * n->x + n->y * n->y) {
                n->x = a;
                n->y = b;
            }
        }
    }
    int scale = 16384 / radius;
    for (int i = lo; i <= hi; ++i) {
        ex_c_point_t n = nearest[i - lo];
        if (n.x == 127) continue;
        int u = n.x * scale >> 8, v = n.y * scale >> 8;
        ex_c_wax(r, i, ink, u, v, u * u + v * v);
    }
}

/* A toy radar. The rotating pointer is centred halfway along its length
 * to stay within the same short rope workspace as the eyebrows. */
static void ex_c_scan(const ex_row_t *r, const ex_pose_t *p)
{
    int x = p->cx, y = p->cy;
    int a = (int)(p->ms * 27u & 65535);
    int u = (47 * glass_sin_q15(a + 16384)) >> 15;
    int v = (47 * glass_sin_q15(a)) >> 15;
    ex_c_bead(r, x, y, 124, 124, EX_C_PLUM);
    ex_c_press(r, x, y, 130, 130, EX_C_SEA, EX_C_BAND, 0);
    ex_c_press(r, x, y, 78, 78, EX_C_BLUE, EX_C_BAND, 0);
    ex_c_press(r, x, y, 40, 40, EX_C_BLUE, EX_C_BAND, 0);
    for (int i = 0; i < 3; ++i) {
        int angle = 11300 + i * 23000;
        int rad = i == 2 ? 55 : 96;
        int px = x + ((rad * glass_sin_q15(angle + 16384)) >> 15);
        int py = y + ((rad * glass_sin_q15(angle)) >> 15);
        int size = 17 - ((a - angle) & 65535) / 6144;
        ex_c_bead(r, px, py, size, size, EX_C_GOLD);
    }
    const ex_c_point_t arm[] = {{-u,-v},{u,v}};
    ex_c_roll(r, x + u, y + v, 7, EX_C_LIME, arm, 2);
    ex_c_bead(r, x, y, 16, 16, EX_C_PEARL);
}

static void ex_c_jaw(const ex_row_t *r, int x, int y, int h)
{
    ex_c_press(r, x, y - h / 3, 66, h, EX_C_PLUM, EX_C_LID, 0);
    ex_c_bead(r, x, y + h / 2, 31, 13, EX_C_ROSE);
    ex_c_bead(r, x, y - 6, 57, 10, EX_C_PEARL);
}

static void ex_clay(const ex_row_t *r, const ex_pose_t *p)
{
    static const ex_c_point_t grin[] = {{-30,-7},{-24,1},{-15,7},{-5,10},{5,10},{16,7},{24,1},{30,-8}};
    static const ex_c_point_t small[] = {{-23,8},{-16,2},{-6,-2},{5,-4},{16,-3}};
    static const ex_c_point_t brow[] = {{-46,5},{-35,-4},{-24,-8},{-12,-8},{-3,-6},{11,0},{25,3},{34,2},{42,-4}};
    static const ex_c_point_t raised[] = {{-43,6},{-27,-4},{-14,-10},{-1,-12},{11,-11},{22,-7},{33,1},{41,10}};
    static const ex_c_point_t furrow[] = {{-43,-4},{-29,-8},{-16,-8},{-3,-4},{17,5},{29,7},{37,4},{41,-4}};
    static const ex_c_point_t arch[] = {{-48,24},{-45,9},{-39,-6},{-31,-17},{-21,-24},{-10,-28},{1,-29},
                                       {12,-28},{24,-23},{34,-15},{42,-3},{47,11},{50,25}};
    static const ex_c_point_t nap[] = {{-53,-15},{-46,-2},{-37,9},{-26,16},{-13,20},{0,21},{13,20},{25,16},
                                      {36,9},{45,-1},{54,-16}};
    static const ex_c_point_t smirk[] = {{-32,7},{-21,10},{-9,11},{3,10},{15,5},{25,-2},{34,-13}};
    static const ex_c_point_t spiral[] = {
        {2,29},{15,26},{25,19},{31,10},{32,-1},{28,-12},{20,-21},{9,-26},{-5,-27},{-18,-24},
        {-28,-16},{-33,-6},{-33,4},{-28,13},{-19,19},{-9,21},{2,19},{12,14},{17,6},{17,-2},
        {12,-10},{5,-14},{-4,-14},{-12,-11},{-17,-5},{-17,2},{-12,7},{-6,8},{0,6},{3,1}
    };
    static const ex_c_point_t zed[] = {{-18,-21},{17,-23},{-16,21},{21,19}};
    static const ex_c_point_t tiny_zed[] = {{-13,-13},{10,-15},{-11,14},{14,12}};
    static const ex_c_point_t lid_l[] = {{-62,-15},{-40,-13},{-13,-9},{11,-4},{34,2},{59,10}};
    static const ex_c_point_t lid_r[] = {{-59,10},{-35,2},{-10,-5},{14,-10},{40,-14},{62,-17}};
    static const ex_c_point_t proud_l[] = {{-39,-13},{-12,-7},{12,1},{40,11}};
    static const ex_c_point_t proud_r[] = {{-41,13},{-20,2},{2,-7},{22,-13},{40,-15}};
    static const ex_c_point_t check[] = {{-43,1},{-15,31},{44,-39}};
    static const ex_c_point_t laugh_l[] = {{-37,-38},{35,1},{-35,34}};
    static const ex_c_point_t laugh_r[] = {{37,-38},{-35,1},{35,34}};
    static const ex_c_point_t five[] = {
        {0,-50},{14,-16},{51,-15},{21,8},{32,43},{0,22},
        {-32,43},{-21,8},{-51,-15},{-14,-16},{0,-50}
    };
    int cx = p->cx, cy = p->cy, tilt = p->tilt, gaze = p->gaze;
    int bob = glass_sin_q15(p->ms * 32u) >> 12;
    int pop = p->beat / 32, blink = p->blink;
    ex_c_set(r, p->caption);
    if (p->caption && r->y >= 350) return;

#define EX_C_ROPE(x,y,rad,ink,path) ex_c_roll(r, (x), (y), (rad), (ink), path, sizeof(path)/sizeof((path)[0]))
    /* Keep the blue bead eyes and peach cheeks across live reactions.
     * The standalone cards below can use the entire stage for a symbol. */
    if (p->companion) {
        const ex_mood_t m = p->mood;
        for (int s = -1; s <= 1; s += 2) {
            int x = cx + s * 81, y = cy + s * tilt - 9;
            if (m == EX_SLEEPY) {
                EX_C_ROPE(x,y,12,EX_C_SKY,nap);
            } else if (m == EX_HAPPY || m == EX_LAUGHING || (m == EX_WINK && s > 0)) {
                EX_C_ROPE(x,y,12,EX_C_SKY,arch);
            } else if (m == EX_LOVE) {
                ex_c_press(r,x,y,50,50,EX_C_ROSE,EX_C_HEART,s*10);
            } else {
                int h = m == EX_PROUD || m == EX_WORKING || m == EX_SCANNING ? 42 :
                        m == EX_CURIOUS ? 58 + s * 11 : 72;
                h -= ((h-9)*blink) >> 8;
                ex_c_bead(r,x,y,47,h,EX_C_SKY);
                if (h > 26) ex_c_bead(r,x-15+gaze,y-h/3+p->gaze_y,15,h/4,EX_C_PEARL);
            }
            ex_c_bead(r,cx+s*132,cy+82+s*tilt,30,20,EX_C_PEACH);
            if (m == EX_PARTY || m == EX_SUCCESS)
                ex_c_press(r,x+s*55,y-64+bob,21,24,EX_C_GOLD,EX_C_STAR,0);
        }
        if (m == EX_THINKING || m == EX_WORKING)
            for (int i = 0; i < 3; ++i)
                ex_c_bead(r,cx+33+i*27,cy-104-i*6+(glass_sin_q15(p->ms*55u-i*12000u)>>13),
                          7+i,7+i,EX_C_PEARL);
        if (m == EX_CURIOUS || m == EX_ALERT)
            EX_C_ROPE(cx+81,cy-105,9,EX_C_SKY,raised);
        if (p->speaking || m == EX_LAUGHING) {
            ex_c_jaw(r,cx,cy+73,p->speaking ? 22+p->amp/10 : 46+bob);
        } else if (m == EX_OOPS || m == EX_ALERT) {
            ex_c_press(r,cx,cy+76,22,26,EX_C_SKY,EX_C_RING,0);
        } else if (m == EX_PROUD || m == EX_WINK) {
            EX_C_ROPE(cx,cy+88,9,EX_C_SKY,smirk);
        } else {
            EX_C_ROPE(cx,cy+88,9,EX_C_SKY,grin);
        }
        return;
    }
    switch (p->mood) {
    case EX_HELLO:
    case EX_CURIOUS: {
        bool curious = p->mood == EX_CURIOUS;
        ex_c_pigment_t ink = curious ? EX_C_SEA : EX_C_SKY;
        for (int s = -1; s <= 1; s += 2) {
            int x = cx + s * 81 + gaze;
            int y = cy + s * tilt + (curious ? 13 : -9);
            int w = (curious ? (s < 0 ? 39 : 55) : 47) + blink / 48;
            int h = (curious ? (s < 0 ? 52 : 78) : 72) + p->spring / 48;
            h -= ((h - 9) * blink) >> 8;
            ex_c_bead(r, x, y, w, h, ink);
            if (h > 26 && (!curious || s > 0))
                ex_c_bead(r, x - w / 3 + gaze, y - h / 3, w / 3, h / 4, EX_C_PEARL);
            if (!curious) ex_c_bead(r, cx + s * 132, cy + 82 + s * tilt, 30, 20, EX_C_PEACH);
        }
        if (curious) {
            EX_C_ROPE(cx - 87, cy - 48 - tilt, 10, ink, brow);
            EX_C_ROPE(cx + 83, cy - 94 + tilt - pop, 9, ink, raised);
            EX_C_ROPE(cx + 23 + gaze, cy + 111, 8, ink, small);
        } else {
            EX_C_ROPE(cx, cy + 88, 9, ink, grin);
        }
        break;
    }
    case EX_THINKING: {
        for (int s = -1; s <= 1; s += 2) {
            int x = cx + s * 73, y = cy + 12 + s * tilt;
            int h = 58 - blink / 6;
            ex_c_press(r, x, y, 53, h, EX_C_LILAC, EX_C_BLOCK, s < 0 ? 0 : -2);
            if (h > 27) ex_c_bead(r, x + 18 + gaze, y + 6, 20, h / 3, EX_C_PLUM);
        }
        EX_C_ROPE(cx - 76, cy - 42 + bob / 2, 10, EX_C_LILAC, furrow);
        EX_C_ROPE(cx + 72, cy - 50 - bob / 2, 10, EX_C_LILAC, brow);
        EX_C_ROPE(cx - 3, cy + 106, 8, EX_C_LILAC, small);
        ex_c_bead(r, cx + 133, cy - 39 - bob / 3, 9, 8, EX_C_LILAC);
        ex_c_bead(r, cx + 147, cy - 65 - bob / 2, 13, 12, EX_C_LILAC);
        EX_C_ROPE(cx + (p->caption ? 98 : 108), cy - (p->caption ? 107 : 113) - bob, 7, EX_C_LILAC, spiral);
        break;
    }
    case EX_HAPPY:
        for (int s = -1; s <= 1; s += 2) {
            EX_C_ROPE(cx + s * 92, cy - 21 + s * tilt, 14 + pop / 4, EX_C_LIME, arch);
            ex_c_bead(r, cx + s * 145, cy + 61 + s * tilt, 31 + pop / 3, 21, EX_C_ROSE);
        }
        EX_C_ROPE(cx, cy + 75, 10, EX_C_LIME, grin);
        break;
    case EX_PROUD:
        for (int s = -1; s <= 1; s += 2) {
            int x = cx + s * 88, y = cy - 17 + s * tilt / 3;
            int h = 119 - blink / 3;
            ex_c_press(r, x, y - h / 3, 69, h, EX_C_GOLD, EX_C_LID, -s * 8);
            ex_c_press(r, cx + s * 154, cy - s * 95, 11 + p->twinkle + s * bob / 2,
                       16 + p->twinkle + s * bob / 2, EX_C_GOLD, EX_C_STAR, 0);
            if (s < 0) {
                EX_C_ROPE(x, y, 9, EX_C_HONEY, lid_l);
                EX_C_ROPE(x, y - 48, 8, EX_C_HONEY, proud_l);
            } else {
                EX_C_ROPE(x, y, 9, EX_C_HONEY, lid_r);
                EX_C_ROPE(x, y - 47 - pop, 8, EX_C_HONEY, proud_r);
            }
        }
        EX_C_ROPE(cx + 11 + gaze, cy + 79, 8, EX_C_HONEY, smirk);
        break;
    case EX_OOPS:
        for (int s = -1; s <= 1; s += 2) {
            int x = cx + s * 95, y = cy - 21 + s * tilt;
            int h = 76 + pop / 2 - blink / 4;
            ex_c_press(r, x, y, 75, h, EX_C_CORAL, EX_C_RING, 0);
            if (h > 28) ex_c_bead(r, x - s * 15 + gaze, y + 4, 18, h / 4, EX_C_PEARL);
        }
        ex_c_press(r, cx, cy + 91, 34, 40 + pop, EX_C_CORAL, EX_C_RING, 0);
        break;
    case EX_SLEEPY:
        for (int s = -1; s <= 1; s += 2)
            EX_C_ROPE(cx + s * 94, cy + s * tilt / 2, 14, EX_C_BLUE, nap);
        EX_C_ROPE(cx, cy + 67, 7, EX_C_BLUE, grin);
        EX_C_ROPE(cx + 84 + bob / 2, cy - 76 - bob, 6, EX_C_BLUE, tiny_zed);
        EX_C_ROPE(cx + (p->caption ? 114 : 133) + bob, cy - (p->caption ? 115 : 123) - bob, 8, EX_C_BLUE, zed);
        break;
    case EX_LOVE:
        ex_c_press(r, cx - 74, cy - 21 + tilt, 94 + pop, 89 + pop, EX_C_ROSE, EX_C_HEART, -18 + tilt);
        ex_c_press(r, cx + 83, cy + 56 - tilt, 71 + pop, 69 + pop, EX_C_ROSE, EX_C_HEART, 22 - tilt);
        ex_c_press(r, cx + 88, cy - 94 - bob, 37 + pop / 2, 36 + pop / 2, EX_C_ROSE, EX_C_HEART, 21 + tilt);
        ex_c_press(r, cx - 120, cy + 98 + bob, 28 + pop / 2, 27 + pop / 2, EX_C_ROSE, EX_C_HEART, -24 - tilt);
        break;
    case EX_LISTENING:
        if (r->y < cy - 6)
            ex_c_press(r, cx, cy + 7, 148, 127, EX_C_SKY, EX_C_BAND, 0);
        for (int s = -1; s <= 1; s += 2) {
            int x = cx + s * 63, y = cy - 11 + s * tilt;
            int h = 58 - blink / 6;
            ex_c_bead(r, cx + s * 148, cy - 7, 28, 49, EX_C_BLUE);
            ex_c_bead(r, cx + s * 132, cy - 6, 18, 53, EX_C_SKY);
            ex_c_bead(r, cx + s * 166, cy - 6, 9, 23 + bob, EX_C_PEARL);
            ex_c_bead(r, x + gaze, y, 38, h, EX_C_SEA);
            if (h > 23) ex_c_bead(r, x + gaze - 12, y - h / 3, 13, h / 4, EX_C_PEARL);
        }
        for (int i = -4; i <= 4; ++i) {
            int wave = abs(glass_sin_q15(p->ms * 72u + i * 6021u));
            int h = 9 + ((wave * (29 - abs(i) * 5)) >> 15);
            ex_c_bead(r, cx + i * 21, cy + 87, 8, h, EX_C_SKY);
        }
        break;
    case EX_SCANNING:
        ex_c_scan(r, p);
        break;
    case EX_WINK: {
        int h = 71 - blink / 5;
        ex_c_bead(r, cx - 82 + gaze, cy - tilt - 9, 48, h, EX_C_GOLD);
        if (h > 25) ex_c_bead(r, cx - 96 + gaze, cy - tilt - h / 3 - 9, 16, h / 4, EX_C_PEARL);
        EX_C_ROPE(cx + 81, cy + tilt - pop, 13, EX_C_HONEY, arch);
        ex_c_press(r, cx + 119, cy - 82 - bob, 23 + pop, 31 + pop, EX_C_GOLD, EX_C_STAR, 0);
        ex_c_press(r, cx + 72, cy - 98 + bob, 12, 16, EX_C_PEARL, EX_C_STAR, 0);
        ex_c_bead(r, cx + 129, cy + 70, 30, 18, EX_C_ROSE);
        ex_c_bead(r, cx - 131, cy + 78, 30, 18, EX_C_ROSE);
        EX_C_ROPE(cx + 10, cy + 84, 9, EX_C_HONEY, smirk);
        break;
    }
    case EX_LAUGHING:
        EX_C_ROPE(cx - 86, cy - 24 - tilt, 15, EX_C_HONEY, laugh_l);
        EX_C_ROPE(cx + 86, cy - 24 + tilt, 15, EX_C_HONEY, laugh_r);
        for (int s = -1; s <= 1; s += 2) {
            int phase = (int)((p->ms + 175u * (s + 1)) % 800u) / 20;
            int x = cx + s * (121 + phase / 2), y = cy + 52 + phase;
            int size = 16 - phase / 5;
            ex_c_press(r, x, y, size, size + 8, EX_C_SKY, EX_C_BEAD, -s * 27);
            ex_c_bead(r, x - 4, y - 7, 5, 6, EX_C_PEARL);
        }
        ex_c_jaw(r, cx, cy + 61, 76 + pop + bob * 2);
        break;
    case EX_ALERT:
        for (int s = -1; s <= 1; s += 2) {
            int x = cx + 85 * s, y = cy - 11 + s * tilt;
            ex_c_bead(r, x, y, 56 + pop, 58 + pop, EX_C_CORAL);
            ex_c_bead(r, x - s * 6, y, 29, 37, EX_C_PEARL);
            ex_c_bead(r, x - s * 7, y + 2, 13, 21, EX_C_PLUM);
            if (s < 0) {
                EX_C_ROPE(x, y - 86 - pop, 10, EX_C_CORAL, proud_l);
            } else {
                EX_C_ROPE(x, y - 86 - pop, 10, EX_C_CORAL, proud_r);
            }
        }
        ex_c_bead(r, cx, cy + 51 - pop, 15, 36, EX_C_GOLD);
        ex_c_bead(r, cx, cy + 107 - pop, 15, 15, EX_C_GOLD);
        break;
    case EX_WORKING:
        for (int s = -1; s <= 1; s += 2) {
            int x = cx + s * 79, y = cy - 17 + s * tilt;
            if (abs(r->y - y) > 82) continue;
            int spin = s * (int)(p->ms * 17u & 65535u) + (s > 0 ? 4096 : 0);
            for (int i = 0; i < 8; ++i) {
                int a = spin + i * 8192;
                int u = (56 * glass_sin_q15(a + 16384)) >> 15;
                int v = (56 * glass_sin_q15(a)) >> 15;
                ex_c_bead(r, x + u, y + v, 15, 15, EX_C_LILAC);
            }
            ex_c_press(r, x, y, 55, 55, EX_C_LILAC, EX_C_RING, 0);
            ex_c_bead(r, x, y, 23, 23, EX_C_GOLD);
            ex_c_bead(r, x + (glass_sin_q15(spin) >> 12), y - 5, 6, 6, EX_C_PEARL);
        }
        for (int i = -2; i <= 2; ++i) {
            int q = ex_pulse((int)(p->ms % 1300u), 160 * (i + 2), 160, 80, 360);
            int size = 9 + q / 56;
            ex_c_bead(r, cx + i * 33, cy + 90 - q / 19, size, size, EX_C_LILAC);
        }
        break;
    case EX_SUCCESS:
        for (int s = -1; s <= 1; s += 2) {
            int x = cx + s * 84, y = cy - 11 + s * tilt;
            EX_C_ROPE(x, y - pop, 15, EX_C_LIME, check);
            ex_c_press(r, x + 10 * s, y - 86 - bob * s, 16 + pop, 23 + pop, EX_C_GOLD, EX_C_STAR, 0);
            ex_c_press(r, x + 54 * s, y + 78 + bob * s, 20, 26, EX_C_PEARL, EX_C_STAR, 0);
        }
        EX_C_ROPE(cx, cy + 72, 12, EX_C_LIME, nap);
        break;
    case EX_PARTY: {
        static const ex_c_pigment_t candy[] = {EX_C_SKY, EX_C_GOLD, EX_C_LIME, EX_C_LILAC, EX_C_ROSE};
        for (int i = 0; i < 15; ++i) {
            int a = i * 4369 + (int)(p->ms * 4u & 65535);
            int x = cx + ((174 * glass_sin_q15(a + 16384)) >> 15);
            int y = cy + ((129 * glass_sin_q15(a)) >> 15);
            if (y > cy + 99 && abs(x - cx) < 81) continue;
            ex_c_press(r, x, y, 7, 13, candy[i % 5], EX_C_BEAD, glass_sin_q15(a * 7) >> 10);
        }
        for (int s = -1; s <= 1; s += 2) {
            int x = cx + s * 82, y = cy - 18 + s * (tilt + bob);
            ex_c_bead(r, x, y, 31, 31, EX_C_ROSE);
            EX_C_ROPE(x, y, 12 + pop / 4, EX_C_ROSE, five);
            ex_c_press(r, x, y, 13, 17, EX_C_PEARL, EX_C_STAR, 0);
        }
        ex_c_jaw(r, cx, cy + 69, 72 + pop);
        break;
    }
    default: break;
    }
#undef EX_C_ROPE
}
