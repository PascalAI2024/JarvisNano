/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host tests for the interface cues: the gate and the generator. No ESP-IDF.
 */
#include "unity.h"
#include "jr_core/cue.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define PEAK_CAP_LSB (32767 * (int)JR_CUE_MAX_PERMILLE / 1000 + 1)

static jr_cue_ctx_t calm(void)
{
    jr_cue_ctx_t c = {
        .ui_sounds = true, .owner_muted = false, .phase = JR_ST_IDLE,
        .mood = JR_MOOD_AWAKE, .ota_active = false, .now_ms = 10000u,
    };
    return c;
}

/* ---- the gate ---- */

static void test_gate_allows_every_kind_when_calm_and_physical(void)
{
    for (int k = 0; k < JR_CUE_EXPRESSION; ++k) {
        jr_cue_gate_t g = {0};
        jr_cue_ctx_t c = calm();
        TEST_ASSERT_TRUE_MESSAGE(
            jr_cue_allow(&g, &c, (jr_cue_kind_t)k, JR_CUE_SOURCE_PHYSICAL),
            "a calm, unmuted, physical cue plays");
    }
}

static void test_gate_synthetic_input_never_sounds(void)
{
    for (int k = 0; k < JR_CUE_KIND_COUNT; ++k) {
        jr_cue_gate_t g = {0};
        jr_cue_ctx_t c = calm();
        TEST_ASSERT_FALSE(
            jr_cue_allow(&g, &c, (jr_cue_kind_t)k, JR_CUE_SOURCE_SYNTHETIC));
        TEST_ASSERT_FALSE_MESSAGE(g.tick_seen,
            "a refused synthetic tick must not start the tick clock");
        TEST_ASSERT_FALSE_MESSAGE(g.scrub_seen,
            "a refused synthetic scrub must not start the scrub clock");
    }
}

static void test_gate_owner_mute_silences_every_kind(void)
{
    for (int k = 0; k < JR_CUE_KIND_COUNT; ++k) {
        jr_cue_gate_t g = {0};
        jr_cue_ctx_t c = calm();
        c.owner_muted = true;
        TEST_ASSERT_FALSE(jr_cue_allow(&g, &c, (jr_cue_kind_t)k,
            k >= JR_CUE_EXPRESSION ? JR_CUE_SOURCE_COMPANION : JR_CUE_SOURCE_PHYSICAL));
    }
}

static void test_gate_setting_off_silences_every_kind(void)
{
    for (int k = 0; k < JR_CUE_KIND_COUNT; ++k) {
        jr_cue_gate_t g = {0};
        jr_cue_ctx_t c = calm();
        c.ui_sounds = false;
        TEST_ASSERT_FALSE(jr_cue_allow(&g, &c, (jr_cue_kind_t)k,
            k >= JR_CUE_EXPRESSION ? JR_CUE_SOURCE_COMPANION : JR_CUE_SOURCE_PHYSICAL));
    }
}

static void test_gate_open_microphone_and_speech_block(void)
{
    const jr_state_t blocked[] = { JR_ST_LISTENING, JR_ST_THINKING,
                                   JR_ST_SPEAKING, JR_ST_ASKING };
    const jr_state_t open[] = { JR_ST_IDLE, JR_ST_CONNECTING,
                                JR_ST_HANDSHAKING, JR_ST_DRAINING,
                                JR_ST_RECONNECTING, JR_ST_BACKOFF,
                                JR_ST_FATAL };
    for (size_t i = 0; i < sizeof blocked / sizeof blocked[0]; ++i) {
        jr_cue_gate_t g = {0};
        jr_cue_ctx_t c = calm();
        c.phase = blocked[i];
        TEST_ASSERT_FALSE(
            jr_cue_allow(&g, &c, JR_CUE_CONFIRM, JR_CUE_SOURCE_PHYSICAL));
    }
    for (size_t i = 0; i < sizeof open / sizeof open[0]; ++i) {
        jr_cue_gate_t g = {0};
        jr_cue_ctx_t c = calm();
        c.phase = open[i];
        TEST_ASSERT_TRUE(
            jr_cue_allow(&g, &c, JR_CUE_CONFIRM, JR_CUE_SOURCE_PHYSICAL));
    }
}

