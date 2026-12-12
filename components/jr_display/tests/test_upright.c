/* SPDX-License-Identifier: Apache-2.0 */
#include "upright.h"

#include <limits.h>
#include <stdio.h>

static unsigned checks, failures;
#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        ++failures; \
        printf("FAIL %s:%d: %s\n", __func__, __LINE__, #condition); \
    } \
} while (0)

static void check_turns(void)
{
    const int up[4][2] = { {0, -1000}, {1000, 0}, {0, 1000}, {-1000, 0} };
    for (uint8_t next = 0; next < 4; ++next) {
        jr_upright_t s = {0};
        const uint8_t old = (next + 3) % 4;
        const int x = up[next][0], y = up[next][1];
        for (uint32_t ms = 0; ms <= 400; ms += 100) {
            CHECK(jr_upright_step(&s, ms, true, x, y, old) == old);
        }
        CHECK(jr_upright_step(&s, 500, true, x + 21, y - 17, old) == next);
        /* A delayed frame can still pick up the same recommendation. */
        CHECK(jr_upright_step(&s, 600, true, x, y, old) == next);
        CHECK(jr_upright_step(&s, 700, true, x, y, next) == next);
    }
}

static void check_rejections(void)
{
    static const int vectors[][2] = {
        {0, 0}, {350, 10}, {680, 730}, {-750, 610}, {-700, -700},
        {1100, -470}, {1400, 0}, {INT_MIN, INT_MAX}, {INT_MAX, INT_MIN},
    };
    for (unsigned i = 0; i < sizeof vectors / sizeof vectors[0]; ++i) {
        jr_upright_t s = {0};
        CHECK(jr_upright_step(&s, 0, true, 900, 0, 2) == 2);
        for (uint32_t ms = 400; ms <= 1200; ms += 200) {
            CHECK(jr_upright_step(&s, ms, true, vectors[i][0], vectors[i][1], 2) == 2);
        }
        CHECK(jr_upright_step(&s, 1300, true, 900, 0, 2) == 2);
    }
}

static void check_motion(void)
{
    jr_upright_t s = {0};
    /* Each sample is well within the same quadrant. The direction is
     * moving, though, so it must settle again before it can rotate. */
    for (uint32_t ms = 0; ms <= 1000; ms += 100) {
        const int y = (ms % 200) ? 260 : -260;
        CHECK(jr_upright_step(&s, ms, true, 900, y, 0) == 0);
    }
    CHECK(jr_upright_step(&s, 1400, true, -900, 0, 0) == 0);
    CHECK(jr_upright_step(&s, 1800, true, 0, -900, 0) == 0);
    CHECK(jr_upright_step(&s, 1900, true, -900, 0, 0) == 0);
    CHECK(jr_upright_step(&s, 2400, true, -895, 10, 0) == 3);
}

static void check_clock(void)
{
    jr_upright_t s = {0};
    CHECK(jr_upright_step(&s, 0, true, 0, 800, 1) == 1);
    CHECK(jr_upright_step(&s, 400, false, 0, 800, 1) == 1);
    CHECK(jr_upright_step(&s, 500, true, 0, 800, 1) == 1);
    CHECK(jr_upright_step(&s, 1250, true, 0, 800, 1) == 1);
    CHECK(jr_upright_step(&s, 1760, true, 0, 790, 1) == 2);
    CHECK(jr_upright_step(&s, UINT32_MAX - 249, true, 0, 800, 1) == 1);
    CHECK(jr_upright_step(&s, 150, true, 0, 800, 1) == 1);
    CHECK(jr_upright_step(&s, 250, true, 0, 800, 1) == 2);
}

static void check_pixels(void)
{
    enum { side = 466, rows = 12 };
    static uint16_t src[side * rows], dst[side * rows];
    for (unsigned i = 0; i < side * rows; i++) src[i] = (uint16_t)(i + 1);
    for (unsigned turn = 1; turn <= 3; turn++) {
        for (int y = 0; y < side; y += rows) {
            const int end = y + rows > side ? side : y + rows;
            jr_strip_rect_t r = {0, y, side, end};
            jr_strip_rect_t out = jr_upright_strip(turn, side, r, src, dst);
            int w = out.x2 - out.x1, h = out.y2 - out.y1;
            CHECK(w * h == side * (end - y));
            CHECK(out.x1 >= 0 && out.x2 <= side && out.y1 >= 0 && out.y2 <= side);
            bool match = true;
            /* Undo the panel turn exactly as a touch does. Test every pixel
             * through the short final strip, including all four corners. */
            for (int i = 0; i < w * h; i++) {
                const int px = out.x1 + i % w, py = out.y1 + i / w;
                const int x = turn == 1 ? py : turn == 2 ? side - 1 - px : side - 1 - py;
                const int ly = turn == 1 ? side - 1 - px : turn == 2 ? side - 1 - py : px;
                if (ly < y || ly >= end || dst[i] != src[(ly - y) * side + x])
                    match = false;
            }
            CHECK(match);
        }
    }
}

static void check_in_place(void)
{
    enum { SIDE = 466, ROWS = 12 };
    static _Alignas(4) uint16_t storage[SIDE * ROWS + 2];
    uint16_t *pixels = storage + 1;  /* valid RGB565, deliberately off word alignment */
    const jr_strip_rect_t cases[] = {
        {0, 0, SIDE, ROWS}, {0, 456, SIDE, SIDE}, {3, 21, 10, 24}, {5, 11, 6, 12}
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        const jr_strip_rect_t r = cases[i];
        const int n = (r.x2 - r.x1) * (r.y2 - r.y1);
        storage[0] = 0x1234;
        pixels[n] = 0xabcd;
        for (int k = 0; k < n; ++k) pixels[k] = (uint16_t)(k + 1);
        const jr_strip_rect_t out = jr_upright_strip(2, SIDE, r, pixels, pixels);
        CHECK(out.x1 == SIDE - r.x2 && out.y1 == SIDE - r.y2 &&
              out.x2 == SIDE - r.x1 && out.y2 == SIDE - r.y1);
        bool match = true;
        for (int k = 0; k < n; ++k) match &= pixels[k] == n - k;
        CHECK(match && storage[0] == 0x1234 && pixels[n] == 0xabcd);
    }
}

int main(void)
{
    check_turns();
    check_rejections();
    check_motion();
    check_clock();
    check_pixels();
    check_in_place();
    if (failures == 0U) printf("upright passed (%u checks)\n", checks);
    else printf("%u failure(s) of %u checks\n", failures, checks);
    return failures ? 1 : 0;
}
