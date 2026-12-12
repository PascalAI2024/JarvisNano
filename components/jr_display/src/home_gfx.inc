/* SPDX-License-Identifier: Apache-2.0
 * Home. Work in the display's scan strips and share one timestamp with the
 * audio wave. The rim breathes on its own, opens for a syllable, and parks
 * when the presenter enters its low-power cadence. */
static void home_ring_rows(uint16_t *dst, int y1, int y2, bool swap,
                           uint32_t ms, jr_wave_mode_t mode, int amp, int strength,
                           int tx, int ty)
{
    const bool listening = mode == JR_WAVE_LISTEN;
    const bool speaking = mode == JR_WAVE_SPEAK;
    const bool thinking = mode == JR_WAVE_THINK;
    const bool muted = mode == JR_WAVE_MUTED;
    const uint16_t top = muted ? 0xff30 : thinking ? 0xa37f : listening ? 0x0ffc : 0x2eff;
    const uint16_t base = muted ? 0xfb00 : thinking ? 0xf9d3 : listening ? 0x029f :
                          speaking ? 0xe1bf : 0x393f;
    const int pulse = (32768 + glass_sin_q15(ms * (thinking ? 32u : 13u))) >> 8;
    const int energy = (speaking || listening) ? amp : 0;
    /* Opposing parallax in the two rims, from the same stabilised
     * gravity vector as the wave. Limit travel so they never cross. */
    const int dx = ms ? tx / 24 : 0;
    const int dy = ms ? ty / 24 : 0;
    const int radius = 206 * 16 + pulse / 2 + energy / 7;
    const int width = 20 + pulse / 18 + energy / 12;
    const int bright = 116 + pulse / 3 + energy / 5;
    const uint8_t alpha = (uint8_t)((bright * strength) >> 8);
    for (int y = y1; y < y2; ++y) {
        uint16_t *row = dst + (size_t)(y - y1) * HUD_W;
        const uint16_t c = sp_lerp565(top, base, (y-33)*256/400);
        glass_glow_row(row, y, 0, HUD_W-1, SP_CX*16 + dx, SP_CY*16 + dy,
                       radius-width, radius, 0, GLASS_TURN_Q16, false,
                       13*16, 74, c, alpha, swap);
        glass_ring_row(row, y, 0, HUD_W-1, SP_CX*16 + dx, SP_CY*16 + dy,
                       radius-width, radius, 0, GLASS_TURN_Q16, c, alpha, swap);
        /* A thin wake contracts as the main ring expands. */
        const int echo = 224*16 - pulse/4;
        glass_ring_row(row, y, 0, HUD_W-1, SP_CX*16 - dx*2, SP_CY*16 - dy*2,
                       echo-16, echo, 0, GLASS_TURN_Q16, c, alpha/3, swap);
    }
}

static void home_title_rows(uint16_t *dst, int y1, int y2, bool swap, jr_face_t face,
                            const hud_env_t *env, bool playing, int strength)
{
    if (y1 >= 144 || y2 <= 52) return;
    const bool muted = env->privacy_muted || face == JR_FACE_MUTED;
    const char *label = muted ? "MIC MUTED" : face == JR_FACE_LISTENING ? "LISTENING" :
        face == JR_FACE_LINKING ? "CONNECTING" : face == JR_FACE_THINKING ? "THINKING" :
        face == JR_FACE_SPEAKING ? (playing ? "SPEAKING" : "REPLYING") :
        face == JR_FACE_ERROR ? "CHECK LINK" : "JARVIS";
    const uint16_t tint = muted ? 0xfe2b : face == JR_FACE_ERROR ? 0xfaca :
        face == JR_FACE_THINKING ? 0xcc7f : face == JR_FACE_LISTENING ? 0x4ff6 : 0x8ebf;
    sg_txt_t title, clock = {0}, battery = {0};
    sg_txt_make(&title, GLASS_FONT_TEXT, label, (int)strlen(label), SP_CX, 112, 4, tint, strength);
    uint32_t cw = __atomic_load_n(&s_clock_word, __ATOMIC_ACQUIRE);
#ifdef ESP_PLATFORM
    if (!(cw & (1u << 16))) cw = s_home_wall_hhmm;
#endif
    char time[6], pct[6];
    if (cw & (1u << 16)) {
        dream_clock_text(time, cw);
        sg_txt_make(&clock, GLASS_FONT_VALUE, time, 5, SP_CX, 58, 1, SP_C_INK, strength);
    }
    if (env->batt_pct <= 100) {
        int n = sp_num(pct, 0, sizeof pct, env->batt_pct);
        n = sp_str(pct, n, sizeof pct, "%");
        const uint16_t col = env->charging ? 0x77f0 : env->batt_pct < 15 ? 0xfb43 : 0xa556;
        sg_txt_make(&battery, GLASS_FONT_LABEL, pct, n, 309, 67, 0, col, strength);
    }
    const int bars = sp_wifi_bars(__atomic_load_n(&s_links_word, __ATOMIC_ACQUIRE));
    for (int y = y1; y < y2; ++y) {
        uint16_t *row = dst + (size_t)(y - y1) * HUD_W;
        if (clock.len) {
            sg_txt_row(row, y, 0, HUD_W-1, swap, &clock);
            sg_txt_row(row, y, 0, HUD_W-1, swap, &battery);
            sp_wifi_bars_row(row, y, 0, HUD_W-1, 153, 77, bars, 0xa556, strength, swap);
        } else {
            glass_icon_row(row, y, 0, HUD_W-1, muted ? GLASS_ICON_MIC_MUTED : GLASS_ICON_MIC,
                           GLASS_ICON_SM, SP_CX-14, 57, tint, strength, swap);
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
