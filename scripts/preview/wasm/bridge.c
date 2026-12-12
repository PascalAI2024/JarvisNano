/* SPDX-License-Identifier: Apache-2.0
 * Offline preview only. The production renderer writes the same big-endian
 * RGB565 strips consumed by the browser mirror. No device APIs are linked.
 */
#include "aquarium_gfx.h"

static uint16_t pixels[JR_AQ_W * JR_AQ_H];
static jr_display_aq_state_t tank = {
    .active = true, .hour = 14, .coral_level = 5, .fish_count = 6,
    .fish = {{0, 2, 28, 18}, {1, 2, 32, 102}, {2, 2, 36, 72},
             {3, 2, 40, 32}, {5, 2, 44, 13}, {6, 2, 48, 92}},
};

uint16_t *step(uint32_t now_ms, unsigned biome, unsigned algae)
{
    tank.biome = biome <= 2 ? biome : 0;
    tank.algae = algae <= 100 ? algae : 100;
    jr_aquarium_step(now_ms, 0, 0, &tank);
    for (int y = 0; y < JR_AQ_H; y += 12) {
        int rows = y + 12 > JR_AQ_H ? JR_AQ_H - y : 12;
        jr_aquarium_rows(pixels + y * JR_AQ_W, y, rows, true);
    }
    return pixels;
}

void tap(int x, int y)
{
    if ((unsigned)x < JR_AQ_W && (unsigned)y < JR_AQ_H) {
        jr_aquarium_tap((uint16_t)x, (uint16_t)y);
    }
}

void shake(void)
{
    jr_aquarium_shake();
}
