/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Ink on a warm paper disc. The character moves independently of the paper.
 * Paint in scan order, with no path cache or scratch image between strips.
 */
enum {
    EX_V_INK = 0x1082, EX_V_WHITE = 0xfffd, EX_V_CREAM = 0xff79,
    EX_V_BLUSH = 0xeb0b, EX_V_ROSE = 0xf2cd, EX_V_WINE = 0xb987
};

/* Pressure-tapered pen stroke. Step the quadratic and its first difference
 * in Q14, so a long arch costs only additions between the inked pixels. */
static void ex_v_bow(const ex_row_t *r, int x, int y, int end, int ey,
                     int bend, int weight, uint16_t ink)
{
    if (r->y < (y < ey ? y : ey) + (bend < 0 ? bend : 0) - weight ||
        r->y > (y > ey ? y : ey) + (bend > 0 ? bend : 0) + weight) return;
    if (x > end) {
        int a = x, b = y;
        x = end; y = ey; end = a; ey = b;
    }
    const int n = end - x;
    if (n <= 0) return;
    const int q = 65536 * bend / (n * n);
    int dy = (ey - y) * 16384 / n + q * (n - 1);
    int v = (y - r->y) * 16384 - 8192;
    const int step = 256 * weight / n;
    int pen = 128 * weight;
    for (int i = 0; i < n; ++i, ++x) {
        const int a = pen + 128 - (abs(v) >> 6);
        if (a > 0 && x >= r->lo && x <= r->hi)
            r->px[x] = glass_blend565(r->px[x], ink, a >= 255 ? 255 : a, r->swap);
        pen += i < n / 2 ? step : -step;
        v += dy;
        dy -= 2 * q;
    }
}

/* A steep stroke, also used for the lines radiating from an idea. */
static void ex_v_line(const ex_row_t *r, int x, int y, int dx, int dy, int w, uint16_t c)
{
    if (abs(dx) > abs(dy)) {
        ex_v_bow(r, x, y, x + dx, y + dy, 0, w, c);
    } else if (dy && abs(2 * (r->y - y) + 1 - dy) < abs(dy)) {
        ex_span(r, x + (r->y - y) * dx / dy, w * 16, c);
    }
}

static void ex_v_heart(const ex_row_t *r, int x, int y, int a, int side, uint16_t c)
{
    /* Tilt each tip in towards the nose. Join the lobes at their widest
     * latitude, then accelerate to a point. */
    const int dy = r->y - y + a;
    if (dy < -a || dy >= 3 * a) return;
    x += side * (a - dy) / 6;
    if (dy < 0) {
        ex_oval(r, x - a, y - a, a, a, c);
        ex_oval(r, x + a, y - a, a, a, c);
    } else {
        const int t = (dy * 256 + 128) / (3 * a);
        ex_span(r, x, (a * (65536 - ((t * t * (448 - 3 * t / 4)) >> 8))) >> 11, c);
    }
}