static void test_gate_rest_moods_and_ota_block(void)
{
    const jr_mood_t moods[] = { JR_MOOD_AWAKE, JR_MOOD_AMBIENT,
                                JR_MOOD_WHISPER, JR_MOOD_DREAM };
    const bool plays[] = { true, true, false, false };
    for (int i = 0; i < 4; ++i) {
        jr_cue_gate_t g = {0};
        jr_cue_ctx_t c = calm();
        c.mood = moods[i];
        TEST_ASSERT_EQUAL(plays[i],
            jr_cue_allow(&g, &c, JR_CUE_DISMISS, JR_CUE_SOURCE_PHYSICAL));
    }
    jr_cue_gate_t g = {0};
    jr_cue_ctx_t c = calm();
    c.ota_active = true;
    TEST_ASSERT_FALSE(jr_cue_allow(&g, &c, JR_CUE_LIMIT, JR_CUE_SOURCE_PHYSICAL));
}

static void test_gate_tick_rate_limit_is_120_ms(void)
{
    jr_cue_gate_t g = {0};
    jr_cue_ctx_t c = calm();
    TEST_ASSERT_TRUE(jr_cue_allow(&g, &c, JR_CUE_TICK, JR_CUE_SOURCE_PHYSICAL));
    c.now_ms += 119u;
    TEST_ASSERT_FALSE(jr_cue_allow(&g, &c, JR_CUE_TICK, JR_CUE_SOURCE_PHYSICAL));
    /* A refused tick does not push the window out. */
    c.now_ms += 1u;
    TEST_ASSERT_TRUE(jr_cue_allow(&g, &c, JR_CUE_TICK, JR_CUE_SOURCE_PHYSICAL));
    /* Other cues are not rate limited and do not reset the tick clock. */
    c.now_ms += 10u;
    TEST_ASSERT_TRUE(jr_cue_allow(&g, &c, JR_CUE_CONFIRM, JR_CUE_SOURCE_PHYSICAL));
    TEST_ASSERT_TRUE(jr_cue_allow(&g, &c, JR_CUE_CONFIRM, JR_CUE_SOURCE_PHYSICAL));
    c.now_ms += 110u;
    TEST_ASSERT_TRUE(jr_cue_allow(&g, &c, JR_CUE_TICK, JR_CUE_SOURCE_PHYSICAL));
}

static void test_gate_tick_rate_limit_survives_clock_wrap(void)
{
    jr_cue_gate_t g = {0};
    jr_cue_ctx_t c = calm();
    c.now_ms = 0xFFFFFFF0u;
    TEST_ASSERT_TRUE(jr_cue_allow(&g, &c, JR_CUE_TICK, JR_CUE_SOURCE_PHYSICAL));
    c.now_ms = 0x00000010u;   /* 32 ms later across the wrap */
    TEST_ASSERT_FALSE(jr_cue_allow(&g, &c, JR_CUE_TICK, JR_CUE_SOURCE_PHYSICAL));
    c.now_ms = 0x00000080u;   /* 144 ms later */
    TEST_ASSERT_TRUE(jr_cue_allow(&g, &c, JR_CUE_TICK, JR_CUE_SOURCE_PHYSICAL));
}

static void test_gate_rejects_invalid_kind(void)
{
    jr_cue_gate_t g = {0};
    jr_cue_ctx_t c = calm();
    TEST_ASSERT_FALSE(jr_cue_allow(&g, &c, JR_CUE_KIND_COUNT,
                                   JR_CUE_SOURCE_PHYSICAL));
}

/* ---- level ---- */

