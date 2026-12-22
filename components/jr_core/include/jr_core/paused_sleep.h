/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include "jr_core/mood.h"

#define JR_PAUSED_SLEEP_DEFAULT false
#define JR_PAUSED_SLEEP_QUIET_MS 5000u

typedef struct {
    bool enabled, paused, idle;
    bool mic_on, adc_on, dac_on, amp_on, playback_pending;
    bool on_battery, updating, probation, ringing;
    bool touch_quiet, http_quiet, wake_ready, rest_gear, realtime_owner;
    jr_mood_t mood;
} jr_paused_sleep_in_t;

static inline bool jr_paused_sleep_allowed(const jr_paused_sleep_in_t *in)
{
    return in->enabled && in->paused && in->idle && !in->mic_on && !in->adc_on &&
           !in->dac_on && !in->amp_on && !in->playback_pending && in->on_battery &&
           !in->updating && !in->probation && !in->ringing && in->touch_quiet &&
           in->http_quiet && in->wake_ready && in->rest_gear && !in->realtime_owner &&
           (in->mood == JR_MOOD_WHISPER || in->mood == JR_MOOD_DREAM);
}

/* Zero means no activity observed. Unsigned subtraction handles clock wrap. */
static inline bool jr_paused_sleep_quiet(uint32_t now_ms, uint32_t last_ms)
{
    return last_ms == 0u || now_ms - last_ms >= JR_PAUSED_SLEEP_QUIET_MS;
}
