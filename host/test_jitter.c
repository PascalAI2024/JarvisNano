/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * host/test_jitter.c — the playback feeder's reply / hole / pre-roll walk,
 * driven on the host with no ring, no DAC and no clock.
 *
 * The stepper is fed the way the feeder feeds it: once per pass, with the
 * ring level it saw, whether the last DAC write is still audible, and whether
 * an earcon owns the ring. A pass is one TICK here; the feeder's own cadence
 * is ~32 ms while writing and 10 ms while dry, and nothing below depends on
 * which — only on the 80 ms tail and the 2.5 s reply window.
 */
#include "unity.h"
#include "jr_dsp/dsp.h"
#include "../components/jr_audio/src/playback_gate.h"
#include <string.h>

#define TICK_MS 10u

typedef struct {
    jr_jitter_t j;
    uint32_t now;
    uint32_t tail_until;      /* the harness's DAC tail, like the feeder's */
    unsigned holes, ignored, gaps_opened, gaps_ended, replies_ended, quiet, changes;
    uint32_t last_hole_ms;
    uint32_t last_prev_ms;
} sim_t;

static void sim_init(sim_t *s, uint32_t preroll_ms)
{
    memset(s, 0, sizeof *s);
    jr_jitter_init(&s->j, preroll_ms);
    s->now = 1000u;
}

static void tick(sim_t *s, uint32_t avail, bool earcon)
{
    const bool tail = (int32_t)(s->tail_until - s->now) > 0;
    jr_jitter_out_t o;
    jr_jitter_feed(&s->j, s->now, avail, tail, earcon, JR_JITTER_CONTINUE, &o);
    s->holes += o.hole_booked;
    s->ignored += o.hole_ignored;
    s->gaps_opened += o.gap_opened;
    s->gaps_ended += o.gap_ended;
    s->replies_ended += o.reply_ended;
    s->quiet += o.quiet;
    s->changes += o.preroll_changed;
    if (o.hole_booked) {
        s->last_hole_ms = o.hole_ms;
    }
    if (o.preroll_changed) {
        s->last_prev_ms = o.preroll_prev_ms;
    }
    if (avail > 0u) {
        /* A write happened this pass; it is audible 80 ms past its end. */
        s->tail_until = s->now + TICK_MS + JR_JITTER_TAIL_MS;
    }
    s->now += TICK_MS;
}

static void play(sim_t *s, uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += TICK_MS) tick(s, 768u, false);
}

static void dry(sim_t *s, uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += TICK_MS) tick(s, 0u, false);
}

/* A reply that plays cleanly, then the silence that ends it. */
static void clean_reply(sim_t *s)
{
    play(s, 400u);
    dry(s, 3000u);
}

/* A reply with one 300 ms network hole in the middle. */
static void holey_reply(sim_t *s)
{
    play(s, 500u);
    dry(s, 300u);
    play(s, 500u);
    dry(s, 3000u);
}

/* The measured defect: a 100 ms tone fed 256 samples at a time by the app
 * task while the prio-19 feeder drains 768 — the ring is dry every other
 * pass with the tone's own tail still audible. */
static void starved_earcon(sim_t *s, uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += TICK_MS) {
        tick(s, (t / TICK_MS) % 2u == 0u ? 256u : 0u, true);
    }
}

static void test_jitter_reply_with_one_hole_steps_600_to_900(void)
{
    sim_t s;
    sim_init(&s, 600u);
    holey_reply(&s);
    TEST_ASSERT_EQUAL_UINT(1u, s.holes);
    TEST_ASSERT_UINT32_WITHIN(TICK_MS, 300u, s.last_hole_ms);
    TEST_ASSERT_EQUAL_UINT(1u, s.replies_ended);
    TEST_ASSERT_EQUAL_UINT(1u, s.gaps_ended);
    TEST_ASSERT_EQUAL_UINT(1u, s.changes);
    TEST_ASSERT_EQUAL_UINT32(600u, s.last_prev_ms);
    TEST_ASSERT_EQUAL_UINT32(900u, s.j.preroll_ms);
}