static void test_amplitude_is_quiet_and_below_the_chime(void)
{
    /* The chime plays at 8 % = 80 permille. */
    for (int k = 0; k < JR_CUE_KIND_COUNT; ++k) {
        for (int v = 0; v <= 120; v += 5) {
            const uint16_t a = jr_cue_amplitude_permille((jr_cue_kind_t)k, v);
            TEST_ASSERT_TRUE(a >= 1u);
            TEST_ASSERT_TRUE(a <= JR_CUE_MAX_PERMILLE);
            TEST_ASSERT_TRUE(a < 80u);
        }
        TEST_ASSERT_TRUE(jr_cue_amplitude_permille((jr_cue_kind_t)k, 10) <=
                         jr_cue_amplitude_permille((jr_cue_kind_t)k, 100));
    }
    TEST_ASSERT_TRUE(jr_cue_amplitude_permille(JR_CUE_TICK, 100) <
                     jr_cue_amplitude_permille(JR_CUE_CONFIRM, 100));
}

/* ---- the generator ---- */

static int16_t buf[JR_CUE_MAX_SAMPLES];

static void test_render_lengths_match_the_brief(void)
{
    TEST_ASSERT_EQUAL_UINT(528, jr_cue_samples(JR_CUE_TICK));      /* 22 ms */
    TEST_ASSERT_EQUAL_UINT(2160, jr_cue_samples(JR_CUE_CONFIRM));  /* 90 ms */
    TEST_ASSERT_EQUAL_UINT(1680, jr_cue_samples(JR_CUE_DISMISS));  /* 70 ms */
    TEST_ASSERT_EQUAL_UINT(1320, jr_cue_samples(JR_CUE_LIMIT));    /* 55 ms */
    TEST_ASSERT_EQUAL_UINT(336, jr_cue_samples(JR_CUE_SCRUB));     /* 14 ms */
    TEST_ASSERT_EQUAL_UINT(2880, jr_cue_samples(JR_CUE_MODE));     /* 120 ms */
    TEST_ASSERT_EQUAL_UINT(1560, jr_cue_samples(JR_CUE_MUTE_ON));  /* 65 ms */
    TEST_ASSERT_EQUAL_UINT(1800, jr_cue_samples(JR_CUE_MUTE_OFF)); /* 75 ms */
    TEST_ASSERT_EQUAL_UINT(0, jr_cue_samples(JR_CUE_KIND_COUNT));
    for (int k = 0; k < JR_CUE_KIND_COUNT; ++k) {
        TEST_ASSERT_TRUE(jr_cue_samples((jr_cue_kind_t)k) <= JR_CUE_MAX_SAMPLES);
    }
}

static void test_render_edges_are_zero_and_peak_is_capped(void)
{
    for (int k = 0; k < JR_CUE_KIND_COUNT; ++k) {
        const size_t n = jr_cue_samples((jr_cue_kind_t)k);
        TEST_ASSERT_EQUAL_UINT(n, jr_cue_render((jr_cue_kind_t)k,
            JR_CUE_MAX_PERMILLE, buf, JR_CUE_MAX_SAMPLES));
        TEST_ASSERT_EQUAL_INT16(0, buf[0]);
        TEST_ASSERT_EQUAL_INT16(0, buf[n - 1u]);
        int peak = 0;
        for (size_t i = 0; i < n; ++i) {
            const int a = abs((int)buf[i]);
            if (a > peak) peak = a;
        }
        TEST_ASSERT_TRUE_MESSAGE(peak > 0, "a cue is not silent");
        TEST_ASSERT_TRUE_MESSAGE(peak <= PEAK_CAP_LSB,
                                 "no cue peaks above 5 % of full scale");
        /* The release is a raised cosine, so the last samples are tiny. */
        TEST_ASSERT_TRUE(abs((int)buf[n - 2u]) < 33);
        TEST_ASSERT_TRUE(abs((int)buf[1]) < 33);
    }
}

