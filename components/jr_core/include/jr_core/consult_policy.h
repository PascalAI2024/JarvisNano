/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * One owner serializes access. Zero initialization admits the first consult.
 * Store timings and aggregate counts only. All times use the same ms clock.
 */
#ifndef JR_CORE_CONSULT_POLICY_H
#define JR_CORE_CONSULT_POLICY_H

#include <stdbool.h>
#include <stdint.h>

#define JR_CONSULT_GAP_MS      15000u
#define JR_CONSULT_WINDOW_MS  600000u
#define JR_CONSULT_LIMIT           3u
#define JR_CONSULT_SLOW_MS     12000u
#define JR_CONSULT_MAX_BACKOFF_MS 300000u

typedef struct {
    uint32_t attempts, successes, failures, latency_ms;
    uint32_t starts_ms[JR_CONSULT_LIMIT];  /* newest first, including cancellations */
    uint32_t finished_ms, backoff_ms;
    uint8_t used;
    bool busy, cooling;
} jr_consult_policy_t;

/* UINT32_MAX means the current call must finish or be cancelled first.
 * Compare unsigned ages, so a clock wrap and idle spans over INT32_MAX
 * work alike. A full 2^32 ms gap is unobservable with this clock. */
static inline uint32_t jr_consult_wait_ms(const jr_consult_policy_t *p, uint32_t now_ms)
{
    if (p->busy) return UINT32_MAX;
    if (!p->used) return 0u;
    const uint32_t age = now_ms - p->starts_ms[0];
    uint32_t wait = age < JR_CONSULT_GAP_MS ? JR_CONSULT_GAP_MS - age : 0u;
    if (p->used == JR_CONSULT_LIMIT && age < JR_CONSULT_WINDOW_MS) {
        const uint32_t oldest = now_ms - p->starts_ms[JR_CONSULT_LIMIT - 1u];
        if (oldest < JR_CONSULT_WINDOW_MS && JR_CONSULT_WINDOW_MS - oldest > wait)
            wait = JR_CONSULT_WINDOW_MS - oldest;
    }
    if (p->cooling) {
        const uint32_t elapsed = now_ms - p->finished_ms;
        if (elapsed < p->backoff_ms && p->backoff_ms - elapsed > wait)
            wait = p->backoff_ms - elapsed;
    }
    return wait;
}

static inline bool jr_consult_begin(jr_consult_policy_t *p, uint32_t now_ms)
{
    if (jr_consult_wait_ms(p, now_ms)) return false;
    /* Trim expired starts before shifting. At most two can still count. */
    unsigned keep = 0;
    while (keep < p->used && keep < JR_CONSULT_LIMIT - 1u &&
           now_ms - p->starts_ms[keep] < JR_CONSULT_WINDOW_MS)
        ++keep;
    for (unsigned i = keep; i; --i) p->starts_ms[i] = p->starts_ms[i - 1u];
    p->used = (uint8_t)(keep + 1u);
    p->starts_ms[0] = now_ms;
    p->cooling = false;
    p->busy = true;
    ++p->attempts;
    return true;
}

static inline void jr_consult_finish(jr_consult_policy_t *p, uint32_t now_ms, bool success)
{
    if (!p->busy) return;
    const uint32_t sample = now_ms - p->starts_ms[0];
    /* Seed from the first completed call, then weight each new sample 1/4. */
    p->latency_ms = (p->successes || p->failures)
        ? (uint32_t)((3ull * p->latency_ms + sample + 2u) / 4u) : sample;
    if (success) ++p->successes;
    else ++p->failures;
    if (success && sample <= JR_CONSULT_SLOW_MS) {
        p->backoff_ms = 0u;
    } else {
        /* A slow success costs 30 s, a failure at least 60 s. Repeated
         * trouble doubles the delay until a responsive call resets it. */
        const uint32_t floor_ms = success ? 30000u : 60000u;
        uint32_t delay = 2u * p->backoff_ms;
        if (delay < floor_ms) delay = floor_ms;
        p->backoff_ms = delay < JR_CONSULT_MAX_BACKOFF_MS ? delay : JR_CONSULT_MAX_BACKOFF_MS;
    }
    p->finished_ms = now_ms;
    p->cooling = p->backoff_ms != 0u;
    p->busy = false;
}

static inline void jr_consult_cancel(jr_consult_policy_t *p)
{
    p->busy = false;
}

#endif /* JR_CORE_CONSULT_POLICY_H */
