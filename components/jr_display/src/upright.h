/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Zero-initialise once. Only the sampler owns this state. */
typedef struct {
    uint32_t since_ms, last_ms;
    int16_t anchor_x, anchor_y;
    uint8_t candidate;
    bool pending;
} jr_upright_t;

/* The UP vector is in physical glass coordinates (+x right, +y down),
 * independent of the rotation already applied. Pass valid=false for a
 * stale IMU sample or impact. Output is clockwise quarter turns. */
static inline uint8_t jr_upright_step(jr_upright_t *s, uint32_t now, bool valid,
                                      int x_mg, int y_mg, uint8_t applied)
{
    enum { DWELL_MS = 450, MAX_GAP_MS = 650, MAX_MG = 1150, STILL_MG = 180 };
    /* Bound before taking absolute values or squaring. */
    if (!valid || x_mg < -MAX_MG || x_mg > MAX_MG ||
        y_mg < -MAX_MG || y_mg > MAX_MG) {
        s->pending = false;
        return applied;
    }
    const int ax = x_mg < 0 ? -x_mg : x_mg;
    const int ay = y_mg < 0 ? -y_mg : y_mg;
    const int major = ax > ay ? ax : ay;
    const int minor = ax > ay ? ay : ax;
    /* Leave a dead band on either side of each diagonal. A nearly flat
     * device has no useful up direction, regardless of compass bearing. */
    if (major < 550 || 3 * major < 5 * minor ||
        ax * ax + ay * ay > MAX_MG * MAX_MG) {
        s->pending = false;
        return applied;
    }
    const uint8_t turn = ax > ay ? (x_mg > 0 ? 1 : 3) : (y_mg > 0 ? 2 : 0);
    if (turn == applied) {
        s->pending = false;
        return applied;
    }

    /* Compare against the start of the dwell so a slow sweep through a
     * quadrant cannot look still. Two fresh 2 Hz samples can settle it. */
    const int dx = x_mg - s->anchor_x, dy = y_mg - s->anchor_y;
    if (!s->pending || turn != s->candidate || now - s->last_ms > MAX_GAP_MS ||
        dx * dx + dy * dy > STILL_MG * STILL_MG) {
        s->pending = true;
        s->candidate = turn;
        s->since_ms = now;
        s->anchor_x = (int16_t)x_mg;
        s->anchor_y = (int16_t)y_mg;
    }
    s->last_ms = now;
    return now - s->since_ms >= DWELL_MS ? turn : applied;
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
