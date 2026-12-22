/* Included by jr_display.c. All coordinates are panel coordinates, including
 * during a page slide. A strip can be painted independently of its neighbours. */
static const struct {
    char name[9];
    uint16_t tint;
} launcher_apps[] = {
    { "WATCH", 0x55FF }, { "WEATHER", 0xFE27 }, { "REEF", 0x36F5 },
    { "INBOX", 0xFBAE }, { "CODEX",   0xB45F }, { "STATUS", 0x5E9F },
    { "FOCUS", 0xFB4D }, { "BREATHE", 0x76F1 }, { "CONTROLS", 0x95BF },
    [JR_APPS_HIT_SECURITY] = { "SECURITY", 0xFBCD },
};
_Static_assert(sizeof launcher_apps / sizeof launcher_apps[0] == JR_APPS_ITEM_COUNT,
               "painted and touchable launcher rows must agree");

/* Translate the local marks into panel coordinates before glass clips them. */
typedef struct {
    uint16_t *row;
    int x, cy, y, lo, hi;
    bool swap;
} launcher_pen_t;

static void launcher_dot(const launcher_pen_t *p, int x, int y, int radius, uint16_t ink)
{
    glass_disc_row(p->row, p->y, p->lo, p->hi, (p->x + x) * 16, (p->cy + y) * 16,
                   radius * 16, ink, 255, p->swap);
}

static void launcher_ring(const launcher_pen_t *p, int x, int y, int r, int width, uint16_t ink)
{
    glass_ring_row(p->row, p->y, p->lo, p->hi, (p->x + x) * 16, (p->cy + y) * 16,
                   (r - width) * 16, r * 16, 0, GLASS_TURN_Q16, ink, 255, p->swap);
}

static void launcher_bar(const launcher_pen_t *p, int x, int y, int w, int h, uint16_t ink)
{
    surface_rrect_row(p->row, p->y, p->lo, p->hi, p->x + x - w, p->cy + y - h,
                      p->x + x + w, p->cy + y + h, 2, ink, 255, ink, 255, 0, 0, p->swap);
}

/* A three-pixel diagonal, progressing down from (x,y) by abs(dx). */
static void launcher_diag(const launcher_pen_t *p, int x, int y, int dx, uint16_t ink)
{
    const int d = p->y - p->cy - y;
    if (d < 0 || d > (dx < 0 ? -dx : dx)) return;
    const int cx = p->x + x + (dx < 0 ? -d : d);
    for (int i = -2; i <= 2; ++i) {
        if (cx + i < p->lo || cx + i > p->hi) continue;
        p->row[cx + i] = glass_blend565(p->row[cx + i], ink,
                                        i == 2 || i == -2 ? 125 : 255, p->swap);
    }
}

