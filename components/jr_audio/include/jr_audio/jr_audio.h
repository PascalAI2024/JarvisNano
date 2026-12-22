/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * jr_audio — L1 Audio Pipeline adapter (device implementation).
 *
 * Two one-way lanes on the pinned I2S0 duplex clock (24 kHz shared), behind the
 * pure AudioSource / AudioSink ports:
 *
 *   capture (AudioSource): esp_codec_dev 4-lane TDM read (24 kHz) -> 24->16
 *       downsample (per lane) -> demux (mic = buffer lane 1, echo-ref = lane 0,
 *       the MEASURED order) -> esp-sr AEC (FD_LOW_COST, filter_length 4, 16 kHz)
 *       -> digital gain + soft-knee -> 16 kHz mono frames the core pulls.
 *
 *   playback (AudioSink): 24 kHz mono chunks the core pushes into a drop-newest
 *       PSRAM ring; a feeder task drains it to the ES8311 via esp_codec_dev_write.
 *       mute_now() is the synchronous fast-kill (ES8311 mute + ring flush) callable
 *       from the capture task on a barge — it must not block.
 *
 * Everything ESP-IDF (codec_dev / esp-sr / board_manager) stays on this side of
 * the port; the core never sees a lane, a sample rate, or an esp_codec type.
 */
#ifndef JR_AUDIO_JR_AUDIO_H
#define JR_AUDIO_JR_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "jr_core/cue.h"
#include "jr_core/voice_history.h"
#include "jr_ports/audio_source.h"
#include "jr_ports/audio_sink.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Acquire the ES7210/ES8311 codec handles (double-cast, spec §codec-bringup),
 * validate ADC (24 kHz, 4-ch, mask 0) and DAC (24 kHz, muted), apply gains,
 * close both for boot privacy, create AEC, allocate the ring, and start the
 * feeder. Physical unmute restores codec rates/gains before any I/O.
 * Returns ESP_OK when the codec path is up. A degraded return still leaves the
 * ports safe to call (they no-op). */
esp_err_t jr_audio_init(void);

/* Only the composition root publishes the physical privacy/flip gate. False
 * closes ADC sampling, clears microphone/reference taps, and feeds text turns
 * paced silence. It does not interrupt DAC playback. */
void jr_audio_set_microphone_enabled(bool enabled);

/* Bounded paired shutdown before deep sleep; failure leaves sleep aborted. */
esp_err_t jr_audio_prepare_sleep(void);

typedef struct {
    bool microphone_enabled;
    bool adc_open;
    bool dac_open;
    bool pa_on;
    uint32_t hardware_reads;
    uint32_t silent_frames;
    uint32_t failures;
    uint32_t gain_failures;   /* codec gain writes that still failed after retries */
} jr_audio_power_stats_t;
void jr_audio_power_stats(jr_audio_power_stats_t *out);

/* Dead-microphone watch (jr_core/mic_watch.h): the ADC is open and meant to be
 * open but the raw microphone lane is electrically silent / how many times the
 * ADC was reopened to recover it. Scalar getters so an HTTP handler needs no
 * stats struct on its small stack. */
bool     jr_audio_mic_dead(void);
uint32_t jr_audio_mic_recoveries(void);

/* The two port factories the composition root injects into the core. Valid
 * after jr_audio_init(). */
jr_audio_source_t jr_audio_source(void);
jr_audio_sink_t   jr_audio_sink(void);

/* Last measured aec_process() cost in microseconds (the on-device <10 ms/32 ms
 * gate reads this). 0 until the first AEC frame runs. */
uint32_t jr_audio_last_aec_us(void);

/* AEC-clean mic RMS (jr_dsp_rms scale, 0..32768), sampled before the uplink
 * make-up gain. The buffer handed to the transport is amplified ~6x so the
 * model can hear the user; judging voice activity on that same buffer scales
 * the room's noise bed up with it. This is the unamplified view. */
float jr_audio_clean_rms(void);

/* Live linear PCM RMS (0..32767) of the speech chunk currently being written
 * to the DAC by the playback feeder (0 when muted, idle, or playing earcons).
 * Lock-free and DAC-synced for speech-reactive glass visuals. */
uint16_t jr_audio_playback_live_rms(void);

/* Live 16-band log-spaced audio spectrum (0..255 per band), lock-free.
 * Tracks speaker speech output during playback, or unmuted mic capture when
 * playback is idle (never feeds mic audio while privacy-paused). */