static void test_jitter_three_clean_replies_step_900_to_700(void)
{
    sim_t s;
    sim_init(&s, 900u);
    clean_reply(&s);
    TEST_ASSERT_EQUAL_UINT32(900u, s.j.preroll_ms);
    clean_reply(&s);
    TEST_ASSERT_EQUAL_UINT32(900u, s.j.preroll_ms);
    clean_reply(&s);
    TEST_ASSERT_EQUAL_UINT32(700u, s.j.preroll_ms);
    TEST_ASSERT_EQUAL_UINT(0u, s.holes);
    TEST_ASSERT_EQUAL_UINT(3u, s.replies_ended);
    TEST_ASSERT_EQUAL_UINT(1u, s.changes);
}

static void test_jitter_earcon_is_no_reply_no_hole_no_step(void)
{
    sim_t s;
    sim_init(&s, 600u);
    starved_earcon(&s, 100u);
    dry(&s, 3000u);
    TEST_ASSERT_GREATER_THAN_UINT(0u, s.quiet);
    TEST_ASSERT_EQUAL_UINT(0u, s.holes);
    TEST_ASSERT_EQUAL_UINT(0u, s.gaps_opened);
    TEST_ASSERT_EQUAL_UINT(0u, s.gaps_ended);
    TEST_ASSERT_EQUAL_UINT(0u, s.replies_ended);
    TEST_ASSERT_EQUAL_UINT(0u, s.changes);
    TEST_ASSERT_EQUAL_UINT32(600u, s.j.preroll_ms);
    TEST_ASSERT_FALSE(s.j.reply_open);
}

static void test_jitter_hole_inside_earcon_tail_is_ignored(void)
{
    sim_t s;
    sim_init(&s, 600u);
    /* Chunked enqueue: the outstanding count itself drops to zero between the
     * app task's chunks, so the starvation hole lands in the earcon's TAIL,
     * not under an outstanding sample. The DAC tail is active throughout. */
    tick(&s, 256u, true);
    tick(&s, 0u, false);
    tick(&s, 256u, true);
    tick(&s, 0u, false);
    tick(&s, 256u, true);
    dry(&s, 3000u);
    TEST_ASSERT_EQUAL_UINT(0u, s.holes);
    TEST_ASSERT_EQUAL_UINT(0u, s.gaps_opened);
    TEST_ASSERT_EQUAL_UINT(0u, s.replies_ended);
    TEST_ASSERT_EQUAL_UINT32(600u, s.j.preroll_ms);

    /* And the stepper is fully awake again for the real reply that follows. */
    clean_reply(&s);
    TEST_ASSERT_EQUAL_UINT(1u, s.replies_ended);
    TEST_ASSERT_EQUAL_UINT(0u, s.holes);
}

static void test_jitter_earcon_after_reply_leaves_it_clean(void)
{
    sim_t s;
    sim_init(&s, 900u);
    /* A reply ends, its tail passes, the owner long-presses mute: the sweep
     * plays inside the 2.5 s window. The reply must still count as clean. */
    play(&s, 400u);
    dry(&s, 200u);
    starved_earcon(&s, 100u);
    dry(&s, 3000u);
    TEST_ASSERT_EQUAL_UINT(0u, s.holes);
    TEST_ASSERT_EQUAL_UINT(1u, s.replies_ended);
    TEST_ASSERT_EQUAL_UINT32(1u, s.j.clean_replies);
    TEST_ASSERT_EQUAL_UINT32(900u, s.j.preroll_ms);
}

static void test_jitter_ceiling_holds_at_1500(void)
{
    sim_t s;
    sim_init(&s, 1400u);
    holey_reply(&s);
    TEST_ASSERT_EQUAL_UINT32(1500u, s.j.preroll_ms);
    holey_reply(&s);
    TEST_ASSERT_EQUAL_UINT32(1500u, s.j.preroll_ms);
    TEST_ASSERT_EQUAL_UINT(2u, s.holes);
    TEST_ASSERT_EQUAL_UINT(1u, s.changes);
}

static void test_jitter_floor_holds_at_600(void)
{
    sim_t s;
    sim_init(&s, 700u);
    clean_reply(&s);
    clean_reply(&s);
    clean_reply(&s);
    TEST_ASSERT_EQUAL_UINT32(600u, s.j.preroll_ms);
    clean_reply(&s);
    clean_reply(&s);
    clean_reply(&s);
    TEST_ASSERT_EQUAL_UINT32(600u, s.j.preroll_ms);
    TEST_ASSERT_EQUAL_UINT(6u, s.replies_ended);
    TEST_ASSERT_EQUAL_UINT(1u, s.changes);
}

