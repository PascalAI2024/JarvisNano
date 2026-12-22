# Glass preview: the real compositor, animated, on the desk

**What it is** — `components/jr_display/tests/probe/glass_preview.c` is a host probe that plays a script against the production compositor (`jr_display.c`, `#include`d over the same stubs the frame tests use) and writes every composed frame. `scripts/glass-preview.py` builds it in the `jarvisnano-hosttests` Docker image and assembles the frames into an animation.

**How we use it here** — To watch screen entries, the control shade, watch style changes and the face move before a flash, instead of judging motion from single captured frames. Transitions come from the production state machine (`nav_step`, `sp_fade_tick`, `overlay_fade_tick`) reacting to a stub clock advanced one frame interval at a time. No frame is interpolated by the tool.

---

## Run it

```bash
python scripts/glass-preview.py --script ring --out /tmp/ring.gif --contact-sheet 3
python scripts/glass-preview.py --script shade --slow 4 --scale 2
python scripts/glass-preview.py --script watch --check      # runs twice, requires identical frame hashes
python scripts/glass-preview.py --script interactions --fps 24 --check  # shade, feeding and all three habitats
python scripts/glass-preview.py --script presence --fps 24 --check --contact-sheet 24 --out /tmp/presence.gif
```

Options: `--script NAME|PATH`, `--out PATH`, `--scale 1|2`, `--slow N` (play at 1/N speed), `--knob WORD` (the perf knob word; 0 is the shipped path, see below), `--fps 2..24` (render cadence, see below), `--format apng|gif|webp` (which file is reported as main), `--contact-sheet [K]` (every K-th frame, labelled with time and the script step that fired), `--check`, `--work DIR`. Needs Docker, Python 3 with Pillow and numpy.

Outputs beside `--out`: `.gif` (always; 256 colours, so the glows band, and GIF stores 10 ms units so durations carry the rounding to keep the clip length exact), `.png` (APNG, 24-bit, the default main file because it does not band), `.webp` (lossless, when Pillow has WebP), `_sheet.png`.

Cadence: `JR_DISPLAY_RENDER_FPS` is 24 (`jr_display.c:60`, the measured panel ceiling). `main/app.h:85-88` lowers it by mood: AWAKE 24, AMBIENT 12, WHISPER 6, DREAM 3. The default is 24; `--fps 12` previews the ambient cadence.

### The panel dip: `--knob 1`

`--knob 1` sets `JR_KNOB_PANEL_DIP` (`perf_knob.h`). The probe then pumps the brightness chain as `panel_flush` does, once at the start of a frame and once before each of the other 38 strips, calls `dip_frame_done()` after the last strip, and dims the frame it writes by the light the glass had over that scan, the mean of `f(dip)` (dip squared over 256) at those 39 pumps. The report gains a table of every brightness write made inside a recorded frame (frame, ms, dip, the 0x51 value sent, with the mood at 100) and a line for each dark hold with the `dip_hold_ms` it reported. The frame hashes printed by the probe are those of the undimmed framebuffer, so they compare directly with knob 0; the dimming exists only in the written animation. Knob 0 pumps nothing and the animation is byte for byte what it was.

```bash
python scripts/glass-preview.py --script slide --knob 1 --out /tmp/slide.gif --contact-sheet 1
```

What the dimming does not model: the CO5300's own response to a 0x51 write, in particular what it does with a write in the middle of a scan, and what 0x51 = 0 looks like on the panel (black, or a faint glow). The probe treats the glass as lit by the average of the writes inside a frame.

## Script format

One step per line; `#` starts a comment. Scripts live in `components/jr_display/tests/probe/preview/NAME.script`.