void jr_audio_get_spectrum(uint8_t out_bands[16]);

/* How long the last source read was blocked waiting (guard + codec), in
 * microseconds. The canceller runs inside the read, so the read's duration
 * alone cannot say whether the frame was already waiting. */
uint32_t jr_audio_last_read_wait_us(void);

/* Bench: run `frames` frames of pseudo-random noise through the live canceller
 * under the ADC guard and return the mean aec_process time in microseconds
 * (worst frame in *max_us when given), or -1 when there is no canceller or the
 * guard is busy. Opens nothing and reads no microphone. The noise adapts the
 * filter, so the first second of the next real reply is not a measurement.
 * Call from the capture caller's task only (the voice task); it holds the
 * guard for the whole run, so keep frames small (64 is about 0.8 s). */
int jr_audio_aec_bench(int frames, uint32_t *max_us);

/* True while decoded PCM is queued, a codec write is in flight, or the final
 * DMA/physical-output tail is still expected to be audible. The composition
 * root uses this to defer Gemini's terminal marker until playback is really
 * drained, preventing the speaker tail from reopening a phantom user turn. */
bool jr_audio_playback_pending(void);

/* Generation/turn boundary. Drain queued speech without waiting for PCM
 * that cannot arrive. Idempotent and independent of DAC tail ownership. */
void jr_audio_playback_complete(void);

/* Playback telemetry (N6.2): holes the speaker actually heard. See the
 * definitions above the feeder in jr_audio.c for exactly what each counts. */
typedef struct {
    uint32_t underruns;       /* ring ran dry mid-reply, audio resumed <1.5 s */
    uint32_t max_gap_ms;      /* longest such hole */
    bool     low_water_valid; /* false until a reply has been fed */
    uint32_t low_water_ms;    /* emptiest the ring was when a chunk arrived */
    uint32_t dac_failures;    /* codec write errors */
    uint32_t replies_ended;   /* replies drained or closed by prolonged silence */
    uint32_t prerolls;        /* replies that started with a full pre-roll */
    uint32_t preroll_timeouts;/* replies that started short (max wait hit) */
    /* Telling a server pause from a local starve (2026-11-10). A hole is the
     * ring running dry; these say who left it dry. If max_gap_ms (above) is
     * large while feeder_stall_max_ms stays near the 32 ms chunk, the feeder
     * kept pace and nothing arrived: the server or the socket. If the stall is
     * large, the feeder itself was kept off the CPU with audio waiting. */
    uint32_t holes_ignored;   /* dry under the DAC tail, back before it mattered */
    uint32_t feeder_stall_max_ms; /* longest gap between feeder passes that had audio waiting */
    uint32_t refill_holds;    /* times a hole made the feeder hold for a bigger lead */
    uint32_t refill_hold_max_ms;  /* longest such hold: silence the hold itself added */
    uint32_t refill_hold_total_ms;
} jr_audio_playback_stats_t;

void jr_audio_playback_stats(jr_audio_playback_stats_t *out);
void jr_audio_playback_stats_reset(void);

/* One voice-task-owned reply window, independent of lifetime counters. */
void jr_audio_reply_begin(void);
bool jr_audio_reply_started(void);
bool jr_audio_reply_end(jr_voice_playback_t *out);

/* ---- composition-root controls beyond the two port surfaces ---- */

/* Clear the fast-kill mute (maps JR_CMD_UNMUTE_DAC). mute is asserted via the
 * sink's mute_now(). */
void jr_audio_dac_unmute(void);

/* True while the fast-kill mute is asserted (feeder discards everything).
 * Diagnostic visibility: a stuck mute is "no sound with green counters". */
bool jr_audio_dac_muted(void);

/* Register the owner's speaker-mute query (privacy pause or flip latch, which
 * live in main.c). While it returns true, the tones the policy table in
 * jr_core/dac_mute.c marks silent (today only the interface cues) refuse with
 * ESP_ERR_INVALID_STATE; every older tone sounds as it always did. A tone that does play opens a muted DAC only for its
 * own length and mutes it again after: it never changes the mute state. */
void jr_audio_set_owner_mute_probe(bool (*probe)(void));

/* Flush the playback ring without muting (maps JR_CMD_FLUSH_PLAYBACK_RING). */
void jr_audio_flush_playback(void);

