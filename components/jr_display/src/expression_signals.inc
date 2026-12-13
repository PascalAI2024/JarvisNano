/*
 * SPDX-License-Identifier: Apache-2.0
 * Signal reactions. Live meters use the frame's voice snapshot.
 */

static void ex_signal_listen(const ex_row_t *r, const ex_pose_t *p)
{
    const int x = p->cx, y = p->cy;
    const uint16_t a = p->light, b = p->pearl;
    /* The crown of the headset joins the two sliding ear cups. */
    if (r->y < y - 11) {
        ex_arc(r, x, y + 17, 132, 4, 35500, 27304, a, b);
        ex_hud_ring(r, x, y + 17, 124, 2, 40700, 16904, a, 143);
    }
    for (int s = -1; s <= 1; s += 2) {
        const int u = x + s*71, v = y - 11 + s*p->tilt;
        const int dy = abs(r->y - v);
        if (dy > 72) continue;
        const int cup = x + s*132;
        if (dy < 35) {
            const int d = dy > 23 ? dy - 23 : 0;
            ex_span(r, cup, surface_isqrt((144 - d*d)*256), a);
            if (dy < 25) ex_span(r, cup - s*3, 40, b);
            if (dy < 18) ex_span(r, cup + s*16, 33, a);
        }
        ex_halo(r, u, v, 65, 68, a, 145);
        ex_lens(r, u, v, 44, 5, a, b);
        const int h = 27 - p->blink/11;
        ex_oval(r, u + p->gaze, v, 18, h, a);
        ex_oval(r, u + p->gaze, v, 12, h*3/4, b);
        ex_oval(r, u + p->gaze - 4, v - h/3, 5, h/5, 0xffff);
    }
}

/* A compact meter fits below the live smile. An explicit headset card
 * has the full mouth area available. */
static void ex_listen_bars(const ex_row_t *r, const ex_pose_t *p, bool compact)
{
    const int x = p->style == EX_CYBER ? p->cx : HUD_W / 2;
    const int v = p->style == EX_CYBER ? p->cy + (compact ? 116 : 75) : 321;
    const uint16_t a = p->light, b = p->pearl;
    const int d = abs(r->y - v);
    if (d > (compact ? 16 : 41)) return;
    ex_halo(r, x, v, compact ? 76 : 98, compact ? 16 : 40,
            a, p->listening ? 34 + (p->amp >> 2) : 73);
    for (int i = -8; i <= 8; ++i) {
        int h;
        if (p->listening) {
            /* The middle bar tracks mic level. Fan the 16 bands out from
             * low to high, with enough level underneath for quiet speech
             * below the FFT gate. At rest only a row of dots remains. */
            const int k = abs(i);
            const int band = k ? p->bands[2*k - (i < 0 ? 2 : 1)] : p->amp;
            h = 1 + (((p->amp + 3*band) * (9-k)) >> 8);
        } else {
            const int phase = glass_sin_q15(p->ms*112u - i*6900u) +
                              glass_sin_q15(p->ms*69u + i*3500u);
            h = 3 + ((abs(phase) * (9-abs(i))) >> 14);
        }
        if (compact) h = 1 + h / 3;
        if (d > h + 2) continue;
        const int u = x + i * (compact ? 8 : 11);
        const uint16_t c = surface_lerp565(a, b, h * (compact ? 19 : 7));
        if (d < h) ex_span(r, u, 48, c);
        else ex_oval(r, u, v + (r->y < v ? -h : h), 3, 3, c);
    }
}

static void ex_signal_scan(const ex_row_t *r, const ex_pose_t *p)
{
    const int x = p->cx, y = p->cy, d = abs(r->y - y);
    if (d > 135) return;
    const int angle = (int)(p->ms * 31u & 65535u);
    const uint16_t a = p->light, b = p->pearl;
    ex_halo(r, x, y, 134, 134, a, 70);
    ex_lens(r, x, y, 113, 3, a, b);
    if (d <= 32) {
        ex_hud_ring(r, x, y, 125, 5, -2400, 4800, a, 214);
        ex_hud_ring(r, x, y, 125, 5, 32768 - 2400, 4800, a, 214);
    } else if (d >= 114) {
        ex_hud_ring(r, x, y, 125, 5, (r->y < y ? 49152 : 16384) - 2400, 4800, a, 214);
    }
    if (d >= 111) return;
    const uint16_t grid = surface_lerp565(0, a, 83);
    if (d < 1) ex_span(r, x, 110*16, grid);
    ex_span(r, x, 12, grid);
    for (int i = 1; i <= 3; ++i)
        ex_hud_ring(r, x, y, i*29, 2, 0, 65536, a, 110);
    /* Glass clips the angular sectors into spans, with no per-pixel atan. */
    for (int k = 0; k < 6; ++k)
        ex_hud_ring(r, x, y, 110, 104, angle - (k+1)*1830, 1830, a, 124 - k*22);
    ex_hud_ring(r, x, y, 111, 106, angle - 490, 490, b, 255);
    ex_oval(r, x, y, 8, 8, b);
    for (int i = 0; i < 2; ++i) {
        const int u = x + (i ? -62 : 45), v = y + (i ? 35 : -46);
        /* Phosphor decays from the instant the sweep crosses each blip. */
        const int age = (angle - (i ? 27400 : 57230)) & 65535;
        const int power = 255 - (age >> 9);
        ex_halo(r, u, v, 27, 27, a, power);
        ex_hud_ring(r, u, v, 13 + (age >> 12), 2, 0, 65536, a, power);
        ex_oval(r, u, v, 7, 7, surface_lerp565(a, 0xffff, power));
    }
}

