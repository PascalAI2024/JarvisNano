# Display: `esp_emote_gfx` Engine

**What it is** — `espressif2022/esp_emote_gfx` is a lightweight emotion-driven graphics engine for embedded systems. It provides a widget set for animated and static baked images on the CO5300 AMOLED panel. Version is managed via the IDF component manager.

**How we use it here** — `esp_emote_gfx` drives the JarvisRobot emote face: idle animations, voice-state transitions (listening / thinking / speaking), and the reactive waveform display. Assets are pre-baked AAF/EAF frames stored in the `emote` flash partition at `0x820000`.

---

## Findings & gotchas

### 2026-12-12 · Continuous rotation

Roll the case with the screen facing you. The paired [mirror](../INPUT_MAP.md)
stays upright. Each contact keeps the angle it started with.

| Path | Work per refresh | Extra PSRAM |
| --- | --- | ---: |
| 0° or 180° | Native or reverse in place | 0 B |
| 90° or 270° | Transpose a strip and its panel window | 11,184 B scratch |
| Between axes | Gather logical rows, then sample the visible circle into the two existing DMA strips | 434,312 B frame |

The strip scratch stays available once allocated. The frame can coexist with it
across axis crossings. Upright Reef keeps its latest clean frame in that same
allocation so a turn can start without a second tank render. Once the case is
on an axis and Reef no longer needs the frame, the renderer releases it on
the first refresh after 1.5 seconds of stability. Allocation leaves at least
2,800 KiB of PSRAM free. A failed allocation holds the displayed angle.

