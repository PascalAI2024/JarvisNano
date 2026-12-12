/* SPDX-License-Identifier: Apache-2.0 */
#include "upright.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static unsigned checks, failures;
#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        ++failures; \
        printf("FAIL %s:%d: %s\n", __func__, __LINE__, #condition); \
    } \
} while (0)

static int difference(uint16_t a, uint16_t b)
{
    const int d = (int)a - b;
    return d > 32767 ? d - 65536 : d < -32768 ? d + 65536 : d;
}

static void check_turns(void)
{
    /* Compare the integer angle to an independent reference in all octants.
     * Five Q16 units are under 0.03 degrees. */
    for (int x = -800; x <= 800; ++x) {
        for (int y = -800; y <= 800; y += 1600) {
            const uint16_t a = (uint16_t)lround(atan2(x, -y) * 32768 / acos(-1));
            const uint16_t b = (uint16_t)lround(atan2(y, -x) * 32768 / acos(-1));
            CHECK(abs(difference(jr_upright_angle(x, y), a)) <= 5);
            CHECK(abs(difference(jr_upright_angle(y, x), b)) <= 5);
        }
    }
    const int up[4][2] = { {0, -1000}, {1000, 0}, {0, 1000}, {-1000, 0} };
    for (int i = 0; i < 4; ++i) {
        jr_upright_t s = {0};
        const uint16_t target = i * 16384;
        uint16_t angle = target - 16384;
        for (int f = 0; f < 12; ++f) {
            const int noise = (f % 2) ? 18 : -18;
            uint16_t next = jr_upright_step(&s, f * 42, true,
                up[i][0] + noise, up[i][1] - noise, angle);
            CHECK(difference(next, angle) >= 0 && difference(next, angle) <= 5461);
            if (!f) CHECK(next != angle); /* no dwell */
            if (f >= 9) CHECK(next == target); /* exact despite hand tremor */
            angle = next;
        }
    }
}

static void check_rejections(void)
{
    static const int vectors[][2] = {
        {0, 0}, {345, 10}, {1100, -470}, {1400, 0}, {INT_MIN, INT_MAX}, {INT_MAX, INT_MIN}
    };
    jr_upright_t s = {0};
    uint16_t angle = jr_upright_step(&s, 0, true, 900, 0, 0);
    for (unsigned i = 0; i < sizeof vectors / sizeof vectors[0]; ++i) {
        CHECK(jr_upright_step(&s, 50 * (i + 1), true, vectors[i][0], vectors[i][1],
                              angle) == angle);
    }
    /* A weak projection only works while already tracking. */
    CHECK(jr_upright_step(&s, 350, true, 400, 0, angle) == angle);
    uint16_t next = jr_upright_step(&s, 400, true, 500, 0, angle);
    CHECK(next > angle);
    angle = jr_upright_step(&s, 450, true, 400, 0, next);
    CHECK(angle > next);
    CHECK(jr_upright_step(&s, 500, false, -1000, 0, angle) == angle);
    CHECK(jr_upright_step(&s, 550, true, 400, 0, angle) == angle);
    CHECK(jr_upright_step(&s, 600, true, 900, 0, angle) > angle);
}

static void check_motion(void)
{
    /* Sweep twice through all diagonals and the wrap at 90 deg/s. */
    const int frames[] = {42, 63, 125};
    for (int k = 0; k < 3; ++k) {
        for (int dir = -1; dir <= 1; dir += 2) {
            jr_upright_t s = {0};
            uint16_t angle = 0;
            for (int t = 0; t <= 8000; t += frames[k]) {
                const double rad = dir * t * acos(-1) / 2000;
                const int x = (int)lround(1000 * sin(rad));
                const int y = (int)lround(-1000 * cos(rad));
                const uint16_t target = (uint16_t)(dir * t * 16384 / 1000);
                const uint16_t next = jr_upright_step(&s, t, true, x, y, angle);
                CHECK(dir * difference(next, angle) >= 0);
                CHECK(abs(difference(next, target)) < 820); /* within 4.5 degrees */
                angle = next;
            }
        }
    }
    /* A sudden inversion takes the short way in multiple bounded steps. */
    jr_upright_t s = {0};
    uint16_t angle = 0;
    for (int t = 0; t <= 1250; t += 125) {
        const uint16_t next = jr_upright_step(&s, t, true, -10, 980, angle);
        CHECK(difference(next, angle) <= 0 && difference(next, angle) >= -5461);
        angle = next;
    }
    CHECK(angle == 32768);
    /* Resting between the axes stays quiet, then follows small real moves. */
    angle = 8192;
    for (int i = 0; i < 12; ++i) {
        CHECK(jr_upright_step(&s, 1500 + 42 * i, true, i % 2 ? 704 : 710, -707,
                              angle) == angle);
    }
    CHECK(jr_upright_step(&s, 2004, true, 720, -695, angle) > angle);
}

