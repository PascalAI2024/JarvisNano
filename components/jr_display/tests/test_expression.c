/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Companion rendering is independent of strip size, row order, previous
 * frames and panel byte order. Compare to a whole-frame render, not a
 * golden image, so these invariants survive changes to the artwork.
 */
#include "jr_display.c"
#include "idf_stubs.inc"

static uint16_t reference[HUD_W * HUD_H], strip[HUD_W * 12 + 2];

/* The host scripts and device share the surface latch. A frame that straddles
 * the millisecond counter wrap still has a single pose. Presenting the same
 * expression again should start the gesture over. */
static bool check_clock(void)
{
    const jr_display_surface_t surface = {
        .kind = JR_DISPLAY_SURFACE_EXPRESSION, .title = "hello", .body = "Hi!"
    };
    const uint32_t start = UINT32_MAX - 100;
    const uint32_t ages[] = {0, 560, 1580, 0};
    s_display.board.swap_color_bytes = false;
    for (int frame = 0; frame < 4; ++frame) {
        if (!ages[frame] && jr_display_surface_present(&surface) != ESP_OK) return false;
        ++s_frame_no;
        s_fade_prev_ms = start + (frame == 3 ? 4000 : ages[frame]);
        memset(reference, 0, sizeof reference);
        const ex_pose_t expected = ex_pose(surface.title, true, ages[frame]);
        draw_expression(&s_display, 0, HUD_H, reference, &expected, surface.body);
        for (int y = 0; y < HUD_H; y += 12) {
            const int end = y + 12 > HUD_H ? HUD_H : y + 12;
            memset(strip, 0, sizeof strip);
            apply_surface_overlay(&s_display, 0, y, HUD_W, end, strip);
            if (memcmp(reference + y * HUD_W, strip, (end - y) * HUD_W * sizeof *strip))
                return false;
            s_fade_prev_ms += 3;
        }
    }
    return true;
}

static bool check_pose(const char *mood, const char *caption, uint32_t ms, bool swap)
{
    const uint16_t guard = 0xa55au;
    s_display.board.swap_color_bytes = swap;
    for (int end = HUD_H; end > 0; end -= 12) {
        const int start = end < 12 ? 0 : end - 12;
        const int n = (end - start) * HUD_W;
        memset(strip + 1, 0, n * sizeof(uint16_t));
        strip[0] = strip[n + 1] = guard;
        const ex_pose_t pose = ex_pose(mood, caption && caption[0], ms);
        draw_expression(&s_display, start, end, strip + 1, &pose, caption);
        if (strip[0] != guard || strip[n + 1] != guard) return false;
        for (int i = 0; i < n; ++i) {
            const uint16_t px = strip[i + 1];
            if ((swap ? glass_bswap(px) : px) != reference[start * HUD_W + i]) return false;
        }
    }
    return true;
}

int main(void)
{
    unsigned checks = 0;
    static const char *moods[] = {"hello", "curious", "thinking", "happy",
                                  "proud", "oops", "sleepy", "love",
                                  "listening", "scanning", "wink", "laughing",
                                  "alert", "working", "success", "party"};
    static const uint32_t times[] = {0, 195, 560, 1580, 1690, 4300, UINT32_MAX};
    static const char *captions[] = {NULL, "", "Hello!", "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW"};
    static const char *styles[] = {"", "vintage.", "clay.", "nova.", "ruby.", "vega.", "iris."};
    static const char *invalid[] = {NULL, "", "Hello", "clay.", "vintage.clay.happy",
                                    "cyber.hello", "vintage.love!", "clay.unknown",
                                    "nova.", "vega.clay.oops", "Ruby.wink",
                                    "iris.", "iris.vega.wink", "Iris.hello"};
    _Static_assert(sizeof styles / sizeof *styles == JR_EX_STYLES, "Missing style");
    _Static_assert(sizeof moods / sizeof *moods == JR_EX_MOODS, "Missing mood");
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i) {
        if (jr_display_expression_valid(invalid[i])) return 1;
    }
    for (size_t k = 0; k < sizeof styles / sizeof *styles; ++k) {
        for (size_t i = 0; i < sizeof moods / sizeof *moods; ++i) {
            char name[32];
            snprintf(name, sizeof name, "%s%s", styles[k], moods[i]);
            if (!jr_display_expression_valid(name) ||
                jr_expression_index(name) != (int)(k * JR_EX_MOODS + i)) return 1;
            for (size_t j = 0; j < sizeof times / sizeof *times; ++j) {
                const char *caption = captions[j % 4];
                const uint32_t ms = times[j];
                memset(reference, 0, sizeof reference);
                s_display.board.swap_color_bytes = false;
                const ex_pose_t pose = ex_pose(name, caption && caption[0], ms);
                draw_expression(&s_display, 0, HUD_H, reference, &pose, caption);
                int eyes[2] = {0}, text = 0;
                for (int y = 0; y < HUD_H; ++y) {
                    for (int x = 0; x < HUD_W; ++x) {
                        if (!reference[y * HUD_W + x]) continue;
                        const int dx = x - HUD_W / 2, dy = y - HUD_H / 2;
                        if (dx * dx + dy * dy > JR_DISPLAY_SHELL_R_MAX * JR_DISPLAY_SHELL_R_MAX) {
                            fprintf(stderr, "%s: outside safe circle at %d,%d\n", name, x, y);
                            return 1;
                        }
                        if (y > 128 && y < 268 && abs(dx) > 36) ++eyes[dx > 0];
                        if (y >= 357) ++text;
                    }
                }
                if (!eyes[0] || !eyes[1] || (caption && *caption && !text) ||
                    !check_pose(name, caption, ms, false) ||
                    !check_pose(name, caption, ms, true)) {
                    fprintf(stderr, "%s: strip, lens or caption mismatch at %u ms\n",
                            name, (unsigned)ms);
                    return 1;
                }
                ++checks;
            }
        }
    }
    if (!check_clock() || !jr_display_expression_active()) {
        fputs("Companion surface clock drifted or failed to restart\n", stderr);
        return 1;
    }
    ++checks;
    jr_display_surface_dismiss();
    if (jr_display_expression_active()) return 1;
    printf("Companion expression tests passed (%u checks)\n", checks + 1);
    return 0;
}