static void test_jitter_pinned_preroll_never_moves(void)
{
    sim_t s;
    sim_init(&s, 600u);
    jr_jitter_pin(&s.j, 1000u);
    holey_reply(&s);
    TEST_ASSERT_EQUAL_UINT32(1000u, s.j.preroll_ms);
    clean_reply(&s);
    clean_reply(&s);
    clean_reply(&s);
    TEST_ASSERT_EQUAL_UINT32(1000u, s.j.preroll_ms);
    TEST_ASSERT_EQUAL_UINT(1u, s.holes);          /* still counted */
    TEST_ASSERT_EQUAL_UINT(4u, s.replies_ended);  /* still delimited */
    TEST_ASSERT_EQUAL_UINT(0u, s.changes);

    /* preroll=0 resets to the floor and re-enables the walk. */
    jr_jitter_pin(&s.j, 0u);
    TEST_ASSERT_EQUAL_UINT32(600u, s.j.preroll_ms);
    holey_reply(&s);
    TEST_ASSERT_EQUAL_UINT32(900u, s.j.preroll_ms);
    TEST_ASSERT_EQUAL_UINT(1u, s.changes);

    jr_jitter_pin(&s.j, 5000u);
    TEST_ASSERT_EQUAL_UINT32(3000u, s.j.preroll_ms);
}

/* A reply with one hole of the given length in the middle. */
static void reply_with_hole(sim_t *s, uint32_t hole_ms)
{
    play(s, 500u);
    dry(s, hole_ms);
    play(s, 500u);
    dry(s, 3000u);
}

/* The 2026-11-10 session: holes of 18 and 107 ms (the 80 ms DAC tail covers
 * most of both) must not step the lead; they are still counted, as ignored,
 * so the cockpit can show how often the ring ran that close. */
static void test_jitter_hole_the_tail_covers_is_not_booked(void)
{
    sim_t s;
    sim_init(&s, 600u);
    reply_with_hole(&s, 20u);
    TEST_ASSERT_EQUAL_UINT(0u, s.holes);
    TEST_ASSERT_EQUAL_UINT(1u, s.ignored);
    TEST_ASSERT_EQUAL_UINT(1u, s.replies_ended);
    TEST_ASSERT_EQUAL_UINT32(600u, s.j.preroll_ms);
    TEST_ASSERT_EQUAL_UINT(0u, s.changes);
    TEST_ASSERT_EQUAL_UINT32(1u, s.j.clean_replies);   /* it was a clean reply */

    reply_with_hole(&s, 110u);
    TEST_ASSERT_EQUAL_UINT(0u, s.holes);
    TEST_ASSERT_EQUAL_UINT(2u, s.ignored);
    TEST_ASSERT_EQUAL_UINT32(600u, s.j.preroll_ms);
}

static void test_jitter_hole_you_can_hear_is_still_booked(void)
{
    sim_t s;
    sim_init(&s, 600u);
    reply_with_hole(&s, 210u);
    TEST_ASSERT_EQUAL_UINT(1u, s.holes);
    TEST_ASSERT_EQUAL_UINT(0u, s.ignored);
    TEST_ASSERT_EQUAL_UINT32(900u, s.j.preroll_ms);
}

/* The whole logged session, replayed: six replies with holes of 607 ms, none,
 * 208 ms, 107 ms, none, 18 ms. The old policy booked four holes and walked
 * 600 -> 900 -> 1200 -> 1500; this one books two, ends at 1200, and three
 * clean replies later it comes back down. */
static void test_jitter_the_logged_session_replayed(void)
{
    sim_t s;
    sim_init(&s, 600u);
    reply_with_hole(&s, 610u);
    TEST_ASSERT_EQUAL_UINT32(900u, s.j.preroll_ms);
    clean_reply(&s);
    reply_with_hole(&s, 210u);
    TEST_ASSERT_EQUAL_UINT32(1200u, s.j.preroll_ms);
    reply_with_hole(&s, 110u);
    clean_reply(&s);
    reply_with_hole(&s, 20u);
    TEST_ASSERT_EQUAL_UINT(2u, s.holes);
    TEST_ASSERT_EQUAL_UINT(2u, s.ignored);
    TEST_ASSERT_EQUAL_UINT32(1000u, s.j.preroll_ms);   /* 1200 - 200 after 3 clean */
    clean_reply(&s);
    clean_reply(&s);
    clean_reply(&s);
    TEST_ASSERT_EQUAL_UINT32(800u, s.j.preroll_ms);
}