static void ex_v_eye(const ex_row_t *r, const ex_pose_t *p, int side)
{
    const ex_mood_t m = p->mood;
    const bool large = !p->caption;
    const int d = large ? 64 : 53;
    const int x = p->cx + side * d, y = p->cy - d / 3 + side * p->tilt;
    const int lift = p->twinkle - 12;
    const int w = (large ? 37 : 31) + (m == EX_OOPS || m == EX_SLEEPY ? 8 :
                  m == EX_CURIOUS ? 4 * side : 0);
    const int h = (large ? 58 : 48) + (m == EX_CURIOUS ? 6 * side : 0);
    if (r->y < y - h - 55 || r->y > y + h + 30) return;
    const int by = y - h - 13 - p->spring / 64;
    if (m == EX_ALERT || m == EX_WORKING) {
        const int v = m == EX_WORKING ? by + 23 : by;
        ex_v_bow(r, x-side*30, v+10, x+side*28, v-6-lift, -3, 6, EX_V_INK);
    } else if (m == EX_CURIOUS || m == EX_THINKING || m == EX_PROUD) {
        if (side < 0) {
            ex_v_bow(r, x - w - 5, by + 13, x + w + 2, by + 21 + lift, -4, 6, EX_V_INK);
            ex_v_line(r, x + w + 11, by + 9, -3, 12, 1, EX_V_INK);
        } else {
            ex_v_bow(r, x - w + 2, by, x + w - 3, by + 3, -18 - lift, 5, EX_V_INK);
        }
    } else if (m == EX_SLEEPY || m == EX_OOPS) {
        ex_v_bow(r, x - side * 21, by - 9, x + side * 22, by + 7 + lift, 4, 4, EX_V_INK);
    } else {
        ex_v_bow(r, x - side * 20, by, x + side * 24, by + 9, -11, 4, EX_V_INK);
    }

    if (m == EX_SUCCESS) {
        const int u = x - side*2, v = y + 20 - p->beat/38;
        for (int k = 10; k >= 5; k -= 5) {
            const uint16_t ink = k == 10 ? EX_V_INK : 0x350b;
            ex_v_line(r, u-26, v-19, 18, 19, k, ink);
            ex_v_line(r, u-8, v, 35, -47, k, ink);
            ex_oval(r, u-8, v, k, k, ink);
            ex_oval(r, u-26, v-19, k, k, ink);
            ex_oval(r, u+27, v-47, k, k, ink);
        }
    } else if (m == EX_LAUGHING) {
        const int v = y - 6 + side*lift;
        for (int j = -1; j <= 1; j += 2)
            ex_v_bow(r, x-side*w, v+2, x+side*(w-2), v+j*(21-p->beat/60),
                     -j*4, 6, EX_V_INK);
        const int t = (int)((p->ms + (side+1)*170u) % 730u) * 50 / 730;
        const int u = x + side*(w+12+t/3), ty = v + 25 + t*t/40;
        const int a = 12 - t/7;
        ex_oval(r, u, ty, a+2, a+4, EX_V_INK);
        ex_oval(r, u, ty, a, a+2, 0x5e7c);
        ex_oval(r, u-2, ty-3, 2, 3, EX_V_WHITE);
    } else if (m == EX_LOVE) {
        const int a = (large ? 24 : 20) + p->beat / 90;
        ex_v_heart(r, x, y, a + 2, side, EX_V_INK);
        ex_v_heart(r, x, y, a, side, EX_V_WINE);
        ex_v_heart(r, x, y - 2, a - 1, side, EX_V_ROSE);
        ex_oval(r, x - a + side * 5, y - a - 6, 7, 8, 0xff3b);
        ex_oval(r, x - a - 6 + side * 5, y - a + 6, 3, 3, 0xff9d);
        ex_v_line(r, x + side * (2*a+3), y - 26, side * 14, -19, 3, EX_V_ROSE);
        ex_v_line(r, x + side * (2*a+8), y - 16, side * 16, -6, 2, EX_V_ROSE);
    } else if (m == EX_HAPPY || (m == EX_WINK && side > 0) || m == EX_PARTY) {
        const int b = y + 1 - p->beat / 55;
        ex_v_bow(r, x - w, b, x + w, b, -22, 8, EX_V_INK);
        ex_v_bow(r, x, b - 10, x - side * w, b, -3, 2, EX_V_INK);
        for (int i = 0; i < 2; ++i)
            ex_v_bow(r, x + side * (w + 8), b - 4 - i * 6,
                     x + side * (w + 25), b - 3 - i * 11, -3, 2, EX_V_INK);
    } else {
        const int hh = h - (h - 4) * p->blink / 256;
        const bool droop = m == EX_SLEEPY || m == EX_PROUD;
        const bool wide = m == EX_OOPS || m == EX_ALERT;
        const int dy = r->y - y;
        if (wide || m == EX_SLEEPY)
            ex_oval(r, x, y + hh / 4, w - 3, hh - 1, 0xd611);
        ex_oval(r, x, y, w, hh, EX_V_INK);
        if (hh > 7 && abs(dy) <= hh - 5) {
            ex_oval(r, x, y, w - 5, hh - 5, EX_V_WHITE);
            /* Clip moving pupils and lids to the inside of the ink contour. */
            const int span = surface_isqrt((hh - 5)*(hh - 5) - dy*dy) * (w - 5) / (hh - 5);
            ex_row_t eye = *r;
            if (eye.lo < x - span) eye.lo = x - span;
            if (eye.hi > x + span - 1) eye.hi = x + span - 1;
            const int px = x + p->gaze - side * (m == EX_CURIOUS ? 15 : wide ? 9 : 4) +
                           (m == EX_SCANNING ? (glass_sin_q15(p->ms*29u) >> 12) : 0);
            const int py = y + (m == EX_THINKING ? -hh/3 : m == EX_SLEEPY ? hh/4 : hh/9);
            const int pw = wide ? w / 3 : w * 9 / 16;
            const int ph = wide ? hh * 2 / 5 : hh * 7 / 10;
            ex_oval(&eye, px, py, pw, ph, EX_V_INK);
            if (wide) {
                ex_oval(&eye, px - 3, py - ph/3, 3, 5, EX_V_WHITE);
            } else if (abs(r->y - py) < ph / 3) {
                /* A wedge out of the iris, the pie cut in a 1930s cel. */
                const int cut = (px + 2 - abs(r->y - py) * 2);
                ex_row_t pie = eye;
                if (pie.hi > cut) pie.hi = cut;
                ex_oval(&pie, px, py, pw, ph, EX_V_WHITE);
            }
            if (droop) {
                const int lid = y + (m == EX_SLEEPY ? 6 + lift : -6);
                const int slope = m == EX_SLEEPY ? 12 : 4;
                const int edge = x + side * (r->y - lid) * w / slope;
                if (side > 0 && edge > eye.lo) eye.lo = edge;
                if (side < 0 && edge < eye.hi) eye.hi = edge;
                if (eye.lo <= eye.hi)
                    ex_oval(&eye, x, y, w - 5, hh - 5, m == EX_SLEEPY ? 0xce17 : 0xe652);
                ex_v_bow(r, x - side * (w + 5), lid - slope, x + side * (w + 5),
                         lid + slope, 0, 5, EX_V_INK);
            }
        }
        if (!wide && m != EX_SLEEPY && hh > 15) {
            const int cheek = y + hh * 3 / 4;
            ex_oval(r, x, cheek + 19, w + 1, 20, EX_V_CREAM);
            ex_v_bow(r, x - side * w, cheek + 11, x + side * w, cheek + 5, -8, 3, EX_V_INK);
        }
    }
    if (m == EX_LOVE || m == EX_HAPPY || m == EX_SUCCESS || (m == EX_WINK && side > 0)) {
        const int bx = x + side * 31, b = y + (m == EX_LOVE ? h+6 : 28);
        ex_halo(r, bx, b, 34, 19, EX_V_ROSE, 108);
        for (int j = -1; j <= 1; ++j)
            ex_v_line(r, bx + j * 10 - 5, b + 7, 10, -14, 2, EX_V_BLUSH);
    }
}