static void test_render_refuses_a_small_buffer_and_clamps_amplitude(void)
{
    TEST_ASSERT_EQUAL_UINT(0, jr_cue_render(JR_CUE_CONFIRM, 40, buf, 100));
    TEST_ASSERT_EQUAL_UINT(0, jr_cue_render(JR_CUE_KIND_COUNT, 40, buf,
                                            JR_CUE_MAX_SAMPLES));
    TEST_ASSERT_EQUAL_UINT(0, jr_cue_render(JR_CUE_TICK, 40, NULL,
                                            JR_CUE_MAX_SAMPLES));
    const size_t n = jr_cue_render(JR_CUE_LIMIT, 1000, buf, JR_CUE_MAX_SAMPLES);
    int peak = 0;
    for (size_t i = 0; i < n; ++i) {
        if (abs((int)buf[i]) > peak) peak = abs((int)buf[i]);
    }
    TEST_ASSERT_TRUE_MESSAGE(peak <= PEAK_CAP_LSB,
                             "an oversize amplitude request is clamped");
}

/* Sign changes: the rising cue speeds up, the falling one slows. */
static size_t crossings(const int16_t *x, size_t n)
{
    size_t c = 0;
    for (size_t i = 1; i < n; ++i) {
        if ((x[i - 1u] < 0) != (x[i] < 0)) ++c;
    }
    return c;
}

static void test_confirm_rises_and_dismiss_falls(void)
{
    size_t n = jr_cue_render(JR_CUE_CONFIRM, 40, buf, JR_CUE_MAX_SAMPLES);
    TEST_ASSERT_TRUE(crossings(buf + n / 2u, n / 2u) >
                     crossings(buf, n / 2u) * 14 / 10);
    n = jr_cue_render(JR_CUE_DISMISS, 35, buf, JR_CUE_MAX_SAMPLES);
    TEST_ASSERT_TRUE(crossings(buf + n / 2u, n / 2u) <
                     crossings(buf, n / 2u));
}

/* Single-frequency DFT energy normalized by sample count (for spectral checks). */
static double band_energy(const int16_t *x, size_t n, double freq_hz)
{
    double re = 0.0, im = 0.0;
    const double step = 2.0 * M_PI * freq_hz / (double)JR_CUE_SAMPLE_RATE_HZ;
    for (size_t i = 0; i < n; ++i) {
        const double s = (double)x[i];
        re += s * cos(step * (double)i);
        im -= s * sin(step * (double)i);
    }
    return (re * re + im * im) / (double)(n * n);
}

static void test_gate_scrub_rate_limit_is_45_ms(void)
{
    jr_cue_gate_t g = {0};
    jr_cue_ctx_t c = calm();
    TEST_ASSERT_TRUE(jr_cue_allow(&g, &c, JR_CUE_SCRUB, JR_CUE_SOURCE_PHYSICAL));
    c.now_ms += 44u;
    TEST_ASSERT_FALSE(jr_cue_allow(&g, &c, JR_CUE_SCRUB, JR_CUE_SOURCE_PHYSICAL));
    /* A refused scrub does not push the window out. */
    c.now_ms += 1u;
    TEST_ASSERT_TRUE(jr_cue_allow(&g, &c, JR_CUE_SCRUB, JR_CUE_SOURCE_PHYSICAL));
    /* TICK and SCRUB maintain independent rate-limit windows. */
    c.now_ms += 10u;
    TEST_ASSERT_TRUE(jr_cue_allow(&g, &c, JR_CUE_TICK, JR_CUE_SOURCE_PHYSICAL));
    TEST_ASSERT_FALSE(jr_cue_allow(&g, &c, JR_CUE_SCRUB, JR_CUE_SOURCE_PHYSICAL));
    c.now_ms += 35u;
    TEST_ASSERT_TRUE(jr_cue_allow(&g, &c, JR_CUE_SCRUB, JR_CUE_SOURCE_PHYSICAL));
    TEST_ASSERT_FALSE(jr_cue_allow(&g, &c, JR_CUE_TICK, JR_CUE_SOURCE_PHYSICAL));

    /* Clock wrap safety for SCRUB. */
    jr_cue_gate_t gw = {0};
    c.now_ms = 0xFFFFFFF0u;
    TEST_ASSERT_TRUE(jr_cue_allow(&gw, &c, JR_CUE_SCRUB, JR_CUE_SOURCE_PHYSICAL));
    c.now_ms = 0x00000010u; /* +32 ms across wrap */
    TEST_ASSERT_FALSE(jr_cue_allow(&gw, &c, JR_CUE_SCRUB, JR_CUE_SOURCE_PHYSICAL));
    c.now_ms = 0x00000020u; /* +48 ms across wrap */
    TEST_ASSERT_TRUE(jr_cue_allow(&gw, &c, JR_CUE_SCRUB, JR_CUE_SOURCE_PHYSICAL));
}

