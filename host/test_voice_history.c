/* SPDX-License-Identifier: Apache-2.0 */
#include "unity.h"
#include "jr_core/voice_history.h"

#include <string.h>

static void retained_across_sleep_reset_and_wrap(void)
{
    jr_voice_history_t rtc = {0}, restored;
    jr_voice_history_restore(&rtc);
    for (uint32_t i = 0; i < JR_VOICE_HISTORY_CAP + 3; i++) {
        const jr_voice_reply_t r = { .start_uptime_ms = i, .duration_ms = i + 10 };
        jr_voice_history_append(&rtc, &r);
    }
    /* Each boot gets fresh runtime state; only the RTC bytes are carried. */
    memcpy(&restored, &rtc, sizeof rtc);
    jr_voice_history_restore(&restored);
    TEST_ASSERT_TRUE(jr_voice_history_valid(&restored));
    TEST_ASSERT_EQUAL_UINT32(16, restored.count);
    for (uint32_t i = 0; i < restored.count; ++i) {
        TEST_ASSERT_EQUAL_UINT32(i + 3, jr_voice_history_at(&restored, i)->start_uptime_ms);
        TEST_ASSERT_EQUAL_UINT32(i + 13, jr_voice_history_at(&restored, i)->duration_ms);
    }
    TEST_ASSERT_NULL(jr_voice_history_at(&restored, 16));
    const jr_voice_reply_t next = { .start_unix_s = 1780000000 };
    jr_voice_history_append(&restored, &next);
    memcpy(&rtc, &restored, sizeof rtc);
    jr_voice_history_restore(&rtc);
    TEST_ASSERT_EQUAL_UINT32(4, jr_voice_history_at(&rtc, 0)->start_uptime_ms);
    TEST_ASSERT_EQUAL_UINT32(1780000000, jr_voice_history_at(&rtc, 15)->start_unix_s);
}

static void rejects_power_on_garbage(void)
{
    jr_voice_history_t rtc;
    memset(&rtc, 0xa5, sizeof rtc);
    TEST_ASSERT_FALSE(jr_voice_history_valid(&rtc));
    jr_voice_history_restore(&rtc);
    TEST_ASSERT_EQUAL_UINT32(0, rtc.count);
    TEST_ASSERT_NULL(jr_voice_history_at(&rtc, 0));
}

static void rejects_bad_checksum(void)
{
    jr_voice_history_t rtc = {0};
    jr_voice_history_restore(&rtc);
    const jr_voice_reply_t reply = { .duration_ms = 1200 };
    jr_voice_history_append(&rtc, &reply);
    rtc.replies[0].duration_ms ^= 1u;
    TEST_ASSERT_FALSE(jr_voice_history_valid(&rtc));
    jr_voice_history_restore(&rtc);
    TEST_ASSERT_NULL(jr_voice_history_at(&rtc, 0));
}

static void clean_verdict(void)
{
    const jr_voice_reply_t r = { .rx_gap_max_ms = 180, .parser_wait_max_ms = 110,
                                  .playback = {.feeder_stall_max_ms = 32, .refill_max_ms = 129} };
    TEST_ASSERT_EQUAL(JR_VOICE_CLEAN, jr_voice_verdict(&r));
}

static void late_network_verdict(void)
{
    const jr_voice_reply_t r = { .rx_gap_max_ms = 800, .parser_wait_max_ms = 28,
        .playback = {.holes = 1, .hole_max_ms = 234, .refill_max_ms = 580, .refill_holds = 1} };
    TEST_ASSERT_EQUAL(JR_VOICE_LATE_NETWORK, jr_voice_verdict(&r));
}

static void parser_wait_verdict(void)
{
    const jr_voice_reply_t r = { .rx_gap_max_ms = 42, .parser_wait_max_ms = 480,
                                 .playback = {.holes = 1, .hole_max_ms = 180} };
    TEST_ASSERT_EQUAL(JR_VOICE_PARSER_WAIT, jr_voice_verdict(&r));
}

static void feeder_stall_verdict(void)
{
    const jr_voice_reply_t r = { .rx_gap_max_ms = 180, .playback.feeder_stall_max_ms = 250 };
    TEST_ASSERT_EQUAL(JR_VOICE_FEEDER_STALL, jr_voice_verdict(&r));
}

