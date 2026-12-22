/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * jr_display — asynchronous CO5300 / esp_emote_gfx presenter.
 *
 * jr_display_start() returns the domain display port immediately. Hardware,
 * SPIFFS, and the graphics engine are brought up by a dedicated presenter
 * task. The port callbacks never call the graphics engine and never block;
 * latest intent wins in a 32-bit mailbox.
 */
#ifndef JR_DISPLAY_JR_DISPLAY_H
#define JR_DISPLAY_JR_DISPLAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "jr_ports/display.h"
#include "jr_display/companion.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    JR_DISPLAY_INIT_STOPPED = 0,
    JR_DISPLAY_INIT_STARTING,
    JR_DISPLAY_INIT_READY,
    JR_DISPLAY_INIT_FAILED,
} jr_display_init_state_t;

typedef enum {
    JR_DISPLAY_TEST_OFF = 0,
    JR_DISPLAY_TEST_COLOR_BARS,
    JR_DISPLAY_TEST_GRID,
    JR_DISPLAY_TEST_WHITE,
    JR_DISPLAY_TEST_RED,
    JR_DISPLAY_TEST_GREEN,
    JR_DISPLAY_TEST_BLUE,
    JR_DISPLAY_TEST_TOUCH_CHALLENGE,
} jr_display_test_pattern_t;

typedef enum {
    JR_DISPLAY_AGENT_NONE = 0,
    JR_DISPLAY_AGENT_WORKING,
    JR_DISPLAY_AGENT_VERIFYING,
    JR_DISPLAY_AGENT_WAITING,
    JR_DISPLAY_AGENT_SUCCEEDED,
    JR_DISPLAY_AGENT_FAILED,
} jr_display_agent_state_t;

#define JR_DISPLAY_SURFACE_TITLE_CAP   25U
#define JR_DISPLAY_SURFACE_BODY_CAP    49U
#define JR_DISPLAY_SURFACE_ACTION_CAP  3U
#define JR_DISPLAY_SURFACE_LABEL_CAP   13U

typedef enum {
    JR_DISPLAY_SURFACE_NOTICE = 0,
    JR_DISPLAY_SURFACE_PROGRESS,
    JR_DISPLAY_SURFACE_RESULT,
    JR_DISPLAY_SURFACE_CHOICE,
    JR_DISPLAY_SURFACE_CONSENT,
    JR_DISPLAY_SURFACE_EXPRESSION,
    JR_DISPLAY_SURFACE_JOB_APPROVAL, /* Local only, via jr_display_job_approval_present. */
} jr_display_surface_kind_t;

/* Expression names travel in title. The optional caption is body. */
#define JR_DISPLAY_EXPRESSION_CAP 33U
bool jr_display_expression_valid(const char *name);

/* Bounded transient card supplied by a paired Android/Mac companion. Text is
 * deliberately short enough to remain readable on the 466 px round panel. */
typedef struct {
    jr_display_surface_kind_t kind;
    char title[JR_DISPLAY_SURFACE_TITLE_CAP];
    char body[JR_DISPLAY_SURFACE_BODY_CAP];
    char action_labels[JR_DISPLAY_SURFACE_ACTION_CAP]
                      [JR_DISPLAY_SURFACE_LABEL_CAP];
    uint8_t action_count;
} jr_display_surface_t;

typedef struct {
    uint16_t width;
    uint16_t height;
    size_t bytes;
    uint64_t frame_id;
    uint64_t last_flush_ms;
    bool valid;
    jr_display_test_pattern_t test_pattern;
} jr_display_snapshot_info_t;

/* Milliseconds since this boot's esp_timer startup, not the external wake
 * edge: ROM/startup latency is excluded. The first actual color-DMA callback
 * marks one completed transfer, not optical first-light or a full frame.
 * A false validity flag means the corresponding timestamp is unavailable.
 * init_finished includes failed init attempts; init_state gives the outcome. */
typedef struct {
    uint32_t init_start_boot_ms;
    uint32_t init_end_boot_ms;
    uint32_t first_transfer_done_boot_ms;
    bool init_started;
    bool init_finished;
    bool first_transfer_valid;
    /* First completed valid-time Glance clock strip. Same boot-relative,
     * non-optical time base; not a completed frame or external wake edge. */
    uint32_t first_glance_time_transfer_done_boot_ms;
    bool first_glance_time_transfer_valid;
} jr_display_boot_timing_t;

typedef enum {
    JR_DISPLAY_REST_NONE = 0,
    JR_DISPLAY_REST_DREAM,
    JR_DISPLAY_REST_NIGHTSTAND,
    JR_DISPLAY_REST_GLANCE,
} jr_display_rest_mode_t;

/* Main owns idle/lease/update/lifetime and local night policy. Renderer also
 * refuses foreground work and an unplugged Nightstand. No brightness change. */
void jr_display_rest_set(jr_display_rest_mode_t mode, bool usb_present, bool night);
/* Publish at VAD edges and before phase presentation. Busy refuses stale Rest
 * intent independently; idle LISTENING may accompany Nightstand/Glance. */
void jr_display_rest_voice_busy_set(bool busy);
void jr_display_panel_on_request(void);
/* True only after latest recovery commands and a matching transfer complete. */
bool jr_display_panel_is_on(void);

/* Where the hud layer's compositing time goes. One timer read per strip per
 * part (never per row); `jr_display_split_name()` gives each its JSON key, so
 * /api/display?split=1 prints them with no lookup table on the reader's side. */
typedef enum {
    JR_DISPLAY_SPLIT_HUD_FRAME = 0,   /* the home HUD pieces: rim, privacy ring, comet, ripple */
    JR_DISPLAY_SPLIT_HUD_SPACE,       /* apply_space_overlay: the shell's backdrop, screens, orbit */
    JR_DISPLAY_SPLIT_HUD_CLOCK,       /* apply_clock_overlay: the watch */
    JR_DISPLAY_SPLIT_HUD_OTA,         /* update ring and commit ring */
    JR_DISPLAY_SPLIT_HUD_CAPTION,
    JR_DISPLAY_SPLIT_HUD_ASK,         /* the ask presentation and its choices */
    JR_DISPLAY_SPLIT_HUD_BLOOM,
    JR_DISPLAY_SPLIT_SPACE_VEIL,      /* inside hud_space: face veil and fold to black */
    JR_DISPLAY_SPLIT_SPACE_SCREEN,    /* the focal screens, their rings and their text */
    JR_DISPLAY_SPLIT_SPACE_SHEET,     /* the detail sheet */
    JR_DISPLAY_SPLIT_SPACE_SHADE,     /* the control shade */
    JR_DISPLAY_SPLIT_SPACE_ORBIT,     /* the orbit rail, dots and mark */
    JR_DISPLAY_SPLIT_CLOCK_CLEAR,     /* inside hud_clock: the dial disc clear */
    JR_DISPLAY_SPLIT_CLOCK_FACE,      /* the hands, dial, markers */
    JR_DISPLAY_SPLIT_CLOCK_CELLS,     /* the sun arc and the dial's text cells */
    JR_DISPLAY_SPLIT_COUNT
} jr_display_split_t;

/* The JSON key of a split timer, or NULL out of range. */
const char *jr_display_split_name(unsigned index);

/* Time the next few seconds of frames into the split timers. They are off
 * otherwise (a timer read per part per strip is not free); GET
 * /api/display?split=1 arms them, so its first answer carries what the last
 * request counted and the next one, seconds later, the window to subtract. */
