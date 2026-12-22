/* SPDX-License-Identifier: Apache-2.0 */
#include "jr_core/voice_history.h"

#include <stddef.h>
#include <string.h>

#define HISTORY_MAGIC 0x4a525601u  /* JR voice, RTC layout v1 */

static uint32_t checksum(const jr_voice_history_t *h)
{
    uint32_t hash = 2166136261u;
    const unsigned char *bytes = (const unsigned char *)h;
    for (size_t i = 0; i < offsetof(jr_voice_history_t, checksum); ++i) {
        hash = (hash ^ bytes[i]) * 16777619u;
    }
    return hash;
}

bool jr_voice_history_valid(const jr_voice_history_t *h)
{
    return h->magic == HISTORY_MAGIC && h->next < JR_VOICE_HISTORY_CAP &&
           h->count <= JR_VOICE_HISTORY_CAP && h->checksum == checksum(h);
}

void jr_voice_history_restore(jr_voice_history_t *h)
{
    if (!jr_voice_history_valid(h)) {
        memset(h, 0, sizeof *h);
        h->magic = HISTORY_MAGIC;
        h->checksum = checksum(h);
    }
}

void jr_voice_history_append(jr_voice_history_t *h, const jr_voice_reply_t *r)
{
    h->replies[h->next] = *r;
    h->replies[h->next].verdict = jr_voice_verdict(r);
    h->next = (h->next + 1u) % JR_VOICE_HISTORY_CAP;
    if (h->count < JR_VOICE_HISTORY_CAP) ++h->count;
    h->checksum = checksum(h);
}

const jr_voice_reply_t *jr_voice_history_at(const jr_voice_history_t *h, uint32_t i)
{
    if (i >= h->count) return NULL;
    return &h->replies[(h->next + JR_VOICE_HISTORY_CAP - h->count + i) % JR_VOICE_HISTORY_CAP];
}

const char *jr_voice_verdict_name(uint32_t verdict)
{
    switch (verdict) {
    case JR_VOICE_CLEAN: return "clean";
    case JR_VOICE_LATE_NETWORK: return "late_network";
    case JR_VOICE_PARSER_WAIT: return "parser_wait";
    case JR_VOICE_FEEDER_STALL: return "feeder_stall";
    case JR_VOICE_REFILL_HOLD: return "refill_hold";
    default: return "mixed";
    }
}

jr_voice_verdict_t jr_voice_verdict(const jr_voice_reply_t *r)
{
    /* A late frame inside an unbroken buffer isn't itself a stutter. A
     * feeder stall >= three 32 ms writes can starve DMA without a dry ring. */
    const bool hole = r->playback.holes != 0u;
    const bool network = hole && r->rx_gap_max_ms >= 130u;
    const bool parser = hole && r->parser_wait_max_ms >= 96u;
    const bool feeder = r->playback.feeder_stall_max_ms >= 96u;
    /* Refill follows starvation; it is not an independent trigger. */
    if (network + parser + feeder > 1) return JR_VOICE_MIXED;
    if (network) return JR_VOICE_LATE_NETWORK;
    if (parser) return JR_VOICE_PARSER_WAIT;
    if (feeder) return JR_VOICE_FEEDER_STALL;
    if (hole || r->playback.refill_max_ms >= 130u) return JR_VOICE_REFILL_HOLD;
    return JR_VOICE_CLEAN;
}

static void max_with(uint32_t *max, uint32_t value)
{
    if (value > *max) *max = value;
}

void jr_voice_playback_note(jr_voice_playback_t *p, uint32_t hole_ms,
                            uint32_t refill_ms, uint32_t feeder_gap_ms)
{
    if (hole_ms) {
        ++p->holes;
        max_with(&p->hole_max_ms, hole_ms);
    }
    if (refill_ms) {
        ++p->refill_holds;
        p->refill_total_ms += refill_ms;
        max_with(&p->refill_max_ms, refill_ms);
    }
    max_with(&p->feeder_stall_max_ms, feeder_gap_ms);
}

void jr_voice_window_rx(jr_voice_window_t *w, uint32_t at_ms, uint32_t wait_ms)
{
    if (w->rx_seen) max_with(&w->reply.rx_gap_max_ms, at_ms - w->rx_ms);
    w->rx_ms = at_ms;
    w->rx_seen = true;
    max_with(&w->reply.parser_wait_max_ms, wait_ms);
}

void jr_voice_window_fps(jr_voice_window_t *w, uint32_t now_ms,
                         uint32_t frames, bool end)
{
    if (!w->fps_started) {
        w->fps_started = true;
    } else {
        const uint32_t elapsed = now_ms - w->fps_ms;
        /* Full windows, plus a final window if this was a short reply (or
         * enough time elapsed to avoid quantizing a normal 24 fps to zero). */
        if (elapsed < 1000u && !(end && elapsed && (!w->fps_sampled || elapsed >= 250u))) return;
        const uint32_t fps = (uint32_t)((frames - w->frames) * 10000ULL / elapsed);
        if (!w->fps_sampled || fps < w->reply.fps_min_x10) w->reply.fps_min_x10 = fps;
        w->fps_sampled = true;
    }
    w->fps_ms = now_ms;
    w->frames = frames;
}
