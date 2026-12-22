/* SPDX-License-Identifier: Apache-2.0 */
/* Opaque data screen. Latch once per scan, then draw into the normal strips. */
static _Atomic uint32_t s_security_room_word;

enum { SECURITY_COUNT_BITS = 7, SECURITY_PHASE_SHIFT = 28 };
#define SECURITY_COUNT_MASK 0x7fU
#define SECURITY_LIMITED_BIT (1U << 31)

void jr_display_security_room_set(jr_display_security_room_phase_t phase,
                                  const uint16_t counts[4], bool limited)
{
    uint32_t word = (uint32_t)phase << SECURITY_PHASE_SHIFT;
    if (phase == JR_DISPLAY_SECURITY_ROOM_LIVE) {
        for (unsigned i = 0; i < 4; ++i) word |= (uint32_t)counts[i] << (i * SECURITY_COUNT_BITS);
        if (limited) word |= SECURITY_LIMITED_BIT;
    }
    atomic_store(&s_security_room_word, word);
}

static void security_title(sg_txt_t *line, glass_font_id_t font, const char *text,
                           int x, int y, int tracking, uint16_t color)
{
    sg_txt_make(line, font, text, strlen(text), x, y, tracking, color, 255);
}

static void security_room_rows(jr_display_ctx_t *ctx, int y1, int y2, uint16_t *pixels, uint32_t word)
{
    static sg_txt_t lines[13];
    static char numbers[5][5];
    static unsigned n;
    if (y1 == 0) {
        const unsigned phase = (word >> SECURITY_PHASE_SHIFT) & 7U;
        const bool live = phase == JR_DISPLAY_SECURITY_ROOM_LIVE;
        const bool limited = (word & SECURITY_LIMITED_BIT) != 0;
        n = 0;
        security_title(&lines[n++], GLASS_FONT_LABEL, "SECURITY DEMO", SP_CX, 53, 3, SP_C_GOLD);
        security_title(&lines[n++], GLASS_FONT_LABEL, "THE ROOM", SP_CX, 121, 3, SP_C_INK);
        if (live) {
            const char *const labels[] = {"PHONES", "EARBUDS", "WATCHES", "OTHER"};
            unsigned total = 0;
            for (unsigned i = 0; i < 4; ++i) {
                const unsigned count = (word >> (i * SECURITY_COUNT_BITS)) & SECURITY_COUNT_MASK;
                const int x = SP_CX - 117 + (int)i * 78;
                total += count;
                snprintf(numbers[i], sizeof numbers[i], "%u", count);
                security_title(&lines[n++], GLASS_FONT_VALUE, numbers[i], x, 315, 0, SP_C_INK);
                security_title(&lines[n++], GLASS_FONT_LABEL, labels[i], x, 346, 0, SP_C_GREY);
            }
            snprintf(numbers[4], sizeof numbers[4], "%u%s", total, limited ? "+" : "");
            security_title(&lines[n++], GLASS_FONT_HERO, numbers[4], SP_CX, 163, 0, SP_C_INK);
            security_title(&lines[n++], GLASS_FONT_TEXT,
                           total ? "RECENT BLE SIGNALS" : "NO SIGNALS YET", SP_CX, 242, 1, SP_C_GREY);
        } else {
            const char *status = phase == JR_DISPLAY_SECURITY_ROOM_STARTING ? "STARTING SCAN" : "SCAN UNAVAILABLE";
            security_title(&lines[n++], GLASS_FONT_VALUE, status, SP_CX, 181, 0, SP_C_INK);
            security_title(&lines[n++], GLASS_FONT_TEXT, "PASSIVE BLUETOOTH", SP_CX, 229, 0, SP_C_GREY);
        }
        security_title(&lines[n++], GLASS_FONT_LABEL, "SWIPE DOWN TO EXIT", SP_CX, 388, 1, SP_C_GREY);
    }
    const bool swap = ctx->board.swap_color_bytes;
    memset(pixels, 0, (size_t)(y2 - y1) * HUD_W * sizeof *pixels);
    for (int y = y1; y < y2; ++y) {
        int lo = 0, hi = HUD_W - 1;
        if (!sp_clip(y, &lo, &hi)) continue;
        uint16_t *row = pixels + (size_t)(y - y1) * HUD_W;
        glass_ring_row(row, y, lo, hi, SP_CX * 16, 194 * 16, 101 * 16, 105 * 16,
                       0, GLASS_TURN_Q16, SP_C_GOLD, 88, swap);
        for (unsigned i = 0; i < n; ++i) sg_txt_row(row, y, lo, hi, swap, &lines[i]);
    }
}
