# Power modes on the 1.75C — what the chip offers, what the firmware uses

**Updated:** 2026-12-22. September measurements below are historical; the
table describes the current single-target firmware.

## What

The ESP32-S3 has four power modes. This page records which ones JarvisNano
drives, how, and what was measured on the way, so the next person does not
rediscover the two gotchas at the bottom.

| Mode | Used | How |
|---|---|---|
| Active, in gears | yes | **240 MHz** in AWAKE and during foreground work, speech, OTA or a lease; **160 MHz** for ordinary rest (e.g. AMBIENT); **80 MHz** for quiet WHISPER/DREAM or muted USB Nightstand without realtime work. `cpu_gear_set()` keeps min=max; there is no DFS within a gear. `/api/debug/gain?cpu=80`, `160` or `240` forces a gear; `cpu=0` restores auto. |
| Modem-sleep | yes | **NONE** during live voice I/O, OTA, a lease or an HTTP boost; **MAX** in DREAM or quiet battery WHISPER without recent touch or an HTTP boost; **MIN** otherwise. Provisioning keeps the radio awake. |
| Light-sleep | opt-in, off by default | Normal I²S capture holds a PM lock; pause closes ADC and DAC after playback drains and disables the amp. Tickless idle is compiled in, but automatic light sleep is admitted only in paused, idle **battery** WHISPER/DREAM at 80 MHz, with audio off, a validated image, no update or ringing timer, and five seconds without touch or HTTP. `jarvisctl tune light_sleep=1` enables the experiment until reboot; `light_sleep=0` disables it. Hardware savings and wake behavior are not yet verified. |
| Deep-sleep | yes | `enter_deep_sleep()` in `main/power.c`, normally ten minutes into DREAM on battery, subject to the sleep guards. |

**Battery saver.** Below 20 % on the cell every wait on the ladder is divided
by four (`JR_MOOD_SAVER_DIV`): AMBIENT at 5 s, WHISPER at 75 s, DREAM at
3 min 45 s, deep sleep 2 min 30 s later. It is an input to the pure ladder,
so plugging in restores the normal waits at once. The speaker's pre-roll is
adaptive too (`components/jr_audio`): starts at 900 ms, +300 after a reply
with a hole, −200 after three clean replies, bounded to 600–1500 ms.

On STATUS, the `CPU` row shows the frequency and radio state separately:
`SAVE` means either modem-sleep tier; it does not mean the chip is in
light sleep. The `CHIP` row shows the S3 die temperature. Use the paired
cockpit GET for the exact modem tier and the health GET for the cumulative
automatic light-sleep counters.

## How the deep sleep works

```mermaid
stateDiagram-v2
    [*] --> AWAKE
    AWAKE --> AMBIENT: still 20 s
    AMBIENT --> WHISPER: still 5 min
    WHISPER --> DREAM: still 15 min
    AWAKE --> DREAM: face-down
    AWAKE --> WHISPER: muted · still 5 s (the cable no longer holds it)
    DREAM --> SLEEP: 10 min more · on battery · no update · no companion · 3 min since boot
    SLEEP --> AWAKE: lift (QMI8658 INT1, GPIO21)
    SLEEP --> AWAKE: touch (CST9217 INT, GPIO11)
    SLEEP --> DREAM: 4 h timer
    AMBIENT --> AWAKE: motion / voice
    WHISPER --> AWAKE: motion / voice
    DREAM --> AWAKE: motion / tap / wake word
```

- **The rule is pure.** `jr_mood_sleep_due()` (`components/jr_core`) is true
  once the ladder has sat in DREAM for `JR_MOOD_SLEEP_MS` (10 min). The
  composition root adds the world: never on USB (USB holds the ladder AWAKE
  anyway), never while `s_ota_active`, never under an operator lease, never in
  the first `SLEEP_MIN_UPTIME_MS` (3 min) after any boot.
- **The hand-off, in order:** caption `SLEEPING - LIFT TO WAKE`; the IMU
  sampler stops; `jr_imu_arm_wake_on_motion(100)` programs the QMI8658
  Wake-on-Motion engine onto INT1 (recipe in
  [imu-interrupt-routing.md](./imu-interrupt-routing.md)); the render task
  takes the CO5300 through DISPOFF and SLPIN (`jr_display_panel_off_request`,
  applied inside `panel_flush` because that is the only place a panel command
  may be issued); then the wake sources.
- **Wake sources, each armed only if its line is quiet at that moment**, so a
  wrong polarity costs a wake source and never a boot loop: ext0 on GPIO21
  level high (IMU), ext1 on GPIO11 any-low (touch, with the RTC pull-up kept
  on through `ESP_PD_DOMAIN_RTC_PERIPH`), and a timer, always. Both GPIOs are
  RTC-capable (0–21 on the S3). The AXP2101 PWR key cannot wake the S3 from
  deep sleep on this board.
- **RTC memory carries the way back:** whether the mic was live
  (`s_rtc_was_listening`), how many sleeps, and which sources were armed. A
  lifted device boots straight to `LISTENING`; a timer wake resumes the ladder
  at DREAM so the glass stays dark and the chip sleeps again in ten minutes
  unless something happens; a device that was muted stays muted.
