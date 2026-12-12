/* SPDX-License-Identifier: Apache-2.0
 * Cyber celebrations. All geometry is local to this row, including the
 * cut-outs in the stars and the moving tongue inside the laugh. */

/* Draw both outer strokes before their cores so the joint stays bright.
 * Cut each diagonal perpendicular to its axis before adding round caps. */
static void ex_em_angle(const ex_row_t *r, const ex_pose_t *p, int x, int y,
                        int ax, int ay, int bx, int by)
{
    int dy = r->y - y;
    if (abs(dy) > 96) return;
    for (int pass = 0; pass < 2; ++pass) {
        int w = pass ? 7 : 10;
        uint16_t color = pass ? p->pearl : p->light;
        for (int i = 0; i < 2; ++i) {
            int u = i ? bx : ax, v = i ? by : ay;
            if (dy * v >= -w * abs(v) && abs(dy) <= abs(v) + w) {
                int len2 = u * u + v * v;
                int mid = u * dy * 16 / v;
                int half = w * surface_isqrt(256 * len2) / abs(v);
                int start = -dy * v * 16 / u, end = (len2 - dy * v) * 16 / u;
                int lo = u > 0 ? start : end, hi = u > 0 ? end : start;
                if (lo < mid - half) lo = mid - half;
                if (hi > mid + half) hi = mid + half;
                if (hi > lo) ex_span(r, x + ((lo + hi + 16) >> 5), (hi - lo) / 2, color);
            }
            ex_oval(r, x + u, y + v, w, w, color);
        }
        ex_oval(r, x, y, w, w, color);
    }
}

static void ex_em_laugh(const ex_row_t *r, const ex_pose_t *p, int y, int h)
{
    int dy = r->y - y;
    ex_halo(r, p->cx, y + h / 2, 105, 68, p->light, 80);
    if (dy < 0 || dy >= h) return;
    int half = 65 * surface_isqrt(h * h - dy * dy) / h;
    ex_span(r, p->cx, half * 16, p->light);
    ex_span(r, p->cx, half * 16 - 34, p->pearl);
    if (dy < 7 || dy >= h - 6) return;
    int inner = 58 * surface_isqrt((h - 6) * (h - 6) - dy * dy) / (h - 6);
    ex_span(r, p->cx, inner * 16, surface_lerp565(0x1005, 0x500d, dy * 240 / h));
    int t = h - 6 - dy;
    if (t < 19) {
        int tongue = surface_isqrt(19 * 19 - t * t) * 2;
        ex_span(r, p->cx, (tongue < inner ? tongue : inner) * 16,
                surface_lerp565(0xf90a, 0xfd14, t * 12));
    }
}

/* A five-point star has a single horizontal interval until the notch
 * between its lower tips. Lean it into each beat without rotating a bitmap. */
static void ex_em_five(const ex_row_t *r, int x, int y, int size, int lean, uint16_t ink)
{
    int d = (r->y - y) * 100 / size;
    if (d < -100 || d > 81) return;
    int outer = d < -31 ? (100 + d) * 28 / 69 :
                d < -15 ? 28 + (d + 31) * 67 / 16 :
                d < 14 ? 95 - (d + 15) * 51 / 29 : 44 + (d - 14) * 15 / 67;
    int inner = d > 43 ? (d - 43) * 59 / 38 : 0;
    x += d * lean / 100;
    if (!inner) {
        ex_span(r, x, outer * size * 16 / 100, ink);
    } else {
        int mid = (outer + inner) * size / 200;
        int width = (outer - inner) * size * 8 / 100;
        ex_span(r, x - mid, width, ink);
        ex_span(r, x + mid, width, ink);
    }
}

static void ex_em_confetti(const ex_row_t *r, const ex_pose_t *p)
{
    static const uint16_t colors[] = {0x47ff, 0xff69, 0xfb3a, 0x97ec, 0xb4ff};
    if (p->caption && r->y > 334) return;
    for (int i = 0; i < 18; ++i) {
        int a = i * 3641 + (int)(p->ms * 4u & 65535);
        int radius = 150 + (i * 23 % 34);
        int y = p->cy + ((glass_sin_q15(a) * (radius - 25)) >> 15);
        int d = r->y - y;
        if (abs(d) > 8) continue;
        int x = p->cx + ((glass_sin_q15(a + 16384) * radius) >> 15);
        uint16_t color = colors[i % 5];
        if (!(i % 3)) ex_star(r, x, y, 8, color);
        else if (abs(d) < 7) {
            int skew = glass_sin_q15(p->ms * 39u + i * 7829u);
            ex_span(r, x + ((skew * d) >> 15), 44, color);
        }
    }
}

