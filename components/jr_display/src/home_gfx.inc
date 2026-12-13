/* SPDX-License-Identifier: Apache-2.0
 * Home. Work in the display's scan strips and share one timestamp with the
 * audio wave. The rim breathes on its own, opens for a syllable, and parks
 * when the presenter enters its low-power cadence. */

/* Home clears to black before laying down this unbroken ring. Fuse its AA
 * edge and soft falloff into one write, visiting only the annulus. Over
 * these 13px either side of a 206px+ radius, (d²-r²)/2r is within 1/2px
 * in the dim tail and well within 1/16px at both bright edges. */
static void home_glow_row(uint16_t *row, int y, int cx16, int cy16, int radius,
                          int width, int inv, uint16_t color, int alpha, bool swap)
{
    enum { glow = 13 * 16 };
    const int dy = y * 16 + 8 - cy16, dy2 = dy * dy;
    const int outer = radius + glow, inner = radius - width - glow - 16;
    if (dy2 >= outer * outer) return;
    const int half = sp_isqrt((outer * outer - dy2) >> 8) + 2;
    const int hole = sp_isqrt((inner * inner - dy2) >> 8) - 1;
    const int cx = cx16 >> 4;
    const int start = cx < half ? 0 : cx - half;
    const int end = cx + half < HUD_W ? cx + half : HUD_W - 1;
    const int peak = (alpha * 112) >> 8; /* 74/256, scaled for glow² in Q16 */
    const uint8_t *dither = &k_sp_bayer[(y & 3) * 4];
    for (int x = start; x <= end; ++x) {
        if (hole > 0 && x == cx - hole) x += 2 * hole;
        const int dx = x * 16 + 8 - cx16;
        const int delta = (dx * dx + dy2 - radius * radius) * inv;
        const int outer_d = (delta + (1 << 21)) >> 22;
        const int inner_d = -width - outer_d;
        const int edge = outer_d > inner_d ? outer_d : inner_d;
        if (edge >= glow) continue;
        const int f = edge <= 0 ? glow : glow - edge;
        int a = (f * f * peak) >> 16;
        if (edge < 8) {
            const int coverage = edge <= -8 ? 16 : 8 - edge;
            a += (alpha * coverage * (256 - a) + 2048) >> 12;
        }
        const int d = dither[x & 3] * 16;
        const int red = ((color >> 11) * a + d) >> 8;
        const int green = (((color >> 5) & 63) * a + d) >> 8;
        const int blue = ((color & 31) * a + d) >> 8;
        const uint16_t out = (uint16_t)((red << 11) | (green << 5) | blue);
        row[x] = swap ? glass_bswap(out) : out;
    }
}

static void home_ring_rows(uint16_t *dst, int y1, int y2, bool swap,
                           uint32_t ms, jr_wave_mode_t mode, int amp, int strength,
                           int tx, int ty)
{
    const bool listening = mode == JR_WAVE_LISTEN;
    const bool speaking = mode == JR_WAVE_SPEAK;
    const bool muted = mode == JR_WAVE_MUTED;
    /* One cyan signature throughout the turn. Only privacy changes hue. */
    const uint16_t top = muted ? 0xff30 : 0x2eff;
    const uint16_t base = muted ? 0xfb00 : 0x393f;
    const int pulse = (32768 + glass_sin_q15(ms * 13u)) >> 8;
    const int energy = (speaking || listening) ? amp : 0;
    /* Opposing parallax in the two rims, from the same stabilised
     * gravity vector as the wave. Limit travel so they never cross. */
    const int dx = ms ? tx / 24 : 0;
    const int dy = ms ? ty / 24 : 0;
    const int radius = 206 * 16 + pulse / 2 + energy / 7;
    const int width = 20 + pulse / 18 + energy / 12;
    const int bright = 116 + pulse / 3 + energy / 5;
    const uint8_t alpha = (uint8_t)((bright * strength) >> 8);
    const int inv = ((1 << 22) + radius) / (2 * radius);
    for (int y = y1; y < y2; ++y) {
        uint16_t *row = dst + (size_t)(y - y1) * HUD_W;
        const uint16_t c = sp_lerp565(top, base, (y-33)*256/400);
        home_glow_row(row, y, SP_CX*16 + dx, SP_CY*16 + dy,
                      radius, width, inv, c, alpha, swap);
        /* A thin wake contracts as the main ring expands. */
        const int echo = 224*16 - pulse/4;
        glass_ring_row(row, y, 0, HUD_W-1, SP_CX*16 - dx*2, SP_CY*16 - dy*2,
                       echo-16, echo, 0, GLASS_TURN_Q16, c, alpha/3, swap);
    }
}