/* Exercise the production feeder's admission decisions as well as the
 * telemetry above. Ignoring a short hole is only useful if PCM keeps moving. */
static jr_pb_pass_t feed(jr_pb_gate_t *g, uint32_t now, size_t avail, bool tail)
{
    return jr_pb_step(g, now, avail, 768u, tail, 600u, -1);
}

static void test_playback_burst_wakes_on_first_write_and_preroll_only(void)
{
    jr_pb_gate_t g = {0};
    size_t level = 0, drained = 0;
    unsigned wakes = 0;
    /* A 1024 ms burst. Service notifications immediately, then let the
     * first DAC write pace the consumer while the burst finishes. */
    for (unsigned i = 1; i <= 32; ++i) {
        jr_pb_queued(&g, 768, false);
        const bool wake = jr_pb_needs_wake(&g, level, 768, true);
        level += 768;
        if (!wake) continue;
        ++wakes;
        jr_pb_pass_t p = feed(&g, i, level, false);
        if (i == 1) {
            TEST_ASSERT_EQUAL_UINT(0, p.take);
            TEST_ASSERT_TRUE(p.wait_ms > 0);
        } else {
            TEST_ASSERT_EQUAL_UINT(19, i); /* first write past 600 ms */
            TEST_ASSERT_TRUE(p.full);
        }
        drained += p.take;
        level -= p.take;
    }
    TEST_ASSERT_EQUAL_UINT(2, wakes);
    while (level) {
        const size_t take = feed(&g, 32, level, true).take;
        TEST_ASSERT_EQUAL_UINT(768, take);
        drained += take;
        level -= take;
    }
    TEST_ASSERT_EQUAL_UINT(32 * 768, drained);
    TEST_ASSERT_TRUE(jr_pb_needs_wake(&g, 0, 1, true));
}

static void test_playback_refill_wakes_at_target_or_completion_and_retries_power(void)
{
    jr_pb_gate_t g = {.phase = PB_PLAYING};
    feed(&g, 1000, 0, true);
    TEST_ASSERT_TRUE(jr_pb_needs_wake(&g, 0, 96, true));
    TEST_ASSERT_EQUAL_UINT(0, feed(&g, 1500, 96, false).take);
    const size_t target = 875 * 24; /* 500 ms outage */
    TEST_ASSERT_FALSE(jr_pb_needs_wake(&g, 96, target - 97, true));
    TEST_ASSERT_TRUE(jr_pb_needs_wake(&g, target - 1, 1, true));
    TEST_ASSERT_FALSE(jr_pb_needs_wake(&g, target, 1, true));
    TEST_ASSERT_TRUE(jr_pb_needs_wake(&g, 96, 1, false));
    TEST_ASSERT_FALSE(jr_pb_needs_wake(&g, 96, 0, false));
    /* A short final packet still releases the gate without a full lead. */
    TEST_ASSERT_TRUE(jr_pb_complete(&g, 96));
    TEST_ASSERT_EQUAL_UINT(96, feed(&g, 1510, 96, false).take);
    jr_pb_queued(&g, 800, true);
    TEST_ASSERT_TRUE(jr_pb_needs_wake(&g, 0, 800, true));
}

static void test_playback_bridges_only_a_live_dac_tail(void)
{
    jr_pb_gate_t g = {0};
    TEST_ASSERT_TRUE(feed(&g, 100, 600*24, false).full);
    feed(&g, 700, 0, true);
    jr_pb_pass_t p = feed(&g, 779, 128, true);
    TEST_ASSERT_EQUAL_UINT(128, p.take);
    TEST_ASSERT_FALSE(p.full || p.timed_out || p.refill_held_ms);
    feed(&g, 800, 0, true);
    TEST_ASSERT_EQUAL_UINT(0, feed(&g, 820, 128, false).take);
    TEST_ASSERT_EQUAL_UINT(0, feed(&g, 825, 128, true).take);
    p = feed(&g, 930, 880*24, false);
    TEST_ASSERT_TRUE(p.full);
    TEST_ASSERT_EQUAL_UINT32(110, p.refill_held_ms);
    TEST_ASSERT_EQUAL_UINT32(0, feed(&g, 962, 768, true).refill_held_ms);
    feed(&g, 1000, 0, true);
    TEST_ASSERT_EQUAL_UINT(0, feed(&g, 1080, 128, true).take);
}

