/* SPDX-License-Identifier: Apache-2.0 */
#include "jr_probe/gpio_probe.h"

#include <string.h>

#include "driver/gpio.h"
#include "jarvis_board.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define PIN_LCD_TE   GPIO_NUM_13   /* CO5300 TE output (schematic LCD_TE)      */
#define PIN_PWR_KEY  GPIO_NUM_3    /* SYS_OUT, the PWR-key mirror (strapping)  */
#define TE_WINDOW_MAX_MS   1000u
#define PWR_WATCH_MAX_MS   5000u

void jr_probe_te(uint32_t window_ms, jr_probe_te_t *out)
{
    memset(out, 0, sizeof(*out));
    if (window_ms == 0 || window_ms > TE_WINDOW_MAX_MS) { window_ms = 500; }
    out->window_ms = window_ms;

    jarvis_board_te_sample_t sample;
    if (!jarvis_board_te_measure(window_ms, &sample)) {
        out->why = "display sync unavailable or busy";
        return;
    }
    out->ok = true;
    out->edges = sample.edges;
    /* Use complete periods so an edge at either end of the sample window
     * doesn't make a healthy panel alternate between 58 and 60 Hz. */
    out->hz = sample.span_us
        ? (uint32_t)(((uint64_t)(sample.edges - 1U) * 1000000U + sample.span_us / 2U) / sample.span_us)
        : 0U;
    out->period_us_min = sample.period_us_min;
    out->period_us_max = sample.period_us_max;
    out->level_now = gpio_get_level(PIN_LCD_TE);
}

void jr_probe_pwr_key(uint32_t watch_ms, jr_probe_pwr_t *out)
{
    memset(out, 0, sizeof(*out));
    if (watch_ms > PWR_WATCH_MAX_MS) { watch_ms = PWR_WATCH_MAX_MS; }

    /* Enable the input buffer only. gpio_config() would also write the pull
     * bits; GPIO3 is a strapping pin and keeps whatever it booted with. */
    if (gpio_set_direction(PIN_PWR_KEY, GPIO_MODE_INPUT) != ESP_OK) {
        out->why = "gpio_set_direction failed";
        return;
    }
    out->ok = true;
    out->level = gpio_get_level(PIN_PWR_KEY);
    out->level_min = out->level;
    out->level_max = out->level;
    if (watch_ms == 0) { return; }

    out->watched = true;
    out->watch_ms = watch_ms;
    int prev = out->level;
    const int64_t start = esp_timer_get_time();
    int64_t last = start;
    const int64_t end = start + (int64_t)watch_ms * 1000;
    int64_t high_us = 0;
    while (last < end) {
        vTaskDelay(1);
        const int64_t now = esp_timer_get_time();
        const int lv = gpio_get_level(PIN_PWR_KEY);
        if (prev) { high_us += now - last; }
        if (lv != prev) { out->transitions++; }
        if (lv < out->level_min) { out->level_min = lv; }
        if (lv > out->level_max) { out->level_max = lv; }
        prev = lv;
        last = now;
    }
    out->high_ms = (uint32_t)(high_us / 1000);
}
