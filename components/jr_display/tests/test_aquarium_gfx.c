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

static void test_slow_frames(void)
{
    /* Cross the 32-bit clock boundary on the 127 ms frame. */
    uint32_t now = UINT32_MAX - 200u;
    memset(&s_aq, 0, sizeof s_aq);
    jr_aquarium_step(now, 0, 0, &tank);
    const aq_fish_sim_t *jelly = &s_aq.fish[4];
    static const uint32_t gaps[] = {126, 127, 160, 500, 501, 60000};
    for (unsigned i = 0; i < sizeof gaps / sizeof gaps[0]; ++i) {
        const uint16_t pulse = jelly->pulse_q8;
        const uint16_t flow = s_aq.plankton.flow_ms;
        const int beats = gaps[i] <= 500 ? 2 : 1;
        now += gaps[i];
        jr_aquarium_step(now, 0, 0, &tank);
        CHECK((uint16_t)(jelly->pulse_q8 - pulse) == 5 * 256 * beats);
        CHECK(s_aq.plankton.flow_ms - flow == 42 * beats);
    }
}

/* Render real, frozen poses at the centre, where the panel cannot hide a
 * clipped fin. The reference row bypasses just the species bounding box.
 * Draw the production row in two pieces to exercise the panel clip too. */
static uint32_t check_pose(aq_fish_sim_t pose, int phase)
{
    enum { C = JR_AQ_CX, LO = C - 76, HI = C + 76, WATER = 0x0084 };
    uint16_t right[JR_AQ_W], left[JR_AQ_W], reference[JR_AQ_W];
    aq_fish_sim_t wide = pose;
    const int nose = pose.facing > 0 ? pose.bx1 - C : C - pose.bx0;
    const int tail = pose.facing > 0 ? C - pose.bx0 : pose.bx1 - C;
    wide.bx0 = wide.by0 = LO;
    wide.bx1 = wide.by1 = HI;
    unsigned visible = 0, clipped = 0, mirrored = 0;
    int dx = 0, dy = 0;
    uint32_t hash = 2166136261u;
    CHECK(pose.active && pose.fx == C && pose.fy == C);
    CHECK(pose.bx0 > LO && pose.bx1 < HI && pose.by0 > LO && pose.by1 < HI);
    for (int y = LO; y <= HI; ++y) {
        for (int x = LO; x <= HI; ++x) right[x] = left[x] = WATER;
        for (int facing = 1; facing >= -1; facing -= 2) {
            uint16_t *row = facing > 0 ? right : left;
            for (int x = LO; x <= HI; ++x) reference[x] = WATER;
            pose.facing = wide.facing = facing;
            pose.bx0 = C - (facing > 0 ? tail : nose);
            pose.bx1 = C + (facing > 0 ? nose : tail);
            aq_render_fish_row(reference, y, LO, HI, &wide, false);
            aq_render_fish_row(row, y, C, HI, &pose, false);
            aq_render_fish_row(row, y, LO, C - 1, &pose, false);
            for (int x = LO; x <= HI; ++x) {
                if (row[x] != reference[x]) {
                    ++clipped;
                    dx = aq_max(dx, aq_max(pose.bx0 - x, x - pose.bx1));
                    dy = aq_max(dy, aq_max(pose.by0 - y, y - pose.by1));
                }
                if (facing == 1) {
                    visible += row[x] != WATER;
                    hash = (hash ^ row[x]) * 16777619u;
                } else if (!(pose.x_q8 & 255)) {
                    mirrored += left[x] != right[2 * C - x];
                }
            }
        }
    }
    if (clipped || mirrored || visible < 20) {
        printf("species %u stage %u pose %d: %u visible, %u mirrored errors, "
               "%u clipped (extra x=%d y=%d)\n", pose.species, pose.stage,
               phase, visible, mirrored, clipped, dx, dy);
    }
    CHECK(!clipped && !mirrored && visible >= 20);
    return hash;
}