static void launcher_icon(const launcher_pen_t *p, int app, uint16_t ink, uint16_t base)
{
    const uint16_t white = 0xFFFF;
    switch (app) {
    case 0: /* Dial with a contrasting minute hand */
        launcher_ring(p, 0, 0, 18, 3, ink);
        launcher_bar(p, 0, -5, 1, 6, white);
        launcher_diag(p, 0, 0, 7, white);
        launcher_dot(p, 0, 0, 3, ink);
        break;
    case 1: /* Sun peeking out from a bank of cloud */
        launcher_dot(p, 7, -7, 10, ink);
        launcher_dot(p, -5, 3, 12, base);
        launcher_dot(p, -5, 3, 9, white);
        launcher_dot(p, 5, 6, 7, white);
        launcher_dot(p, -13, 8, 6, white);
        launcher_bar(p, -3, 10, 11, 3, white);
        break;
    case 2: { /* Reef fish and two rising bubbles */
        const int dy = p->y - p->cy - 3;
        const int h = dy < 0 ? -dy : dy;
        if (h < 10) {
            const int span = 14 - (h * h + 5) / 7;
            for (int i = -18; i <= 17; ++i) {
                if ((i >= 3 - span && i <= 3 + span) || i <= -9 - h) {
                    const int x = p->x + i;
                    if (x >= p->lo && x <= p->hi)
                        p->row[x] = glass_blend565(p->row[x], ink, 255, p->swap);
                }
            }
        }
        launcher_dot(p, 9, 2, 2, base);
        launcher_ring(p, 13, -10, 4, 2, white);
        launcher_dot(p, 5, -16, 2, white);
        break;
    }
    case 3: /* Folded envelope */
        launcher_bar(p, 0, 0, 17, 12, ink);
        launcher_bar(p, 0, 0, 14, 9, base);
        launcher_diag(p, -13, -9, 13, ink);
        launcher_diag(p, 13, -9, -13, ink);
        break;
    case 4: /* Terminal prompt */
        launcher_diag(p, -13, -11, 11, ink);
        launcher_diag(p, -2, 0, -11, ink);
        launcher_bar(p, 9, 10, 7, 1, white);
        break;
    case 5: /* Ascending signal */
        for (int i = 0; i < 4; ++i) {
            launcher_bar(p, -14 + i * 9, 10 - i * 4, 3, 4 + i * 4, i == 3 ? white : ink);
        }
        break;
    case 6: /* Focus reticle */
        launcher_ring(p, 0, 0, 15, 3, ink);
        launcher_dot(p, 0, 0, 5, white);
        for (int i = -1; i <= 1; i += 2) {
            launcher_bar(p, 16 * i, 0, 4, 1, ink);
            launcher_bar(p, 0, 16 * i, 1, 4, ink);
        }
        break;
    case 7: /* Four interlocking petals */
        for (int i = -1; i <= 1; i += 2) {
            launcher_ring(p, 8 * i, 0, 11, 2, ink);
            launcher_ring(p, 0, 8 * i, 11, 2, ink);
        }
        launcher_dot(p, 0, 0, 4, white);
        break;
    case 8: /* Independent sliders */
        for (int i = -1; i <= 1; ++i) {
            const int x = i == 0 ? 8 : -7;
            launcher_bar(p, 0, i * 11, 16, 1, ink);
            launcher_dot(p, x, i * 11, 6, base);
            launcher_dot(p, x, i * 11, 4, white);
        }
        break;
    case JR_APPS_HIT_SECURITY:
        launcher_ring(p, 0, 0, 18, 2, ink);
        launcher_ring(p, 0, 0, 11, 2, ink);
        launcher_dot(p, 0, 0, 4, white);
        break;
    }
}

