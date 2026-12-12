/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Interleave producer calls with the real display scan. The producer can
 * replace a pending frame at any time, but only the renderer may retire the
 * image currently supplying pixels. Check every strip in both byte orders.
 */
#include "jr_display.c"
#include "idf_stubs.inc"

enum { FRAME_PX = HUD_W * HUD_H, FRAME_BYTES = FRAME_PX * sizeof(uint16_t) };
static unsigned checks;
#define REQUIRE(condition) do {                                               \
    ++checks;                                                                 \
    if (!(condition)) {                                                       \
        fprintf(stderr, "FAIL %s:%d: %s\n", __func__, __LINE__, #condition);   \
        return false;                                                         \
    }                                                                         \
} while (0)

static void next_scan(uint32_t elapsed_ms)
{
    s_fake_us += (int64_t)elapsed_ms * 1000;
    overlay_fade_tick();
}

static uint16_t colour(unsigned index, uint16_t seed)
{
    return (uint16_t)(index * 197u + seed);
}

static uint16_t *image(uint16_t seed)
{
    uint16_t *p = heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) {
        for (unsigned i = 0; i < FRAME_PX; ++i) p[i] = colour(i, seed);
    }
    return p;
}

/* The colour pattern is regenerated independently. Reading the submitted
 * pointer here would mask accidental byte swaps and writes during the fade. */
static bool check_scan(int first, int end, uint16_t seed)
{
    static uint16_t strip[12 * HUD_W + 2];
    const bool swap = s_display.board.swap_color_bytes;
    const int mix = s_canvas_ease * 32 / 256;
    for (int y = first; y < end; y += 12) {
        const int bottom = y + 12 < end ? y + 12 : end;
        const int n = (bottom - y) * HUD_W;
        memset(strip, 0xa5, sizeof strip);
        REQUIRE(apply_foreground_screen(&s_display, y, bottom, strip + 1));
        REQUIRE(strip[0] == 0xa5a5 && strip[n + 1] == 0xa5a5);
        for (int i = 0; i < n; ++i) {
            const unsigned pos = y * HUD_W + i;
            uint16_t expected = colour(pos, seed);
            if (mix < 32) expected = hud_mix565(0, expected, mix, false);
            if (swap) expected = glass_bswap(expected);
            if (strip[i + 1] != expected) {
                fprintf(stderr, "FAIL canvas pixel %u,%u at fade %d: %04x != %04x\n",
                        pos % HUD_W, pos / HUD_W, mix, strip[i + 1], expected);
                return false;
            }
        }
    }
    return true;
}