static void home_title_rows(uint16_t *dst, int y1, int y2, bool swap, jr_face_t face,
                            const hud_env_t *env, bool playing, int strength, bool portrait)
{
    if (y1 >= 144 || y2 <= 35) return;
    const int lift = portrait ? 15 : 0;
    const bool muted = env->privacy_muted || face == JR_FACE_MUTED;
    const char *label = muted ? "MIC MUTED" : face == JR_FACE_LISTENING ? "READY" :
        face == JR_FACE_LINKING ? "CONNECTING" : face == JR_FACE_THINKING ? "THINKING" :
        face == JR_FACE_SPEAKING ? (playing ? "SPEAKING" : "REPLYING") :
        face == JR_FACE_ERROR ? "CHECK LINK" : "JARVIS";
    const uint16_t tint = muted ? 0xfe2b : face == JR_FACE_ERROR ? 0xfaca :
        face == JR_FACE_THINKING ? 0xcc7f : face == JR_FACE_LISTENING ? 0x4ff6 : 0x8ebf;
    sg_txt_t title, clock = {0}, battery = {0};
    sg_txt_make(&title, GLASS_FONT_TEXT, label, (int)strlen(label), SP_CX, 97-lift, 4, tint, strength);
    uint32_t cw = __atomic_load_n(&s_clock_word, __ATOMIC_ACQUIRE);
#ifdef ESP_PLATFORM
    if (!(cw & (1u << 16))) cw = s_home_wall_hhmm;
#endif
    char time[6], pct[6];
    if (cw & (1u << 16)) {
        dream_clock_text(time, cw);
        sg_txt_make(&clock, GLASS_FONT_VALUE, time, 5, SP_CX, 58-lift, 1, SP_C_INK, strength);
    }
    if (env->batt_pct <= 100) {
        int n = sp_num(pct, 0, sizeof pct, env->batt_pct);
        n = sp_str(pct, n, sizeof pct, "%");
        const uint16_t col = env->charging ? 0x77f0 : env->batt_pct < 15 ? 0xfb43 : 0xa556;
        sg_txt_make(&battery, GLASS_FONT_LABEL, pct, n, 309, 67-lift, 0, col, strength);
    }
    const int bars = sp_wifi_bars(__atomic_load_n(&s_links_word, __ATOMIC_ACQUIRE));
    for (int y = y1; y < y2; ++y) {
        uint16_t *row = dst + (size_t)(y - y1) * HUD_W;
        if (portrait)
            sp_pill_row(row, y, 0, HUD_W-1, SP_CX, 71, 108, 34, 0x0823, strength,
                        muted ? SP_C_GOLD : 0x426c, strength, swap);
        if (clock.len) {
            sg_txt_row(row, y, 0, HUD_W-1, swap, &clock);
            sg_txt_row(row, y, 0, HUD_W-1, swap, &battery);
            sp_wifi_bars_row(row, y, 0, HUD_W-1, 153, 77-lift, bars, 0xa556, strength, swap);
        } else {
            glass_icon_row(row, y, 0, HUD_W-1, muted ? GLASS_ICON_MIC_MUTED : GLASS_ICON_MIC,
                           GLASS_ICON_SM, SP_CX-14, 57-lift, tint, strength, swap);
        }
        sg_txt_row(row, y, 0, HUD_W-1, swap, &title);
    }
}

static void home_apps_rows(uint16_t *dst, int y1, int y2, bool swap, int strength)
{
    const int cy = APPS_BUTTON_Y;
    if (y1 > cy+APPS_BUTTON_HH || y2 <= cy-APPS_BUTTON_HH) return;
    sg_txt_t title;
    sg_txt_make(&title, GLASS_FONT_TEXT, "APPS", 4, SP_CX+15, cy-7, 2, SP_C_INK, strength);
    for (int y = y1; y < y2; ++y) {
        uint16_t *row = dst + (size_t)(y - y1) * HUD_W;
        sp_pill_row(row, y, 0, HUD_W-1, SP_CX, cy, APPS_BUTTON_HW, APPS_BUTTON_HH,
                    0x10c4, strength, 0x426c, strength, swap);
        sg_txt_row(row, y, 0, HUD_W-1, swap, &title);
        const int dy = abs(y-cy);
        if (dy >= 2 && dy <= 9) {
            for (int j = -9; j <= 9; ++j) {
                if (abs(j) < 2 || ((dy == 9 || dy == 2) && (abs(j) == 9 || abs(j) == 2))) continue;
                const int x = SP_CX-30+j;
                row[x] = glass_blend565(row[x], 0x76ff, strength, swap);
            }
        }
    }
}