static void ex_v_mouth(const ex_row_t *r, const ex_pose_t *p)
{
    const ex_mood_t m = p->mood;
    const int x = p->cx + p->gaze / 2, y = p->cy + (p->caption ? 44 : 55);
    if (r->y < y - 51 || r->y > y + 88) return;
    const bool laugh = m == EX_HAPPY || m == EX_LAUGHING || m == EX_SUCCESS;
    if (m != EX_LOVE && m != EX_OOPS && m != EX_SLEEPY && m != EX_ALERT) {
        const int nose = y - (laugh ? 41 : 23);
        if (abs(r->y - nose) <= 16)
            glass_arc_row(r->px, r->y, r->lo, r->hi, x*16, nose*16,
                          144, 216, laugh ? 31744 : 38100,
                          laugh ? 34816 : 47400, EX_V_INK, 255, r->swap);
    }
    if (p->speaking) {
        const int h = 6 + (p->amp >> 4);
        ex_oval(r, x, y+18, 43, h, EX_V_INK);
        ex_oval(r, x, y+18+h/2, 21, h/3, EX_V_ROSE);
    } else if (m == EX_WORKING) {
        ex_oval(r, x, y+15, 40, 17, EX_V_INK);
        ex_oval(r, x, y+15, 35, 12, EX_V_WHITE);
        ex_v_bow(r, x-36, y+12, x+36, y+12, 4, 2, EX_V_INK);
        for (int i = -1; i <= 1; ++i)
            ex_v_line(r, x+17*i, y+4, 0, 22, 1, EX_V_INK);
    } else if (m == EX_PARTY || m == EX_ALERT) {
        const int a = m == EX_PARTY ? 14 : 20 + p->beat/48;
        ex_oval(r, x, y+16, a, a+4, EX_V_INK);
        ex_oval(r, x, y+19, a-7, a-5, m == EX_PARTY ? EX_V_ROSE : EX_V_WINE);
    } else if (m == EX_PROUD || m == EX_CURIOUS || m == EX_WINK || m == EX_LISTENING) {
        const int w = m == EX_CURIOUS ? 41 : 59;
        ex_v_bow(r, x - w, y, x + w - 12, y + 18, 14 + p->beat / 64, 4, EX_V_INK);
        ex_v_bow(r, x - w - 8, y + 8, x - w + 12, y - 4, -4, 3, EX_V_INK);
        ex_v_bow(r, x - 24, y + 40, x + 13, y + 41, 4, 2, EX_V_INK);
    } else if (m == EX_THINKING || m == EX_SCANNING) {
        ex_v_bow(r, x - 20, y + 6, x + 14, y + 5, -7, 3, EX_V_INK);
    } else if (m == EX_OOPS || m == EX_SLEEPY) {
        const bool shock = m == EX_OOPS;
        const int h = shock ? 33 + p->spring / 52 : 14 + p->twinkle / 3;
        const int v = y + (shock ? 19 : 24);
        const int w = shock ? 30 : 24;
        ex_oval(r, x, v, w, h, EX_V_INK);
        ex_oval(r, x, v + h/2, w/2, h/4, EX_V_ROSE);
        if (shock) ex_v_bow(r, x - 13, v + h + 8, x + 13, v + h + 8, -3, 2, EX_V_INK);
    } else {
        /* The smile opens from the corners. A second, shallow parabola
         * scoops out the top lip and leaves a curved band of teeth. */
        const int w = (laugh ? 76 : m == EX_LOVE ? 44 : 52) + (p->caption ? 0 : 9);
        const int v = y - (m == EX_SUCCESS ? 22 : laugh ? 33 : 0);
        const int h = (laugh ? 69 : 46) + p->beat / 36 + (p->caption ? 0 : 7) +
                      (m == EX_LAUGHING ? 20 + (glass_sin_q15(p->ms*147u) >> 12) : 0);
        const int d = r->y - v, lip = laugh ? 12 : 8;
        if (d >= 0 && d < h) {
            const int a = surface_isqrt((h*h - d*d)*256) * w / h;
            const int b = d < lip ? surface_isqrt((lip - d)*256*256 / lip) * w / 16 : 0;
            ex_span(r, x, a, EX_V_INK);
            if (laugh && d >= 7 && d < 28) {
                ex_span(r, x, surface_isqrt((28 - d)*256*256 / 21) * (w-13) / 16, EX_V_WHITE);
                if (d < lip + 5)
                    ex_span(r, x, surface_isqrt((lip + 5 - d)*256*256 / (lip-2)) * (w-13) / 16,
                            EX_V_INK);
            }
            if (b) ex_span(r, x, b, EX_V_CREAM);
            const int t = w / 4;
            for (int s = -1; s <= 1; s += 2)
                ex_oval(r, x + s * (t-3), v + h - 13, t, 8, EX_V_ROSE);
        }
        if (m != EX_LOVE) {
            for (int s = -1; s <= 1; s += 2)
                ex_v_bow(r, x + s*(w-7), v-7, x + s*(w+10), v+5, 3, 3, EX_V_INK);
        }
        ex_v_bow(r, x-19, v+h+8, x+19, v+h+8, 5, 2, EX_V_INK);
    }
}

