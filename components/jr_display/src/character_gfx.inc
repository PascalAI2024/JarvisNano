/* SPDX-License-Identifier: Apache-2.0
 * Apps > Character. Preview directly from the expression rig, independent of
 * the user's saved face. The launcher snapshots the page once per scan. */
static void character_rows(jr_display_ctx_t *ctx, int y1, int y2, uint16_t *pixels,
                           uint8_t style, bool muted)
{
    static const uint16_t tints[JR_CHARACTER_COUNT] = {
        [EX_CYBER] = 0x47ff, [EX_VINTAGE] = 0xff74, [EX_CLAY] = 0x66f6,
        [EX_NOVA] = 0xfbf9, [EX_RUBY] = 0xfbad, [EX_VEGA] = 0x8fed, [EX_IRIS] = 0xc49f
    };
    static ex_pose_t pose;
    static bool current;
    static char title[12];
    static sg_txt_t name, action, back;
    const bool swap = ctx->board.swap_color_bytes;
    const uint16_t tint = tints[style];
    if (y1 == 0) {
        current = style == jr_display_character();
        pose = ex_character_pose(style * JR_EX_MOODS + EX_HELLO, s_fade_prev_ms, 0, true);
        const char *label = jr_display_character_name(style);
        size_t n = 0;
        while (label[n] && n + 1 < sizeof title) {
            title[n] = (char)(label[n] - 'a' + 'A');
            ++n;
        }
        title[n] = 0;
        sg_txt_make(&name, GLASS_FONT_VALUE, title, (int)n, SP_CX, 352, 3, SP_C_INK, 255);
        const char *hint = current ? "SELECTED" : "TAP TO SAVE";
        sg_txt_make(&action, GLASS_FONT_TEXT, hint, (int)strlen(hint),
                    SP_CX + (current ? 10 : 0), 390, 1, current ? tint : 0x0022, 255);
        sg_txt_make(&back, GLASS_FONT_LABEL, "SWIPE DOWN TO EXIT", 18, SP_CX, 422, 1, 0xadd9, 255);
        s_frame_motion = MOTION_EXPRESSION;
    }
    draw_expression(ctx, y1, y2, pixels, &pose, "");
    for (int y = y1; y < y2; ++y) {
        int lo = 0, hi = HUD_W - 1;
        if (!sp_clip(y, &lo, &hi)) continue;
        uint16_t *row = pixels + (size_t)(y - y1) * HUD_W;
        if (y <= 52) {
            if (muted && y < 31)
                glass_arc_row(row, y, lo, hi, SP_CX*16, SP_CY*16, 206*16, 210*16,
                              GLASS_Q16_12_OCLOCK - 1200, 2400, SP_C_GOLD, 255, swap);
            sp_pill_row(row, y, lo, hi, SP_CX, 40, 77, 11, 0x0843, 255, 0x2147, 255, swap);
            for (int i = 0; i < JR_CHARACTER_COUNT; ++i) {
                const int x = SP_CX + 20 * (i - JR_CHARACTER_COUNT / 2);
                if (i == style)
                    sp_pill_row(row, y, lo, hi, x, 40, 8, 3, tint, 255, tint, 255, swap);
                else
                    glass_disc_row(row, y, lo, hi, x*16, 40*16, 3*16, 0x6b90, 255, swap);
            }
        } else if (abs(y - 219) < 23) {
            for (int side = -1; side <= 1; side += 2) {
                launcher_pen_t p = {row, SP_CX + side * 190, 219, y, lo, hi, swap};
                launcher_dot(&p, 0, 0, 18, 0x0884);
                launcher_ring(&p, 0, 0, 18, 1, sp_lerp565(0x1085, tint, 112));
                launcher_diag(&p, -side*4, -8, side*8, tint);
                launcher_diag(&p, side*4, 0, -side*8, tint);
            }
        } else if (y >= 349) {
            sg_txt_row(row, y, lo, hi, swap, &name);
            if (abs(y - 397) < 22) {
                sp_pill_row(row, y, lo, hi, SP_CX, 397, 86, 19,
                            tint, current ? 36 : 255, tint, current ? 110 : 255, swap);
                if (current) {
                    launcher_pen_t p = {row, SP_CX - 48, 397, y, lo, hi, swap};
                    launcher_diag(&p, -8, -1, 6, tint);
                    launcher_diag(&p, 8, -5, -10, tint);
                }
                sg_txt_row(row, y, lo, hi, swap, &action);
            }
            sg_txt_row(row, y, lo, hi, swap, &back);
        }
    }
}