void jr_display_split_arm(void);

/* The dev-only perf knob (perf_knob.h): a word of pixel-identical cost
 * candidates, 0 the shipped path. Set from httpd, read once a frame by the
 * render task. */
void jr_display_set_perf_knob(uint32_t knob);
uint32_t jr_display_perf_knob(void);

typedef struct {
    jr_display_init_state_t init_state;
    esp_err_t last_error;
    bool task_running;
    bool blanked;

    jr_face_t requested_face;
    jr_face_t applied_face;
    uint8_t requested_amplitude;
    uint8_t applied_bucket;

    uint32_t requests;
    uint32_t state_changes;
    uint32_t segment_sets;
    uint32_t asset_load_failures;
    uint32_t flush_submissions;
    uint32_t flush_completions;
    uint32_t flush_errors;
    uint32_t actual_fps;      /* vendor engine rate used by health and OTA */
    uint32_t render_fps_x10;  /* compositor frame starts/s in tenths, 0 at rest */
    uint32_t motion_intervals; /* adjacent frames in the same active animation */
    uint32_t motion_slow;      /* subset with start-to-start delay >= 200 ms */
    uint32_t current_asset_bytes;
    uint32_t free_psram_bytes;
    uint32_t task_stack_hwm;
    /* The software render's own cost, apart from the DMA wait: microseconds
     * compositing strips (wrapping) over frames since boot, and the last
     * whole second's average per frame — ms/frame for the style on the
     * glass from one GET of /api/display. */
    uint32_t render_us;
    uint32_t render_frames;
    uint32_t render_frame_us;
    uint32_t layer_us[5];   /* dial, canvas, hud, shell, surface */
    /* The split inside the hud layer (the clock, the shell's backdrop and
     * screens, the home HUD pieces), wrapping microseconds in the order of
     * jr_display_split_t. The "space_" parts are inside "hud_space" and the
     * "clock_" parts inside "hud_clock": they overlap their parent by design. */
    uint32_t split_us[JR_DISPLAY_SPLIT_COUNT];
    /* The filtered in-plane light the watch hands are lit with (milli-g, screen
     * axes) and the shadow offset it solved to (Q4 px; rest is 32, 48). */
    int32_t light_gx_mg, light_gy_mg;
    int32_t light_shadow_dx_q4, light_shadow_dy_q4;
    /* The lean the dial last drew with (tilt.h, -256..256); 0,0 off CELESTIAL. */
    int32_t tilt_x, tilt_y;
    /* The panel dip (perf knob bit 0): the level now (0..256, 256 = none), the
     * brightness writes it has caused, and the length of the last dark hold. */
    uint32_t dip, dip_writes, dip_hold_ms;
    /* The decoded-dial cache: frames decoded, bytes of PSRAM held, style
     * changes served from it (hits) or decoded for (misses), frames dropped for
     * room, background warm-ups done, and the last decode's milliseconds. */
    uint32_t dial_cached, dial_bytes, dial_hits, dial_misses, dial_evictions;
    uint32_t dial_warms, dial_decode_ms;
    jr_display_boot_timing_t boot_timing;
} jr_display_diag_t;

/* Start the fail-soft presenter and return its nonblocking display port.
 * ESP_OK means the presenter task was created, not that physical init has
 * already completed. Use jr_display_is_ready()/jr_display_get_diag() for the
 * asynchronous result. Idempotent: repeated calls return the same port. */
esp_err_t jr_display_start(jr_display_t *out_port);

bool jr_display_is_ready(void);
esp_err_t jr_display_get_diag(jr_display_diag_t *out_diag);
uint32_t jr_display_render_frame_count(void); /* compositor frame starts, wraps */

typedef enum {
    JR_DISPLAY_SECURITY_ROOM_OFF,
    JR_DISPLAY_SECURITY_ROOM_STARTING,
    JR_DISPLAY_SECURITY_ROOM_LIVE,
    JR_DISPLAY_SECURITY_ROOM_ERROR,
    JR_DISPLAY_SECURITY_ROOM_SWITCHING,
} jr_display_security_room_phase_t;

/* Opaque, panel-only demo screen. Counts in order: phones, Apple (type
 * unknown), earbuds, watches, other; each at most 127. */
#define JR_DISPLAY_SECURITY_ROOM_CATEGORIES 5U
void jr_display_security_room_set(jr_display_security_room_phase_t phase,
                                  const uint16_t counts[JR_DISPLAY_SECURITY_ROOM_CATEGORIES], bool limited);

#define JR_DISPLAY_SECURITY_WIFI_KEY_CAP 13U
typedef enum {
    JR_DISPLAY_SECURITY_WIFI_OFF,
    JR_DISPLAY_SECURITY_WIFI_STARTING,
    JR_DISPLAY_SECURITY_WIFI_WAITING,
    JR_DISPLAY_SECURITY_WIFI_JOINED,
    JR_DISPLAY_SECURITY_WIFI_ERROR,
} jr_display_security_wifi_phase_t;

typedef struct {
    jr_display_security_wifi_phase_t phase;
    bool opened;
    char ssid[33];
    char key[JR_DISPLAY_SECURITY_WIFI_KEY_CAP];
    char host[16];
    char hostname[33], vendor_class[33], language[33];
    const char *system, *browser; /* static labels, never raw HTTP text */
} jr_display_security_wifi_t;

/* Copies the volatile view. NULL clears credentials and participant data. */
void jr_display_security_wifi_set(const jr_display_security_wifi_t *view);

/* Software mirror of the exact byte-swapped RGB565 strips submitted to the
 * CO5300. This is deliberately labelled a mirror, not panel readback. The
 * buffers are allocated lazily in PSRAM. Size is a pure query. Both get_info
 * and copy_rgb565 request one coherent, fresh frame from the presenter. */
size_t jr_display_snapshot_size(void);
esp_err_t jr_display_snapshot_get_info(jr_display_snapshot_info_t *out_info);
esp_err_t jr_display_snapshot_copy_rgb565(void *dst, size_t dst_size,
                                          jr_display_snapshot_info_t *out_info);

/* Replace outgoing renderer pixels with a deterministic hardware test pattern.
 * The normal gfx state continues to run underneath and resumes immediately
 * when JR_DISPLAY_TEST_OFF is selected. */
esp_err_t jr_display_set_test_pattern(jr_display_test_pattern_t pattern);
jr_display_test_pattern_t jr_display_get_test_pattern(void);

/* Physical panel + touch challenge. sector is 0..7 clockwise from 12 o'clock;
 * -1 renders the all-green success state. progress is 0..3. Calling this puts
 * the presenter into JR_DISPLAY_TEST_TOUCH_CHALLENGE until test_pattern=OFF. */
esp_err_t jr_display_set_touch_challenge(int sector, uint8_t progress);

/* Operator/agent identity, plus a second way in to the control shade.
 *
 * agent_active/progress/state own the OUTER rim segments (r224-230) and
 * nothing else, so Agent Link never steals Listening/Speaking foreground and
 * never collides with the spatial shell, which stops at
 * JR_DISPLAY_SHELL_R_MAX. The same state tints the Desk focal ring.
 *
 * shade_open is OR-ed with jr_display_nav_down()'s overlay state: either
 * source opens the one control shade described under SPATIAL SHELL below, so
 * an existing caller that tracks its own shade flag keeps working unchanged
 * while gesture routing moves to the nav API. */
void jr_display_set_shell_state(bool shade_open, bool agent_active,
                                uint8_t agent_progress,
                                jr_display_agent_state_t agent_state);

