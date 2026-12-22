# JarvisNano energy and performance study

**12 December 2026 · Waveshare ESP32-S3-Touch-AMOLED-1.75C · ESP-IDF 5.5.6**

**The CPU stayed at 80 MHz for all six idle dashboard polls.** Previously, five of six polls showed 240 MHz. Median cockpit response time rose from **132 to 204 ms**.

![Paired bars at four-second intervals. The CPU stayed at 80 MHz after the change. Median round-trip time rose by 72 ms. The board experiment below lists every reading.](../images/showcase/idle.svg)

The dashboard polled every four seconds, resetting a five-second boost that kept the CPU at full speed and disabled Wi-Fi modem sleep. [Three read-only requests](../main/request_timing.h) now leave that timer alone. A screen change still triggered the boost.

These measurements cover operating states and response times. Measuring energy use requires a meter.

## What changed

| Priority | Work shipped in this checkout | Evidence and limits |
| --- | --- | --- |
| 1 · Radio and CPU | Only cockpit, health and levels GETs skip the boost, including requests with query strings. Controls, snapshots and uploads keep it. | The [board experiment](#board-experiment) recorded minimum modem sleep on all six updated polls. |
| 2 · AMOLED | [The presenter](../components/jr_display/src/jr_display.c) skips repeat transfers when visible pixels are unchanged. FUTURE reacts to Wi-Fi bars, connection and weather changes. Still and DREAM retry failed transfers. | The [shell harness](../components/jr_display/tests/test_shell.c) went from 60 refresh requests to zero for 60 once-per-second hidden telemetry changes in one fixed wall-clock minute, both muted and unmuted. The resting dial requested three frames over two simulated minutes. These counts exclude the panel’s internal scan. |
| 3 · Browser | [Command Deck](../main/diagnostics.html) suspends hidden polling, pauses offscreen streaming and avoids a redundant 466 × 466 × 2 byte copy per animated aquarium paint. The public page loads motion only on screen. | 434,312 bytes per avoided copy, calculated. The aquarium runs in the browser. Removing a browser copy does not reclaim ESP32 RAM. |
| 4 · Android | [The companion](../android/README.md) polls on visible Cockpit and Settings screens when configured, with Bluetooth idle. Other screens use explicit actions. | At four-second intervals, one inactive screen previously cost up to 15 requests per minute. No background battery percentage is inferred. |
| 5 · Local voice | One radio per boot. The Nano frames push-to-talk audio as independent [IMA ADPCM blocks](../components/jr_dsp/include/jr_dsp/phone_audio.h). The phone handles recognition and inference. | 134 bytes per 16 ms instead of 512 bytes of 16-bit PCM. At eight seconds that is 67,000 vs 256,000 bytes before BLE overhead. A phone connection still needs adequate throughput. |

## Board experiment

The same muted board was powered from USB on the status screen. No active voice turn, capture stream or foreground task. Samples below are authenticated cockpit GETs at seconds 0, 4, 8, 12, 16 and 20. The first response can reflect the state before a poll takes effect.

| Run and firmware ELF prefix | CPU frequency in MHz | Wi-Fi power-save level | Cockpit round trip in ms |
| --- | --- | --- | --- |
| Before · `b8408276e` | 80, 240, 240, 240, 240, 240 | min, then none × 5 | 221.8, 114.8, 126.1, 137.4, 107.0, 138.9 |
| After · `c887eb5a5` | 80, 80, 80, 80, 80, 80 | min × 6 | 235.0, 204.0, 204.0, 313.0, 188.0, 172.0 |

A real screen change still selected 240 MHz and disabled modem sleep. After ten seconds of quiet, all six polls stayed at 80 MHz with minimum modem sleep enabled. A second run including health and levels also held 80 MHz and minimum modem sleep across all six samples. The home display passed the same six-sample check.

**Limits.** Wi-Fi conditions were uncontrolled. The status display reported 1 fps before and 2–3 fps after reboot. Two short runs cannot isolate the cause of the latency change or predict battery life.

**Firmware headroom.** The image occupies 3,616,960 bytes of a 4 MiB OTA slot, leaving 577,344 bytes. After validation the largest free internal block was 25,600 bytes and free PSRAM was 4,569,924 bytes. These snapshots exclude active voice workloads.

### Bluetooth handoff

The physical board acknowledged the paired switch with HTTP 202. A nearby scanner detected Nano's service UUID 3.67 seconds later. With no phone connecting, the board returned to Wi-Fi after 130.64 seconds, still muted. Its OTA state was valid and its running ELF prefix matched the uploaded image. This verifies advertising and timeout recovery. The [phone test](../android/README.md) still needs a real handset.

### Reproduce without sending commands

Use the same host and pairing credentials as [jarvisctl](CODEX.md). Close all dashboard tabs and phone clients, let the board settle, and hold brightness, screen, privacy, Wi-Fi access point and USB state constant. Run the first command on each firmware revision. The second exercises the other two endpoints between samples. The script reports selected fields only.

```sh
python scripts/check-idle.py
python scripts/check-idle.py --all
```

Run `bash scripts/host-tests.sh` to repeat the C and protocol tests. The sleep coordinator tests include requests arriving during the sleep caption, panel handoff, audio shutdown and IMU preparation. The [Bluetooth handoff](../main/phone.c) reserves time for the HTTP reply and uses the same admission lock as sleep. A 202 queues a transition. The voice task can refuse if a task becomes active.

## Paused-state light sleep: same-image A/B

`jarvisctl tune light_sleep=0` (default) or `jarvisctl tune light_sleep=1` changes
one runtime-only setting. It resets to off at boot. Keep `cpu=0` (automatic).
The opt-in requires voice paused, mic/ADC/DAC/amp off, no queued PCM, a fresh
on-battery sample, a validated image with no OTA in progress, no ringing timer,
WHISPER or DREAM at 80 MHz, and five seconds without touch or HTTP traffic.
It does not defer or disable the normal deep-sleep schedule.

1. Use the same installed image and board. Start each arm at a comparable
   state of charge, ideally 45–65% and within three percentage points of the
   paired arm. Wait until OTA validation has finished. Disconnect USB, mute
   voice, keep the unit face-up, and use the same watch face, brightness and
   Wi-Fi access point. Disable scheduled alarms and close dashboard/phone
   clients. Touch once before each arm to reset the stillness clock.
2. Set the arm with `jarvisctl tune light_sleep=0` or `light_sleep=1`. At the
   start and after **20 minutes**, read battery percent/voltage and uptime
   from the paired cockpit GET, and `light_sleep.enabled`, `entries`,
   `elapsed_ms`, and `audio_power` from the paired `/api/device/health` GET.
   Log reset reason and Wi-Fi reconnects. Do not poll in between: even a
   read-only GET restarts the five-second light-sleep quiet window. Stop
   before 25 minutes of stillness (the normal face-up deep-sleep boundary).
   Discard any run with a reboot, USB insertion, or a differing power/voice/
   screen state. Repeat at least three pairs, alternating which setting goes
   first.
3. Report each arm's battery percentage points per hour, voltage change,
   and the counter deltas, not just the setting. With the switch off, both
   light-sleep deltas must be zero. A nonzero on-arm `entries` delta and SDK
   elapsed time are evidence of automatic sleep; a zero delta means the
   workload or a driver lock prevented it. Whole-percent fuel-gauge readings
   are coarse and cannot measure current. Prefer a supply-side logger for
   energy and peak draw.
4. Separately test a tap/hold, lift, an HTTP request, USB plug and unplug, a
   timer expiry/chime, and unpause from eligible rest. Check for a missed
   gesture, delayed wake, broken glass transfer, Wi-Fi reconnect, or lost
   first audio frame. Return the setting to `0` afterward.

**Why this may work.** The paused audio power policy closes both sides of
duplex I²S once playback drains and turns the amp off. In IDF 5.5.6,
`i2s_channel_enable` acquires its PM lock and `i2s_channel_disable` releases
it; enabled capture would veto automatic sleep even when no samples are
being read. The CPU stays at the existing fixed gear when awake, with an
explicit `NO_LIGHT_SLEEP` fence on touch/HTTP and other ineligible states.
The SPI LCD and shared I²C transaction drivers hold their own PM locks. The
CST9217 uses GPIO11 low-level EXT1 wake without replacing its normal GPIO
edge interrupt; the wake callback hands the contact back to the existing
touch worker. The QMI8658 still samples motion on FreeRTOS deadlines; its
INT1 wake-on-motion setup is for **deep** sleep only. Wi-Fi keeps the
existing modem-sleep policy and IDF radio locks. Power and motion changes
are seen at the existing sampler/voice-loop cadence, not asynchronously at
the external chips. See [ESP-IDF power management](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32s3/api-reference/system/power_management.html).

**Remaining idle work.** In WHISPER/DREAM the voice loop polls as often as
once per 100 ms (20 ms when not fully idle); IMU is 20 samples/s at 21 Hz
low-power accel ODR (100 samples/s at 125 Hz awake); the PMIC polls the key
every 500 ms and the battery every 1 s. The renderer targets 6/3 fps, and
already suppresses redundant transfers for stable selected scenes; internal
panel scan is not measured. The idle feeder now waits for notification
when the codecs are reconciled instead of waking once per second. Failed
codec transitions retain their retry. Sampling and frame-rate policy are
unchanged so touch, lift, alarm and same-image comparisons stay meaningful.

No board measurements of light sleep, wake behavior, or battery savings
have been made for this change.

## Why these choices

The search covered JarvisMCP, Alexandria’s paper index, Firecrawl, arXiv, implementation guides and ESP32 community reports. The shortlist favours work that applies to the existing S3 board and can be checked without replacing its panel, wake engine or battery. Several sources are preprints. Measurements from different processors are kept separate.

* **Reduce idle work before changing clock policy.** Espressif describes the response-time cost of [Wi-Fi modem sleep](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32s3/api-guides/low-power-mode/low-power-mode-wifi.html) and the effect of [power-management locks](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32s3/api-reference/system/power_management.html). Use the project's pinned SDK for this decision. A [community ESP32 watch report](https://www.reddit.com/r/esp32/comments/1r9bsn8/finally_fixed_my_battery_life_on_esp32s33_hours_6/) suggested deeper sleep. It is anecdotal, and an asleep Nano cannot serve a live dashboard.
* **Spend display work on changes people see.** The [wearable AMOLED study](https://arxiv.org/abs/2503.08137) separates electronics, emission and optical losses. [Wear OS ambient guidance](https://developer.android.com/training/wearables/always-on) supports sparse updates at rest. Neither establishes that this panel can change its internal scan rate. Preserve live voice feedback, gestures, alarms and charging changes.
* **Count bytes as well as compute.** The November 2026 [ten-device TinyML benchmark](https://arxiv.org/abs/2611.03392) found memory traffic predictive on accelerators. The S3 belongs to the unaccelerated group, so measure elapsed time and heap headroom here. An [ESP32-S3 LPWAN study](https://arxiv.org/abs/2510.24829) compares local processing and transmission. Its LTE-M, NB-IoT and LoRaWAN energy ratios do not apply to Bluetooth.
* **Bound speech on the board.** The October 2026 [Kroko streaming ASR experiment](https://arxiv.org/abs/2610.38739) used a dual 400 MHz ESP32-P4 with 32 MB PSRAM. Even its reduced configuration occupied 19.63 MB. Keep the S3 wake word and move optional transcription to Android. [BLE loss measurements](https://pmc.ncbi.nlm.nih.gov/articles/PMC8533907/) and [Android GATT guidance](https://developer.android.com/reference/android/bluetooth/BluetoothGatt) motivate sequence checks and testing negotiated transport limits on physical phones.
* **Stop timers at the owner.** [Page visibility](https://developer.mozilla.org/en-US/docs/Web/API/Page_Visibility_API) and [intersection observation](https://developer.mozilla.org/en-US/docs/Web/API/Intersection_Observer_API) distinguish hidden tabs from offscreen panels. Android's [lifecycle coroutine guidance](https://developer.android.com/topic/libraries/architecture/coroutines) and [network access guidance](https://developer.android.com/develop/connectivity/network-ops/network-access-optimization) informed the foreground polling rules.

## Next experiments, in order

1. **Measure energy at the supply.** Use a synchronized voltage/current logger, following the [2026 HardwareX monitoring study](https://pubmed.ncbi.nlm.nih.gov/41937866/). Compare alternating old/new runs with identical battery state and a fixed display. Repeat at least three times each for quiet, polling, voice and aquarium. Record joules per minute, peak current, median and p95 input latency, and missed wakes. USB charging can mask device draw, so isolate charging before estimating runtime.
2. **Test a real Samsung phone and a second Android vendor.** Measure negotiated MTU, missing blocks, time to first text, recognition quality, device temperature and energy per successful turn. Compare phone CPU and supported GPU backends. Keep a manual timeout and verify an interrupted clip is discarded. The emulator ran Qwen and imported Vosk. That leaves spoken transcription, phone playback and the full radio path unverified.
3. **Profile wake-word processing end to end.** The [keyword-spotting study](https://arxiv.org/abs/2509.07051) measured preprocessing and inference together on STM32. Measure capture, resampling, feature extraction and inference separately here. Reject a saving that loses the first syllable or increases missed wakes. Keep the current wake engine until that comparison exists.