static void ex_emotes(const ex_row_t *r, const ex_pose_t *p)
{
    int x = p->cx, y = p->cy, beat = p->beat / 32;
    int bob = glass_sin_q15(p->ms * 88u) >> 13;
    switch (p->mood) {
    case EX_WINK:
        ex_hud_target(r, p, x - 77, y - 8 - p->tilt);
        ex_halo(r, x + 77, y - 9, 81, 50, p->light, 103);
        ex_arc(r, x + 76, y + 37 + p->tilt - beat, 55, 8, 38800, 20704, p->light, p->pearl);
        ex_halo(r, x + 124, y - 73 - beat, 40, 40, p->light, 142);
        ex_star(r, x + 124, y - 73 - beat, 12 + p->twinkle + beat, p->pearl);
        ex_star(r, x + 93, y - 96 + bob, 24 - p->twinkle, p->light);
        ex_arc(r, x + 7, y + 30, 53, 6, 4720, 17280, p->light, p->pearl);
        break;
    case EX_LAUGHING:
        for (int s = -1; s <= 1; s += 2) {
            int u = x + s * 82, v = y - 18 + s * p->tilt + bob;
            ex_halo(r, u, v, 84, 72, p->light, 125);
            ex_em_angle(r, p, u - s * 33, v, s * 66, -39 + beat, s * 66, 34 - beat);
            int q = (int)((p->ms + (s + 1) * 164u) % 720u) * 64 / 720;
            int dx = x + s * (119 + q / 2), dy = y + 33 + q * q / 96;
            int size = 11 - q / 9;
            ex_halo(r, dx, dy, 27, 30, 0x07ff, 128);
            ex_oval(r, dx, dy, size, size, 0x05ff);
            int d = dy - r->y;
            if (d > 0 && d < 2 * size)
                ex_span(r, dx - s * d / 2, (2 * size - d) * 8, 0x07ff);
            ex_oval(r, dx - 2, dy, size / 3, size / 2, 0xdfff);
        }
        ex_em_laugh(r, p, y + 43, 53 + beat - bob * 3);
        break;
    case EX_SUCCESS:
        for (int s = -1; s <= 1; s += 2) {
            int u = x + s * 79, v = y - 15 + s * p->tilt;
            ex_halo(r, u, v, 84, 81, p->light, 110);
            int spin = s * (int)(p->ms * 12u & 65535);
            for (int i = 0; i < 3; ++i)
                ex_hud_ring(r, u, v, 60 + beat / 2, 2, spin + i * 21845, 17500, p->light, 176);
            ex_em_angle(r, p, u - 13, v + 28, -26, -26, 54, -62 - beat);
            ex_star(r, u + s * 25, v - 80 - s * bob, 14 + s * bob, p->pearl);
            ex_star(r, u + s * 42, v + 77, 19 - s * bob, p->light);
        }
        ex_arc(r, x, y + 27, 70 + beat / 2, 7, 5600, 21568, p->light, p->pearl);
        break;
    case EX_PARTY:
        ex_em_confetti(r, p);
        for (int s = -1; s <= 1; s += 2) {
            int u = x + s * 78, v = y - 10 + s * (p->tilt + bob);
            int size = 60 + beat, lean = s * (7 + bob);
            ex_halo(r, u, v, 87, 89, p->light, 142);
            ex_em_five(r, u, v, size, lean, p->light);
            ex_em_five(r, u, v, size - 9, lean, p->pearl);
            ex_em_five(r, u, v, size - 22, lean, p->light);
            ex_star(r, u, v, 11 + beat, 0xffff);
        }
        ex_em_laugh(r, p, y + 60, 48 + beat + bob);
        break;
    default: break;
    }
}