/* Desk/companion surface. Present/dismiss are thread-safe. hit_test returns a
 * zero-based action index or -1 and uses exactly the geometry drawn on glass. */
esp_err_t jr_display_surface_present(const jr_display_surface_t *surface);

/* Exact UTF-8 approval text at body size; no truncation or glyph substitution.
 * Only this local entry point can present CANCEL (0) and START (1). */
#define JR_DISPLAY_JOB_GOAL_MAX 120U
#define JR_DISPLAY_JOB_GOAL_CAP (4U * JR_DISPLAY_JOB_GOAL_MAX + 1U)
bool jr_display_job_text_valid(const char *goal);
esp_err_t jr_display_job_approval_present(const char *goal);

void jr_display_surface_dismiss(void);
bool jr_display_surface_is_active(void);
/* Boot-relative time of the current RESULT's first uninterrupted lit full
 * scan, or zero if hidden, replaced, or not yet transferred. Not optical. */
uint32_t jr_display_result_visible_since(void);
bool jr_display_expression_active(void);

/* The saved character is independent of watch dials and one-shot reactions.
 * IDs are stable on flash. Publish only after a successful settings commit. */
#define JR_CHARACTER_COUNT 7
uint8_t jr_display_character(void);
void jr_display_character_set(uint8_t style);
const char *jr_display_character_name(uint8_t style);
int jr_display_character_index(const char *name);

/* Voice task owns phase and timed reactions. Input and diagnostics observe
 * the frame selected by the renderer, even if a higher priority UI intervenes. */
void jr_display_talk_set(jr_talk_mode_t mode, bool enabled, uint32_t now_ms);
bool jr_display_talk_react(const char *name, uint32_t now_ms, uint32_t ttl_ms);
bool jr_display_talk_visible(void);
void jr_display_talk_status(const char **phase, const char **mood);
/* Zero for input predating the last complete consent scan or while hidden. */
uint32_t jr_display_consent_token(uint32_t emitted_ms);
bool jr_display_canvas_visible(void);
int jr_display_surface_hit_test(uint16_t x, uint16_t y);


/* Feed the HUD layer the world-state it cannot see from inside the display:
 * battery charge, privacy state, and device tilt. Cheap and lock-free (one
 * packed word), so the caller may push it from any task at any cadence — the
 * flush path reads the most recent value. Keeping sensor/session components
 * out of jr_display's dependency list is deliberate: the composition root
 * owns that wiring.
 *
 * batt_pct: 0..100, or 0xFF when no battery/unknown.
 * privacy_muted: true renders the persistent outer gold privacy ring.
 * roll_deg/pitch_deg: straight from jr_imu; 0,0 disables tilt parallax. */
void jr_display_set_hud_env(uint8_t batt_pct, bool charging,
                            bool privacy_muted,
                            float roll_deg, float pitch_deg);

/* The room's light on the watch hands: the UP vector projected into the glass
 * plane, milli-g, SCREEN axes (x right, y down), clamped to +-1200. Any task,
 * any cadence (one packed word); the render task filters and solves it once a
 * frame. valid=false (no IMU) leaves the rest light. */
void jr_display_set_light(int gx_mg, int gy_mg, bool valid);

/* The tilt the dial leans by (tilt parallax, docs/reference/tilt-parallax.md).
 * The composition root registers a source once; the render task calls it once
 * a frame, and ONLY while CELESTIAL is the watch on a lit panel at the awake
 * cadence, so no other screen ever reads it. The source returns the low-passed
 * in-plane UP vector in milli-g, SCREEN axes (x right, y down), or false when
 * the sensor has no answer; it must not block or touch a bus. NULL removes it. */
typedef bool (*jr_display_tilt_fn_t)(int *x_mg, int *y_mg);
void jr_display_set_tilt_source(jr_display_tilt_fn_t fn);

/* Genuine idle DREAM intent. Local foreground/OTA guards still win. This
 * publishes a packed bit; panel work remains on the presenter/render tasks.
 * The composition root must disable this throughout OTA image probation. */
void jr_display_dream_set(bool enabled);

/* Enable/disable the procedural HUD overlay at runtime. Exists so the HUD's
 * true frame-rate cost can be A/B measured on the panel instead of estimated —
 * flip it and read actual_fps from /api/display. Enabled by default. */
void jr_display_set_hud_enabled(bool enabled);

/* STATE-05/06: present / dismiss the tap-to-answer choice arcs.
 *
 * `question` and labels[] only have to stay alive ACROSS THIS CALL: the
 * display copies everything it renders (labels capped at 24 chars, question
 * wrapped to 2x24) into its own storage before publishing. A caller may
 * therefore rewrite or drop its ask snapshot the moment this returns — a
 * re-ask that memsets the previous ask's storage while frames of the old
 * presentation are still flushing can no longer blank or tear the glass.
 * question may be NULL: the arcs and labels then render without a prompt.
 * n == 0 (or labels == NULL) dismisses. Idempotent: dismissing when nothing is
 * shown is a no-op, which is what JR_CMD_DISMISS_CHOICES requires.
 *
 * jr_display_choice_hit() maps a raw panel tap to a choice index, or -1. It
 * gates on the arc band, so taps on the face or the bezel ticks do NOT answer.
 *
 * The presentation eases in/out over ~250 ms render-side. A dismissal keeps
 * the tapped arc lit through the exit fade (the confirmation beat); the hit
 * test dies with the dismiss itself, so a fading ask never answers a tap. */
void jr_display_present_choices(const char *question,
                                const char *const *labels, int n);
void jr_display_dismiss_choices(void);
bool jr_display_choices_active(void);
int  jr_display_choice_hit(int x, int y);
void jr_display_set_choice_selected(int index);
bool jr_display_hud_enabled(void);

/* STATE-04: live caption chip — a subtitle band at the bottom of the glass
 * mirroring what the agent is saying. The text is COPIED at set time (up to
 * 96 chars, wrapped to 2x38 display columns; the tail of a longer sentence is
 * clipped — it is a rolling caption). SINGLE-WRITER: the app task calls
 * set/clear, the render task only reads. Hidden automatically while a choice
 * ask is on screen — the ask owns the glass. NULL or "" clears. The on/off
 * edges ease over ~250 ms render-side (band and text together); text swaps
 * while visible stay immediate — a live transcript must not lag its voice. */
void jr_display_caption_set(const char *text);
void jr_display_caption_transcript(const char *text);
/* A caption that names where you are, not something being said: the name of a
 * screen the swipe landed on, or the watch style just chosen. It is a LABEL:
 * text with a soft halo and no plate behind it; when it replaces a label already
 * up it crossfades at the midpoint of the slide (the old name eases out with its
 * screen, the new one in with its own); it stays up for a short time after the
 * transition has settled and then fades over ~250 ms by itself (nobody has to
 * clear it); and like every caption it is not drawn while the control shade or
 * the detail sheet holds the glass. SCREEN labels sit in the footer band; STYLE
 * labels sit higher, clear of the six o'clock marks of every dial. */
typedef enum {
    JR_DISPLAY_LABEL_SCREEN = 0,
    JR_DISPLAY_LABEL_WATCH_STYLE,
} jr_display_label_kind_t;
#define JR_DISPLAY_LABEL_SCREEN_HOLD_MS 600u    /* after the slide settles */
#define JR_DISPLAY_LABEL_STYLE_HOLD_MS  1200u   /* after the style has changed */
void jr_display_caption_label(const char *text, jr_display_label_kind_t kind);
/* Pin a caption so no other writer can replace it until unpinned (the OTA
 * "DO NOT UNPLUG" instruction). set/clear are ignored while pinned. */