static void launcher_rows(uint16_t *pixels, int y1, int y2, bool swap, int scroll_q8, bool muted)
{
    if (y2 <= y1) return;
    memset(pixels, 0, (size_t)(y2 - y1) * HUD_W * sizeof *pixels);
    if (scroll_q8 < 0) scroll_q8 = 0;
    const int last_page_q8 = (JR_APPS_PAGE_COUNT - 1) * 256;
    if (scroll_q8 > last_page_q8) scroll_q8 = last_page_q8;
    const int offset = (scroll_q8 * 255 + 128) >> 8;
    const char page[] = { (char)('1' + ((scroll_q8 + 128) >> 8)), '/', '0' + JR_APPS_PAGE_COUNT, 0 };
    const uint16_t accent = 0x66DF;
    sg_txt_t character, count, hint, close;
    sg_txt_make(&character, GLASS_FONT_TEXT, "CHARACTER", 9, 244, 62, 0, 0x0842, 255);
    sg_txt_make(&count, GLASS_FONT_TEXT, page, 3, 332, 62, 1, accent, 255);
    sg_txt_make(&hint, GLASS_FONT_TEXT, "SWIPE OR TILT", 13, SP_CX, 366, 2, 0xA5D9, 255);
    sg_txt_make(&close, GLASS_FONT_TEXT, "CLOSE", 5, SP_CX + 13, 403, 2, SP_C_INK, 255);
    for (int y = y1; y < y2; ++y) {
        int lo = 0, hi = HUD_W - 1;
        if (!sp_clip(y, &lo, &hi)) continue;
        uint16_t *row = pixels + (size_t)(y - y1) * HUD_W;
        if (y < 99) {
            glass_icon_row(row, y, lo, hi, muted ? GLASS_ICON_MIC_MUTED : GLASS_ICON_MIC,
                           GLASS_ICON_SM, 117, 55, muted ? 0xFBCD : accent, 255, swap);
            /* The visor stays in the header on every page. */
            sp_pill_row(row, y, lo, hi, 228, 69, 80, 24, accent, 255, 0xB7FF, 255, swap);
            sp_pill_row(row, y, lo, hi, 171, 69, 14, 10, 0x0842, 255, 0x0842, 255, swap);
            const launcher_pen_t visor = { row, 171, 69, y, lo, hi, swap };
            launcher_bar(&visor, -5, 0, 1, 4, SP_C_INK);
            launcher_bar(&visor, 5, 0, 1, 4, SP_C_INK);
            sg_txt_row(row, y, lo, hi, swap, &character);
            sg_txt_row(row, y, lo, hi, swap, &count);
        } else if (y < 354) {
            /* Translate just the list, clipping both entering and leaving rows
             * at the same boundaries as the three 85-pixel touch targets. */
            const int app = (y - 99 + offset) / 85;
            const int cy = 141 + app * 85 - offset;
            const int dy = y - cy;
            if (app < JR_APPS_ITEM_COUNT) {
                const uint16_t tint = launcher_apps[app].tint;
                sp_pill_row(row, y, lo, hi, 228, cy, 164, 36, 0x10C4, 255, 0x29A8, 200, swap);
                if (dy >= -29 && dy <= 29) {
                    const uint16_t base = sp_lerp565(0x0842, tint, 50);
                    const launcher_pen_t pen = { row, 101, cy, y, lo, hi, swap };
                    launcher_dot(&pen, 0, 0, 28, base);
                    if (dy >= -21 && dy <= 21) launcher_icon(&pen, app, tint, base);
                    const char *name = launcher_apps[app].name;
                    glass_text_row(row, y, lo, hi, GLASS_FONT_VALUE, name, strlen(name),
                                   148, cy - 12, 1, SP_C_INK, 255, swap);
                    launcher_diag(&pen, 254, -8, 8, 0x94D4);
                    launcher_diag(&pen, 262, 0, -8, 0x94D4);
                }
            }
            /* Only moving rows cross the outer six pixels. Fade their cut
             * edges beneath the fixed header and footer, never the thumb. */
            const int edge = y < 226 ? y - 99 : 353 - y;
            if (edge < 16 && (cy < 141 || cy > 311)) {
                const int travel = cy < 141 ? 141 - cy : cy - 311;
                const int fade = (16 - edge) * (travel < 8 ? travel : 8) / 4;
                for (int x = lo; x <= hi; ++x)
                    row[x] = sp_fade_to_black565(row[x], swap, fade);
            }
            /* The thumb traverses one section of the 60-degree rail per page. */
            const int start = GLASS_TURN_Q16 - 5460;
            const int span = 10920 / JR_APPS_PAGE_COUNT;
            const int pos = start + ((scroll_q8 * span) >> 8);
            glass_arc_row(row, y, lo, hi, SP_CX * 16, SP_CY * 16, 208 * 16, 211 * 16,
                          start, 10920, 0x2146, 255, swap);
            glass_arc_row(row, y, lo, hi, SP_CX * 16, SP_CY * 16, 207 * 16, 212 * 16,
                          pos, span, accent, 255, swap);
        } else {
            sg_txt_row(row, y, lo, hi, swap, &hint);
            sp_pill_row(row, y, lo, hi, SP_CX, 410, 67, 21, 0x1926, 255, 0x426C, 255, swap);
            const launcher_pen_t pen = { row, SP_CX - 34, 410, y, lo, hi, swap };
            launcher_diag(&pen, -6, -6, 12, 0xCE9C);
            launcher_diag(&pen, 6, -6, -12, 0xCE9C);
            sg_txt_row(row, y, lo, hi, swap, &close);
        }
    }
}
