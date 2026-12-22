/* SPDX-License-Identifier: Apache-2.0 */
/* Opaque data screen. Latch once per scan, then draw into the normal strips. */
static _Atomic uint64_t s_security_room_word;
static _Atomic bool s_security_wifi_active;
static jr_display_security_wifi_t s_security_wifi;

void jr_display_security_wifi_set(const jr_display_security_wifi_t *view)
{
    taskENTER_CRITICAL(&s_surface_mux);
    s_security_wifi = view ? *view : (jr_display_security_wifi_t){0};
    atomic_store(&s_security_wifi_active, s_security_wifi.phase != JR_DISPLAY_SECURITY_WIFI_OFF);
    taskEXIT_CRITICAL(&s_surface_mux);
}

enum { SECURITY_COUNT_BITS = 7, SECURITY_PHASE_SHIFT = SECURITY_COUNT_BITS * JR_DISPLAY_SECURITY_ROOM_CATEGORIES };
#define SECURITY_COUNT_MASK 0x7fU
#define SECURITY_LIMITED_BIT (UINT64_C(1) << (SECURITY_PHASE_SHIFT + 3))

void jr_display_security_room_set(jr_display_security_room_phase_t phase,
                                  const uint16_t counts[JR_DISPLAY_SECURITY_ROOM_CATEGORIES], bool limited)
{
    uint64_t word = (uint64_t)phase << SECURITY_PHASE_SHIFT;
    if (phase == JR_DISPLAY_SECURITY_ROOM_LIVE) {
        for (unsigned i = 0; i < JR_DISPLAY_SECURITY_ROOM_CATEGORIES; ++i) {
            word |= (uint64_t)counts[i] << (i * SECURITY_COUNT_BITS);
        }
        if (limited) word |= SECURITY_LIMITED_BIT;
    }
    atomic_store(&s_security_room_word, word);
}

static void security_title(sg_txt_t *line, glass_font_id_t font, const char *text,
                           int x, int y, int tracking, uint16_t color)
{
    sg_txt_make(line, font, text, strlen(text), x, y, tracking, color, 255);
}

static sg_txt_t s_security_lines[2 * JR_DISPLAY_SECURITY_ROOM_CATEGORIES + 5];