static void test_new_cues_endpoints_and_bounded_peaks(void)
{
    const jr_cue_kind_t added[] = {
        JR_CUE_SCRUB, JR_CUE_MODE, JR_CUE_MUTE_ON, JR_CUE_MUTE_OFF
    };
    for (size_t i = 0; i < sizeof added / sizeof added[0]; ++i) {
        const jr_cue_kind_t k = added[i];
        const uint16_t nom = jr_cue_amplitude_permille(k, 100);
        const size_t n = jr_cue_render(k, nom, buf, JR_CUE_MAX_SAMPLES);
        TEST_ASSERT_EQUAL_UINT(jr_cue_samples(k), n);
        TEST_ASSERT_EQUAL_INT16(0, buf[0]);
        TEST_ASSERT_EQUAL_INT16(0, buf[n - 1u]);
        TEST_ASSERT_TRUE(abs((int)buf[1]) < 33);
        TEST_ASSERT_TRUE(abs((int)buf[n - 2u]) < 33);
        int peak = 0;
        for (size_t s = 0; s < n; ++s) {
            const int a = abs((int)buf[s]);
            if (a > peak) peak = a;
        }
        const int nom_cap = 32767 * (int)nom / 1000 + 1;
        TEST_ASSERT_TRUE(peak > 0);
        TEST_ASSERT_TRUE(peak <= nom_cap);
        TEST_ASSERT_TRUE(peak <= PEAK_CAP_LSB);
    }
    TEST_ASSERT_TRUE(jr_cue_amplitude_permille(JR_CUE_SCRUB, 100) <
                     jr_cue_amplitude_permille(JR_CUE_TICK, 100));
    TEST_ASSERT_TRUE(jr_cue_amplitude_permille(JR_CUE_TICK, 100) <
                     jr_cue_amplitude_permille(JR_CUE_MODE, 100));
}

