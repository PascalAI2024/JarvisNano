# Security Demo

**What it is** — Two offline demo screens on the Waveshare 1.75C: a passive Bluetooth room count and a one-client Wi-Fi demo. The Nano restarts between radios. Neither demo boot starts the microphone, wake word, Gemini, the normal dashboard or its API.

**Start** — On Home, tap **Apps**, swipe up to page 4 and tap **Security** on the glass. A paired operator can also send `POST /api/security/demo` with the pairing token and `X-JarvisNano-Control: 1`. The 202 response means queued, not already restarted. Finish active timers, stopwatches, calls and firmware updates first.

---

## Findings & gotchas

**[2026-12-22] Count live advertisements, not people.** The Room shows distinct advertising addresses seen in the configured window (5 s by default). A device can use multiple addresses, rotate them, or not advertise at all. When the table fills, the total is explicitly a lower bound. No per-device data reaches the Room screen.

The Bluetooth SIG Appearance field can label a phone, earbud or watch. The room also has an **Apple** bucket for Apple advertisements without a known type. An opaque background advertisement or a proprietary payload that does not parse still counts there by company ID; it contributes no earbud or watch hint, and a standard Appearance still wins. The hints are from 2019–2020 Apple packet observations, unconfirmed on current devices. Apple is not synonymous with iPhone; Microsoft and Google company/UUID assignments alone likewise do not identify a Windows or Android device. No activity status, model, battery, name or address is displayed.

**[2026-12-22] Proximity is not device consent.** There is no volunteer Bluetooth detail screen. Even with a tap and a near–far–near cue, a silent volunteer handset can be absent from the scan while another nearby device supplies the only matching trace. The gap and dwell cannot prove which device volunteered.

**[2026-12-22] Join the named demo network deliberately.** Swipe left from the Room. Connect to the label and random key on the glass; then open the local HTTP address shown there. Nano accepts one station and does not supply an internet route or DNS override. The server exposes one read-only page with no form or login. It does not answer another hostname or intercept internet connectivity checks. DHCP hostname and class are optional. Platform/browser and language are what the browser chose to report, not verified fingerprints. Missing values stay missing. Device details clear on disconnect.

**[2026-12-22] Exit without changing setup.** Swipe down from either screen to return to the normal Nano. The Room exits after two minutes without touch. **Join Me** defaults to five minutes idle: a touch, a volunteer joining, or their first local page open restarts that timer. The whole Wi-Fi session ends after 15 minutes by default, even with repeated joins. Both Wi-Fi limits are build settings. Demo data is in RAM, not NVS, logs, a mirror endpoint or a flash core dump. No saved Wi-Fi or provision settings are touched. A new demo AP boot generates a new key.

---

## Primary sources

| Source | Notes |
|---|---|
| [Bluetooth SIG Assigned Numbers](https://www.bluetooth.com/specifications/assigned-numbers/) | AD type, Appearance values, Apple, Microsoft and Google assignments. |
| `components/jr_core/src/security_room.c:23` | Bounded classification and sliding-window de-duplication. |
| `components/jr_ble/src/jr_ble.c:403` | Passive scan and mutually exclusive BLE boot claim. |
| `main/security_demo.c:99` | One-shot boot before the normal app initializes. |
| `main/security_demo_lwip_hooks.h:8` | Pinned ESP-IDF 5.5.6 stock DHCP post-state hook. |
| `main/security_demo_wifi.c:119` | Local page, client binding and metadata projection. |

---

## Open questions

- Current phones may suppress their hostname or language or omit Appearance. Real radio behavior, AP join and departure, current Apple hints and the physical panel still need a device run.
- Static size is available from the IDF map; live heap and the largest contiguous internal block require a flashed device.

---

## See also

- [Input map](../INPUT_MAP.md#security-demo) — entry, next screen and exit.
- [Glass preview](glass-preview.md) — run `scripts/glass-preview.py --script security-demo` for synthetic states rendered by the firmware compositor.