- [Mount](../../main/main.c#L44) follows the [1.75C schematic, sheet 2](https://files.waveshare.com/wiki/ESP32-S3-Touch-AMOLED-1.75C/ESP32-S3-Touch-AMOLED-1.75C-schematic.pdf#page=2).
  With USB at the bottom, sensor +X points up and +Y points left.
  The display transform maps them to screen right and down once.
- [Motion](../../components/jr_display/src/upright.h#L35) uses the
  [existing accelerometer samples](../../components/jr_imu/src/jr_imu.c#L156).
  Tracking starts at 0.45 g across the screen and holds down to 0.35 g.
  Gravity gives no heading on a flat table. The gyroscope stays off.
- [Scanout](../../components/jr_display/src/jr_display.c#L13410) samples
  the angle once per frame, late during an ongoing turn. While moving,
  Reef can reuse a clean tank for up to 145 ms after composition.
  The [reuse check](../../components/jr_display/src/jr_display.c#L13339)
  skips the engine's 39 source strips. A new tap or overlay forces a redraw.
  [Touch](../../components/jr_hal/src/input_touch.c#L156) applies the inverse.
- [Power](../../main/main.c#L3453) requests the live CPU and sensor rates
  during a turn and for 300 ms after the renderer settles. This covers a
  smooth roll that does not trigger the shake or movement detectors.
- [DMA completion](../../scripts/patch-v5-managed.py) rechecks the pending
  transfer count after a missed wake. A timeout alone never frees a buffer.
- [Decoder tests](../../scripts/test_gfx_stage.py) inject failed allocations
  and parser errors. The previous animation stays available and the renderer
  waits 500 ms before retrying a failed clip change during speech.
- **Bench check** — Send a paired POST to `/api/display/test?pattern=rotation`
  with the control header. Compare `display.rotation_deg`, `render_frames`
  and `flush_errors` in `/api/cockpit` over six seconds. This exercises
  scanout. Verify physical tracking separately with a slow turn past 45°,
  then reverse direction across 0° and swipe down from the visible top.

![Home and Reef renderer measurements](../evidence/rotation-preview-2026-12-12.svg)

One run per scene on a muted 1.75C with USB power. Rates use the change in
`render_frames` between the first and last Wi-Fi samples from 0.35 s to 6 s.
Both previews returned to zero with no transfer errors. On Reef, three of
87 frame intervals across the preview and settling period reached 200 ms.
A separate run with fewer status requests measured 13.2 fps over 5.14 s
in motion with no such gap. Test a hand roll separately to check the mount.

**[2026-09-02] The engine renders every period whether or not a pixel changed — the target fps is the idle cost**

`gfx_render_loop_task` calls `gfx_render_handler` whenever `1000/fps` ms have
elapsed; there is no dirty check. Measured on the 1.75C: 63 % of core 0 for
nine minutes of a dark, muted DREAM face. The fps is fixed at
`gfx_emote_init` upstream, so `scripts/patch-v5-managed.py` adds a five-line
`gfx_emote_set_fps()` (one u32 store the loop reads each pass) and
`jr_display_set_render_fps(2..24)` publishes it from any task; unchanged
values never reach the engine. The rest ladder owns it (`main/main.c`, mood
tick: 24/12/6/3 per rung; the input loop restores 24 on the first event).

**[2026-09-02] The faces do not ride with the app image — and a missing clip must not retry**

`/api/ota/upload` writes an app slot only. The first boot of the firmware
that named `rwave_muted.eaf` found no such file on the art partition and
logged `apply failed (retry in 500 ms)` at 2 Hz with no face shown. Now
`apply_face` records the face in `missing_faces` on `ESP_ERR_NOT_FOUND`,
logs once, and binds `face_fallback()` (rest and muted → idle, linking →
thinking; the original five are their own fallback) — `shown_face` keeps the
bound clip apart from the requested face. `POST /api/ota/assets`
(`jarvisctl art`) erases and rewrites the whole `emote_assets` partition
from `build/emote_assets.bin` and reboots to remount; it answers `409` in
app probation because that reboot would roll the app back. A full write is
about 150 s.

**[2026-08-14] Panel commands may ONLY be issued from the render task — brightness included**

The CO5300 frame flush and every other panel command (`set_brightness`, and any
future `esp_lcd_panel_*` call) are transactions on the **same QSPI device**. v5
deliberately has no display arbiter — `ARCHITECTURE.md` "Display Ownership" —
so nothing catches a second writer. Issuing a panel command from another task
races the flush and breaks the SPI bus acquire/release pairing:

```
E bus_lock: spi_bus_lock_acquire_end(755): Cannot release a lock that hasn't been acquired.
assert failed: spi_device_release_bus spi_master.c:1413 (ret == ESP_OK)
```

Proven on hardware 2026-08-14: a mood-driven brightness ramp called
`jr_display_set_brightness()` from the **voice task**, and the crash landed
inside `panel_co5300_draw_bitmap` on the render task, mid-flush.

**The pattern to follow** (see `jr_display.c`, `brightness_pump`): a public
setter must only publish an atomic *target*; the value is applied from
`panel_flush`, which runs on the gfx render task with the previous DMA already
completed and the bus idle. Two properties come free and both matter — the
caller may be any task at any rate, and the pump short-circuits unchanged
values. Without that short-circuit an unconditional per-tick write produced
**889 identical panel writes in 100 s (8.9/s)**, which both drowned the serial
console and multiplied the race window ~9× per second.

Note this rule is broader than the older `emote_lock` guidance in
`ARCHIVE/ANIMATION_OPTIMIZATION.md` §4.3: that mutex serializes `gfx_*` calls
and does **not** protect the QSPI bus from a raw `esp_lcd_*` command.

Evidence: `docs/evidence/20260814-mood-rtc-flash-report.md` (decoded backtrace,
before/after write counts).

**[2026-05-21] There is NO `gfx_canvas` widget — runtime CPU-drawn buffers do not work**

`esp_emote_gfx`'s `include/widget/` contains: `gfx_anim.h`, `gfx_img.h`, `gfx_label.h`, `gfx_button.h`, `gfx_qrcode.h`, `gfx_motion.h`, `gfx_motion_scene.h`, `gfx_mesh_img.h`. There is **no `gfx_canvas`**.

This was proven on hardware: feeding a runtime CPU-drawn RGB565A8 buffer to `gfx_img_set_src` renders as a skewed spiral / white garbage at all sizes, including a 64×64 solid-color test square (confirmed with `WAVEFORM_DIAG=1`). The cause is NOT PSRAM cache coherency — `gfx_blend.c::gfx_sw_blend_img_draw` is a CPU software blend, so cache is not involved. Every other lever (color-swap, stride, DSC flags) was also ruled out.

Root cause: `gfx_img.c` uses `src_stride = header.w` (never reads `header.stride`); `gfx_color_t` is exactly 2 bytes (`union{uint16_t full}`); the blend math is self-consistent for 466 px. No existing reference project (xiaozhi, EchoEar, any other) drives `gfx_img_set_src` with a runtime CPU buffer. All references use flash-baked images exclusively.

**Consequence: the runtime CPU-drawn waveform path is dead.** `WAVEFORM_ENABLED` is currently `0` in `waveform.c`. The fallback baked emote face shows instead.

Source: `managed_components/espressif2022__esp_emote_gfx/` (engine internals); memory file `project_waveform_solo_state.md`.

**[2026-05-21] Sanctioned reactive-face paths (no canvas)**

Two supported paths for a reactive face without runtime CPU drawing:

1. **AAF animation player (`gfx_anim`)** — Flash-baked `.aaf` asset sequences. Call `anim_player_set_segment(handle, start, end, fps, repeat)` to select and play a segment. Drive `fps` or `start/end` from audio RMS to create reactivity. Template: xiaozhi `main/boards/esp-hi/emoji_display.cc`.

2. **`gfx_motion` / `gfx_motion_scene`** — Affine transform (scale/rotate/translate) of a baked image at runtime. A single baked ring or bar image driven by `amp_cb` via `gfx_motion` is the cleanest reactive-waveform path and avoids the dead CPU-buffer route entirely.

No public project drives a face from live audio amplitude — the amplitude→display mapping is original work.

**[2026-05-21] AAF packer is NOT in `esp_emote_gfx`**

`esp_emote_gfx/scripts/image_converter.py` only converts a single PNG to RGB565/RGB565A8. It does NOT produce `.aaf` multi-frame animation files.

The real AAF packer is the `esp_mmap_assets` component in `espressif/esp-iot-solution` (`py_tool/spiffs_assets_gen.py`). See [asset-pipeline.md](./asset-pipeline.md).

**[2026-05-21] `image_converter.py` usage**

```bash
python3 image_converter.py img.png              # RGB565A8 (alpha), C array
python3 image_converter.py img.png --format rgb565 # smaller, no alpha
python3 image_converter.py img.png --bin         # raw binary vs C array
python3 image_converter.py img.png --swap16      # byte-swap for QSPI panels (likely needed for CO5300)
python3 image_converter.py img.png --output DIR  # output directory
```

Use for static baked sprites. Pair with `esp_mmap_assets` for animated `.aaf` sequences.

Source: `esp_emote_gfx/scripts/` (local managed component copy).

**[2026-05-21] Widget API summary**

| Widget | Header | Use |
|--------|--------|-----|
| `gfx_anim` | `include/widget/gfx_anim.h` | AAF animation player — the reactive-face workhorse |
| `gfx_img` | `include/widget/gfx_img.h` | Static baked image (flash-baked only) |
| `gfx_label` | `include/widget/gfx_label.h` | Text |
| `gfx_motion` | `include/widget/gfx_motion.h` | Affine transform/tween of a baked object |
| `gfx_motion_scene` | `include/widget/gfx_motion_scene.h` | Scene-level motion composition |
| `gfx_button` | `include/widget/gfx_button.h` | Touch button |
| `gfx_qrcode` | `include/widget/gfx_qrcode.h` | QR code display |
| `gfx_mesh_img` | `include/widget/gfx_mesh_img.h` | Mesh-distorted image |

---

## Primary sources

| Source | Notes |
|--------|-------|
| [`espressif2022/esp_emote_gfx`](https://github.com/espressif2022/esp_emote_gfx) | Engine source. Widget APIs in `include/widget/`. |
| [`managed_components/espressif2022__esp_emote_gfx/`](../../managed_components/espressif2022__esp_emote_gfx/) | Local managed component. Check `gfx_img.c` and `gfx_blend.c` for blend internals. |
| [`xiaozhi-esp32 emoji_display.cc`](https://github.com/78/xiaozhi-esp32/blob/main/main/boards/esp-hi/emoji_display.cc) | Template for state→animation mapping and `anim_player_set_segment` usage. |
| [`xiaozhi-esp32 assets.cc`](https://github.com/78/xiaozhi-esp32/blob/main/main/assets.cc) | AAF asset mounting from a flash partition labelled `"assets"`. |
| [`esp-brookesia`](https://github.com/espressif/esp-brookesia) | Checked and ruled out — no `gfx_canvas`, no `anim_player` symbols. Skip for the runtime-buffer question. |

---

## Animation Performance: Known Issues & Fixes (2026-05-23)

> Full analysis: **[docs/ARCHIVE/ANIMATION_OPTIMIZATION.md](../ARCHIVE/ANIMATION_OPTIMIZATION.md)**

### 🔴 Root causes of choppy/noisy animation (in priority order)

**1. Compiler is in DEBUG mode (`-O0`) — single biggest issue**
- Config: `CONFIG_COMPILER_OPTIMIZATION_DEBUG=y` in `sdkconfig`
- Impact: 3–5× slower pixel math, EAF decode, and lerp calculations
- Fix: `idf.py menuconfig` → Compiler options → Optimization Level → **Performance (-O2)**

**2. GFX engine FPS capped at 10** (not 20/24 as intended)
- Source: `esp-claw/components/common/emote/emote.c` line 155: `.fps = 10`
- The `gfx_render_loop_task` (gfx_core.c:185–210) only renders 10× per second regardless
  of what `gfx_anim_set_segment(…, fps, …)` requests
- Fix: change to `.fps = 30` in `emote_get_default_config()`

**3. Partial render buffer too small (1.6% of screen = 29 flush strips per frame)**
- Source: `emote.c` line 158: `.buf_pixels = (size_t)s_lcd_width * 16` = 7,456 pixels
- At 30 FPS this would require 870 SPI transactions/second
- Fix: change to `.buf_pixels = (size_t)s_lcd_width * (s_lcd_height / 4)` ≈ quarter-screen strips

### ✅ What IS correctly configured
- Double buffering ON: `.double_buffer = true`
- DMA enabled: `.buff_dma = true`
- CPU at 240 MHz, PSRAM Octal at 80 MHz
- GDMA handlers in IRAM (`CONFIG_GDMA_CTRL_FUNC_IN_IRAM=y`)
- PSRAM is DMA-capable (`CONFIG_SOC_PSRAM_DMA_CAPABLE=y`)

### [2026-06-10] Status update: fixes 1–2 applied; fix 3 had regressed, now resolved via PSRAM buffers

- Fix 1 ✅ — `CONFIG_COMPILER_OPTIMIZATION_PERF=y` (-O2) is live in `application/edge_agent/sdkconfig:684`.
- Fix 2 ✅ — `.fps = 30` in `emote_get_default_config()` (`esp-claw/components/common/emote/emote.c`).
- Fix 3 ❌→✅ — the strip buffer had shrunk further (16 → 48 → **12 rows**) instead of growing. Cause: buffers were allocated with `MALLOC_CAP_DMA` only → **internal SRAM**, which was being fought over by SD-card DMA (see esp-claw commits `d6429e3`, `12af66b`). Only ~5.4% of a frame per strip ⇒ ~39 SPI flushes/frame ⇒ visible tearing/banding at 30 fps.
  - Resolution: set `.buff_spiram = true` alongside `.buff_dma = true` (`gfx_disp.c` allows the combo when `SOC_PSRAM_DMA_CAPABLE`, true on ESP32-S3) and raise `EMOTE_FLUSH_STRIP_ROWS` to `s_lcd_height / 4` (116 rows ⇒ 4 flushes/frame). Buffers (2 × ~108 KB) move to PSRAM, freeing ~22 KB internal SRAM for SD DMA.
  - This mirrors Waveshare's own `05_LVGL_WITH_RAM` ESP-IDF demo for this exact board: dual buffering + DMA from PSRAM is how they reach their advertised 200–300 fps LVGL benchmark (wiki: ESP32-S3-Touch-AMOLED-1.75, demo table).
  - Source: `managed_components/espressif2022__esp_emote_gfx/src/core/gfx_disp.c:57–67` (cap flag logic), `esp_emote_expression/include/expression_emote/emote_init.h` (`buff_spiram` flag).

### [2026-06-10] Smoothness round 2: emote partition 6 MB → 6.875 MB, reactive frame counts raised

- With the render pipeline fixed (30 fps engine, -O2, PSRAM quarter-strips), the remaining
  smoothness lever is baked frame count. Raised `STATE_FRAMES` in
  `firmware/mascot/gen_reactive_face.py`: idle 24→**30**, listen 16→**22**, think 24→**32**,
  speak 16→**22** (rwave total 3.71 MB; loops stay seamless because renderers parameterize on
  `t = i/n`). The runtime needs no change — `reactive_face.c` reads the real frame count from
  each EAF header and the 8 amplitude buckets scale to it.
- Budget: grew the `emote` partition `0x600000` → `0x6E0000` (6.875 MB) by folding in the 896 KB
  free top gap; `storage` moved `0xA20000` → `0xB00000` (5 MB, ends exactly at `0x1000000`).
- ⚠️ The partition CSV's source of truth is `scripts/bootstrap.sh` (`apply_emote_partition_patch`,
  ~line 2186) — it REWRITES `partitions_16MB.csv` on every build, guarded by a grep for the
  current emote size. Editing the CSV alone gets silently reverted at the next build; change the
  bootstrap heredoc (and its guard grep) instead.
- Moving `storage` requires reflashing with `STORAGE=1` (FAT re-laid-out). Wi-Fi + LLM config
  live in NVS (`0x9000`) and survive; runtime `storage_base_path` is the SD card anyway.
- Per-state playback rates are authoritative in `firmware/emote/reactive_face.c`
  (`RWAVE_FPS_IDLE` 24, `RWAVE_FPS_REACTIVE`/`RWAVE_FPS_THINK` 30) — the fps fields in
  `emote.json` are documentation-only for the rwave object.

### [2026-06-10] Fluidity round 3: segment churn + listen visibility

- **Every `gfx_anim_set_segment()` resets `current_frame` to 0.** With the loop window
  re-programmed each amplitude-bucket step, ramping speech restarted the animation every
  ~160 ms — a pulse train, not motion. `reactive_face.c` now does fast-attack/slow-decay:
  the window widens immediately on louder input, but holds `RWAVE_DECAY_HOLD_MS` (600 ms)
  before shrinking, so the loop plays through speech dips instead of restarting.
- **Listen vs idle was indistinguishable in a quiet room** (mic amp ~0 → both show a dim
  breathing core). The listen ramp in `gen_reactive_face.py` now has a baked baseline floor
  (`reach = 0.12 + 0.88·t`): frame 0 shows lit intake spokes + inner ring. Floor size cost is
  real — 0.18 cost +76 KB of RLE and left 25 KB partition headroom; 0.12 leaves ~54 KB.
  Anything visual added to ramp frames multiplies across all 22 of them.

## The baked-dial cache (2026-11-10, N17, feat/glass-dials)

Problem: a style change on WATCH read the clip from flash and decoded it into one
shared 434 KB frame while holding the render lock, every time, so the glass was
dark and the render task stopped for 0.27 to 0.66 s (the asset-partition dials
0.5 to 0.66 s, the two embedded in the app 0.27 s; image 74b3ecf, see the last
section of `docs/evidence/glass-n15-2026-11-10/README.md`). The picture is the
same now; only where it is kept and when it is made changed.

What is kept. Each of the six baked dials has its own decoded frame, 466 x 466 x
2 = 434,312 bytes, in PSRAM (`s_dial_slot[]`, `jr_display.c:962`; slot order
DIVER, DRESS, PILOT, FUTURE, SKELETON, CELESTIAL, `dial_slot_of`, `:7928`). A
frame is allocated the first time its dial is wanted and kept. `valid` is set
only after the whole decode returned OK and is cleared before one starts, so a
decode that fails frees its frame and leaves nothing marked valid
(`dial_fill`, `:8073`). All six frames are 2.6 MB. `s_dial_frame` is still the
one pointer the strips read (`apply_dial`, `:1013`); it names the frame of the dial
on the glass. The readers of that pointer are `apply_dial` only; `watch_layer_ready`
and `watch_style_bound` read `s_dial_frame_face` and `s_dial_blit`, which are
now set when the frame is switched in, so the panel dip's dark hold and the pixel
fade's hold at `TR_CUT_STYLE` end as soon as a cached dial is switched in, with
no change to the dip's code.

Locking. The decode takes no render lock: it writes the dial's own frame, which is
on no one's glass, and the old dial (or the anim) keeps drawing meanwhile. What
`eaf_frame_decode` shares with the running engine is the decoder table that
`eaf_init` fills once with fixed values (`g_eaf_decoders`,
`managed_components/espressif2022__esp_emote_gfx/src/lib/eaf/gfx_eaf_dec.c:22`,
`:705`); the working buffers (`compressed_buffer`, `offsets`, the Huffman and
heatshrink state) are allocated per call. The render lock is held once per change,
in `dial_show` (`:8171`), for a stop, a hide, three stores (`s_dial_frame`,
`s_dial_frame_face`, `s_dial_blit`) and a refresh request: microseconds. The one
path that still holds it for a whole decode is the shared fallback frame below,
because that frame may be on the glass.

Budget. A frame is allocated only if free PSRAM stays above 2 MB afterwards
(`DIAL_PSRAM_FLOOR`, `dial_slot_alloc`, `:7972`). Short of that, the dial used
longest ago is freed and the allocation tried again; never the frame on the glass,
the one being decoded into, or the dial being asked for. With nothing to evict,
a demand decode falls back to today's one shared frame (`s_dial_shared`,
allocated without the floor and decoded under the render lock); if that cannot be
allocated either, `dial_show` answers false and the face stays on the anim path.
Nothing is ever allocated from internal RAM (`MALLOC_CAP_SPIRAM`). On the device
5.1 MB was free with one dial decoded: the other five frames take 2.2 MB and leave
about 2.9 MB, so all six fit above the floor. Frames are released as a set
(`dial_cache_release`, `:8013`) when the dream begins (`:7729`, after
`apply_blank`, so the blit is off) and from the 1 Hz diagnostic tick when free PSRAM
is under 1 MB (`:8650`); a release with the blit on keeps the shown frame. No path
freed the old shared frame before, so these two are new.

Warm-up. After a dial has been on the glass for 1.5 s (`DIAL_WARM_SETTLE_MS`), the
presenter decodes the dials of the next and the previous style, one per pass
(`dial_warm_tick`, `:8274`, called at `:8630`). It runs only when the face request
is settled, no slide, style change or dip is under way, no voice session
(LISTENING, THINKING, SPEAKING, LINKING), no OTA (PREFLIGHT, RECEIVING, PROBATION),
and no dream, quiet frame, blank or parked backdrop (`dial_warm_allowed`, `:8247`).
A warm-up never evicts and never uses the shared frame; a failure is remembered
until the cache is released, so it is not retried. The decode itself cannot be
cut short from outside (one blocking `eaf_frame_decode` on the presenter), so a
style change that arrives during one waits for it, at most the 0.27 to 0.66 s
the stall used to be, but with the old dial still drawing.

Observable. `GET /api/display` gains `"dial_cache":{"n","bytes","hits","misses",
"evictions","warms","decode_ms"}` (decoded frames, bytes held, style changes served
from the cache, decoded on demand, frames freed for room, warm-ups done, the last
decode in ms). The handler's buffer grew from 1408 to 1536 bytes and the byte limit
in `main/tests/test_display_http.py` from 1152 to 1408.

## Open questions

- Can `gfx_motion` / `gfx_motion_scene` transform params be updated each frame from an audio RMS value? If yes, this is the cleaner reactive path than per-state AAF segment selection.
- What is the maximum `fps` argument accepted by `anim_player_set_segment`? Is it bounded by the display refresh rate or the AAF frame count?
- Is there a way to confirm `gfx_anim` uses double-buffering / DMA such that changing `fps` mid-play does not drop a frame?

---

## See also

- [asset-pipeline.md](./asset-pipeline.md) — AAF packer, EAF encoder, `emote_assets.bin` build.
- [waveshare-amoled-175.md](./waveshare-amoled-175.md) — CO5300 panel specs (466×466, QSPI).
- [audio-es8311-es7210.md](./audio-es8311-es7210.md) — Audio RMS source for amplitude-reactive face.
- [ANIMATION_OPTIMIZATION.md](../ARCHIVE/ANIMATION_OPTIMIZATION.md) — Historical performance audit and change sequence.
