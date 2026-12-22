/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define JR_VOICE_HISTORY_CAP 16u

typedef enum {
    JR_VOICE_CLEAN, JR_VOICE_LATE_NETWORK, JR_VOICE_PARSER_WAIT,
    JR_VOICE_FEEDER_STALL, JR_VOICE_REFILL_HOLD, JR_VOICE_MIXED,
} jr_voice_verdict_t;

typedef struct {
    uint32_t preroll_ms, holes, hole_max_ms;
    uint32_t refill_holds, refill_total_ms, refill_max_ms, feeder_stall_max_ms;
} jr_voice_playback_t;

typedef struct {
    uint32_t start_unix_s;       /* 0 until wall time is set */
    uint32_t start_uptime_ms;    /* first PCM received, relative to this boot */
    uint32_t duration_ms;        /* first PCM received through playback drain */
    jr_voice_playback_t playback;
    uint32_t rx_gap_max_ms, parser_wait_max_ms;
    uint32_t fps_min_x10;        /* minimum measured interval rate, not target FPS */
    uint32_t cpu_mhz;            /* gear at first PCM */
    int32_t rssi_dbm;           /* 0 when unavailable */
    uint32_t verdict;           /* jr_voice_verdict_t, fixed RTC layout */
} jr_voice_reply_t;

typedef struct {
    uint32_t magic, next, count;
    jr_voice_reply_t replies[JR_VOICE_HISTORY_CAP];
    uint32_t checksum;
} jr_voice_history_t;

/* Runtime only; never persisted. One instance per active reply, zeroed at
 * its start. Playback has a separate window owned by the feeder/ring. */
typedef struct {
    jr_voice_reply_t reply;
    uint32_t rx_ms, fps_ms, frames;
    bool rx_seen, fps_started, fps_sampled;
} jr_voice_window_t;

bool jr_voice_history_valid(const jr_voice_history_t *h);
void jr_voice_history_restore(jr_voice_history_t *h);
void jr_voice_history_append(jr_voice_history_t *h, const jr_voice_reply_t *r);
const jr_voice_reply_t *jr_voice_history_at(const jr_voice_history_t *h, uint32_t i);
const char *jr_voice_verdict_name(uint32_t verdict);
jr_voice_verdict_t jr_voice_verdict(const jr_voice_reply_t *r);

void jr_voice_playback_note(jr_voice_playback_t *p, uint32_t hole_ms,
                            uint32_t refill_ms, uint32_t feeder_gap_ms);
void jr_voice_window_rx(jr_voice_window_t *w, uint32_t at_ms, uint32_t wait_ms);
void jr_voice_window_fps(jr_voice_window_t *w, uint32_t now_ms,
                         uint32_t frames, bool end);