static void test_playback_real_gap_rebuilds_lead_and_respects_pins(void)
{
    jr_pb_gate_t g = {.phase = PB_PLAYING};
    feed(&g, 1000, 0, true);
    TEST_ASSERT_EQUAL_UINT(0, feed(&g, 1794, 900*24-1, false).take);
    jr_pb_pass_t p = feed(&g, 1810, 900*24, false);
    TEST_ASSERT_TRUE(p.full);
    TEST_ASSERT_EQUAL_UINT32(16, p.refill_held_ms);
    feed(&g, 2000, 0, true);
    p = jr_pb_step(&g, 2794, 900*24-1, 768, false, 600, 900);
    TEST_ASSERT_EQUAL_UINT(0, p.take);
    p = jr_pb_step(&g, 2800, 900*24, 768, false, 600, 900);
    TEST_ASSERT_TRUE(p.full);
    feed(&g, 3000, 0, true);
    p = jr_pb_step(&g, 3794, 40, 768, false, 600, 0);
    TEST_ASSERT_EQUAL_UINT(40, p.take);
    feed(&g, 3800, 0, true);
    TEST_ASSERT_EQUAL_UINT(0, feed(&g, 6400, 599*24, false).take);
    TEST_ASSERT_TRUE(feed(&g, 6420, 600*24, false).full);
}

/* Replay the dry intervals of two Gemini replies. The 2134 ms silence
 * between them must start a new lead even inside the 2500 ms fallback. */
static void test_playback_repeat_holes_adapt_only_within_the_reply(void)
{
    jr_pb_gate_t g = {.phase = PB_PLAYING};
    const uint32_t gaps[] = {615, 301, 637, 475, 220};
    const uint32_t leads[] = {900, 1125, 900, 1168, 1105};
    uint32_t now = 1000;
    for (unsigned i = 0; i < 5; ++i) {
        feed(&g, now, 0, true);
        if (i == 2) {
            TEST_ASSERT_FALSE(jr_pb_complete(&g, 0));
            now += 2134;
            TEST_ASSERT_TRUE(feed(&g, now, 600*24, false).full);
            now += 600;
            feed(&g, now, 0, true);
        }
        now += gaps[i];
        const size_t target = leads[i] * 24;
        TEST_ASSERT_EQUAL_UINT(0, feed(&g, now, target - 1, false).take);
        TEST_ASSERT_TRUE(jr_pb_needs_wake(&g, target - 1, 1, true));
        TEST_ASSERT_TRUE(feed(&g, now + 10, target, false).full);
        now += 10 + leads[i];
    }
    /* A missing end marker falls back to silence. Neither a bridged tail
     * nor a near miss may escalate the next genuine outage. */
    feed(&g, now, 0, true);
    now += JR_JITTER_REPLY_GAP_MS + 1;
    TEST_ASSERT_TRUE(feed(&g, now, 600*24, false).full);
    feed(&g, now + 600, 0, true);
    TEST_ASSERT_EQUAL_UINT(768, feed(&g, now + 620, 768, true).take);
    feed(&g, now + 652, 0, true);
    TEST_ASSERT_TRUE(feed(&g, now + 760, 900*24, false).full);
    feed(&g, now + 1660, 0, true);
    TEST_ASSERT_TRUE(feed(&g, now + 2260, 900*24, false).full);
    feed(&g, now + 3160, 0, true);
    TEST_ASSERT_EQUAL_UINT(0, feed(&g, now + 3760, 1200*24 - 1, false).take);
    TEST_ASSERT_TRUE(feed(&g, now + 3770, 1200*24, false).full);
}