void jr_display_caption_pin(const char *text);
void jr_display_caption_unpin(void);
bool jr_display_caption_pinned(void);
/* Current published facts only: a pinned or active nonambient caption owns
 * the foreground. Cleared captions and the fixed idle hints do not. */
bool jr_display_caption_foreground(void);
void jr_display_caption_clear(void);

/* TRANS-05: transient tap ripple — an expanding, fading ring from panel
 * point (x, y) that self-clears after ~400 ms. Fire-and-forget from the app
 * task; a new tap replaces any ripple still in flight (single slot, no
 * queue). Drawn under the ask presentation and the caption: feedback, not
 * chrome. */
void jr_display_ripple(int x, int y);

/* The same single slot, drawn as a REFUSAL: the ring contracts in dim neutral
 * instead of expanding in cyan. A layer that rejects an event overwrites the
 * accept ripple already fired for that tap, so the user sees exactly one
 * transient — the rejecting one. docs/INTERACTION_MODEL.md §7. */
void jr_display_ripple_reject(int x, int y);

/* Received, but bound to nothing on this surface: expands like an accept so it
 * reads as "seen", but dim like a reject so it does not claim something
 * happened. Pairs with a caption naming what this surface DOES accept. */
void jr_display_ripple_neutral(int x, int y);

/* Hold-to-commit ring, 0..100 (0 clears it). Fire-and-forget from the app
 * task; the render task reads the published value. Shares the choice band and
 * is drawn only when no ask is up, so the two can never collide. */
void jr_display_commit_ring(uint8_t pct);


/* TRANS-01: the wake bloom — VISION.md's "point of light blooms into the
 * ring", for the moment WakeNet hears "Jarvis" from rest. A centre seed of
 * light collapses as a cyan wavefront expands to the face ring over ~600 ms,
 * then erases itself. Fire-and-forget from ANY task (one release-store); a
 * re-fire restarts it; no dismiss exists or is needed. Drawn topmost so it
 * reads over a watch mid fade-out — the exact state a wake from rest is in.
 * Renders only while frames flush: fired while the panel is blanked, the
 * visible part is whatever remains of the 600 ms once the face returns, so
 * call it AFTER (or simultaneously with) the mood poke that wakes the
 * display, never before a deliberate delay. */
void jr_display_bloom(void);

/* UI-01: ambient watch face for the privacy-muted state — the whole strip
 * dims (the baked bezel ticks become the dial) and two hands plus a hub draw
 * over it. SINGLE-WRITER: the app task calls this at ~1 Hz; the render task
 * only reads. on/hh/mm are packed into one word and published with a single
 * release-store, so the renderer can never see a torn time. hh 0..23,
 * mm 0..59 (out-of-range folds to 0). Never coexists with a choice ask (the
 * ask wins); renders UNDER the caption so status text stays readable.
 *
 * `on` is intent, not an instant switch: the presenter eases the dim and the
 * hands in/out over ~400 ms (ease-in-out, render-side), so callers toggle
 * freely — a reversal mid-fade walks back from wherever it is. During the
 * fade-out the hands hold the LAST shown time; publishing zeros with off is
 * therefore safe. */
void jr_display_clock_set(bool on, int hh, int mm, int ss);

/* WATCH STYLES (2026-09-02). The same three numbers drawn four ways; the
 * choice is two bits in the nav word, read lock-free by the render task,
 * persisted by the composition root. A horizontal swipe on WATCH steps it
 * (RIGHT = next, LEFT = previous, wrapping). docs/GLASS_DESIGN.md §B. */
typedef enum {
    JR_WATCH_JARVIS = 0,   /* cyan hour, white minute, gold seconds; no dial */
    JR_WATCH_DIVER,        /* baked black sunburst + lume; Mercedes hands, date */
    JR_WATCH_DRESS,        /* baked champagne sunburst; dauphine gold, no seconds */
    JR_WATCH_PILOT,        /* baked matte black; sword hands, three sub-dials */
    JR_WATCH_MINIMAL,      /* drawn warm-white dial; thin blued hands, no seconds */
    JR_WATCH_FUTURE,       /* baked tech dial; slim cyan hands, four data cells */
    JR_WATCH_SKELETON,     /* baked open movement; rose-gold lume hands */
    JR_WATCH_CELESTIAL,    /* baked star field; slim gold leaf hands */
    JR_WATCH_STYLE_ORRERY = 8,  /* baked midnight planetarium; real ephemeris & moon phase */
    JR_WATCH_STYLE_REACTOR = 9, /* baked titanium/copper core; 32-bar spectrum and voice wave */
    JR_WATCH_STYLE_COUNT = 10
} jr_watch_style_t;

/* The day for the dials that show one (DIVER's window, FUTURE's date cell).
 * wday 0 = Sunday, mday 1..31, mon 0..11 — struct tm's own numbering. Any
 * task; one release-store. Unset (all zero) means "no date": the cells stay
 * blank rather than inventing one. */
void jr_display_clock_set_date(int wday, int mday, int mon);
/* THE DAY ARC (wave N13): today's sunrise and sunset in minutes past local
 * midnight, published at 1 Hz beside the clock; -1 for either clears it.
 * FUTURE and PILOT draw the daylight as a thin gold arc on a 24-hour scale
 * (noon at 12 o'clock) with a dot for now; the other dials stay as designed. */
void jr_display_sun_set(int rise_min, int set_min);

void             jr_display_watch_style_set(jr_watch_style_t style);
void             jr_display_watch_style_step(int dir);   /* +1 next, -1 prev */
jr_watch_style_t jr_display_watch_style(void);
const char      *jr_display_watch_style_name(jr_watch_style_t style);

/* Pushed canvas: a full-frame RGB565 (little-endian) image that temporarily
 * replaces the face — the glass as a remote drawing surface for the paired
 * companion / JarvisMCP. Exact panel dimensions only (466x466). The image is
 * copied (caller keeps ownership) and converted to panel byte order once.
 * ttl_ms is clamped to (0, 300000]; 0 picks the 30 s default. A test pattern,
 * if set, still wins (diagnostics outrank decoration). Any-task safe.
 * Arrival and departure (clear or TTL expiry) fade through black over
 * ~400 ms render-side; a repeat show while already visible swaps content
 * without re-fading, so streamed updates stay immediate. */
esp_err_t jr_display_canvas_show(const uint16_t *rgb565, size_t width,
                                 size_t height, uint32_t ttl_ms);
/* Transfer a heap_caps-allocated frame directly to the renderer on success.
 * On failure the caller retains ownership. The pixels may be byte-swapped. */
esp_err_t jr_display_canvas_submit(uint16_t *rgb565, size_t width,
                                   size_t height, uint32_t ttl_ms, uint32_t receipt_id);
uint32_t jr_display_canvas_remaining_ms(void);
void jr_display_canvas_clear(void);
/* Reject a delayed clear if a newer frame owns the panel. Zero is unconditional. */
bool jr_display_canvas_clear_if(uint32_t receipt_id);
bool jr_display_canvas_active(void);

/* CO5300 panel brightness 0..100. Safe to call from ANY task at ANY rate: this
 * only publishes a target, which the render task applies during its next flush.
 * The panel command must not be issued off the render task — it shares one QSPI
 * device with the frame flush and racing it asserts in spi_device_release_bus.
 * No-op until the presenter is ready. */