/* Ink the complete silhouette first. The inner pass unites the four
 * rounded finger shapes without seams through the palm. */
static void ex_v_glove(const ex_row_t *r, int x, int y, int side)
{
    if (r->y < y-51) return;
    const bool point = !side;
    const int s = point ? -1 : side;
    const int cuff = x + s*11;
    if (r->y >= y+24)
        ex_span(r, cuff + s*(r->y-y-24)/2, 16*17, EX_V_INK);
    ex_oval(r, cuff, y + 24, 22, 12, EX_V_INK);
    ex_oval(r, cuff, y + 24, 18, 8, 0xe697);
    for (int k = 4; k >= 0; k -= 4) {
        const uint16_t c = k ? EX_V_INK : EX_V_WHITE;
        ex_oval(r, x, y, 25+k, 24+k, c);
        if (point) {
            ex_oval(r, x-12-(r->y-y+18)/4, y-20, 10+k, 20+k, c);
            ex_oval(r, x+24, y-15, 31+k, 10+k, c);
            ex_oval(r, x+20, y+2, 13+k, 9+k, c);
            ex_oval(r, x+16, y+13, 11+k, 8+k, c);
        } else {
            for (int j = -1; j <= 1; ++j)
                ex_oval(r, x + s*(j*14 - (r->y-y)/6), y-21+abs(j)*6, 9+k, 22+k, c);
            ex_oval(r, x + s*(23-(r->y-y)/2), y-1, 8+k, 13+k, c);
        }
    }
    if (point) {
        ex_v_bow(r, x+9, y-2, x+31, y-4, -4, 2, EX_V_INK);
        ex_v_bow(r, x+14, y+8, x+26, y+8, -2, 2, EX_V_INK);
    } else {
        for (int j = -1; j <= 0; ++j)
            ex_v_line(r, x+s*(j*14+13), y-36, -s*4, 24, 2, EX_V_INK);
    }
    for (int j = 0; j < 2; ++j)
        ex_v_line(r, x + s*(5+j*7), y+9, -s*(point ? 8 : -4), -9, 1, EX_V_INK);
}