static void test_new_cues_distinct_spectral_energy(void)
{
    /* JR_CUE_SCRUB: high-pitched micro-detent centered around 2.4 kHz. */
    size_t n = jr_cue_render(JR_CUE_SCRUB, 40, buf, JR_CUE_MAX_SAMPLES);
    const double scrub_hi = band_energy(buf, n, 2400.0);
    const double scrub_lo = band_energy(buf, n, 350.0);
    TEST_ASSERT_TRUE_MESSAGE(scrub_hi > scrub_lo * 10.0,
                             "SCRUB concentrates energy at 2.4 kHz");

    /* JR_CUE_MODE: ascending 3-note triad C5 -> G5 -> D6. */
    n = jr_cue_render(JR_CUE_MODE, 46, buf, JR_CUE_MAX_SAMPLES);
    const size_t third = n / 3u;
    const size_t z1 = crossings(buf, third);
    const size_t z2 = crossings(buf + third, third);
    const size_t z3 = crossings(buf + 2u * third, n - 2u * third);
    TEST_ASSERT_TRUE_MESSAGE(z2 > z1, "MODE middle note rises above first");
    TEST_ASSERT_TRUE_MESSAGE(z3 > z2, "MODE final note rises above middle");
    TEST_ASSERT_TRUE(band_energy(buf, n, 523.25) > 0.0);
    TEST_ASSERT_TRUE(band_energy(buf, n, 784.0) > 0.0);
    TEST_ASSERT_TRUE(band_energy(buf, n, 1174.66) > 0.0);

    /* JR_CUE_MUTE_ON: warm descending mechanical thock (520 -> 290 Hz). */
    n = jr_cue_render(JR_CUE_MUTE_ON, 38, buf, JR_CUE_MAX_SAMPLES);
    TEST_ASSERT_TRUE_MESSAGE(crossings(buf + n / 2u, n / 2u) <
                             crossings(buf, n / 2u),
                             "MUTE_ON pitch descends");
    const double mute_on_lo = band_energy(buf, n, 400.0);
    const double mute_on_hi = band_energy(buf, n, 1200.0);
    TEST_ASSERT_TRUE_MESSAGE(mute_on_lo > mute_on_hi * 4.0,
                             "MUTE_ON carries warm low-mid body energy");

    /* JR_CUE_MUTE_OFF: bright airy ascending bloom (440 -> 880 Hz + air). */
    n = jr_cue_render(JR_CUE_MUTE_OFF, 40, buf, JR_CUE_MAX_SAMPLES);
    TEST_ASSERT_TRUE_MESSAGE(crossings(buf + n / 2u, n / 2u) >
                             crossings(buf, n / 2u),
                             "MUTE_OFF pitch ascends");
    const double mute_off_hi = band_energy(buf, n, 880.0) +
                               band_energy(buf, n, 1100.0);
    TEST_ASSERT_TRUE_MESSAGE(mute_off_hi > mute_on_hi * 2.0,
                             "MUTE_OFF is spectrally brighter than MUTE_ON");
}

