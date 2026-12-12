/* SPDX-License-Identifier: Apache-2.0 */
#include <stdio.h>
#include <string.h>

/* Exercise the device storage path against the existing ESP heap stub. */
#define ESP_PLATFORM 1
#include "aquarium_gfx.c"
#undef ESP_PLATFORM

static unsigned checks, failures;
#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        ++failures; \
        printf("FAIL %s:%d: %s\n", __func__, __LINE__, #condition); \
    } \
} while (0)

static unsigned allocations;
void *heap_caps_calloc(size_t n, size_t bytes, unsigned caps)
{
    static aq_ctx_t storage;
    CHECK(n == 1 && bytes == sizeof storage);
    CHECK(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    return ++allocations == 1u ? NULL : &storage;
}

static const jr_display_aq_state_t tank = {
    .active = true, .hour = 14, .coral_level = 5, .fish_count = 8,
    .fish = {
        {0, 2, 35, 18}, {1, 2, 45, 102}, {2, 2, 39, 72}, {3, 3, 71, 32},
        {5, 3, 12, 13}, {6, 2, 54, 92}, {4, 0, 46, 30}, {7, 1, 77, 88},
    },
};

static void test_storage(void)
{
    const uint32_t start = UINT32_MAX - 500u;
    uint8_t alpha = 255;
    uint16_t row[JR_AQ_W] = {0};
    CHECK(!jr_aquarium_ready(false, start) && allocations == 0);
    CHECK(!jr_aquarium_ready(true, start) && allocations == 1);
    jr_aquarium_tap(233, 233);
    jr_aquarium_shake();
    jr_aquarium_step(start, 0, 0, &tank);
    jr_aquarium_rows(row, 233, 1, false);
    CHECK(row[233] == 0 && !jr_aquarium_biome_toast(start, &alpha) && !alpha);
    CHECK(!jr_aquarium_ready(true, start + 999u) && allocations == 1);
    CHECK(!jr_aquarium_ready(false, start + 1000u) && allocations == 1);
    CHECK(jr_aquarium_ready(true, start + 1000u) && allocations == 2);
    jr_aquarium_step(start + 1000u, 0, 0, &tank);
    CHECK(jr_aquarium_ready(true, start + 3000u) && allocations == 2);
    CHECK(s_aq.initialized && s_aq.fish_count == tank.fish_count);
}

static void test_motion(void)
{
    memset(&s_aq, 0, sizeof s_aq);
    const uint32_t start = UINT32_MAX - 30u;
    jr_aquarium_step(start, 0, 0, &tank);
    const aq_fish_sim_t *jelly = &s_aq.fish[4];
    uint16_t pulse = jelly->pulse_q8;
    const uint16_t tail = s_aq.fish[0].tail_q8;
    jr_aquarium_step(start + 21u, 0, 0, &tank);
    CHECK((uint16_t)(jelly->pulse_q8 - pulse) == 5 * 128);
    pulse = jelly->pulse_q8;
    jr_aquarium_step(start + 21u, 0, 0, &tank);
    CHECK(jelly->pulse_q8 == pulse);
    jr_aquarium_step(start + 63u, 0, 0, &tank);
    CHECK((uint16_t)(jelly->pulse_q8 - pulse) == 5 * 256);
    CHECK((uint16_t)(s_aq.fish[0].tail_q8 - tail) >= 8 * 256);
    pulse = jelly->pulse_q8;
    jr_aquarium_step(start + 147u, 0, 0, &tank);
    CHECK((uint16_t)(jelly->pulse_q8 - pulse) == 5 * 512);
}

static int pellets_left(void)
{
    int count = 0;
    for (int i = 0; i < JR_AQ_MAX_PELLETS; ++i) {
        count += s_aq.pellets[i].active;
    }
    return count;
}

static void test_feeding(void)
{
    memset(&s_aq, 0, sizeof s_aq);
    unsigned visitors = 0, diners = 0;
    for (int k = 0; k < 120; ++k) {
        if (k == 15) {
            jr_aquarium_tap(233, 180);
            CHECK(pellets_left() == 3);
        }
        jr_aquarium_step(8000u + k * 42u, 0, 0, &tank);
        unsigned targets = 0;
        for (int i = 0; i < tank.fish_count; ++i) {
            const aq_fish_sim_t *f = &s_aq.fish[i];
            if (f->target) {
                CHECK(f->savor_ms == 0);
                CHECK((targets & (1u << f->target)) == 0);
                targets |= 1u << f->target;
                visitors |= 1u << i;
            }
            if (f->heart_alpha) {
                visitors |= 1u << i;
                if (!(diners & (1u << i))) {
                    CHECK(f->savor_ms == AQ_SAVOR_MS);
                    CHECK(f->heart_y < f->fy);
                    diners |= 1u << i;
                }
            }
        }
        if (k == 15) { CHECK(visitors != 0); }
    }
    CHECK(pellets_left() == 0);
    CHECK(diners == visitors);
    int distinct = 0;
    for (int i = 0; i < tank.fish_count; ++i) {
        distinct += (diners >> i) & 1u;
        CHECK(s_aq.fish[i].heart_alpha == 0);
    }
    CHECK(distinct == 3);
}

static void test_edge_and_resume(void)
{
    memset(&s_aq, 0, sizeof s_aq);
    jr_display_aq_state_t solo = tank;
    solo.fish_count = 1;
    solo.fish[0].stage = 0;
    jr_aquarium_step(8000, 0, 0, &solo);
    jr_aquarium_tap(UINT16_MAX, UINT16_MAX);
    jr_aquarium_step(68000, 0, 0, &solo);
    CHECK(s_aq.ripples[0].active && s_aq.ripples[0].born_ms == 68000);
    CHECK(pellets_left() == 3);
    CHECK(s_aq.fish[0].target != 0);
    int k = 1;
    for (; k < 145 && !s_aq.fish[0].savor_ms; ++k) {
        jr_aquarium_step(68000u + k * 42u, 0, 0, &solo);
    }
    CHECK(s_aq.fish[0].savor_ms == AQ_SAVOR_MS);
    CHECK(!s_aq.ripples[0].active);
    for (int i = 0; i < 20; ++i, ++k) {
        jr_aquarium_step(68000u + k * 42u, 0, 0, &solo);
        CHECK(pellets_left() == 2);
    }
    for (int i = 0; i < 20; ++i) {
        jr_aquarium_shake();
        jr_aquarium_tap(233, 180);
        jr_aquarium_step(68000u + (k + i) * 42u, 0, 0, &solo);
    }
    for (int i = 0; i < AQ_AMBIENT_BUBBLES; ++i) {
        CHECK(s_aq.bubbles[i].active && !s_aq.bubbles[i].burst);
    }
    jr_aquarium_shake();
    jr_aquarium_step(128000, 0, 0, &solo);
    CHECK(s_aq.shake_ms == AQ_SHAKE_MS);
    jr_aquarium_step(128000 + AQ_SHAKE_MS, 0, 0, &solo);
    CHECK(s_aq.shake_ms == 0);
}

static void test_lighting_after_biome_change(void)
{
    memset(&s_aq, 0, sizeof s_aq);
    jr_display_aq_state_t state = tank;
    jr_aquarium_step(8000, 0, 0, &state);
    const uint16_t day = s_aq.row_water[108];
    state.biome = AQ_BIOME_KOI;
    state.hour = 0;
    jr_aquarium_step(8042, 0, 0, &state);
    state.biome = AQ_BIOME_REEF;
    jr_aquarium_step(8084, 0, 0, &state);
    CHECK(s_aq.row_water[108] != day);
    CHECK(s_aq.is_night);
    state.hour = 14;
    jr_aquarium_step(8126, 0, 0, &state);
    CHECK(s_aq.row_water[108] == day);
    CHECK(!s_aq.is_night);
}

/* Compare the entire frame to the panel's 12-row strips, and again in
 * reverse order with byte swapping and a different strip height. */
static void test_render(int biome, int hour)
{
    static uint16_t frame[JR_AQ_W * JR_AQ_H], strip[JR_AQ_W * 12];
    memset(&s_aq, 0, sizeof s_aq);
    jr_display_aq_state_t state = tank;
    state.biome = biome;
    state.hour = hour;
    state.algae = 90;
    for (int k = 0; k <= 25; ++k) {
        if (k == 15) { jr_aquarium_tap(233, 180); }
        if (k == 22) { jr_aquarium_shake(); }
        jr_aquarium_step(8000u + k * 42u, 256, -256, &state);
    }
    aq_fish_sim_t *tetra = &s_aq.fish[2];
    CHECK(tetra->heart_alpha == 255);
    aq_ctx_t frozen;
    memcpy(&frozen, &s_aq, sizeof frozen);
    memset(frame, 0xa5, sizeof frame);
    jr_aquarium_rows(frame, 0, JR_AQ_H, false);
    tetra->heart_alpha = 0;
    jr_aquarium_rows(strip, tetra->heart_y, 1, false);
    CHECK(frame[tetra->heart_y * JR_AQ_W + tetra->fx] != strip[tetra->fx]);
    tetra->heart_alpha = frozen.fish[2].heart_alpha;
    unsigned rim_writes = 0;
    for (int y = 0; y < JR_AQ_H; ++y) {
        for (int x = 0; x < JR_AQ_W; ++x) {
            const int dx = x - JR_AQ_CX, dy = y - JR_AQ_CY;
            if (dx * dx + dy * dy > JR_AQ_R_CLIP * JR_AQ_R_CLIP) {
                rim_writes += frame[y * JR_AQ_W + x] != 0xa5a5;
            }
        }
    }
    CHECK(rim_writes == 0);
    for (int y = 0; y < JR_AQ_H; y += 12) {
        const int n = aq_min(12, JR_AQ_H - y);
        memset(strip, 0xa5, sizeof strip);
        jr_aquarium_rows(strip, y, n, false);
        CHECK(!memcmp(strip, frame + y * JR_AQ_W, n * JR_AQ_W * sizeof(uint16_t)));
    }
    for (int end = JR_AQ_H; end > 0; end -= 7) {
        const int y = aq_max(end - 7, 0);
        memset(strip, 0xa5, sizeof strip);
        jr_aquarium_rows(strip, y, end - y, true);
        unsigned mismatches = 0;
        for (int i = 0; i < (end - y) * JR_AQ_W; ++i) {
            mismatches += strip[i] != aq_bswap(frame[y * JR_AQ_W + i]);
        }
        CHECK(!mismatches);
    }
    CHECK(!memcmp(&frozen, &s_aq, sizeof frozen));
}

int main(void)
{
    test_storage();
    test_motion();
    test_feeding();
    test_edge_and_resume();
    test_lighting_after_biome_change();
    test_render(AQ_BIOME_REEF, 14);
    test_render(AQ_BIOME_REEF, 23);
    test_render(AQ_BIOME_ABYSS, 7);
    test_render(AQ_BIOME_KOI, 9);
    if (failures == 0U) printf("aquarium passed (%u checks)\n", checks);
    else printf("%u failure(s) of %u checks\n", failures, checks);
    return failures != 0;
}