static void security_room_rows(jr_display_ctx_t *ctx, int y1, int y2, uint16_t *pixels, uint64_t word)
{
    sg_txt_t *const lines = s_security_lines;
    static char numbers[JR_DISPLAY_SECURITY_ROOM_CATEGORIES + 1][4];
    static unsigned n;
    if (y1 == 0) {
        const unsigned phase = (word >> SECURITY_PHASE_SHIFT) & 7U;
        const bool live = phase == JR_DISPLAY_SECURITY_ROOM_LIVE;
        const bool limited = (word & SECURITY_LIMITED_BIT) != 0;
        n = 0;
        security_title(&lines[n++], GLASS_FONT_LABEL, "SECURITY DEMO", SP_CX, 53, 3, SP_C_GOLD);
        security_title(&lines[n++], GLASS_FONT_LABEL, "THE ROOM", SP_CX, 121, 3, SP_C_INK);
        if (live) {
            const char *const labels[] = {"PHONES", "APPLE", "EARBUDS", "WATCHES", "OTHER"};
            unsigned total = 0;
            for (unsigned i = 0; i < JR_DISPLAY_SECURITY_ROOM_CATEGORIES; ++i) {
                const unsigned count = (word >> (i * SECURITY_COUNT_BITS)) & SECURITY_COUNT_MASK;
                const int x = SP_CX + ((int)i - 2) * 71;
                total += count;
                snprintf(numbers[i], sizeof numbers[i], "%u", count);
                security_title(&lines[n++], GLASS_FONT_VALUE, numbers[i], x, 315, 0, SP_C_INK);
                security_title(&lines[n++], GLASS_FONT_LABEL, labels[i], x, 346, 0, SP_C_GREY);
            }
            char *const hero = numbers[JR_DISPLAY_SECURITY_ROOM_CATEGORIES];
            snprintf(hero, sizeof numbers[0], "%u", total);
            security_title(&lines[n++], GLASS_FONT_HERO, hero, SP_CX, 163, 0, SP_C_INK);
            security_title(&lines[n++], GLASS_FONT_LABEL, limited ? "AT LEAST THIS MANY" :
                           total ? "RECENT BLE SIGNALS" : "NO SIGNALS YET", SP_CX, 238, 1, SP_C_GREY);
        } else {
            const bool switching = phase == JR_DISPLAY_SECURITY_ROOM_SWITCHING;
            const char *status = switching ? "SWITCHING RADIO" :
                phase == JR_DISPLAY_SECURITY_ROOM_STARTING ? "STARTING SCAN" : "SCAN UNAVAILABLE";
            security_title(&lines[n++], GLASS_FONT_TEXT, status, SP_CX, 181, 1, SP_C_INK);
            security_title(&lines[n++], GLASS_FONT_LABEL, switching ? "NEXT: JOIN DEMO WI-FI" : "PASSIVE BLUETOOTH",
                           SP_CX, 229, 0, SP_C_GREY);
        }
        if (phase != JR_DISPLAY_SECURITY_ROOM_SWITCHING) {
            security_title(&lines[n++], GLASS_FONT_LABEL, "LEFT WI-FI    DOWN EXIT", SP_CX, 388, 1, SP_C_GREY);
        }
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

static void security_fit(char *text, glass_font_id_t font, int width)
{
    size_t n = strlen(text);
    while (n > 1 && glass_text_width(font, text, n, 0) > width) {
        text[--n] = '\0';
        text[n - 1] = '.';
    }
}

static void security_wifi_rows(jr_display_ctx_t *ctx, int y1, int y2, uint16_t *pixels,
                               jr_display_security_wifi_t *frame)
{
    sg_txt_t *const lines = s_security_lines;
    static char system[40], url[26];
    static unsigned n;
    if (y1 == 0) {
        const bool joined = frame->phase == JR_DISPLAY_SECURITY_WIFI_JOINED;
        const bool waiting = frame->phase == JR_DISPLAY_SECURITY_WIFI_WAITING;
        memset(system, 0, sizeof system);
        n = 0;
        security_title(&lines[n++], GLASS_FONT_LABEL, "SECURITY DEMO", SP_CX, 55, 3, SP_C_GOLD);
        security_title(&lines[n++], GLASS_FONT_VALUE, "JOIN ME", SP_CX, 89, 1, SP_C_INK);
        if (joined || waiting) {
            snprintf(url, sizeof url, "http://%s", frame->host);
        }
        if (joined) {
            const char *sys = frame->system, *browser = frame->browser;
            snprintf(system, sizeof system, "%s%s%s", sys ? sys : "", sys && browser ? " / " : "",
                     browser ? browser : "");
            const bool vendor = !system[0] && frame->vendor_class[0];
            security_fit(frame->hostname, GLASS_FONT_VALUE, 280);
            security_fit(frame->vendor_class, GLASS_FONT_TEXT, 300);
            security_fit(system, GLASS_FONT_TEXT, 300);
            security_fit(frame->language, GLASS_FONT_TEXT, 280);
            security_title(&lines[n++], GLASS_FONT_LABEL, "DHCP HOSTNAME", SP_CX, 140, 2, SP_C_GREY);
            security_title(&lines[n++], GLASS_FONT_VALUE, frame->hostname[0] ? frame->hostname : "NOT SEEN",
                           SP_CX, 158, 0, SP_C_INK);
            security_title(&lines[n++], GLASS_FONT_LABEL, vendor ? "DHCP CLASS" : "SYSTEM / BROWSER",
                           SP_CX, 206, 2, SP_C_GREY);
            security_title(&lines[n++], GLASS_FONT_TEXT, vendor ? frame->vendor_class :
                           system[0] ? system : frame->opened ? "UNKNOWN" : "OPEN THE PAGE",
                           SP_CX, 225, 0, SP_C_INK);
            security_title(&lines[n++], GLASS_FONT_LABEL, "HTTP LANGUAGE", SP_CX, 265, 2, SP_C_GREY);
            security_title(&lines[n++], GLASS_FONT_TEXT, frame->language[0] ? frame->language :
                           frame->opened ? "NOT SENT" : "WAITING", SP_CX, 284, 0, SP_C_INK);
            security_title(&lines[n++], GLASS_FONT_TEXT, url, SP_CX, 334, 0, SP_C_GOLD);
        } else if (waiting) {
            const size_t name_len = strlen(frame->ssid);
            if (glass_text_width(GLASS_FONT_TEXT, frame->ssid, name_len, 0) > 286) {
                /* The network name must be shown in full, even if the
                 * configured label uses unusually wide glyphs. */
                const size_t split = (name_len + 1) / 2;
                sg_txt_make(&lines[n++], GLASS_FONT_TEXT, frame->ssid, split, SP_CX, 135, 0, SP_C_INK, 255);
                security_title(&lines[n++], GLASS_FONT_TEXT, frame->ssid + split, SP_CX, 158, 0, SP_C_INK);
            } else {
                security_title(&lines[n++], GLASS_FONT_TEXT, frame->ssid, SP_CX, 146, 0, SP_C_INK);
            }
            security_title(&lines[n++], GLASS_FONT_LABEL, "WI-FI KEY", SP_CX, 195, 2, SP_C_GREY);
            security_title(&lines[n++], GLASS_FONT_VALUE, frame->key, SP_CX, 215, 1, SP_C_GOLD);
            security_title(&lines[n++], GLASS_FONT_TEXT, url, SP_CX, 269, 0, SP_C_INK);
            security_title(&lines[n++], GLASS_FONT_TEXT, "JOIN TO SHARE ON GLASS", SP_CX, 314, 0, SP_C_GREY);
            security_title(&lines[n++], GLASS_FONT_LABEL, "NAME, BROWSER, LANGUAGE", SP_CX, 343, 1, SP_C_GREY);
        } else {
            security_title(&lines[n++], GLASS_FONT_VALUE,
                           frame->phase == JR_DISPLAY_SECURITY_WIFI_STARTING ? "STARTING WI-FI" : "WI-FI UNAVAILABLE",
                           SP_CX, 200, 0, SP_C_INK);
        }
        security_title(&lines[n++], GLASS_FONT_LABEL, "SWIPE DOWN TO EXIT", SP_CX, 388, 1, SP_C_GREY);
    }
    const bool swap = ctx->board.swap_color_bytes;
    memset(pixels, 0, (size_t)(y2 - y1) * HUD_W * sizeof *pixels);
    for (int y = y1; y < y2; ++y) {
        int lo = 0, hi = HUD_W - 1;
        if (!sp_clip(y, &lo, &hi)) continue;
        uint16_t *row = pixels + (size_t)(y - y1) * HUD_W;
        glass_ring_row(row, y, lo, hi, SP_CX * 16, SP_CY * 16, 181 * 16, 183 * 16,
                       0, GLASS_TURN_Q16, SP_C_GOLD, 48, swap);
        for (unsigned i = 0; i < n; ++i) sg_txt_row(row, y, lo, hi, swap, &lines[i]);
    }
}