/* Live tuning for /api/debug/gain. Any arg < 0 is left unchanged. mic_db/ref_db
 * are ES7210 per-channel PGA (chip-mic indices); out_vol is the ES8311 0..100
 * volume. */
void jr_audio_set_gains(int mic_db, int ref_db, int out_vol);

/* Runtime tune for the SPEAKING mic gain (the low PGA used while the model
 * speaks so the echo stays unclipped for the AEC). < 0 leaves it unchanged. */
void jr_audio_set_speak_mic_db(int speak_db);

/* Readbacks for the values above. /api/debug/gain used to echo its own
 * request arguments (-1 = "unchanged") as if they were device state, so a
 * plain read of the tuning returned three impossible numbers. */
/* Jitter buffer: lead before the first word (preroll) and after a hole
 * (refill), both in ms. -1 leaves a value unchanged. Automatic refill reads
 * back its maximum. Setting refill pins it to an exact lead until reboot. */
void jr_audio_set_jitter_ms(int preroll_ms, int refill_ms);
int  jr_audio_preroll_ms(void);
int  jr_audio_refill_ms(void);

int jr_audio_mic_db(void);
int jr_audio_ref_db(void);
int jr_audio_out_vol(void);
int jr_audio_speak_mic_db(void);

/* Percent of the computed uplink make-up compensation while the PGA is turned
 * down for the canceller (0 = none, 100 = full, max 400). */
void jr_audio_set_speak_gain_percent(int percent);
int jr_audio_speak_gain_percent(void);

/* Ask for a canceller mode (esp_aec.h aec_mode_t: 0,1,3,4,5,6) and/or filter
 * length (1..8); -1 leaves one unchanged. Safe from any task: it only stores
 * the request, the capture caller applies it between frames. */
void jr_audio_request_aec(int mode, int filter);
int jr_audio_aec_mode(void);               /* active, as last applied */
int jr_audio_aec_filter(void);
uint32_t jr_audio_aec_reconfigs(void);     /* successful rebuilds, lifetime */
uint32_t jr_audio_aec_reconfig_fails(void);

/* Playback digital make-up gain as a percent of unity (100 == 1.0x). Applied
 * before the soft-knee limiter at the sink-write seam. Board default: 400 on
 * the original 1.75, 200 on the hotter 1.75C chain. Clamped to 25..800; out
 * of range is ignored. Live-tunable via /api/debug/gain?pbgain=. */
void jr_audio_set_playback_gain_percent(int percent);
int  jr_audio_playback_gain_percent(void);

/* Select the capture PGA state. The app calls this on phase transitions:
 * true while the model is SPEAKING (low mic gain -> unclipped echo -> the AEC
 * cancels it, ~180 residual instead of a railed ~9000), false otherwise (full
 * mic gain for the user's own voice). This is v4's barge-enabling fix. */
void jr_audio_set_speaking(bool speaking);

/* Rolling two-second diagnostics taps. They are fed at the existing single
 * codec read/write seams—never by a competing I2S owner. Diagnostic producers
 * are best-effort and never wait for a reader, so an export cannot stall the
 * realtime audio path. MIC_CLEAN is the exact gained 16 kHz uplink PCM;
 * PLAYBACK is PCM successfully accepted by the codec write seam (after any
 * codec-dev software-volume mutation, but before analogue gain/speaker).
 *
 * jr_audio_diag_copy() requires capacity_samples >= available_samples at copy
 * time. Allocate info.capacity_samples to avoid a producer racing the export.
 * On ESP_ERR_INVALID_SIZE it copies nothing and returns the current requirement
 * through out_info. Successful copies are chronological (oldest to newest). */
typedef enum {
    JR_AUDIO_TAP_MIC_CLEAN = 0,
    JR_AUDIO_TAP_MIC_RAW,
    JR_AUDIO_TAP_REFERENCE,
    JR_AUDIO_TAP_PLAYBACK,
    JR_AUDIO_TAP_COUNT,
} jr_audio_tap_kind_t;

typedef struct {
    uint32_t sample_rate;
    uint32_t available_samples;
    uint32_t capacity_samples;
    uint64_t total_samples;
    int16_t peak;
    float rms;
    uint32_t clipped_samples;
} jr_audio_tap_info_t;

/* Cursor window returned by jr_audio_diag_copy_since(). Sample positions are
 * absolute and end-exclusive, so callers can pass end_sample back as their
 * next `after` cursor without overlap. */