- **From a desk:** `GET /api/debug/sleep` → `{"wake":"lift|touch|timer|power",
  "sleeps":n,"armed":{"lift":..,"touch":..},"lift_fail":"none|arm|high"}`.
  `POST /api/debug/sleep?now=1&wake_s=45` forces a sleep with a 45-second
  timer. A wake before the timer means a line was already at its wake level;
  a timer wake means both were quiet.

## Findings

| Date | Finding | Evidence |
|---|---|---|
| 2026-09-01 | Forced sleep at 80 s uptime with a 45 s timer: HTTP gone in 10 s, back in 51 s, `wake: timer`, `armed: lift true, touch true`, IMU sampler live after the wake with fresh samples | PLAN.md N10.4 |
| 2026-09-01 | **A deep sleep during OTA probation rolls the image back.** Deep sleep is a reboot through the bootloader; an image still `PENDING_VERIFY` is treated as a failed boot. The first forced test woke on the previous firmware. Now `enter_deep_sleep()` refuses while the running image is in probation and the debug route answers `409` | `main/main.c` `image_in_probation()` |
| 2026-09-01 | **The QMI8658 on this board never sets `STATUSINT.CmdDone`** for any CTRL9 command, with either `CTRL8` handshake type, over 100 ms of polling. The command still lands (the wake line and the readback agree), so the handshake is logged and not fatal; the engine is cleared at boot with a soft reset (`0x60 = 0xB0`) instead of a command. Revision register reads `0x7C` | `components/jr_imu/src/jr_imu.c` `imu_ctrl9()` |
| 2026-09-01 | Die temperature 43 °C at rest on the cell with Wi-Fi up; the owner's "it is hot" was the enclosure over charging + AMOLED + a 240 MHz core that never scaled | STATUS `CHIP` row |
| 2026-09-02 | **Muted is a watch.** With the microphone off by the owner's hand the ladder takes `quiet` (`jr_mood_in_t`, from `s_voice_privacy_paused`): five seconds still (`JR_MOOD_QUIET_MS`) and it is WHISPER — the dim watch at brightness 22, 6 fps and the then-current 160 MHz gear — with AMBIENT skipped and USB no longer counted as busy. Motion, a touch, a live phase and face-down keep their meanings, DREAM and sleep keep their clocks, so this is not the 2026-08 mute-forces-DREAM-at-8 mistake in new clothes: a muted device that is asking stays readable. Pinned by `test_mood_quiet_rests_as_a_watch_in_five_seconds` (mutation-checked). Owner: "when in mute mode should go in low power mode with watch with low brightness" | `components/jr_core/src/mood.c`; `main/main.c` mood tick |
| 2026-09-02 | **The renderer was 63 % of core 0 over nine minutes of a dark, muted DREAM** (`gfx_render` 1,092 M of 1,744 M run-time ticks): `esp_emote_gfx` draws every `1000/fps` ms with no dirty check. `jr_display_set_render_fps()` now follows the ladder — 24 AWAKE or anything live, 12 AMBIENT, 6 WHISPER, 3 DREAM — and the input loop restores 24 on the first touch. Requires the managed patch `gfx_emote_set_fps` (`scripts/patch-v5-managed.py`) | `/api/diag/tasks` `run` counters; `docs/reference/display-emote-gfx.md` |
| 2026-09-01 | **Idle share per core, awake and muted, 240 MHz:** core 0 ≈ 43 % idle with the renderer alone ≈ 50 % of it; core 1 ≈ 96 % idle (≈ 72 % with a session open, the AFE on it). **At 160 MHz:** core 0 37 % idle, renderer 55 %, 16 fps, a spoken reply with one 12 ms hole. That test used the then-current renderer workload; it predates the current 80 MHz quiet gear. Enabling `CONFIG_PM_ENABLE` + run-time stats cost ≈ 5 KB of free internal RAM; the largest block stayed 32 KB | `/api/diag/tasks` (`run` counters, `total_runtime`), `/api/debug/gain?cpu=` |

## Open questions

- The lift wake has been proven armed and quiet, not proven by a hand: a
  device off USB, face-down ten minutes, then lifted. Expect `wake: lift`.
  If it reads `timer`, lower `SLEEP_WOM_MG`.
- The AXP2101 does not expose current. Confirm paused light-sleep residency
  and savings with the [same-image A/B procedure](../ENERGY_RESEARCH.md#paused-state-light-sleep-same-image-ab).
- Transfer suppression and the slower rest cadence do not establish the
  panel's internal scan power. Measure the render task over a known interval
  and measure energy separately.

## Sources

- `main/main.c:4714` — the mood tick's radio/CPU gears and render cadence;
  `app_main` restores intent after a deep-sleep wake.
- `main/power.c` — automatic-light-sleep fence, `cpu_gear_set()` and
  `enter_deep_sleep()`.
- `components/jr_core/include/jr_core/mood.h` — the ladder and
  `JR_MOOD_SLEEP_MS`; `host/test_mood.c` pins the rule both ways.
- `components/jr_imu/src/jr_imu.c` — `jr_imu_arm_wake_on_motion()`.
- `components/jr_net/src/jr_net.c` — `jr_net_set_ps_level()`,
  `jr_net_power_save_active()`.
- [ESP-IDF 5.5.6 power management](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32s3/api-reference/system/power_management.html)
  — tickless idle and the driver PM-lock contract.

## See also

[imu-interrupt-routing.md](./imu-interrupt-routing.md) · [board-175c.md](./board-175c.md) · `docs/GLASS_DESIGN.md` §F4