static void ex_v_idea(const ex_row_t *r, int x, int y, int lift)
{
    if (abs(r->y-y) > 36) return;
    const int a = 15 + (lift + 4) / 3;
    for (int i = -2; i <= 2; ++i) {
        const int dx = i * (abs(i) == 1 ? 17 : 12);
        const int dy = abs(i) == 1 ? 17 : i ? 0 : 24;
        ex_v_line(r, x+dx, y-dy, dx/4, -dy/4, 2, 0xdc25);
    }
    ex_oval(r, x, y+12, 11, 17, EX_V_INK);
    ex_oval(r, x, y, a+3, a+3, EX_V_INK);
    ex_oval(r, x, y, a, a, 0xff07);
    ex_oval(r, x-6, y-6, 4, 5, EX_V_WHITE);
    for (int i = 0; i < 2; ++i) {
        ex_v_line(r, x + (i ? 6 : -6), y, i ? -4 : 4, a, 1, EX_V_INK);
        ex_v_line(r, x-7, y+20+i*4, 14, -2, 1, 0xde99);
    }
    ex_v_bow(r, x-6, y, x+6, y, 4, 1, EX_V_INK);
}

/* Leave the solid middle for the next layer. Only the antialiased joins
 * need overdraw, irrespective of how wide the disc gets at the equator. */
static void ex_v_edge(const ex_row_t *r, int outer, int inner, uint16_t c)
{
    if (outer <= 0) return;
    if (inner < 16) {
        ex_span(r, 233, outer, c);
        return;
    }
    ex_row_t left = *r, right = *r;
    const int a = 233 - (inner >> 4) - 1, b = 233 + (inner >> 4);
    if (left.hi > a) left.hi = a;
    if (right.lo < b) right.lo = b;
    ex_span(&left, 233, outer, c);
    ex_span(&right, 233, outer, c);
}

static void ex_v_headset(const ex_row_t *r, const ex_pose_t *p, int reach)
{
    const int x = p->cx, y = p->cy;
    if (r->y <= y) {
        for (int j = 0; j < 2; ++j)
            glass_arc_row(r->px, r->y, r->lo, r->hi, 16*x, 16*y,
                          16*(reach-5+j*4), 16*(reach+8-j*4),
                          32768, 32768, j ? EX_V_WINE : EX_V_INK, 255, r->swap);
    }
    for (int s = -1; s <= 1; s += 2) {
        const int u = x + s*reach, v = y - 5 + s*(p->twinkle-12);
        ex_oval(r, u, v, 21, 38, EX_V_INK);
        ex_oval(r, u + s*3, v, 13, 32, EX_V_ROSE);
        ex_oval(r, u + s*8, v-8, 4, 12, 0xff5b);
        const int nx = x + s*(reach-26), ny = y + 76 + s*(p->twinkle-12);
        ex_oval(r, nx, ny, 9, 7, EX_V_INK);
        ex_v_line(r, nx+7, ny, 0, -29, 2, EX_V_INK);
        ex_v_bow(r, nx+5, ny-29, nx+20, ny-19, -1, 4, EX_V_INK);
    }
}