static void test_paired_motifs(void)
{
    jr_cue_gate_t gate = {0};
    jr_cue_ctx_t c = calm();
    const jr_cue_kind_t hello = jr_cue_expression("hello");
    const jr_cue_kind_t party = jr_cue_expression("iris.party");
    TEST_ASSERT_EQUAL_UINT(JR_CUE_EXPRESSION, hello);
    TEST_ASSERT_EQUAL_UINT(JR_CUE_KIND_COUNT - 1, party);
    TEST_ASSERT_EQUAL_UINT(JR_CUE_EXPRESSION + 95, jr_cue_expression("vega.party"));
    TEST_ASSERT_EQUAL_UINT(JR_CUE_EXPRESSION + 96, jr_cue_expression("iris.hello"));
    TEST_ASSERT_EQUAL_UINT(JR_CUE_EXPRESSION + JR_EX_MOODS + EX_WINK,
                           jr_cue_expression("vintage.wink"));
    TEST_ASSERT_EQUAL_UINT(JR_CUE_EXPRESSION + EX_CLAY * JR_EX_MOODS + EX_PARTY,
                           jr_cue_expression("clay.party"));
    TEST_ASSERT_EQUAL_UINT(JR_CUE_KIND_COUNT, jr_cue_expression(NULL));
    TEST_ASSERT_EQUAL_UINT(JR_CUE_KIND_COUNT, jr_cue_expression("cyber.wink"));
    TEST_ASSERT_EQUAL_UINT(JR_CUE_KIND_COUNT, jr_cue_expression("clay.vintage.wink"));
    TEST_ASSERT_EQUAL_UINT(JR_CUE_KIND_COUNT, jr_cue_expression("Iris.wink"));
    TEST_ASSERT_EQUAL_UINT(JR_CUE_KIND_COUNT, jr_cue_expression("iris.iris.love"));
    TEST_ASSERT_FALSE(jr_cue_allow(&gate, &c, hello, JR_CUE_SOURCE_PHYSICAL));
    TEST_ASSERT_FALSE(jr_cue_allow(&gate, &c, JR_CUE_TICK, JR_CUE_SOURCE_COMPANION));
    for (int i = 0; i < 7; ++i) {
        c = calm();
        switch (i) {
        case 0: c.ui_sounds = false; break;
        case 1: c.owner_muted = true; break;
        case 2: c.ota_active = true; break;
        case 3: c.phase = JR_ST_LISTENING; break;
        case 4: c.phase = JR_ST_CONNECTING; break;
        case 5: c.mood = JR_MOOD_WHISPER; break;
        case 6: c.mood = JR_MOOD_DREAM; break;
        }
        TEST_ASSERT_FALSE(jr_cue_allow(&gate, &c, hello, JR_CUE_SOURCE_COMPANION));
        TEST_ASSERT_FALSE(gate.expression_seen);
    }
    c = calm();
    c.now_ms = UINT32_MAX - 20u;
    TEST_ASSERT_TRUE(jr_cue_allow(&gate, &c, hello, JR_CUE_SOURCE_COMPANION));
    c.now_ms += JR_CUE_EXPRESSION_MIN_GAP_MS - 1;
    TEST_ASSERT_FALSE(jr_cue_allow(&gate, &c, party, JR_CUE_SOURCE_COMPANION));
    ++c.now_ms;
    TEST_ASSERT_TRUE(jr_cue_allow(&gate, &c, party, JR_CUE_SOURCE_COMPANION));

    uint32_t hashes[JR_EX_COUNT];
    for (int i = 0; i < JR_EX_COUNT; ++i) {
        const jr_cue_kind_t kind = (jr_cue_kind_t)(JR_CUE_EXPRESSION + i);
        char key[32];
        snprintf(key, sizeof key, "%s%s", jr_expression_prefix((ex_style_t)(i / JR_EX_MOODS)),
                 jr_expression_mood((ex_mood_t)(i % JR_EX_MOODS)));
        TEST_ASSERT_EQUAL_UINT(kind, jr_cue_expression(key));
        const size_t n = jr_cue_samples(kind);
        TEST_ASSERT_TRUE(n > 0 && n <= JR_CUE_MAX_SAMPLES);
        TEST_ASSERT_EQUAL_UINT(jr_cue_samples((jr_cue_kind_t)(JR_CUE_EXPRESSION + i % JR_EX_MOODS)), n);
        TEST_ASSERT_EQUAL_UINT(0, jr_cue_render(kind, 40, buf, n - 1));
        TEST_ASSERT_EQUAL_UINT(n, jr_cue_render(kind, 40, buf, n));
        uint32_t hash = 2166136261u;
        for (size_t j = 0; j < n; ++j) hash = (hash ^ (uint16_t)buf[j]) * 16777619u;
        for (int j = 0; j < i; ++j) TEST_ASSERT_TRUE(hash != hashes[j]);
        hashes[i] = hash;
    }
}

static uint64_t phrase_energy(size_t at_ms, size_t len_ms)
{
    const size_t start = at_ms * JR_CUE_SAMPLE_RATE_HZ / 1000u;
    const size_t n = len_ms * JR_CUE_SAMPLE_RATE_HZ / 1000u;
    uint64_t sum = 0;
    for (size_t i = 0; i < n; ++i) {
        const int sample = buf[start + i];
        sum += (uint64_t)(sample * sample);
    }
    return sum;
}