static void test_playback_terminal_drains_once_and_never_primes_next_reply(void)
{
    jr_pb_gate_t g = {0};
    jr_pb_queued(&g, 900, false);
    TEST_ASSERT_EQUAL_UINT(0, feed(&g, 0, 900, false).take);
    TEST_ASSERT_TRUE(jr_pb_complete(&g, 900));
    TEST_ASSERT_TRUE(jr_pb_complete(&g, 900));
    jr_pb_pass_t p = feed(&g, 30, 900, false);
    TEST_ASSERT_EQUAL_UINT(768, p.take);
    TEST_ASSERT_FALSE(p.full || p.timed_out);
    TEST_ASSERT_EQUAL_UINT(132, feed(&g, 62, 132, true).take);
    TEST_ASSERT_EQUAL_UINT(0, feed(&g, 63, 50, true).take);
    TEST_ASSERT_TRUE(jr_pb_complete(&g, 50));
    jr_pb_queued(&g, 30, false);  /* newer data supersedes the marker */
    TEST_ASSERT_EQUAL_UINT(0, feed(&g, 80, 80, false).take);
    TEST_ASSERT_FALSE(jr_pb_complete(&g, 0));
    TEST_ASSERT_TRUE(feed(&g, 100, 600*24, false).full);
    feed(&g, 700, 0, true);
    TEST_ASSERT_EQUAL_UINT(0, feed(&g, 1100, 60, false).take);
    TEST_ASSERT_TRUE(jr_pb_complete(&g, 60));
    p = feed(&g, 1140, 60, false);
    TEST_ASSERT_EQUAL_UINT(60, p.take);
    TEST_ASSERT_EQUAL_UINT32(40, p.refill_held_ms);
    TEST_ASSERT_FALSE(p.full || p.timed_out);
}

static void test_playback_earcon_cannot_drain_or_prime_speech_behind_it(void)
{
    jr_pb_gate_t g = {.phase = PB_PLAYING};
    jr_pb_queued(&g, 800, true);
    TEST_ASSERT_FALSE(jr_pb_complete(&g, 800));
    jr_pb_queued(&g, 300, false);
    jr_pb_pass_t p = feed(&g, 100, 1100, false);
    TEST_ASSERT_TRUE(p.earcon);
    TEST_ASSERT_EQUAL_UINT(768, p.take);
    p = feed(&g, 132, 332, true);
    TEST_ASSERT_TRUE(p.earcon);
    TEST_ASSERT_EQUAL_UINT(32, p.take);
    p = feed(&g, 134, 300, true);
    TEST_ASSERT_FALSE(p.earcon);
    TEST_ASSERT_EQUAL_UINT(0, p.take);
    TEST_ASSERT_TRUE(feed(&g, 200, 600*24, false).full);
    jr_pb_queued(&g, 55, true);
    jr_pb_queued(&g, 66, false);
    TEST_ASSERT_TRUE(jr_pb_complete(&g, 121));
    TEST_ASSERT_EQUAL_UINT(55, feed(&g, 1200, 121, false).take);
    TEST_ASSERT_EQUAL_UINT(66, feed(&g, 1203, 66, true).take);
}

static void test_playback_timeout_and_gap_survive_clock_wrap(void)
{
    jr_pb_gate_t g = {.phase = PB_PLAYING};
    feed(&g, UINT32_MAX - 30, 0, true);
    TEST_ASSERT_EQUAL_UINT(100, feed(&g, 10, 100, true).take);
    feed(&g, UINT32_MAX - 600, 0, true);
    TEST_ASSERT_EQUAL_UINT(0, feed(&g, UINT32_MAX - 100, 100, false).take);
    TEST_ASSERT_EQUAL_UINT32(1, feed(&g, 1898, 100, false).wait_ms);
    jr_pb_pass_t p = feed(&g, 1899, 100, false);
    TEST_ASSERT_EQUAL_UINT(100, p.take);
    TEST_ASSERT_TRUE(p.timed_out);
    TEST_ASSERT_EQUAL_UINT32(2000, p.refill_held_ms);
    TEST_ASSERT_FALSE(feed(&g, 1900, 100, true).timed_out);
}

static void test_playback_ring_copy_preserves_order_across_every_split(void)
{
    const int16_t ring[] = {-2, 3, 5, -99, 0, 17, 120, INT16_MIN};
    for (size_t head = 0; head < 8; ++head) {
        for (size_t count = 1; count < 8; ++count) {
            int16_t out[8] = {0};
            const size_t next = jr_pb_read(out, ring, 8, head, count);
            TEST_ASSERT_EQUAL_UINT((head + count) % 8, next);
            for (size_t i = 0; i < count; ++i) {
                TEST_ASSERT_EQUAL_INT16(ring[(head + i) % 8], out[i]);
            }
            TEST_ASSERT_EQUAL_INT16(0, out[count]);
        }
    }
}