esp_err_t jr_display_set_brightness(uint8_t percent);
/* Publishing before start also seeds the first submitted frame's brightness;
 * the display owner applies it before gfx initialization. No caller panel IO. */

/* Render cadence, 2..24 fps. Any task, any rate; unchanged values are free.
 * The engine draws every period regardless of change, so this is the knob
 * that decides what an idle glass costs. The rest ladder owns it. */
esp_err_t jr_display_set_render_fps(uint8_t fps);
uint8_t jr_display_render_fps(void);

/* Deep-sleep hand-off: ask the render task to switch the CO5300 off (display
 * off, then sleep-in) at its next flush and stop drawing. Any task; returns
 * at once. Poll jr_display_panel_is_off() — it turns true within one frame.
 * There is no way back but a reboot, which is what deep sleep is. */
void jr_display_panel_off_request(void);
bool jr_display_panel_is_off(void);

/* ===== SPATIAL SHELL =====================================================
 *
 * THE VISUAL CONTRACT (this comment is the design document; there is no
 * DESIGN.md). The glass is a 466 px circle, not a small rectangle, so the
 * shell is built from rings, arcs and a centre — never from a drawer, a card,
 * or a list whose corners the bezel would eat.
 *
 * SIX SPACES ON ONE VERTICAL RING — FIVE WHILE NOTHING LIVES ON DESK
 *
 *      JARVIS <-> WATCH <-> WEATHER <-> STATUS <-> (DESK) <-> ACTIVITY
 *
 * THE RING WRAPS (changed 2026-08-29, owner's endless-scroll model). Sliding
 * down walks forward forever and sliding up walks back; there is no end to hit
 * and no wall to bounce off. You find what the device can do by CONTINUING,
 * rather than by remembering a gesture — which is the discoverability problem
 * this shell previously solved by hoping you would read a caption.
 *
 * The old clamp had two stated reasons. One is answered outright: "am I at the
 * end" is not a question an endless ring raises. The other is accepted as a
 * debt — the page indicator jumps the width of the dial when it wraps, and the
 * fix is to draw position as a ROTATING mark rather than a linear one. That is
 * a render change, not a navigation one. Until then the caption names the
 * screen you land on, which answers "where am I" without any dial at all.
 *
 * Edge controls are global; the vertical centre axis owns overlays:
 *
 *      left edge UP/DOWN  -> volume +/− from any screen.
 *      right edge UP/DOWN -> brightness +/− from any screen.
 *      top edge DOWN      -> SHADE on a ring screen (detail closes first).
 *      centre swipe DOWN  -> next screen on the ring (endless).
 *      centre swipe UP    -> previous screen on the ring (endless).
 *      BOOT button tap    -> SHADE. A control surface must stay reachable when
 *                            the glass is confusing, and a button cannot be
 *                            swallowed by whatever is on screen.
 *      double-tap         -> home, the global escape.
 *      swipe L/R          -> watch peek (idempotent; it re-arms, never walks).
 *                             Active voice immediately returns to JARVIS.
 *      double tap -> JARVIS, no overlay. The global escape, from anywhere.
 *      tap        -> jr_display_hit() resolves what was under the finger.
 *      hold       -> privacy. Owned entirely by the caller; the display only
 *                    reflects it through jr_display_set_hud_env().
 *
 * RADIAL BUDGET. The outer band already has three tenants that must stay
 * legible across a room, so THE SPATIAL SHELL NEVER WRITES A PIXEL BEYOND
 * JR_DISPLAY_SHELL_R_MAX — not even its backdrop dim. The battery rim
 * (r215-220), the gold privacy ring (r221-222) and the choice arcs (r223-231)
 * are therefore structurally safe from it: THE CONTROL SHADE CANNOT CONFLICT
 * WITH THE PRIVACY RING BECAUSE IT CANNOT REACH IT. This is enforced in one
 * place — every shell primitive clips its span to this circle — rather than
 * trusted to each renderer.
 *
 *      r <= 104   semantic focal object (the centre means the space)
 *      r <= 168   JR_DISPLAY_SAFE_R — all KEY content: focal object, labels,
 *                 detail rows, shade controls. Nothing readable sits outside,
 *                 so nothing readable is ever cut by the bezel.
 *      r 185-194  the orbital page indicator (peripheral chrome only) —
 *                 the measured free band between baked art at r184 and
 *                 r195; the listening halo shares it
 *      r <= 214   JR_DISPLAY_SHELL_R_MAX — the backdrop veil, and the hard
 *                 clip every shell primitive is bounded by.
 *
 * WHAT EACH SPACE MEANS, AND WHAT ITS CENTRE SHOWS
 *
 *      JARVIS    the animated face, untouched. The shell draws NOTHING here
 *                at rest — no veil, no label — so every existing scene (face,
 *                caption, ask, watch, canvas, bloom, ripple) is bit-identical
 *                to the pre-shell presenter. Detail: session facts.
 *      WATCH     hud_overlay_clock's hands; the shell draws no focal object.
 *      WEATHER   the arc IS the day: a 270-degree gauge for 40..100 F with
 *                the low-to-high span filled in the sky's accent and the
 *                temperature now as a bright mark standing proud of the
 *                ring; a thin inner ring for the chance of rain; the number
 *                large in the disc with the high/low under it and the age
 *                above it once it is old enough to matter. Outside the
 *                gauge, twelve hour segments on the same 270 degrees, now
 *                first, lit by each hour's chance of rain; the sunrise and
 *                sunset under the disc; the headline is the condition
 *                word alone. Stale turns the accents grey and drops the
 *                hours; no data draws two bare tracks and no digit.
 *      STATUS    the battery arc, a headline of the percentage plus the one
 *                word that matters most now, and the sheet with everything.
 *      DESK      a progress ring around a big percentage: the active task.
 *                Ring colour is the agent state from set_shell_state. On
 *                the ring ONLY while JR_DISPLAY_SHELL_AGENT is set; dark,
 *                the ring steps over it and a DESK under the owner's feet
 *                moves them on to ACTIVITY.
 *      ACTIVITY  the last three things Jarvis did, newest first, as rows of
 *                text on a hushed disc; "NOTHING YET" when nothing has.
 *
 * There is no TOOLS space. It was one petal per declared capability with
 * the last-run one lit — a catalog, not a fact about the moment — and it is
 * replaced by ACTIVITY, which shows what actually ran.
 *
 * There is no SETTINGS space. It was four saturated gauges (volume, light,
 * link, memory) around a privacy heart — a diagnostics page wearing a face,
 * in a palette nothing else on the glass used — and its only production
 * visitor was the firmware updater, which navigated there to show its ring.
 * Volume and light read on the shade, privacy is gold everywhere, link is on
 * the SESSION sheet, and free memory belongs to /api/cockpit, not the glass.
 *
 * IDENTITY. Privacy is the loudest thing on the glass: when muted, the
 * indicator, every focal accent (the battery arc, the weather gauge) and the
 * shade's privacy control all turn gold. Nothing else in the shell uses
 * gold — a CLEAR sky is amber for exactly that reason.
 *
 * COST. All of this is procedural and strip-local. The shell adds NO frame
 * buffer, allocates nothing per frame, and holds no unbounded string: every
 * drawable string is a fixed-capacity static array, truncated once at the
 * setter. In JARVIS at rest the whole layer costs one boolean test per strip.
 */