static void check_clock(void)
{
    jr_upright_t s = {0}, ordinary = {0};
    uint16_t a = 0, b = 0;
    for (uint32_t t = 0; t <= 300; t += 50) {
        a = jr_upright_step(&s, UINT32_MAX - 114u + t, true, 750, 500, a);
        b = jr_upright_step(&ordinary, t, true, 750, 500, b);
        CHECK(a == b);
    }
    CHECK(jr_upright_step(&ordinary, 300, true, -1000, 0, b) == b);
    const uint16_t after_sleep = jr_upright_step(&ordinary, 60300, true, -1000, 0, b);
    CHECK(difference(after_sleep, b) > 0 && difference(after_sleep, b) <= 5461);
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

static void check_resample(void)
{
    /* Include the panel's short final strip and sizes that cross the tile
     * boundaries on either side. The source allocation has no padding. */
    const int sides[] = {1, 2, 3, 63, 64, 65, 127, 466};
    enum { ROWS = 12 };
    static uint16_t storage[466 * 19 + 2];
    uint16_t *dst = storage + 1;
    for (unsigned k = 0; k < sizeof sides / sizeof sides[0]; ++k) {
        const int n = sides[k];
        const int rows = n == 466 ? ROWS : 19;
        uint16_t *src = malloc(n * n * sizeof *src);
        CHECK(src != NULL);
        if (!src) return;
        for (int i = 0; i < n * n; ++i) src[i] = (uint16_t)(1 + i % 65535);
        const double center = (n - 1) / 2.0;
        for (int degrees = 0; degrees < 360; degrees += 5) {
            const double rad = degrees * acos(-1) / 180.0;
            const int c = (int)lround(cos(rad) * 32767);
            const int s = (int)lround(sin(rad) * 32767);
            bool match = true;
            for (int y1 = 0; y1 < n; y1 += rows) {
                const int y2 = y1 + rows < n ? y1 + rows : n;
                const int count = n * (y2 - y1);
                memset(storage, 0xa5, (count + 2) * sizeof *storage);
                jr_upright_resample(src, dst, n, y1, y2, c, s);
                match &= storage[0] == 0xa5a5 && dst[count] == 0xa5a5;
                for (int y = y1; y < y2; ++y) {
                    for (int x = 0; x < n; ++x) {
                        /* Independent inverse rotation about the pixel centre. */
                        const double dx = x - center, dy = y - center;
                        uint16_t expected = 0;
                        if (dx * dx + dy * dy < n * n / 4.0) {
                            const int u = (int)floor(center + (c * dx + s * dy) / 32768 + 0.5);
                            const int v = (int)floor(center + (c * dy - s * dx) / 32768 + 0.5);
                            if (u < 0 || v < 0 || u >= n || v >= n) {
                                match = false;
                                continue;
                            }
                            expected = src[v * n + u];
                        }
                        match &= dst[(y - y1) * n + x] == expected;
                    }
                }
            }
            CHECK(match);
        }
        free(src);
    }

    /* A non-unit transform could sample past the source. Fail closed. */
    const uint16_t src[4] = { 1, 2, 3, 4 };
    jr_upright_resample(src, dst, 2, 0, 2, 32767, 32767);
    CHECK(!dst[0] && !dst[1] && !dst[2] && !dst[3]);
    dst[0] = 123;
    jr_upright_resample(src, dst, 2, -1, 2, 32767, 0);
    jr_upright_resample(src, dst, 2, 0, 3, 32767, 0);
    CHECK(dst[0] == 123);
}

int main(void)
{
    check_turns();
    check_rejections();
    check_motion();
    check_clock();
    check_pixels();
    check_in_place();
    check_resample();
    if (failures == 0U) printf("upright passed (%u checks)\n", checks);
    else printf("%u failure(s) of %u checks\n", failures, checks);
    return failures ? 1 : 0;
}
