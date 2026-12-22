/* SPDX-License-Identifier: Apache-2.0 */

#define JOB_LINE_MAX 8
#define JOB_BUTTON_TOP 300

typedef struct {
    uint16_t end;
    int16_t x, y;
} job_line_t;

typedef struct {
    uint8_t count;
    job_line_t line[JOB_LINE_MAX];
} job_layout_t;

typedef struct {
    char goal[JR_DISPLAY_JOB_GOAL_CAP];
    job_layout_t layout;
} job_card_t;

/* Published and scan-latched copies are lazily allocated together in PSRAM.
 * Once installed the pointer stays valid; the render task owns frame alone. */
static struct job_cards {
    job_card_t pending, frame;
} *s_job_cards;

/* The job atlas covers a bounded subset of Unicode. Decode only canonical
 * UTF-8 in those ranges; overlong ASCII, surrogates and missing glyphs must
 * never appear on an approval as a different character or as blank space. */
static uint32_t job_decode(const char *s, size_t len, size_t *pos)
{
    const uint8_t lead = (uint8_t)s[(*pos)++];
    if (lead < 0x80U) return lead;
    const unsigned trail = lead >= 0xC2U && lead <= 0xDFU ? 1U :
                           lead >= 0xE0U && lead <= 0xEFU ? 2U : 0U;
    if (!trail || len - *pos < trail) return 0;
    uint32_t cp = lead & (trail == 1U ? 0x1FU : 0x0FU);
    for (unsigned j = 0; j < trail; ++j) {
        const uint8_t c = (uint8_t)s[(*pos)++];
        if ((c & 0xC0U) != 0x80U) return 0;
        cp = (cp << 6) | (c & 0x3FU);
    }
    return (trail == 2U && cp < 0x800U) || (cp >= 0xD800U && cp <= 0xDFFFU) ? 0 : cp;
}

typedef struct {
    const glass_glyph_t *glyph;
    uint16_t end;
} job_glyph_t;

static bool job_wrap(job_layout_t *layout, const job_glyph_t *glyphs, unsigned n,
                     unsigned rows, bool prefer_words)
{
    const glass_metrics_t m = glass_font_metrics(GLASS_FONT_JOB);
    const int cx = HUD_W / 2, cy = HUD_H / 2;
    const int pitch = m.ink_bottom - m.ink_top;
    const int span = ((int)rows - 1) * pitch;
    int y = 205 - (m.cap_h + span) / 2;
    if (y + span + m.ink_bottom > JOB_BUTTON_TOP)
        y = JOB_BUTTON_TOP - span - m.ink_bottom;
    unsigned pos = 0;
    layout->count = 0;
    for (unsigned r = 0; r < rows && pos < n; ++r, y += pitch) {
        const int top = cy - (y + m.ink_top);
        const int bottom = y + m.ink_bottom - 1 - cy;
        const int dy = top > bottom ? top : bottom;
        if (dy >= JR_DISPLAY_SAFE_R) return false;
        const int half = surface_isqrt(JR_DISPLAY_SAFE_R * JR_DISPLAY_SAFE_R - dy * dy);
        int pen = 0, left = 0, right = -1;
        unsigned end = pos, word_end = pos;
        int word_x = 0;
        while (end < n) {
            const glass_glyph_t *g = glyphs[end].glyph;
            int a = pen + g->xo, b = a + g->w - 1;
            pen += g->adv;
            if (pen - 1 > b) b = pen - 1;
            if (a > left) a = left;
            if (b < right) b = right;
            if (b - a > 2 * half) break;
            left = a;
            right = b;
            ++end;
            if (g->cp == ' ') {
                word_end = end;
                word_x = cx - (right - left + 1) / 2 - left;
            }
        }
        if (end == pos) return false;
        int x;
        if (prefer_words && end < n && word_end > pos) {
            end = word_end; /* The space still belongs to this line's exact byte span. */
            x = word_x;
        } else {
            x = cx - (right - left + 1) / 2 - left;
        }
        layout->line[layout->count++] = (job_line_t){glyphs[end - 1].end, x, y};
        pos = end;
    }
    return pos == n;
}

static bool job_text_layout(const char *goal, job_layout_t *layout)
{
    if (!goal) return false;
    const size_t len = strnlen(goal, JR_DISPLAY_JOB_GOAL_CAP);
    if (!len || len == JR_DISPLAY_JOB_GOAL_CAP) return false;
    job_glyph_t glyphs[JR_DISPLAY_JOB_GOAL_MAX];
    bool has_space = false, has_ink = false;
    unsigned n = 0;
    for (size_t pos = 0; pos < len;) {
        if (n == JR_DISPLAY_JOB_GOAL_MAX) return false;
        const uint32_t cp = job_decode(goal, len, &pos);
        const glass_glyph_t *g = glass_font_glyph(GLASS_FONT_JOB, cp);
        if (!g || (!g->w && cp != ' ')) return false;
        has_space |= cp == ' ';
        has_ink |= g->w != 0;
        glyphs[n++] = (job_glyph_t){g, (uint16_t)pos};
    }
    if (!has_ink) return false;
    for (int prefer_words = has_space; prefer_words >= 0; --prefer_words) {
        for (unsigned rows = 1; rows <= JOB_LINE_MAX; ++rows) {
            if (job_wrap(layout, glyphs, n, rows, prefer_words)) return true;
        }
    }
    return false;
}

static void job_text_row(uint16_t *row, int y, int lo, int hi, bool swap,
                         const job_card_t *card, glass_metrics_t m)
{
    unsigned start = 0;
    for (unsigned i = 0; i < card->layout.count; ++i) {
        const job_line_t *line = &card->layout.line[i];
        if (y >= line->y + m.ink_top && y < line->y + m.ink_bottom) {
            glass_text_row(row, y, lo, hi, GLASS_FONT_JOB, card->goal + start,
                           line->end - start, line->x, line->y, 0, 0xFFFFu, 255, swap);
            break;
        }
        start = line->end;
    }
}