#define JR_DISPLAY_SAFE_R        168   /* readable content stays inside     */
#define JR_DISPLAY_SHELL_R_MAX   214   /* hard clip; privacy ring is beyond */
#define JR_DISPLAY_SPACE_MS      400   /* a change of screen: 4 frames out, 6 in at 24 fps */
#define JR_DISPLAY_SPACE_HOLD_MS 900   /* page indicator lingers this long  */

typedef enum {
    JR_DISPLAY_SPACE_JARVIS = 0,
    JR_DISPLAY_SPACE_WATCH,     /* time, the canonical glance                */
    JR_DISPLAY_SPACE_WEATHER,   /* Fort Lauderdale now: live data, aged      */
    JR_DISPLAY_SPACE_STATUS,    /* one status screen: battery arc, the one
                                 * thing that matters now as its headline,
                                 * and a sheet with everything else — level,
                                 * volts, USB, charge, update, slot, link,
                                 * mic, uptime. It was POWER; the owner asked
                                 * why the battery needed a screen of its own
                                 * when everything could share one          */
    JR_DISPLAY_SPACE_DESK,      /* only while an agent link or lease is live */
    JR_DISPLAY_SPACE_ACTIVITY,  /* the last things Jarvis actually did       */
    JR_DISPLAY_SPACE_COUNT,
} jr_display_space_t;

/* ---- WEATHER: one screen of live data, honest about its age -------------
 *
 * main.c fetches through the JarvisMCP bridge when the screen is entered (at
 * most every ten minutes) and publishes the whole struct; the renderer owns
 * how it looks. fetched_ms is esp_timer time so the glass can show the age —
 * after rest the number WILL be stale, and a stale number that says so is
 * honest where a fresh-looking one lies. sky picks the accent; condition is
 * the word the glass prints (12 glyphs). */
typedef enum {
    JR_DISPLAY_SKY_UNKNOWN = 0,
    JR_DISPLAY_SKY_CLEAR,
    JR_DISPLAY_SKY_PARTLY,
    JR_DISPLAY_SKY_CLOUDS,
    JR_DISPLAY_SKY_FOG,
    JR_DISPLAY_SKY_RAIN,
    JR_DISPLAY_SKY_STORM,
    JR_DISPLAY_SKY_SNOW,
} jr_display_sky_t;

#define JR_DISPLAY_RAIN_HOURS 36   /* today's 24 + tomorrow's first 12 */

typedef struct {
    bool     valid;          /* false: never fetched, or the fetch failed   */
    int16_t  temp_f;
    int16_t  feels_f;
    int16_t  hi_f;
    int16_t  lo_f;
    uint8_t  rain_pct;       /* today's rain 0..100: amount scaled, 25 mm = 100
                              * (the source has no probability; none is invented) */
    uint8_t  humidity_pct;
    uint8_t  wind_mph;
    jr_display_sky_t sky;
    /* Uppercase-safe, e.g. "OVERCAST". 23 glyphs: room for "MODERATE RAIN
     * SHOWERS" whole, so the display shortens at a word (wx_cond_fit) rather
     * than receiving "LIGHT DRIZZL" already cut by a 12-glyph copy. */
    char     condition[24];
    uint32_t fetched_ms;     /* esp_timer ms when the data was received     */
    /* THE NEXT HOURS (wave N13): this fetch's hourly chances of rain from
     * local midnight of the fetch day, 255 where the answer had none, and
     * that midnight's day of month — 0 when this fetch brought no hours,
     * and then WEATHER draws no hour ring at all. */
    uint8_t  rain_hours[JR_DISPLAY_RAIN_HOURS];
    uint8_t  rain_hours_mday;
} jr_display_weather_t;

void jr_display_weather_set(const jr_display_weather_t *weather);

/* ---- ACTIVITY: what Jarvis actually did, newest first --------------------
 *
 * kind is a short tag (<= 8 glyphs: WEB, WEATHER, MEMORY, TIME, ASK, PRICE,
 * SAID), summary is what happened in <= 24 glyphs. The renderer keeps the
 * last three, mirrored to RTC memory so they survive deep sleep and a soft
 * reset (not a power-on). Nothing is invented: an empty feed says so, and a
 * row whose time is not known reads EARLIER on the sheet. */
void jr_display_activity_push(const char *kind, const char *summary);

typedef enum {
    JR_DISPLAY_OVERLAY_NONE = 0,
    JR_DISPLAY_OVERLAY_DETAIL,   /* swipe up:   this space's context sheet */
    JR_DISPLAY_OVERLAY_SHADE,    /* swipe down: the global control shade   */
    JR_DISPLAY_OVERLAY_APPS,     /* Home launcher, one page of three rows   */
} jr_display_overlay_t;

/* What jr_display_hit() found under a tap. The display resolves geometry — it
 * is the only thing that knows where it drew — and the caller decides policy.
 * Nothing here mutates state except through the caller: a PRIVACY_TOGGLE hit
 * does NOT mute the mic, it reports that the user pressed the mute control. */
typedef enum {
    JR_DISPLAY_ACT_NONE = 0,      /* not the shell's — run your own tap path */
    JR_DISPLAY_ACT_FOCUS,         /* the focal object: open/act on the space */
    JR_DISPLAY_ACT_DISMISS,       /* outside a live overlay: close it        */
    JR_DISPLAY_ACT_VOLUME_UP,
    JR_DISPLAY_ACT_VOLUME_DOWN,
    JR_DISPLAY_ACT_PRIVACY_TOGGLE,
    JR_DISPLAY_ACT_AQUARIUM,      /* Glass 3.7: top NANO REEF pill on shade */
    JR_DISPLAY_ACT_BRIGHTNESS_UP,
    JR_DISPLAY_ACT_BRIGHTNESS_DOWN,
    JR_DISPLAY_ACT_START_FOCUS,
    JR_DISPLAY_ACT_START_BREATHE,
} jr_display_action_t;

/* NAVIGATION. Call these from gesture routing; they are the whole state API.
 *
 * Lock-free and safe from ANY task: each is one compare-exchange on a single
 * packed word plus a task notify. They never block, never allocate, and never
 * touch the panel — the render task picks the change up on its next frame and
 * eases into it, so a caller may fire them as fast as a finger moves.
 *
 * next/prev clamp at the ends. up/down toggle: up opens DETAIL (or closes the
 * shade), down opens the SHADE (or closes the detail), which is what makes a
 * two-overlay vertical axis feel like one axis. Every call is idempotent —
 * re-issuing the current state does not restart an animation. */
void jr_display_nav_next(void);
void jr_display_nav_prev(void);
void jr_display_nav_up(void);
void jr_display_nav_down(void);
/* Idempotent from touch, BOOT and HTTP. Closing never changes a detail sheet. */
void jr_display_nav_shade(bool open);
/* Page -1 closes Apps. Nonnegative pages clamp to the last list page.
 * Preview pages read as JR_APPS_CHARACTER_BASE + style. A negative/positive
 * step cycles styles, zero returns to the originating list without saving.
 * Apps hit: item index, -1 miss or still sliding, -2 close, or a hit below. */
