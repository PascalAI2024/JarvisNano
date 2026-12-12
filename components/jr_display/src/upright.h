/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Zero-initialise once. Only the renderer owns this state. */
typedef struct {
    uint32_t last_ms;
    bool tracking;
} jr_upright_t;

/* Angle of a nonzero, bounded UP vector on the physical glass (+x right,
 * +y down). Interpolate atan(i/16) in Q16 turns over the first octant,
 * then unfold it clockwise from 12 o'clock. */
static inline uint16_t jr_upright_angle(int x, int y)
{
    static const uint16_t octant[17] = {
        0, 651, 1297, 1933, 2555, 3159, 3742, 4302, 4836,
        5344, 5826, 6282, 6712, 7117, 7498, 7856, 8192
    };
    const int ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    const int ratio = ax > ay ? (ay << 14) / ax : (ax << 14) / ay;
    const int i = ratio >> 10;
    int a = octant[i];
    if (i < 16) a += ((octant[i + 1] - a) * (ratio & 1023) + 512) >> 10;
    if (ax > ay) a = 16384 - a;
    if (y > 0) a = 32768 - a;
    return (uint16_t)(x < 0 ? -a : a);
}

/* Once per frame, from the actual displayed angle. Pass valid=false for
 * a stale sample, shake or touch lock. One turn is 65536, right is 16384. */
static inline uint16_t jr_upright_step(jr_upright_t *s, uint32_t now_ms, bool valid,
                                       int x_mg, int y_mg, uint16_t applied_q16)
{
    enum { MAX_MG = 1150, ACQUIRE_MG = 450, HOLD_MG = 350, QUARTER = 16384 };
    /* Bound before squaring. Near flat, a weak projection has no reliable
     * bearing. Require a little more tilt to reacquire than to follow. */
    const uint32_t elapsed = now_ms - s->last_ms;
    const bool following = s->tracking && elapsed <= 250u;
    const int min_mg = following ? HOLD_MG : ACQUIRE_MG;
    if (!valid || x_mg < -MAX_MG || x_mg > MAX_MG ||
        y_mg < -MAX_MG || y_mg > MAX_MG) {
        s->tracking = false;
        return applied_q16;
    }
    const int projection = x_mg * x_mg + y_mg * y_mg;
    if (projection < min_mg * min_mg || projection > MAX_MG * MAX_MG) {
        s->tracking = false;
        return applied_q16;
    }
    s->tracking = true;
    s->last_ms = now_ms;
    const int dt = following ? (int)elapsed : 42;
    if (!dt) return applied_q16;

    /* Ease onto exact strip rotations within 1.4 degrees. Taper that
     * correction to zero by 5.6 degrees so a slow pan has no step. */
    int target = jr_upright_angle(x_mg, y_mg);
    const int offset = ((target + QUARTER / 2) % QUARTER) - QUARTER / 2;
    const int distance = offset < 0 ? -offset : offset;
    if (distance <= 256) target -= offset;
    else if (distance < 1024) {
        const int pull = (1024 - distance) / 3;
        target += offset < 0 ? pull : -pull;
    }

    /* Follow the short arc, ignoring 0.35 degrees of resting jitter.
     * Finish the last fraction of a degree on a cardinal for the fast path. */
    const int delta = (int)(uint16_t)(target - applied_q16 + 32768) - 32768;
    if (delta >= -64 && delta <= 64) {
        return target % QUARTER == 0 ? (uint16_t)target : applied_q16;
    }
    /* The IMU already low-passes gravity. Add just 26 ms of smoothing,
     * limited to 450 degrees/s and under 30 degrees even on a long frame. */
    int step = delta * dt / (dt + 26);
    const int limit = dt < 66 ? 82 * dt : 5400;
    if (step > limit) step = limit;
    if (step < -limit) step = -limit;
    return (uint16_t)(applied_q16 + step);
}

/* Inverse-map a clockwise turn from the full logical frame into a disjoint
 * full-width RGB565 strip. The caller supplies glass_cos_q15 / glass_sin_q15.
 * Q16 coordinates include half a pixel for nearest-neighbour rounding. */