static void ex_v_party(const ex_row_t *r, const ex_pose_t *p, int reach)
{
    const int x = p->cx, y = p->cy;
    const int base = y - reach + 51;
    const int d = r->y - base + 57;
    if (d >= 0 && d <= 57) {
        const int u = x + (57-d)/4;
        ex_span(r, u, d*9+28, EX_V_INK);
        ex_span(r, u, d*9-34, d%26 < 13 ? EX_V_ROSE : 0xff06);
    }
    ex_oval(r, x+14, base-56, 10, 10, EX_V_INK);
    ex_oval(r, x+14, base-56, 7, 7, 0x4d99);
    ex_oval(r, x, base, 38, 7, EX_V_INK);
    ex_oval(r, x, base, 34, 4, EX_V_WHITE);
    /* A striped party blower unrolls on the accent. */
    const int h = y + (p->caption ? 60 : 71), w = 50 + p->beat/5;
    const int a = x + p->gaze/2;
    if (abs(r->y-h) < 11) {
        ex_span(r, a+w/2, w*8, EX_V_INK);
        if (abs(r->y-h) < 7) {
            ex_span(r, a+w/2, w*8-42, EX_V_ROSE);
            for (int j = 12; j < w-8; j += 16)
                ex_span(r, a+j+(h-r->y)/2, 49, EX_V_WHITE);
        }
    }
    ex_oval(r, a+w, h-4, 15, 15, EX_V_INK);
    ex_oval(r, a+w, h-4, 11, 11, 0xff06);
    ex_oval(r, a+w, h-4, 5, 5, EX_V_INK);
    static const uint16_t flecks[] = { EX_V_ROSE, 0x3c95, 0xf504 };
    for (int i = 0; i < 12; ++i) {
        const int dy = (int)((p->ms/9u + i*59u) % 198u) - 103;
        const int u = x + (i&1 ? -1 : 1)*(reach-2 + i%3*8 - abs(dy)/6);
        ex_v_line(r, u, y+dy, (i&2) ? 8 : -8, 11, 3, flecks[i%3]);
    }
}

