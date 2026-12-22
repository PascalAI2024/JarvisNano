/* SPDX-License-Identifier: Apache-2.0
 * PCM admission for the 24 kHz playback ring. All state, including the tone
 * prefix and end marker, moves with the samples under the same ring lock.
 * No clocks or drivers here so the host can replay actual feeder decisions. */
#pragma once

#include "jr_dsp/dsp.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PB_REFILL_MS_DEFAULT  525u
#define PB_REFILL_MS_MIN      500u
#define PB_REFILL_MAX_WAIT_MS 1280u
#define PB_PRIME_MAX_WAIT_MS 2000u

typedef struct {
    enum { PB_IDLE, PB_START_WAIT, PB_PLAYING, PB_DRY, PB_REFILL_WAIT } phase;
    uint32_t since_ms;
    uint32_t target;
    size_t tone;
    bool final;
    bool had_hole;
} jr_pb_gate_t;

typedef struct {
    size_t take;
    uint32_t refill_held_ms;
    uint32_t wait_ms;
    bool earcon, full, timed_out;
} jr_pb_pass_t;

/* Tones are admitted only to an empty ring. They must never prime speech
 * queued behind them. New speech supersedes a previous terminal marker. */
static inline void jr_pb_queued(jr_pb_gate_t *g, size_t count, bool tone)
{
    if (!count) return;
    if (tone) *g = (jr_pb_gate_t){ .tone = count };
    else g->final = false;
}

/* Decide under the ring lock, using the level before this write. The first
 * samples start the clock. While priming, only crossing the target releases
 * PCM. Once playing, the feeder loops until empty. Keep the original retry
 * on every write if the output path is still coming up. */
static inline bool jr_pb_needs_wake(const jr_pb_gate_t *g, size_t level,
                                    size_t added, bool output_ready)
{
    if (!added) return false;
    if (!level || !output_ready) return true;
    const bool waiting = g->phase == PB_START_WAIT || g->phase == PB_REFILL_WAIT;
    return waiting && level < g->target && added >= g->target - level;
}

static inline bool jr_pb_complete(jr_pb_gate_t *g, size_t avail)
{
    if (avail == 0) *g = (jr_pb_gate_t){0};
    g->final = avail > g->tone;
    return g->final;
}

/* Rebuild 500–525 ms of lead. A longer outage suggests the next burst may
 * also be late. A zero gap asks for the nominal lead (health reporting).
 * A bench override always selects its exact lead, including zero. */
static inline uint32_t jr_pb_refill_target(uint32_t gap_ms, int32_t refill_ms)
{
    if (refill_ms >= 0) return (uint32_t)refill_ms;
    if (!gap_ms || gap_ms >= JR_JITTER_PREROLL_FLOOR_MS) return PB_REFILL_MS_DEFAULT;
    return PB_REFILL_MS_MIN + gap_ms * (PB_REFILL_MS_DEFAULT - PB_REFILL_MS_MIN)
                              / JR_JITTER_PREROLL_FLOOR_MS;
}

static inline jr_pb_pass_t jr_pb_step(jr_pb_gate_t *g, uint32_t now_ms,
                                      size_t avail, size_t chunk, bool tail,
                                      uint32_t preroll_ms, int32_t refill_ms)
{
    jr_pb_pass_t pass = {0};
    if (!avail) {
        if (g->phase == PB_PLAYING) {
            g->phase = PB_DRY;
            g->since_ms = now_ms;
        }
        return pass;
    }
    const size_t take = avail < chunk ? avail : chunk;
    if (g->tone) {
        pass.earcon = true;
        pass.take = take < g->tone ? take : g->tone;
        g->tone -= pass.take;
        return pass;
    }
    if (g->phase == PB_DRY || g->phase == PB_IDLE) {
        const uint32_t gap = now_ms - g->since_ms;
        const bool refill = g->phase == PB_DRY && gap <= JR_JITTER_REPLY_GAP_MS;
        /* Only a live DAC tail on the first returning packet bridges a gap.
         * Once a real refill has started a later wake cannot bypass it. */
        if (refill && tail && gap < JR_JITTER_TAIL_MS) {
            g->phase = PB_PLAYING;
        } else {
            g->phase = refill ? PB_REFILL_WAIT : PB_START_WAIT;
            g->since_ms = now_ms;
            uint32_t lead = preroll_ms;
            if (refill) {
                lead = jr_pb_refill_target(gap, refill_ms);
                /* Escalate once per reply, on a second audible hole.
                 * Freeze this target until release so wakeups stay exact. */
                if (gap >= JR_JITTER_HOLE_MIN_MS && refill_ms < 0) {
                    if (g->had_hole) lead += JR_JITTER_STEP_UP_MS;
                    g->had_hole = true;
                }
            } else {
                g->had_hole = false;
            }
            g->target = lead * 24u;
        }
    }
    if (g->phase != PB_PLAYING) {
        const uint32_t elapsed = now_ms - g->since_ms;
        pass.full = avail >= g->target;
        if (!pass.full && !g->final) {
            const uint32_t max_wait = g->phase == PB_REFILL_WAIT
                ? PB_REFILL_MAX_WAIT_MS : PB_PRIME_MAX_WAIT_MS;
            if (elapsed < max_wait) {
                pass.wait_ms = max_wait - elapsed;
                return pass;
            }
            pass.timed_out = true;
        }
        if (g->phase == PB_REFILL_WAIT) pass.refill_held_ms = elapsed;
        g->phase = PB_PLAYING;
    }
    pass.take = take;
    if (g->final && take == avail) *g = (jr_pb_gate_t){0};
    return pass;
}

/* At most two contiguous copies from PSRAM, one publication of the head. */
static inline size_t jr_pb_read(int16_t *out, const int16_t *ring, size_t capacity,
                                size_t head, size_t count)
{
    const size_t first = count < capacity - head ? count : capacity - head;
    memcpy(out, ring + head, first * sizeof(*out));
    if (count > first) memcpy(out + first, ring, (count - first) * sizeof(*out));
    return head + count >= capacity ? head + count - capacity : head + count;
}