enum {
    JR_APPS_PAGE_COUNT = 4,
    JR_APPS_CHARACTER_BASE = JR_APPS_PAGE_COUNT,
    JR_APPS_HIT_SECURITY = 9,
    JR_APPS_ITEM_COUNT,
    JR_APPS_HIT_CHARACTER = JR_APPS_ITEM_COUNT,
    JR_APPS_HIT_SAVE,
    JR_APPS_HIT_PREVIOUS,
    JR_APPS_HIT_NEXT,
    JR_APPS_HIT_CANCEL
};
void jr_display_nav_apps(int page);
void jr_display_nav_character_preview(uint8_t style);
void jr_display_nav_character_step(int direction);
int jr_display_apps_page(void);
bool jr_display_apps_button_hit(int x, int y);
int jr_display_apps_hit(int x, int y);
/* Panel-only shade text for physical pairing. Zero clears the code. */
void jr_display_pairing_code_set(uint32_t code);
void jr_display_nav_home(void);   /* JARVIS, no overlay: the global escape */
void jr_display_nav_set(jr_display_space_t space);

jr_display_space_t   jr_display_nav_space(void);
jr_display_overlay_t jr_display_nav_overlay(void);

/* Resolve a raw panel tap against what is actually on the glass right now.
 *
 * Returns JR_DISPLAY_ACT_NONE whenever the shell does not own the point —
 * including while a test pattern, a choice ask, or a companion surface is up,
 * since each of those owns the glass and has its own hit test. A caller can
 * therefore run its existing tap path unchanged and consult this first:
 *
 *      int idx = jr_display_choice_hit(x, y);       // existing paths first
 *      if (idx >= 0) { answer(idx); }
 *      else switch (jr_display_hit(x, y)) { ... }   // then the shell
 *
 * Pure geometry, no side effects, any task. */
jr_display_action_t jr_display_hit(int x, int y);

/* CONTENT. Each setter is the single writer for its space and copies every
 * string it is given (capped at 12 display columns — a longer label is
 * truncated, never wrapped and never allocated). Callers keep ownership and
 * may pass NULL to clear. All are any-task safe and lock-free; text lands
 * before the packed word that gates it, so a racing frame shows stale text at
 * worst, never a partial length. Setting content does NOT navigate. */
void jr_display_space_set_label(jr_display_space_t space, const char *headline,
                                const char *note);

/* JARVIS detail: the live conversation. turns is the exchange count, elapsed_s
 * the session age, linked whether the transport is up. */
void jr_display_jarvis_set_session(bool linked, uint16_t turns,
                                   uint32_t elapsed_s);

/* DESK focal object and detail: the active task. Progress 0..100 drives the
 * segmented bar or classic ring. Task titles use up to 19 display columns. */
void jr_display_desk_set_task(const char *task, uint8_t progress,
                              jr_display_agent_state_t state);

/* Live multi-step checklist for the Codex DESK space (lock-free).
 * leds[i]: 0=off, 1=pass(green), 2=working(violet), 3=wait(amber), 4=fail(red).
 * count == 0 hides the optional DESK checklist. */
void jr_display_desk_set_steps(const char rows[3][20], const uint8_t leds[3], uint8_t count);

/* jr_display_tools_set() is gone with the TOOLS screen; see ACTIVITY. */

/* ---- firmware update, shell-wide ----------------------------------------
 *
 * Update state is sampled once per display scan. Active phases take over
 * the entire panel, including the clock, shade and any pending device card.
 * Only RECEIVING uses percent. IDLE and VALID return to the previous screen.
 * This screen cannot start, approve or cancel an update. Readiness and the
 * current slot are also available on the STATUS detail sheet.
 * Two unknown slots (0xff) designate an art transfer during an upload.
 *
 * SLOTS are partition indices, 0 or 1; anything else means unknown and
 * renders as "?". active_slot is what is running now, target_slot is what an
 * update would be (or is being) written into — the sheet shows them as
 * "0/1", which answers "where am I, where am I going" in three visible glyphs.
 * Passing 0xFF for target_slot, or the same value as active_slot, reads as
 * nothing staged and renders the active slot alone.
 *
 * preflight_ok is the updater's own readiness verdict (power, link, free
 * space). It is what separates PREFLIGHT from BLOCKED, and at rest it is what
 * the UPDATE row reports — so STATUS answers "could this device take an
 * update right now" without an update having to be in flight.
 *
 * Any task, lock-free, no allocation: one packed word, one release-store. */
typedef enum {
    JR_DISPLAY_OTA_IDLE = 0,     /* nothing staged; slot + readiness only   */
    JR_DISPLAY_OTA_PREFLIGHT,    /* readiness checks running                */
    JR_DISPLAY_OTA_BLOCKED,      /* preflight refused (power/link/space)    */
    JR_DISPLAY_OTA_RECEIVING,    /* writing the target slot; percent live   */
    JR_DISPLAY_OTA_PROBATION,    /* booted the new image, not yet confirmed */
    JR_DISPLAY_OTA_VALID,        /* confirmed good; the healthy resting end */
    JR_DISPLAY_OTA_FAILED,
    JR_DISPLAY_OTA_ROLLED_BACK,  /* reverted                                */
    JR_DISPLAY_OTA_VERIFYING,    /* all bytes written, checking the image   */
    JR_DISPLAY_OTA_REBOOTING,    /* boot slot selected; keep LAST           */
} jr_display_ota_state_t;

/* Touch input must never reach a screen hidden by an update. */
bool jr_display_update_visible(void);
void jr_display_ota_set(jr_display_ota_state_t state, uint8_t percent,
                        uint8_t active_slot, uint8_t target_slot,
                        bool preflight_ok);

/* AXP2101 truth for STATUS and the charging rim. percent is 0..100 or
 * 0xff when no battery sample exists. Edge animations are owned by the caller;
 * this setter only publishes bounded state. */
void jr_display_power_set(uint8_t percent, uint16_t millivolts,
                          bool usb_present, bool charging);

/* Live power/charging telemetry for Nightstand & Cortex STATUS (lock-free). */
void jr_display_power_info_set(bool care_enabled, bool care_holding,
                               int32_t eta_min, int16_t rate_pct_x10_hr,
                               int8_t pmic_die_c);

/* The device's connections, for STATUS: what the glass can be trusted to say
 * about the outside world. Any task, lock-free, no allocation: the IP lands
 * before the packed word that gates it. tools is 0 = no gateway key,
 * 1 = worker starting, 2 = ready. radio_saving is the one power mode this
 * firmware drives today — Wi-Fi modem sleep while the device rests. */
typedef struct {
    bool    wifi_up;
    int8_t  rssi_dbm;       /* meaningful only while wifi_up               */
    char    ip[16];         /* dotted quad, "" when there is none          */
    bool    link_open;      /* the Gemini session socket is open right now */
    uint8_t tools;
    bool    desk_live;      /* a companion spoke within the last seconds   */
    bool    radio_saving;
    int8_t  chip_c;         /* die temperature, Celsius                    */
    bool    chip_c_valid;
    uint16_t cpu_mhz;       /* the gear: 240, 160, 80 (0 = unknown)        */
} jr_display_links_t;

void jr_display_links_set(const jr_display_links_t *links);

/* The control shade's readouts: the real volume, and the owner's brightness
 * setting (the cap, 10..100). The panel's live level is the mood ladder's and
 * dips on its own; the shade shows what the owner chose. 0 = not known, and
 * the shade falls back to the panel's own target. Link quality and free
 * memory used to ride along for the SETTINGS gauges; with that screen gone
 * they are /api/cockpit's, not the glass's. */
void jr_display_set_status(uint8_t volume, uint8_t brightness_cap);

/* Fit a spoken line into an ACTIVITY row of cap-1 glyphs: whole if it fits,
 * else its last complete sentence, else its last whole word and "...". Pure.
 * Returns the length written. */
size_t jr_display_activity_fit(char *dst, size_t cap, const char *src);