/* ---- registration (called from test_core.c main, inside UNITY_BEGIN/END) ---- */
static void test_jitter_terminal_closes_reply_before_next_turn(void)
{
    jr_jitter_t j;
    jr_jitter_out_t o;
    jr_jitter_init(&j, 600u);
    jr_jitter_feed(&j, 0, 480, false, false, JR_JITTER_CONTINUE, &o);
    jr_jitter_feed(&j, 20, 0, true, false, JR_JITTER_CONTINUE, &o);
    jr_jitter_feed(&j, 635, 480, false, false, JR_JITTER_CONTINUE, &o);
    TEST_ASSERT_TRUE(o.hole_booked);
    jr_jitter_feed(&j, 655, 0, true, false, JR_JITTER_COMPLETE, &o);
    TEST_ASSERT_TRUE(o.reply_ended);
    TEST_ASSERT_EQUAL_UINT32(1u, o.reply_holes);
    TEST_ASSERT_EQUAL_UINT32(900u, o.preroll_ms);
    TEST_ASSERT_FALSE(o.gap_opened);
    jr_jitter_feed(&j, 656, 0, true, false, JR_JITTER_COMPLETE, &o);
    TEST_ASSERT_FALSE(o.reply_ended);
    jr_jitter_feed(&j, 655 + 2134, 480, false, false, JR_JITTER_CONTINUE, &o);
    TEST_ASSERT_FALSE(o.hole_booked);
    TEST_ASSERT_TRUE(j.reply_open);
    jr_jitter_feed(&j, 2810, 0, true, false, JR_JITTER_CONTINUE, &o);
    jr_jitter_feed(&j, 3100, 480, false, false, JR_JITTER_CANCEL, &o);
    TEST_ASSERT_FALSE(o.reply_ended);
    TEST_ASSERT_FALSE(o.hole_booked);
    TEST_ASSERT_TRUE(j.reply_open);
    TEST_ASSERT_EQUAL_UINT32(0u, j.clean_replies);
    jr_jitter_feed(&j, 3200, 480, false, false, JR_JITTER_COMPLETE, &o);
    TEST_ASSERT_TRUE(o.reply_ended);
    TEST_ASSERT_TRUE(j.reply_open);
    TEST_ASSERT_EQUAL_UINT32(1u, j.clean_replies);
}

void jitter_tests_run(void)
{
    RUN_TEST(test_playback_burst_wakes_on_first_write_and_preroll_only);
    RUN_TEST(test_playback_refill_wakes_at_target_or_completion_and_retries_power);
    RUN_TEST(test_playback_bridges_only_a_live_dac_tail);
    RUN_TEST(test_playback_real_gap_rebuilds_lead_and_respects_pins);
    RUN_TEST(test_playback_repeat_holes_adapt_only_within_the_reply);
    RUN_TEST(test_playback_terminal_drains_once_and_never_primes_next_reply);
    RUN_TEST(test_playback_earcon_cannot_drain_or_prime_speech_behind_it);
    RUN_TEST(test_playback_timeout_and_gap_survive_clock_wrap);
    RUN_TEST(test_playback_ring_copy_preserves_order_across_every_split);
    RUN_TEST(test_jitter_hole_the_tail_covers_is_not_booked);
    RUN_TEST(test_jitter_hole_you_can_hear_is_still_booked);
    RUN_TEST(test_jitter_the_logged_session_replayed);
    RUN_TEST(test_jitter_reply_with_one_hole_steps_600_to_900);
    RUN_TEST(test_jitter_three_clean_replies_step_900_to_700);
    RUN_TEST(test_jitter_earcon_is_no_reply_no_hole_no_step);
    RUN_TEST(test_jitter_hole_inside_earcon_tail_is_ignored);
    RUN_TEST(test_jitter_earcon_after_reply_leaves_it_clean);
    RUN_TEST(test_jitter_ceiling_holds_at_1500);
    RUN_TEST(test_jitter_floor_holds_at_600);
    RUN_TEST(test_jitter_pinned_preroll_never_moves);
    RUN_TEST(test_jitter_terminal_closes_reply_before_next_turn);
}