static void refill_hold_verdict(void)
{
    const jr_voice_reply_t hold = { .rx_gap_max_ms = 110, .playback = {
        .refill_max_ms = 130, .refill_holds = 1} };
    const jr_voice_reply_t hole = { .playback = {.holes = 1, .hole_max_ms = 155} };
    TEST_ASSERT_EQUAL(JR_VOICE_REFILL_HOLD, jr_voice_verdict(&hold));
    TEST_ASSERT_EQUAL(JR_VOICE_REFILL_HOLD, jr_voice_verdict(&hole));
}

static void mixed_verdict(void)
{
    const jr_voice_reply_t r = { .rx_gap_max_ms = 800, .playback = {
        .holes = 1, .hole_max_ms = 450, .feeder_stall_max_ms = 250} };
    TEST_ASSERT_EQUAL(JR_VOICE_MIXED, jr_voice_verdict(&r));
}

static void consecutive_replies_have_separate_maxima(void)
{
    jr_voice_history_t rtc = {0};
    jr_voice_history_restore(&rtc);
    jr_voice_window_t w = {0};
    jr_voice_window_rx(&w, 500, 280);
    jr_voice_window_rx(&w, 900, 40);
    jr_voice_playback_note(&w.reply.playback, 300, 600, 160);
    jr_voice_playback_note(&w.reply.playback, 150, 330, 30);
    jr_voice_window_fps(&w, 800, 10, false);
    jr_voice_window_fps(&w, 1800, 12, false);
    jr_voice_window_fps(&w, 2800, 36, true);
    jr_voice_history_append(&rtc, &w.reply);

    w = (jr_voice_window_t){0};
    jr_voice_window_rx(&w, 8000, 12);
    jr_voice_window_rx(&w, 8050, 8);
    jr_voice_playback_note(&w.reply.playback, 0, 0, 32);
    jr_voice_window_fps(&w, 8000, 100, false);
    jr_voice_window_fps(&w, 8500, 112, true);
    jr_voice_history_append(&rtc, &w.reply);

    const jr_voice_reply_t *a = jr_voice_history_at(&rtc, 0);
    const jr_voice_reply_t *b = jr_voice_history_at(&rtc, 1);
    TEST_ASSERT_EQUAL_UINT32(400, a->rx_gap_max_ms);
    TEST_ASSERT_EQUAL_UINT32(280, a->parser_wait_max_ms);
    TEST_ASSERT_EQUAL_UINT32(2, a->playback.holes);
    TEST_ASSERT_EQUAL_UINT32(300, a->playback.hole_max_ms);
    TEST_ASSERT_EQUAL_UINT32(930, a->playback.refill_total_ms);
    TEST_ASSERT_EQUAL_UINT32(600, a->playback.refill_max_ms);
    TEST_ASSERT_EQUAL_UINT32(160, a->playback.feeder_stall_max_ms);
    TEST_ASSERT_EQUAL_UINT32(20, a->fps_min_x10);
    TEST_ASSERT_EQUAL_UINT32(50, b->rx_gap_max_ms);
    TEST_ASSERT_EQUAL_UINT32(12, b->parser_wait_max_ms);
    TEST_ASSERT_EQUAL_UINT32(0, b->playback.holes);
    TEST_ASSERT_EQUAL_UINT32(0, b->playback.hole_max_ms);
    TEST_ASSERT_EQUAL_UINT32(0, b->playback.refill_holds);
    TEST_ASSERT_EQUAL_UINT32(0, b->playback.refill_total_ms);
    TEST_ASSERT_EQUAL_UINT32(0, b->playback.refill_max_ms);
    TEST_ASSERT_EQUAL_UINT32(32, b->playback.feeder_stall_max_ms);
    TEST_ASSERT_EQUAL_UINT32(240, b->fps_min_x10);
}

void voice_history_tests_run(void)
{
    RUN_TEST(retained_across_sleep_reset_and_wrap);
    RUN_TEST(rejects_power_on_garbage);
    RUN_TEST(rejects_bad_checksum);
    RUN_TEST(clean_verdict);
    RUN_TEST(late_network_verdict);
    RUN_TEST(parser_wait_verdict);
    RUN_TEST(feeder_stall_verdict);
    RUN_TEST(refill_hold_verdict);
    RUN_TEST(mixed_verdict);
    RUN_TEST(consecutive_replies_have_separate_maxima);
}