static void test_fish_poses(void)
{
    jr_display_aq_state_t state = tank;
    const uint32_t now = 1152;
    for (int stage = 0; stage < 4; ++stage) {
        memset(&s_aq, 0, sizeof s_aq);
        for (int i = 0; i < 8; ++i) {
            state.fish[i].species = i;
            state.fish[i].stage = stage;
        }
        jr_aquarium_step(now, 0, 0, &state);
        uint32_t first[8] = {0};
        for (int pose = 0; pose < 8; ++pose) {
            for (int i = 0; i < 8; ++i) {
                aq_fish_sim_t *f = &s_aq.fish[i];
                f->x_q8 = JR_AQ_CX * 256 + (pose >= 4 ? 255 : 0);
                f->y_q8 = JR_AQ_CY * 256 + (pose >= 4 ? 255 : 0);
                f->vx_q8 = 320;
                f->vy_q8 = (pose & 2) ? 240 : -240;
                f->pulse_q8 = (pose & 1) ? 0xc000 : 0x4000;
                f->tail_q8 = (pose & 4) ? (uint16_t)(f->pulse_q8 ^ 0x8000) : f->pulse_q8;
            }
            /* Zero elapsed time refreshes the production bounds and cached
             * bend, pitch, glow and scale without moving our subjects. */
            jr_aquarium_step(now, 0, 0, &state);
            for (int i = 0; i < 8; ++i) {
                const aq_fish_sim_t *f = &s_aq.fish[i];
                CHECK(f->species == i && f->stage == stage && aq_abs(f->pulse_q8_val) == 128);
                const uint32_t hash = check_pose(*f, pose);
                if (pose == 0) first[i] = hash;
                if (pose == 1) CHECK(hash != first[i]);
            }
        }
    }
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

static void test_life_rules(void)
{
    const uint8_t line[8] = {0, 0, 0, 0x1c};
    const uint8_t upright[8] = {0, 0, 8, 8, 8};
    const uint8_t edge[8] = {7};
    const uint8_t pair[8] = {2, 2};
    const uint8_t empty[8] = {0};
    uint8_t a[8], b[8];
    CHECK(aq_life_next(line, a) == 3 && !memcmp(a, upright, sizeof a));
    CHECK(aq_life_next(a, b) == 3 && !memcmp(b, line, sizeof b));
    CHECK(aq_life_next(edge, a) == 2 && !memcmp(a, pair, sizeof a));
    CHECK(aq_life_next(a, b) == 0 && !memcmp(b, empty, sizeof b));
    /* Every centre state and every arrangement of its eight neighbours. */
    unsigned wrong = 0;
    for (unsigned patch = 0; patch < 512; ++patch) {
        uint8_t src[8] = {0};
        int neighbours = 0;
        for (int bit = 0; bit < 9; ++bit) {
            if (patch & (1u << bit)) {
                src[2 + bit / 3] |= 1u << (2 + bit % 3);
                neighbours += bit != 4;
            }
        }
        aq_life_next(src, a);
        const bool expected = neighbours == 3 || (neighbours == 2 && (patch & 16));
        wrong += ((a[3] & 8) != 0) != expected;
    }
    CHECK(wrong == 0);
}

static void test_plankton_inputs(void)
{
    memset(&s_aq, 0, sizeof s_aq);
    jr_display_aq_state_t quiet = tank;
    quiet.fish_count = 0;
    jr_aquarium_step(1000, 0, 0, &quiet);
    aq_ctx_t start = s_aq;
    jr_aquarium_step(1042, -256, -256, &quiet);
    const aq_colony_t left = s_aq.plankton.colonies[0];
    s_aq = start;
    jr_aquarium_step(1042, 256, 256, &quiet);
    const aq_colony_t right = s_aq.plankton.colonies[0];
    CHECK(left.x_q8 < right.x_q8 && left.y_q8 < right.y_q8);

    jr_aquarium_tap(233, 185);
    jr_aquarium_step(1084, 0, 0, &quiet);
    const aq_colony_t *bloom = &s_aq.plankton.colonies[AQ_COLONIES - 1];
    CHECK(aq_abs((bloom->x_q8 >> 8) - 233) < 3 && aq_abs((bloom->y_q8 >> 8) - 185) < 3);
    CHECK(pellets_left() == 3);
    for (int k = 1; k <= 6; ++k) jr_aquarium_step(1084 + k * 42, 0, 0, &quiet);
    const aq_spore_t *first = &s_aq.plankton.dots[0];
    CHECK(first->alpha > 32 && aq_abs(first->x4 / 4 - 233) < 46 && aq_abs(first->y4 / 4 - 185) < 46);
    const aq_plankton_t before = s_aq.plankton;
    jr_aquarium_shake();
    jr_aquarium_step(1378, 0, 0, &quiet);
    for (int i = 0; i < AQ_COLONIES; ++i) {
        const aq_colony_t *c = &s_aq.plankton.colonies[i];
        CHECK(c->generation == before.colonies[i].generation + 1 && c->age_ms == 0);
        CHECK(!memcmp(c->prev, before.colonies[i].live, sizeof c->prev));
    }
}

/* Verify the sparse draw index without a wall-clock threshold. Each centre
 * occurs once and intersects at most fifteen scanlines. */
static bool plankton_index_valid(void)
{
    const aq_plankton_t *p = &s_aq.plankton;
    bool seen[AQ_MAX_SPORES] = {false};
    int count = 0;
    if (!p->count || p->count > AQ_MAX_SPORES) return false;
    for (size_t band = 0; band < sizeof p->bands; ++band) {
        for (int n = p->bands[band]; n; ) {
            if (n > p->count || seen[n - 1]) return false;
            seen[n - 1] = true;
            ++count;
            const aq_spore_t *m = &p->dots[n - 1];
            if ((size_t)(m->y4 >> 5) != band || m->radius > 7 || !m->alpha) return false;
            n = m->next;
        }
    }
    return count == p->count;
}

static void test_plankton_clock_and_limits(void)
{
    const uint32_t begin = UINT32_MAX - 11111u;
    memset(&s_aq, 0, sizeof s_aq);
    const unsigned alloc_before = allocations;
    jr_display_aq_state_t state = tank;
    unsigned invalid = 0, turns = 0;
    uint8_t generation = 0;
    for (unsigned k = 0; k < 2400; ++k) {
        state.biome = (k / 200) % 3;
        if (k % 119 == 21) jr_aquarium_tap(233, 183);
        if (k % 349 == 67) jr_aquarium_shake();
        jr_aquarium_step(begin + k * 42, aq_sin(k) >> 6, aq_cos(k) >> 6, &state);
        invalid += !plankton_index_valid();
        turns += generation != s_aq.plankton.colonies[0].generation;
        generation = s_aq.plankton.colonies[0].generation;
    }
    CHECK(!invalid && turns > 140 && turns < 205);
    CHECK(allocations == alloc_before && sizeof(aq_plankton_t) <= 2048);
    /* The fish and shake stop when their wall-time leases expire. Isolate
     * the plankton clock from those external forces before simulating sleep. */
    state.fish_count = 0;
    s_aq.shake_ms = 0;
    const aq_ctx_t saved = s_aq;
    jr_aquarium_step(begin + 2400u * 42u, 0, 0, &state);
    const aq_plankton_t expected = s_aq.plankton;
    s_aq = saved;
    jr_aquarium_step(begin + 2400u * 42u + 60000u, 0, 0, &state);
    CHECK(!memcmp(&expected, &s_aq.plankton, sizeof expected));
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
    /* Prove the strip equality checks include visible living cells. */
    memset(s_aq.plankton.bands, 0, sizeof s_aq.plankton.bands);
    unsigned changed = 0;
    for (int y = 0; y < JR_AQ_H; y += 12) {
        const int n = aq_min(12, JR_AQ_H - y);
        memset(strip, 0xa5, sizeof strip);
        jr_aquarium_rows(strip, y, n, false);
        for (int i = 0; i < n * JR_AQ_W; ++i) changed += strip[i] != frame[y * JR_AQ_W + i];
    }
    CHECK(changed > 150);
    s_aq.plankton = frozen.plankton;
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

/* Independent scalar reference for pond dithering and the original
 * 44-pixel caustics. Check quantisation, moving overlaps and both orders. */
static void test_pond_light(void)
{
    memset(&s_aq, 0, sizeof s_aq);
    jr_display_aq_state_t state = tank;
    state.biome = AQ_BIOME_KOI;
    for (int t = 0; t < 256; t += 47) {
        jr_aquarium_step(48u * t, 0, 0, &state);
        const int cx[] = {174, 294, 224}, cy[] = {178, 228, 296};
        uint16_t native[JR_AQ_W], swapped[JR_AQ_W];
        unsigned errors = 0;
        for (int y = 0; y < JR_AQ_H; ++y) {
            int lo, hi;
            if (!aq_clip_row(y, &lo, &hi)) continue;
            aq_render_bg_row(native, y, lo, hi, false);
            aq_render_bg_row(swapped, y, lo, hi, true);
            for (int x = lo; x <= hi; ++x) {
                const int dx = x - JR_AQ_CX, dy = y - JR_AQ_CY;
                const int dither = ((x & 1) + (y & 1) * 2) * 140 - 210;
                const int index = aq_max(0, dx*dx + dy*dy + dither) >> 9;
                uint16_t colour = s_aq.koi_rad_lut[0][index];
                for (int i = 0; i < 3; ++i) {
                    const int u = x - cx[i] - ((aq_sin(t + i*73) * 16) >> 14);
                    const int v = y - cy[i] - ((aq_cos(t + i*87) * 14) >> 14);
                    const int strength = aq_max(0, 44*44 - u*u - v*v) * 34 >> 11;
                    colour = aq_add565(colour, aq_rgb565(36, 118, 96), strength, false);
                }
                errors += native[x] != colour || swapped[x] != aq_bswap(colour);
            }
        }
        CHECK(!errors);
    }
}

static void test_glass_mask(void)
{
    memset(&s_aq, 0, sizeof s_aq);
    jr_display_aq_state_t state = tank;
    const uint8_t levels[] = { 15, 16, 82, 82, 0, 82, 100 };
    for (unsigned i = 0; i < sizeof levels; ++i) {
        state.algae = levels[i];
        state.biome = (uint8_t)(i % 3);
        jr_aquarium_step(2500 + 42*i, 0, 0, &state);
        if (state.algae <= 15) continue;
        CHECK(s_aq.moss_level == state.algae);
        const int strength = (state.algae - 15) * 145 / 85;
        size_t index = 0;
        unsigned mismatch = 0;
        for (int y = 0; y < JR_AQ_H; ++y) {
            int lo, hi;
            if (!aq_clip_row(y, &lo, &hi)) continue;
            mismatch += index != s_aq.moss_start[y];
            const int dy = y - JR_AQ_CY;
            for (int x = lo; x <= hi; ++x) {
                const int dx = x - JR_AQ_CX;
                if (aq_abs(dx) < s_aq.moss_half[y]) continue;
                const int d2 = dx*dx + dy*dy;
                const int w = 136 + ((aq_sin((x+y)*2)*58 + aq_cos((x-2*y)*3)*44) >> 14);
                const int fade = aq_clamp((d2 - 192*192)*255 / (212*212 - 192*192), 0, 255);
                const unsigned a = (unsigned)(strength * fade * w) >> 16;
                const uint16_t col = w > 150 ? aq_rgb565(42,118,48) : aq_rgb565(26,86,36);
                if (index >= sizeof s_aq.moss) { CHECK(false); return; }
                const unsigned m = s_aq.moss[index++];
                const uint16_t cached = aq_mix64(0x63af, m & 128u ? aq_rgb565(42,118,48) :
                                                 aq_rgb565(26,86,36), m & 63u, true);
                mismatch += cached != aq_blend565(0x63af, col, a <= 2 ? 0 : a, true);
            }
        }
        CHECK(index == sizeof s_aq.moss && !mismatch);
    }
}

int main(void)
{
    test_storage();
    test_glass_mask();
    test_pond_light();
    test_motion();
    test_slow_frames();
    test_fish_poses();
    test_feeding();
    test_edge_and_resume();
    test_lighting_after_biome_change();
    test_life_rules();
    test_plankton_inputs();
    test_plankton_clock_and_limits();
    test_render(AQ_BIOME_REEF, 14);
    test_render(AQ_BIOME_REEF, 23);
    test_render(AQ_BIOME_ABYSS, 7);
    test_render(AQ_BIOME_KOI, 9);
    if (failures == 0U) printf("aquarium passed (%u checks)\n", checks);
    else printf("%u failure(s) of %u checks\n", failures, checks);
    return failures != 0;
}