typedef struct {
    uint32_t sample_rate;
    uint64_t oldest_sample;
    uint64_t start_sample;
    uint64_t end_sample;
    uint32_t copied_samples;
    bool dropped;
} jr_audio_tap_window_t;

void jr_audio_diag_reset(void);
esp_err_t jr_audio_diag_get_info(jr_audio_tap_kind_t kind,
                                 jr_audio_tap_info_t *out_info);
esp_err_t jr_audio_diag_copy(jr_audio_tap_kind_t kind, int16_t *dst,
                             size_t capacity_samples,
                             jr_audio_tap_info_t *out_info);
/* Copy at most max_samples newer than the absolute `after_sample` cursor.
 * When `latest` is true, establish a cursor at the current producer head and
 * copy nothing. If the requested cursor fell out of the rolling tap, copying
 * resumes at the oldest retained sample and `dropped` is set. A cursor newer
 * than the producer head is rejected. `dst` may be NULL only when latest is
 * true or max_samples is zero. */
esp_err_t jr_audio_diag_copy_since(jr_audio_tap_kind_t kind,
                                   uint64_t after_sample, bool latest,
                                   int16_t *dst, size_t max_samples,
                                   jr_audio_tap_window_t *out_window);

/* Queue a bounded low-volume 400–2000 Hz linear chirp through the real playback
 * ring. duration_ms is clamped to 100..1500 and level_percent to 1..30. The
 * call is all-or-nothing, rejects active playback with ESP_ERR_INVALID_STATE,
 * and unmutes the DAC only after the complete chirp has been queued. */
esp_err_t jr_audio_diag_play_chirp(uint32_t duration_ms,
                                   uint8_t level_percent);

/* The same bounded, low-volume sweep with its endpoints exposed. duration_ms
 * clamps to 100..1500, level_percent to 1..30, and the frequencies to
 * 80..8000 Hz; it rejects active playback exactly as the chirp does, so it can
 * never talk over a reply.
 *
 * This exists so a cue can FALL as well as rise. The attention beat is a
 * rising note, and until now every cue rode that same sweep — which meant a
 * refused gesture sounded identical to an accepted one. A descending note is
 * the cheapest unmistakable "no" available on a device with one speaker and
 * no haptics. See docs/INTERACTION_MODEL.md §7. */
esp_err_t jr_audio_play_sweep(uint16_t start_hz, uint16_t end_hz,
                              uint32_t duration_ms, uint8_t level_percent);

/* The same sweep, named for the acknowledgement of the owner's own mute gesture
 * (long press). Its own row in the owner-mute policy table. */
esp_err_t jr_audio_play_sweep_owner_ack(uint16_t start_hz, uint16_t end_hz,
                                        uint32_t duration_ms,
                                        uint8_t level_percent);

/* A short melody: `notes` harmonic notes at hz[] (80..8000), note_ms each
 * (20..500), back to back, each under a raised-cosine attack and release so
 * the boundaries do not click. volume clamps to 1..30 percent like the
 * sweeps. Rendered whole and queued in one enqueue as UI feedback: it never
 * counts as a reply for the jitter walk, and it rejects active playback
 * exactly as the sweeps do, so it can never talk over a reply. */
esp_err_t jr_audio_play_chime(const uint16_t *hz, size_t notes,
                              uint16_t note_ms, uint8_t volume);

/* Crisp warm 2-note fifth (G5 -> D6) wake acknowledgement. Respects the
 * owner-mute tone policy and never collides with active playback. */
void jr_audio_play_wake_cue(void);

/* Bright harmonic glass-bell arpeggio (E5 -> B5 -> E6) for countdown timer
 * alarms. Uses JR_TONE_ALARM so it breaks through owner mute, preserves
 * earcon accounting (playback.replies stays 0), and never talks over a reply. */
void jr_audio_play_timer_chime(void);

/* One generated interface cue (jr_core/cue.h) at `amp_permille` of full scale.
 * The caller owns the policy (jr_cue_allow); this owns the lane: it drops the
 * cue, returning ESP_ERR_INVALID_STATE, while the owner has muted the speaker
 * or any playback, including another cue, is pending. Never blocks. */
esp_err_t jr_audio_play_cue(jr_cue_kind_t kind, uint16_t amp_permille);

#ifdef __cplusplus
}
#endif

#endif /* JR_AUDIO_JR_AUDIO_H */