static inline void jr_upright_resample(const uint16_t *src, uint16_t *dst, int side,
                                       int y1, int y2, int c, int s)
{
    if (side <= 0 || side > 16384 || y1 < 0 || y2 > side || y1 >= y2) return;
    if (c < -32768 || c > 32768 || s < -32768 || s > 32768 ||
        (unsigned)(c * c) + (unsigned)(s * s) > (1u << 30)) {
        memset(dst, 0, (size_t)side * (y2 - y1) * sizeof *dst);
        return;
    }

    /* Near a quarter-turn each pixel can touch a different PSRAM cache
     * line. Work in short bands so adjacent rows reuse those lines. */
    enum { ROWS = 16, COLS = 64 };
    const int center = side * 32768;
    for (int top = y1; top < y2; top += ROWS) {
        const int bottom = top + ROWS < y2 ? top + ROWS : y2;
        uint16_t inset[ROWS];
        for (int y = top; y < bottom; ++y) {
            /* Find the first visible pixel on this row, in half-pixel
             * units about (side - 1) / 2. The right edge is symmetric. */
            const int dy = 2 * y + 1 - side;
            const int span2 = side * side - dy * dy;
            int lo = 0, hi = side / 2;
            while (lo < hi) {
                const int mid = (lo + hi) / 2;
                const int dx = side - 1 - 2 * mid;
                if (dx * dx < span2) hi = mid;
                else lo = mid + 1;
            }
            inset[y - top] = (uint16_t)lo;
            if (lo) {
                uint16_t *row = dst + (y - y1) * side;
                memset(row, 0, lo * sizeof *row);
                memset(row + side - lo, 0, lo * sizeof *row);
            }
        }
        for (int tile = 0; tile < side; tile += COLS) {
            for (int y = top; y < bottom; ++y) {
                const int pad = inset[y - top];
                const int left = tile > pad ? tile : pad;
                const int right = tile + COLS < side - pad ? tile + COLS : side - pad;
                if (left >= right) continue;

                /* dx² + dy² < side² and c² + s² <= 32768². Each dot
                 * product has magnitude strictly below center, so both
                 * indices are in [0, side) throughout this chord. */
                const int dx = 2 * left + 1 - side, dy = 2 * y + 1 - side;
                int sx = center + c * dx + s * dy;
                int sy = center + c * dy - s * dx;
                uint16_t *out = dst + (y - y1) * side + left;
                for (int x = left; x < right; ++x) {
                    *out++ = src[(sy >> 16) * side + (sx >> 16)];
                    sx += 2 * c;
                    sy -= 2 * s;
                }
            }
        }
    }
}

/* Rotate both the address window and its RGB565 payload. The last strip
 * is shorter than the rest. Coordinates are half-open throughout. Quarter
 * turns require disjoint buffers. A half-turn also works in place. */
typedef struct { int x1, y1, x2, y2; } jr_strip_rect_t;

static inline jr_strip_rect_t jr_upright_strip(uint8_t turn, int side, jr_strip_rect_t r,
                                             const uint16_t *src, uint16_t *dst)
{
    const int w = r.x2 - r.x1, h = r.y2 - r.y1;
    /* Read sequentially from PSRAM. Strided writes stay in internal DMA SRAM. */
    if (turn == 1) {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                dst[x * h + h - 1 - y] = *src++;
        return (jr_strip_rect_t){side - r.y2, r.x1, side - r.y1, r.x2};
    }
    if (turn == 2) {
        if (src == dst) {
            /* Swap whole pixels, even for a halfword-aligned window. No
             * word aliasing or change to the panel's RGB565 byte order. */
            for (int lo = 0, hi = w * h - 1; lo < hi; ++lo, --hi) {
                const uint16_t first = dst[lo], last = dst[hi];
                dst[lo] = last;
                dst[hi] = first;
            }
        } else {
            for (int i = w * h; i > 0; i--) dst[i - 1] = *src++;
        }
        return (jr_strip_rect_t){side - r.x2, side - r.y2, side - r.x1, side - r.y1};
    }
    if (turn == 3) {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                dst[(w - 1 - x) * h + y] = *src++;
        return (jr_strip_rect_t){r.y1, side - r.x2, r.y2, side - r.x1};
    }
    return r; /* zero turns always passes the original buffer through */
}