| Step | Meaning |
|------|---------|
| `scene NAME` | First line. A state from `frame_scenes.inc` (`home`, `watch-diver`, `status-74`, ...; `probe frame list` prints them). Settles 1.5 s unrecorded. |
| `wait MS` | Play MS of clock, frames recorded. |
| `swipe up\|down\|left\|right` | A centre-glass swipe, routed as `main.c` does (see below). |
| `tap X Y` | Trigger the production tap ripple, then hit-test the glass. The privacy button toggles mute, Nano Reef opens the tank, and taps inside the tank drop food. The probe prints the action id. |
| `set glass auto`, `set glass classic` | Select the automatic Glass 3 or classic compositor. |
| `set holo on\|off` | Use `set glass auto` and `set holo on` for the selected character on Home. [Talk](../TOUR.md#talk-mode) works with either `holo` setting. |
| `set character NAME`, `set preview NAME` | Select a character for this run or open the picker without applying a change. Use `cyber` (default), `vintage`, `clay`, `nova`, `ruby`, `vega` or `iris`. |
| `set apps 0` through `set apps 3`, `set apps off` | Open a launcher page, scroll to a different one or close Apps. |
| `set security STATE` | Publish a synthetic [Security Demo](security-demo.md) state from `security-demo.script`; `off` clears it. Neither radio starts. |
| `set expression NAME [CAPTION]`, `set expression off` | Show an expression with an optional caption, or dismiss it. Use a bare mood for Cyber (`set expression proud All green!`) or a [style prefix](../CODEX.md#send-an-expression-or-a-picture) for the other six styles (`set expression iris.wink Nice one`). |
| `tilt X Y`, `tilt orbit MS MG` | Supply simulated in-plane gravity in milli-g, or make one circular movement over MS milliseconds, then return to neutral. |
| `set face idle\|listening\|thinking\|speaking\|muted\|error` | Present the requested face and clear any synthetic voice input. Use `set mute on` as well as `set face muted` to model deliberate privacy. |
| `set talk listening\|thinking\|speaking\|ready [KEY]`, `set talk off` | Show the selected character over the current app. Listening and Speaking supply simulated audio. An optional reaction lasts five seconds. Turn Talk off to return to the app and clear the reaction. |
| `set voice PEAK` | In unmuted listening or speaking, replay a repeating synthetic phrase with peak amplitude 1–255 and 16 spectrum bands. `set voice 0` stops the signal while keeping the current face. |
| `set ota preflight`, `set ota receiving PCT`, `set ota verifying`, `set ota rebooting`, `set ota probation`, `set ota valid` | Publish a simulated update stage. Receiving requires a whole percentage from 0 to 100. Each stage holds until the next command. |
| `set ota blocked`, `set ota failed [PCT]`, `set ota rollback`, `set ota idle` | Exercise refusal, failure at an optional percentage, rollback or a return to idle. |
| `set reef 0`, `set reef 1`, `set reef 2` | Load a sample tank in Tropical Reef, Deep Abyss or Zen Koi Pond. |
| `set reef shake`, `set reef off` | Stir bubbles or close the tank. |
| `open shade`, `close shade` | The BOOT-button door into the shade, and the way out (`shell_dismiss`). |
| `home` | Double tap: `nav_home`. |
| `set battery N`, `set charging on\|off`, `set mute on\|off`, `set agent N`, `set caption TEXT` | State changes at the current frame. |

Steps other than `wait` take no time. Extending is adding lines; a new verb is one `else if` in `main()` of the probe.

### Previewing a character

**[2026-12-12] Picker and saved choice**

Save this as `portrait.script`. The [probe](../../components/jr_display/tests/probe/glass_preview.c#L787-L795) previews Clay, then returns to Iris for Home and Talk. The selection lasts only for this run.

```text
scene home
set glass auto
set holo on
set mute off
set character iris
set preview clay
wait 1000
set apps off
set face listening
wait 1000
set talk listening
wait 1000
set talk speaking iris.wink
wait 1000
set talk off
wait 1000
```

```bash
python scripts/glass-preview.py --script portrait.script --fps 16 --check --contact-sheet 16 --out portrait.gif
```

The [probe passes reaction keys directly](../../components/jr_display/tests/probe/glass_preview.c#L588-L612). Use `iris.wink` for Iris or `wink` for Cyber. On the device, [`show_expression`](display-emote-gfx.md#home-and-talk) uses the saved character when you omit `style`.

### Replaying a conversation

Run `python scripts/glass-preview.py --script talk --fps 24 --out talk.gif` to see Cyber wake up, take over Reef, wink during a reply and return to the same tank. The [script](../../components/jr_display/tests/probe/preview/talk.script) advances phases manually and shortens the waits for a quick preview.

`presence.script` runs for 309 frames at 24 fps (12.875 seconds). Follow the touch at (345, 185), a short question, a thinking pause, silent playback pre-roll, two spoken phrases and the gold muted face. To inspect anticipation, lengthen the `wait` between `set face speaking` and `set voice 236`. To check how the display handles a pause inside a reply, insert `set voice 0`, a wait, then another `set voice` without changing the face.

The probe supplies synthetic amplitude and bands through the same display APIs used by the voice task. It runs offline with no microphone, speaker or model connection. The motion comes from the production compositor. Playback timing and the sensor trajectory are fixtures. The `set face` and `set voice` commands alone do not run the [Talk state machine](display-emote-gfx.md#home-and-talk).

### Browsing the launcher

Run `python scripts/glass-preview.py --script apps --fps 16 --check --gif-only --out apps.gif`.
The loop opens Apps on a muted Home, moves through four pages in both directions and opens Weather. The script drives page changes directly. The [input harness](../../main/tests/test_shell_input.py) separately tests taps, swipes and accelerometer samples. Use `--script waveform` to inspect the speech animation across a pause.

### Rendering the expressions

Run the first command to reproduce the [animated contact sheet](../../images/showcase/reactions.gif). The second plays all 112 reactions in sequence at full resolution.

```bash
python scripts/glass-preview.py --reactions --check --out /tmp/reactions.gif
python scripts/glass-preview.py --script reactions --fps 16 --gif-only --out /tmp/reactions-full.gif
```

[`reactions.script`](../../components/jr_display/tests/probe/preview/reactions.script) records three seconds per gesture. At 16 fps the full sequence runs for 5 minutes 36 seconds and produces 5,376 frames. The raw RGB frames take 3.5 GB per run. Allow 8 GB of temporary space for `--check`, which renders twice to compare frame hashes.

The 736 × 736 gallery groups sixteen moods on each page and staggers their blinks. Cyber, Vintage, Clay, Nova, Ruby, Vega and Iris play for three seconds each, giving a 21-second loop.

Gemini supplied the eight key pose durations for each of the original eight moods in `animation_timings.json`. The additional eight moods have their own hand-tuned timings. The firmware keeps them in 10 ms units in [`ex_act()`](../../components/jr_display/src/expression_gfx.inc). The [Cyber](../../components/jr_display/src/expression_cyber.inc), [Vintage](../../components/jr_display/src/expression_vintage.inc), [Clay](../../components/jr_display/src/expression_clay.inc), [portrait](../../components/jr_display/src/expression_crew.inc) and [Iris](../../components/jr_display/src/expression_iris.inc) renderers draw each pose into RGB565 strips using elapsed time. Neither the probe nor the board needs an image pack, timing file or model connection.

### Checking update screens

`update.script` shows six one-second stages while a muted Home, agent rim, caption and progress card are active underneath. It sends display facts through `jr_display_ota_set`. It never uploads an image, writes flash or reboots a device. These six seconds are a layout test. Real transfer and boot times vary.

```bash
python scripts/glass-preview.py --script update --fps 24 --check --contact-sheet 24 --sheet-cols 3 \
  --work /tmp/glass-update --out /tmp/update.gif
# Optional full-resolution stills, half a second into each stage.
ffmpeg -v error -y -f rawvideo -pix_fmt rgb24 -s 466x466 -r 24 -i /tmp/glass-update/update.rgb \
  -vf "select='eq(mod(n,24),12)'" -fps_mode passthrough /tmp/update-%02d.png
```

`update_sheet.png` samples the first frame of each stage. The six individual PNGs sample frames 12, 36, 60, 84, 108 and 132. Check preflight, 23%, 74%, verification, reboot and probation in order. To check that the background survives, append `set ota valid` and `wait 1000` to a copy. To test a failure, replace the verification step with `set ota failed 74` and finish there. The simulated active slot starts at 0 and changes to 1 for probation and validation.

## What is real and what is a stand-in

The probe follows the production `panel_flush` order. Exclusive foregrounds own a complete strip. Otherwise a rest face or the dial, HUD and shell compose the strip. Navigation, easing, captions, watch hands and the orbit rail use production code.

Stand-ins, printed at the end of every run:

- **Baked fallback faces.** `scripts/glass-preview.py` reads the idle, listening, thinking, speaking and muted contact sheets under `firmware/mascot/reactive/preview/`. Their frame counts and layout follow `STATE_FRAMES` and `write_preview` in `firmware/mascot/gen_reactive_face.py`. The probe supplies these RGB565 frames to the graphics stubs. Production `apply_face` and `program_segment` select the voice segment and decay hold. The stub starts the selected segment immediately and advances it at the requested rate. Idle loops at 24 fps and supplies the fallback for missing sheets and the error face. There is no EAF decoding on the host.
- **Baked dials.** For DIVER, DRESS, PILOT, FUTURE, SKELETON and CELESTIAL, the host composites `dial_*_preview.png` on black, converts it to RGB565 and blits it through `apply_dial`. Hands, caption plate, bloom and date use production code. The probe has no EAF decoder. Its six preview slots omit the ORRERY and REACTOR backgrounds used on the device. JARVIS and MINIMAL draw entirely in code.
- **Face and dial binding is instant.** On the device a face change is an engine rebind with its own latency. The preview switches the background in the frame the nav word changes. A pop that appears exactly where a background changes may be this, so check the layer that moved before calling it firmware.
- **Input is replayed, not routed.** `main.c` does not link on the host. The verbs call the same `jr_display_nav_*`, `jr_display_watch_style_step`, `jr_display_bloom` (not on a style change any more) and `jr_display_caption_set` / `jr_display_caption_label` functions in the order of the swipe handler (`main.c:3541-3700`, `shell_vertical_navigation`, `shell_dismiss`). Not modelled: edge swipes (volume/brightness), left/right on the shade (volume), the 10 s watch peek, cues and sounds, the mood ladder and rest/dream compositing, the room-light IMU input.
- **The clock** shows 10:08 plus the stub clock's seconds, switched on only while the nav space is WATCH, as `main.c:2793` does.

## What to look for in the motion studies

[DeskMate](https://www.reddit.com/r/esp32/comments/1vwww26/deskmate_esp32s3_desktop_companion_with_oled/)
and [Mochi](https://github.com/Contraill/mochi) explore how handling a small
device can give it character. Try the tap and tilt cues in the
[presence sequence](../../components/jr_display/tests/probe/preview/presence.script).
The core leans, then settles. The muted state keeps its amber colour even
if the script supplies audio.

An [ESP32-S3 build that synchronises speech and expression](https://www.reddit.com/r/esp32/comments/1uwfz7w/how_i_synchronized_audio_oled_expressions_leds/)
suggested a useful test. Watch the pause between listening and answering.
The cut-in prompt should follow playback. A network response alone cannot
tell you when sound reaches the speaker.

The [update sequence](../../components/jr_display/tests/probe/preview/update.script)
deliberately puts a card and caption behind a firmware transfer. Every
pixel must match a run with those two inputs removed. The strip compositor
checks this independently in the shell suite, including an update that
changes state in the middle of a scan.

## Findings & gotchas

**[2026-11-10] Motion scripts and the per-frame cost build**
Three scripts cover the transition grammar: `watch-enter` (home to WATCH and back, a baked dial to home and on to WEATHER), `slide` (a ring-screen slide each way and the wrap home) and `style` (dial to dial, a baked dial to MINIMAL, MINIMAL to a baked dial, the wrap). Read them as contact sheets: `--contact-sheet 1` over the frames after a step, 24 fps. In the preview the presenter binds the dial the compositor asked for on its previous frame (`watch_dial_face()`), so the cover that hides a late rebind is exercised, but the device's real decode latency is not.

`glass_preview.c` also builds with `-DPV_COST` for callgrind: every recorded frame is zeroed before it and dumped after it (`CALLGRIND_DUMP_STATS_AT`), so the worst frame of a transition is a number. By hand, in the `jarvisnano-fc` image: `cc -O2 -g -fno-tree-vectorize -fno-tree-slp-vectorize -fno-unroll-loops -DPV_COST` over the `glass_preview` sources listed in `tests/CMakeLists.txt`, then `valgrind --tool=callgrind --callgrind-out-file=DIR/cg.out --dump-instr=no ./gp SCRIPT out=... bg=... fps=24`; the `summary:` line of each `cg.out.N` is that frame's instructions. The count includes the preview's own dial blit (a memcpy), so compare a build with the same preview against another, not against the frame-identity probe.

**[2026-11-10] Instructions per frame for the dip**
`settled.script` (a home face for one second) is the steady-state frame the transition scripts are read against. Per-frame callgrind of `slide`, `watch-enter`, `style` and `settled` at knob 0 and knob 1 is in `frame-cost.md` ("The panel dip, 2026-11-10"). The two knobs do not line up frame for frame, because the dip holds the old screen for a different number of frames, so read the worst frame and the sum over the heavy frames, not a frame-by-frame difference.

**[2026-11-10] The tool cannot see the panel**
A framebuffer is not the glass: the CO5300 AMOLED black, gamma and the QSPI tearing are not here, and frame times are the stub clock's, not the device's. A preview that looks smooth says the eases are right, not that the device holds 24 fps (`frame-cost.md`).

**[2026-11-10] Determinism**
The same script twice gives byte-identical frames (`--check` compares an FNV hash per frame). It is not in `host-tests.sh`: the check needs a Docker build of one more target plus two runs, about ten seconds.

---

## Primary sources

| Source | Notes |
|--------|-------|
| `components/jr_display/tests/probe/glass_preview.c` | The player. |
| `components/jr_display/tests/frame_scenes.inc` | `fc_setup`, the scenes, `fc_hash`. |
| `components/jr_display/src/jr_display.c:1252` | `overlay_fade_tick`, which advances every ease once a frame. |
| `main/main.c:3541` | The swipe handler the verbs mirror. |

---

## Open questions

- Decoding the dial and face EAFs on the host would replace both stand-ins with the exact device pixels.
- Whether the face rebind on the device hides the one-frame cut to black that the preview shows when entering WATCH.

---

## See also

- [Frame cost](./frame-cost.md) — the probe and the scenes this builds on.