static bool check_handoff(void)
{
    uint16_t *first = image(0x1234);
    REQUIRE(first && s_stub_heap_bytes == FRAME_BYTES);
    REQUIRE(jr_display_canvas_submit(NULL, HUD_W, HUD_H, 0, 0) == ESP_ERR_INVALID_ARG);
    REQUIRE(jr_display_canvas_submit(first, HUD_W - 1, HUD_H, 0, 0) == ESP_ERR_INVALID_ARG);
    REQUIRE(!s_canvas_next && !jr_display_canvas_active() && first[0] == 0x1234);
    REQUIRE(jr_display_canvas_submit(first, HUD_W, HUD_H, 0, 0) == ESP_OK);
    REQUIRE(!s_canvas && s_canvas_next == first && s_stub_heap_bytes == FRAME_BYTES);
    REQUIRE(jr_display_canvas_remaining_ms() == 30000);
    next_scan(JR_DISPLAY_FADE_MS / 2);
    REQUIRE(s_canvas == first && !s_canvas_next && s_canvas_ease > 0 && s_canvas_ease < 256);
    REQUIRE(check_scan(0, HUD_H, 0x1234));
    next_scan(JR_DISPLAY_FADE_MS / 2);
    REQUIRE(s_canvas_ease == 256 && check_scan(0, 240, 0x1234));

    /* Two submissions after the first 20 strips. Only the second survives;
     * the bottom of this frame must still match the top. */
    REQUIRE(jr_display_canvas_submit(image(0x4567), HUD_W, HUD_H, 10000, 0) == ESP_OK);
    uint16_t *last = image(0x890a);
    REQUIRE(last && jr_display_canvas_submit(last, HUD_W, HUD_H, 10000, 0) == ESP_OK);
    REQUIRE(s_canvas == first && s_canvas_next == last && s_stub_heap_bytes == 2 * FRAME_BYTES);
    REQUIRE(check_scan(240, HUD_H, 0x1234));
    next_scan(16);
    REQUIRE(s_canvas == last && !s_canvas_next && s_stub_heap_bytes == FRAME_BYTES);
    REQUIRE(s_canvas_ease == 256 && check_scan(0, HUD_H, 0x890a));

    /* An unpresented image must never flash during its predecessor's exit. */
    REQUIRE(jr_display_canvas_submit(image(0xbeef), HUD_W, HUD_H, 5, 0) == ESP_OK);
    next_scan(JR_DISPLAY_FADE_MS / 4);
    REQUIRE(!jr_display_canvas_active() && !s_canvas_next && s_canvas == last);
    REQUIRE(s_stub_heap_bytes == FRAME_BYTES && s_canvas_ease > 0 && s_canvas_ease < 256);
    REQUIRE(check_scan(0, HUD_H, 0x890a));
    next_scan(JR_DISPLAY_FADE_MS);
    REQUIRE(!s_canvas && !s_canvas_ease && !s_stub_heap_bytes);

    REQUIRE(jr_display_canvas_submit(image(0x8765), HUD_W, HUD_H, 5000, 123) == ESP_OK);
    next_scan(JR_DISPLAY_FADE_MS);
    REQUIRE(check_scan(0, 120, 0x8765));
    REQUIRE(jr_display_canvas_submit(image(0xdef0), HUD_W, HUD_H, 5000, 124) == ESP_OK);
    REQUIRE(!jr_display_canvas_clear_if(123));
    REQUIRE(jr_display_canvas_active());
    REQUIRE(jr_display_canvas_clear_if(124));
    REQUIRE(!jr_display_canvas_clear_if(124));
    REQUIRE(!jr_display_canvas_active() && check_scan(120, HUD_H, 0x8765));
    next_scan(JR_DISPLAY_FADE_MS / 2);
    REQUIRE(s_canvas && !s_canvas_next && s_canvas_ease > 0 && s_canvas_ease < 256);
    REQUIRE(check_scan(0, HUD_H, 0x8765));
    next_scan(JR_DISPLAY_FADE_MS);
    REQUIRE(!s_canvas && !s_canvas_ease && !s_stub_heap_bytes);
    return true;
}

static bool check_copy_and_wrap(void)
{
    s_fake_us = ((int64_t)UINT32_MAX - 250) * 1000;
    next_scan(0);
    uint16_t *source = image(0xcafe);
    REQUIRE(source && s_stub_heap_bytes == FRAME_BYTES);
    s_stub_malloc_fail = 1;
    REQUIRE(jr_display_canvas_show(source, HUD_W, HUD_H, 700) == ESP_ERR_NO_MEM);
    REQUIRE(!jr_display_canvas_active() && !s_canvas_next && s_stub_heap_bytes == FRAME_BYTES);
    REQUIRE(jr_display_canvas_show(source, HUD_W, HUD_H, 700) == ESP_OK);
    REQUIRE(s_canvas_next && s_canvas_next != source && s_stub_heap_bytes == 2 * FRAME_BYTES);
    REQUIRE(source[0] == 0xcafe && source[1] == colour(1, 0xcafe));
    memset(source, 0, FRAME_BYTES);
    heap_caps_free(source);
    next_scan(400);
    REQUIRE(jr_display_canvas_remaining_ms() == 300 && s_canvas_ease == 256);
    REQUIRE(check_scan(0, HUD_H, 0xcafe));
    s_fake_us += 299000;
    REQUIRE(jr_display_canvas_remaining_ms() == 1);
    next_scan(1);
    REQUIRE(!jr_display_canvas_active() && s_canvas && s_canvas_ease > 0 && s_canvas_ease < 256);
    REQUIRE(check_scan(0, HUD_H, 0xcafe));
    next_scan(JR_DISPLAY_FADE_MS);
    REQUIRE(!s_canvas && !s_canvas_next && !s_canvas_ease && !s_stub_heap_bytes);
    next_scan(0x80000000u);
    REQUIRE(!jr_display_canvas_active() && !s_canvas_ease);
    return true;
}

int main(void)
{
    s_display.board.width = HUD_W;
    s_display.board.height = HUD_H;
    for (int swap = 0; swap <= 1; ++swap) {
        s_display.board.swap_color_bytes = swap != 0;
        if (!check_handoff() || !check_copy_and_wrap()) return 1;
    }
    printf("canvas tests passed (%u checks)\n", checks);
    return 0;
}