/* N16.4: Countdown timer overlay. Lock-free, any-task safe. Draws an
 * anti-aliased sweep arc at r202-206 (cyan while running, pulsing amber under
 * 60 s, pulsing amber/cyan when ringing — never gold) plus a haloed MM:SS
 * readout. active=false clears immediately. */
void jr_display_timer_set(bool active, bool ringing, uint16_t rem_s,
                          uint8_t pct_left, const char *label);
bool jr_display_timer_active(void);

/* Glass-2: Transient rim level arc at r223-231 (left rim cyan for volume,
 * right rim amber for brightness). Self-expires in 1200 ms with a smooth
 * 200 ms fade. Never overwrites the r221-222 privacy ring. Lock-free. */
void jr_display_rim_level_show(bool is_brightness, uint8_t pct);

/* Wave 2: Chronograph stopwatch overlay. Lock-free, any-task safe. Draws an
 * electric-cyan sweeping chronograph seconds arc at r202-206 plus a bottom
 * haloed MM:SS.d chip (and L1..L4 badge when lap_count > 0). */
void jr_display_stopwatch_set(bool active, bool running, uint32_t elapsed_ms, uint8_t lap_count);

/* Wave 2: CO5300 High-Brightness Mode (HBM 0x66) sunlight boost. Lock-free;
 * applied exclusively on the gfx_render task inside panel_flush(). */
void jr_display_set_hbm(bool enabled);
bool jr_display_get_hbm(void);

/* Wave 2: 60 Hz LCD_TE (GPIO13) tear-free flush statistics (lock-free). */
void jr_display_get_te_stats(bool *enabled, uint32_t *waits, uint32_t *timeouts);

/* Wave 4: Showpiece graphics engine — live 16-band audio spectrum, astronomical
 * calendar date (YYYY-MM-DD) for WATCH:ORRERY, and Home voice wave toggle (legacy holo wire name).
 * All four functions are lock-free and safe to call from any task. */
void jr_display_spectrum_set(const uint8_t bands[16]);
void jr_display_date_set_ymd(uint16_t year, uint8_t month, uint8_t day);
void jr_display_holo_set(bool enabled);
bool jr_display_holo_get(void);

/* Glass 3.0: Unified circular OLED ring & screen language.
 * AUTO (hardware default): Chrono-Arc Home + Aetherium Voice + Atmosphaera
 * Weather + Cortex Command Status/Desk + Rotary Bezel Scrub overlay.
 * CLASSIC preserves the exact Glass-2 pixel-identity path. Lock-free. */
typedef enum {
    JR_GLASS3_AUTO = 0,
    JR_GLASS3_CHRONO = 1,
    JR_GLASS3_AETHERIUM = 2,
    JR_GLASS3_CLASSIC = 3,
} jr_glass3_mode_t;

void jr_display_glass3_set(jr_glass3_mode_t mode);
jr_glass3_mode_t jr_display_glass3_get(void);
const char *jr_display_glass3_name(jr_glass3_mode_t mode);

/* Glass 3.5: Procedural Cold-Boot Ignition splash (0 SPIFFS, lock-free).
 * stage: 0=CORE, 1=AUDIO, 2=WIFI, 3=READY; progress_pct: 0..100.
 * Transitioning active true->false runs a smooth 450 ms alpha crossfade. */
void jr_display_boot_ignition_set(bool active, uint8_t stage, uint8_t progress_pct);
bool jr_display_boot_ignition_active(void);

/* Glass 3.5: Unified Desk Mode overlay (mode: 0=NORMAL, 1=ON_AIR, 2=FOCUS, 3=BREATHE).
 * Lock-free, any-task safe. */
void jr_display_desk_mode_set(uint8_t mode, uint32_t rem_s, uint8_t pct,
                              uint8_t breathe_phase, uint8_t breathe_sec,
                              uint8_t sessions_done, uint8_t sessions_total,
                              bool warn_pulse, const char *label);
bool jr_display_desk_mode_active(void);

/* Glass 3.5: Tactile On-Glass Desk Inbox (displayed cleanly in ACTIVITY space). */
#define JR_DISPLAY_INBOX_MAX 3U
typedef struct {
    uint32_t id;
    bool     done;
    uint8_t  tag;        /* 0=LIFE, 1=WORK */
    char     text[36];
} jr_display_inbox_item_t;

void jr_display_inbox_set(const jr_display_inbox_item_t *items, size_t count, size_t open_count);
/* Returns tapped note id (non-zero) when ACTIVITY space is settled and (x,y)
 * hits one of the visible inbox rows, else 0. */
uint32_t jr_display_inbox_hit(uint16_t x, uint16_t y);

/* Glass 3.7: Tear-free Cinema transition modes. */
typedef enum {
    JR_TRANSITION_SHUTTER = 0, /* 60 Hz CO5300 optical eclipse dip (0% tear possible) */
    JR_TRANSITION_IRIS    = 1, /* Glowing radial aperture wipe (PSRAM dual-frame) */
    JR_TRANSITION_GLIDE   = 2, /* Pre-composed PSRAM vertical slide (~9 ms/f) */
    JR_TRANSITION_CLASSIC = 3, /* Classic Glass-2 pixel slide/fade */
} jr_display_transition_t;

void jr_display_transition_set(jr_display_transition_t mode);
jr_display_transition_t jr_display_transition_get(void);
const char *jr_display_transition_name(jr_display_transition_t mode);

/* Glass 3.7: Live Hold-to-Allow progress (0..100) for destructive CONSENT cards. */
void jr_display_surface_hold_set(uint8_t pct);

/* Glass 3.7: 20-second Reply Gist card ("Every turn ends with something to look at"). */
typedef struct {
    uint8_t  kind;         /* 1=number, 2=event, 3=timer, 4=note, 5=weather, 6=briefing, 7=answer */
    char     eyebrow[24];
    char     hero[44];
    char     detail[44];
    char     detail2[44];
    char     footer[24];
    uint32_t ttl_ms;       /* 0 -> default 20000 ms */
} jr_display_gist_t;

void jr_display_gist_show(const jr_display_gist_t *gist);
void jr_display_gist_dismiss(void);
bool jr_display_gist_active(void);

/* Nano Reef. One serialized publisher and one render task. */
typedef struct {
    uint8_t  species;      /* 0=clown, 1=tang, 2=tetra, 3=koi, 4=mandarin, 5=jelly, 6=manta, 7=seahorse */
    uint8_t  stage;        /* 0=fry, 1=juvenile, 2=adult, 3=elder */
    uint8_t  hunger;       /* 0..100 */
    uint16_t seed;
} jr_display_aq_fish_t;

typedef struct {
    bool     active;
    uint8_t  biome;        /* 0=reef, 1=abyss, 2=koi */
    uint8_t  coral_level;  /* 1..5 */
    uint8_t  algae;        /* 0..100 */
    uint8_t  hour;         /* 0..23 circadian lighting */
    uint8_t  fish_count;   /* 0..8 */
    jr_display_aq_fish_t fish[8];
} jr_display_aq_state_t;

void jr_display_aquarium_set(const jr_display_aq_state_t *st);
bool jr_display_aquarium_active(void);
/* The renderer has reached the tank and no modal has since taken focus. */
bool jr_display_aquarium_visible(void);
void jr_display_aquarium_tap(uint16_t x, uint16_t y);
void jr_display_aquarium_shake(void);

#ifdef __cplusplus
}
#endif

#endif /* JR_DISPLAY_JR_DISPLAY_H */