static void ex_vintage(const ex_row_t *row, const ex_pose_t *p)
{
    const int radius = p->caption ? 157 : 192;
    const int dy = row->y - (p->companion ? 182 : p->caption ? 195 : 226);
    if (dy < -radius || dy >= radius) return;
    const int d = dy*16 + 8;
    const int half = surface_isqrt(radius*radius*256 - d*d);
    const int rim = abs(d) < (radius-1)*16 ? surface_isqrt((radius-1)*(radius-1)*256 - d*d) : 0;
    const int inner = abs(d) < (radius-5)*16 ? surface_isqrt((radius-5)*(radius-5)*256 - d*d) : 0;
    ex_v_edge(row, half, rim, 0xce12);
    ex_v_edge(row, rim, inner, 0xf716);
    ex_span(row, 233, inner, EX_V_CREAM);
    ex_row_t paper = *row;
    const int edge = rim/16;
    if (paper.lo < 233-edge) paper.lo = 233-edge;
    if (paper.hi >= 233+edge) paper.hi = 232+edge;
    if (paper.lo > paper.hi) return;
    const ex_row_t *r = &paper;
    const int x = p->cx, y = p->cy, lift = p->twinkle - 12;
    const int reach = p->caption ? 114 : 135;
    ex_v_eye(r, p, -1);
    ex_v_eye(r, p, 1);
    ex_v_mouth(r, p);
    switch (p->mood) {
    case EX_LISTENING:
        ex_v_headset(r, p, reach);
        break;
    case EX_SCANNING: {
        /* A brass magnifier follows the gaze. */
        const int a = p->caption ? 52 : 62;
        const int u = x + a + lift, v = y - a/3 + p->tilt;
        ex_v_line(r, u+32, v+a-14, 31, 53, 11, EX_V_INK);
        ex_v_line(r, u+32, v+a-14, 31, 53, 6, EX_V_WINE);
        for (int j = 0; j < 2; ++j)
            glass_arc_row(r->px, r->y, r->lo, r->hi, u*16, v*16,
                          (a-4+j*4)*16, (a+8-j*4)*16, 0, 65536,
                          j ? 0xfda5 : EX_V_INK, 255, r->swap);
        ex_v_bow(r, u+17, v-32, u+34, v-11, -5, 4, EX_V_WHITE);
        break;
    }
    case EX_ALERT:
        for (int s = -1; s <= 1; s += 2) {
            const int u = x + s*reach, v = y + s*lift;
            ex_v_line(r, u+s*6, v-33, -s*9, 40, 7, EX_V_INK);
            ex_v_line(r, u+s*6, v-30, -s*9, 34, 4, EX_V_ROSE);
            ex_oval(r, u-s*5, v+21, 8, 8, EX_V_INK);
            ex_oval(r, u-s*5, v+21, 5, 5, EX_V_ROSE);
        }
        break;
    case EX_WORKING: {
        const int v = y - reach + 49;
        if (r->y <= v) {
            ex_oval(r, x, v, reach-23, 59, EX_V_INK);
            ex_oval(r, x, v, reach-29, 54, 0xfe25);
            ex_oval(r, x, v-16, 19, 43, EX_V_INK);
            ex_oval(r, x, v-16, 15, 39, 0xff28);
            ex_oval(r, x-42, v-33, 14, 5, EX_V_WHITE);
        }
        ex_oval(r, x, v, reach-11, 12, EX_V_INK);
        ex_oval(r, x, v, reach-17, 7, 0xfda6);
        break;
    }
    case EX_PARTY:
        ex_v_party(r, p, reach);
        break;
    case EX_WINK:
        ex_star(r, x+reach-15, y-55, 27+lift, EX_V_INK);
        ex_star(r, x+reach-15, y-55, 20+lift, 0xfec4);
        ex_star(r, x+reach+5, y-34, 10-lift, EX_V_ROSE);
        break;
    case EX_THINKING:
        ex_v_glove(r, x-36, y + (p->caption ? 85 : 97) + lift, 0);
        ex_v_idea(r, x + reach - 12, y - reach + 50 + lift, lift);
        break;
    case EX_OOPS:
        for (int s = -1; s <= 1; s += 2)
            ex_v_glove(r, x + s*(reach-32), y + reach - 40 - p->spring/30, s);
        for (int i = 0; i < 2; ++i) {
            const int a = 9 - i*3;
            const int tx = x + reach - 8 + i*15;
            const int ty = y - 54 + i*29 + lift*(i+1);
            const int h = r->y - ty;
            if (h < 0 && h > -3*a) ex_span(r, tx, (h+3*a)*16/3, 0x44d9);
            if (h >= 0) ex_oval(r, tx, ty, a, a, 0x44d9);
            ex_oval(r, tx-2, ty-2, 2, 4, EX_V_WHITE);
        }
        break;
    case EX_SLEEPY:
        for (int i = 0; i < 2; ++i) {
            const int w = 8 + 4*i;
            const int a = x + reach - 41 + i*23;
            const int b = y - reach + 31 - i*24 - lift;
            ex_v_line(r, a-w, b, 2*w, -3, 3, EX_V_INK);
            ex_v_line(r, a+w, b-3, -2*w, 2*w, 3, EX_V_INK);
            ex_v_line(r, a-w, b+2*w-3, 2*w, -3, 3, EX_V_INK);
        }
        break;
    case EX_SUCCESS:
    case EX_PROUD:
        for (int s = -1; s <= 1; s += 2) {
            const int a = 20 + s*lift;
            ex_star(r, x + s*reach, y - s*44, a, EX_V_INK);
            ex_star(r, x + s*reach, y - s*44, a-7, 0xfec4);
        }
        break;
    default: break;
    }
}