static void test_portrait_registers_and_accents(void)
{
    /* The first 50 ms of Proud isolate one A4 before the next voice enters. */
    const char *keys[] = {"nova.proud", "ruby.proud", "vega.proud"};
    const size_t window = JR_CUE_SAMPLE_RATE_HZ / 20u;
    size_t z[3];
    for (int i = 0; i < 3; ++i) {
        const jr_cue_kind_t kind = jr_cue_expression(keys[i]);
        TEST_ASSERT_EQUAL_UINT(JR_CUE_EXPRESSION + (EX_NOVA + i) * JR_EX_MOODS + EX_PROUD, kind);
        TEST_ASSERT_TRUE(jr_cue_render(kind, 44, buf, JR_CUE_MAX_SAMPLES) > window);
        z[i] = crossings(buf, window);
    }
    TEST_ASSERT_TRUE_MESSAGE(z[0] > 44, "Nova glides above A4");
    TEST_ASSERT_TRUE_MESSAGE(z[1] > 30 && z[1] < 40, "Ruby sings in the middle register");
    TEST_ASSERT_TRUE_MESSAGE(z[2] >= 20 && z[2] <= 25, "Vega drops an octave");
    TEST_ASSERT_TRUE_MESSAGE(phrase_energy(0, 15) > 3 * phrase_energy(35, 15),
                             "Vega has a quick percussive decay");

    /* Working consists of three isolated, equal-length notes. */
    TEST_ASSERT_TRUE(jr_cue_render(jr_cue_expression("ruby.working"), 44, buf,
                                   JR_CUE_MAX_SAMPLES) >= 198u * JR_CUE_SAMPLE_RATE_HZ / 1000u);
    const uint64_t downbeat = phrase_energy(0, 56);
    TEST_ASSERT_TRUE(downbeat > 2 * phrase_energy(71, 56));
    TEST_ASSERT_TRUE(downbeat > 2 * phrase_energy(142, 56));
}

static void test_iris_high_register_and_answering_note(void)
{
    /* Proud opens on a steady D5 (440 * 4/3) before the second note enters. */
    const size_t window = JR_CUE_SAMPLE_RATE_HZ / 20u;
    TEST_ASSERT_TRUE(jr_cue_render(jr_cue_expression("iris.proud"), 44, buf,
                                   JR_CUE_MAX_SAMPLES) > window);
    const size_t z = crossings(buf, window);
    TEST_ASSERT_TRUE(z >= 56 && z <= 60);
    const double fifth = band_energy(buf, window, 880.0);
    const double root = band_energy(buf, window, 440.0 * 4 / 3);
    TEST_ASSERT_TRUE(fifth > root * 0.03 && fifth < root * 0.15);
    TEST_ASSERT_TRUE(jr_cue_render(jr_cue_expression("iris.working"), 44, buf,
                                   JR_CUE_MAX_SAMPLES) >= 198u * JR_CUE_SAMPLE_RATE_HZ / 1000u);
    const uint64_t answer = phrase_energy(71, 56);
    TEST_ASSERT_TRUE(answer > phrase_energy(0, 56) * 3 / 2);
    TEST_ASSERT_TRUE(answer > 2 * phrase_energy(142, 56));
}

void cue_ui_tests_run(void)
{
    RUN_TEST(test_paired_motifs);
    RUN_TEST(test_portrait_registers_and_accents);
    RUN_TEST(test_iris_high_register_and_answering_note);
    RUN_TEST(test_gate_allows_every_kind_when_calm_and_physical);
    RUN_TEST(test_gate_synthetic_input_never_sounds);
    RUN_TEST(test_gate_owner_mute_silences_every_kind);
    RUN_TEST(test_gate_setting_off_silences_every_kind);
    RUN_TEST(test_gate_open_microphone_and_speech_block);
    RUN_TEST(test_gate_rest_moods_and_ota_block);
    RUN_TEST(test_gate_tick_rate_limit_is_120_ms);
    RUN_TEST(test_gate_tick_rate_limit_survives_clock_wrap);
    RUN_TEST(test_gate_scrub_rate_limit_is_45_ms);
    RUN_TEST(test_gate_rejects_invalid_kind);
    RUN_TEST(test_amplitude_is_quiet_and_below_the_chime);
    RUN_TEST(test_render_lengths_match_the_brief);
    RUN_TEST(test_render_edges_are_zero_and_peak_is_capped);
    RUN_TEST(test_render_refuses_a_small_buffer_and_clamps_amplitude);
    RUN_TEST(test_confirm_rises_and_dismiss_falls);
    RUN_TEST(test_new_cues_endpoints_and_bounded_peaks);
    RUN_TEST(test_new_cues_distinct_spectral_energy);
}