static void ex_signal_alert(const ex_row_t *r, const ex_pose_t *p)
{
    const int x = p->cx, y = p->cy;
    const uint16_t a = p->light, b = p->pearl;
    const int pulse = p->beat / 38;
    for (int s = -1; s <= 1; s += 2) {
        const int u = x + s*76, v = y - 15 + s*p->tilt;
        ex_halo(r, u, v, 79, 80, a, 118 + pulse*9);
        ex_lens(r, u, v, 45 + pulse, 6, a, b);
        ex_hud_ring(r, u, v, 33, 2, 0, 65536, a, 143);
        ex_oval(r, u - s*4, v, 14, 19, a);
        ex_oval(r, u - s*4, v-2, 9, 12, b);
        ex_oval(r, u - s*4 - 3, v-7, 4, 4, 0xffff);
        const int t = r->y - v + 96 + pulse;
        if (t >= 0 && t < 40) {
            const int head = t < 28 ? 3*t : 84;
            const int tail = t < 12 ? 0 : 3*(t-12);
            const int w = (head-tail)*8;
            const int mid = u + s*(42 - (head+tail)/2);
            ex_span(r, mid, w, a);
            ex_span(r, mid, w-100, b);
        }
    }
    const int v = y + 66 - pulse;
    ex_halo(r, x, v, 44, 71, a, 134);
    const int d = r->y - v;
    if (d >= -39 && d < 8) {
        ex_span(r, x, 128 - d*2, a);
        ex_span(r, x, 70 - d*2, b);
    }
    ex_oval(r, x, v-39, 13, 8, a);
    ex_oval(r, x, v+27, 11, 11, a);
    ex_oval(r, x, v+27, 7, 7, b);
}

static void ex_signal_work(const ex_row_t *r, const ex_pose_t *p)
{
    const int x = p->cx, y = p->cy;
    const uint16_t a = p->light, b = p->pearl;
    for (int s = -1; s <= 1; s += 2) {
        const int u = x + s*72, v = y - 12 + s*p->tilt;
        if (abs(r->y - v) > 80) continue;
        const int spin = s * (int)(p->ms*17u & 65535u) + (s > 0 ? 4096 : 0);
        ex_halo(r, u, v, 80, 80, a, 106);
        const uint16_t enamel = surface_lerp565(b, a, 144 + (r->y-v)*2);
        for (int i = 0; i < 8; ++i)
            ex_hud_ring(r, u, v, 61, 18, spin + i*8192 - 1730, 3460, enamel, 255);
        ex_hud_ring(r, u, v, 48, 18, 0, 65536, enamel, 255);
        ex_hud_ring(r, u, v, 33, 3, 0, 65536, b, 255);
        for (int i = 0; i < 4; ++i) {
            const int angle = spin + i*16384;
            const int dx = (39 * glass_sin_q15(angle + 16384)) >> 15;
            const int dy = (39 * glass_sin_q15(angle)) >> 15;
            ex_oval(r, u+dx, v+dy, 4, 4, 0x1808);
        }
        ex_lens(r, u, v, 16, 4, a, b);
        ex_oval(r, u, v, 6, 6, b);
    }
    if (abs(r->y - y - 81) > 34) return;
    for (int i = 0; i < 5; ++i) {
        const int t = (int)(p->ms % 1400u);
        const int q = ex_pulse(t, 166*i, 155, 44, 410);
        const int u = x + (i-2)*29, v = y + 81 - q/23;
        const int rad = 6 + q/57;
        ex_halo(r, u, v, 21, 21, a, 48 + q/2);
        ex_oval(r, u, v, rad, rad, surface_lerp565(a, b, q));
    }
}

static void ex_signals(const ex_row_t *r, const ex_pose_t *p)
{
    switch (p->mood) {
    case EX_LISTENING:
        ex_signal_listen(r, p);
        ex_listen_bars(r, p, false);
        break;
    case EX_SCANNING:  ex_signal_scan(r, p); break;
    case EX_ALERT:     ex_signal_alert(r, p); break;
    case EX_WORKING:   ex_signal_work(r, p); break;
    default: break;
    }
}
