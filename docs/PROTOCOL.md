# JarvisNano v5 Protocol

> **Runtime authority:** `main/http_routes.c` on the 32 MB **Waveshare ESP32-S3-Touch-AMOLED-1.75C**.
> Voice tools and Android local mode reviewed against source on **2026-12-12**.

JarvisNano runs standalone on the ESP32-S3 by default, with audio, display, touch, Gemini 4 Live and [25–32 voice tools](#built-in-voice-tools). A browser **Command Deck**, **Codex** operator client, or paired **ZeroChat** phone can interact over the local HTTP control plane on port 80.

---

## Brain routes

| Route | Status | Owner of reasoning & audio |
|---|---|---|
| `cloud_gemini` | **Active (default)** | Direct ESP32 → Gemini 4 Live over WSS with [adaptive voice](ADAPTIVE_VOICE.md) |
| `private_wifi` | **Active while leased** | Paired ZeroChat phone claims `mode=zerochat`, reads 16 kHz mic PCM, returns sequenced 24 kHz speaker PCM |
| `desk_codex` | **Optional surface** | Paired desktop/CLI claims `mode=codex`, presents rim-arc choice/notice/progress cards or 466×466 canvases |
| [Android local](#android-local-mode) | **Optional, one boot** | Authenticated Bluetooth LE to a phone running local speech recognition and inference. Replies are text on Nano with optional speech on the phone. |

Entering a `zerochat` lease pauses Gemini with no automatic cloud fallback; lease release, expiry, or physical double-tap restores the prior privacy-safe state.

## Android local mode

With Nano manually muted, hold and release **BOOT** twice for about two seconds each. Repeat while the first hold’s 60-second Wi-Fi claim code is visible. Alternatively, an already paired Wi-Fi client can send `POST /api/phone/local` with token and control headers. No request fields are required.

| Response | Meaning |
|---|---|
| `202 {"ok":true,"queued":true}` | Request queued for the normal voice task to review. Wait for `PAIR IN LOCAL AI` on the physical display. |
| `409 {"ok":false,"error":"mute and finish updates first"}` | Manual privacy pause required, voice task unavailable, switch already pending, admission lock busy, or OTA or boot probation active. A face-down mute alone does not qualify. |

The voice task gives the response 600 ms to leave before switching radios. A queued request also blocks deep sleep. The task discards requests older than two seconds and rechecks privacy and update state before restarting. An active timer, stopwatch, operator lease, desk session, voice turn, card, pending choice or unavailable admission lock can prevent a restart even after a 202. The one-shot boot marker applies only to a software reset outside OTA probation.

During the Bluetooth boot, Wi-Fi, HTTP, OTA, Gemini and wake-word listening are offline. Android authenticates with a **new Bluetooth PIN** displayed on Nano. Pairing enables Studio. The user must separately enable **Serve Nano** for tap shortcuts and optional audio. Neither HTTP nor a Bluetooth write can trigger recording. Nano mutes before sending up to eight seconds of held-button audio. No clip falls back to the cloud.

Swipe down on the idle glass to restart normally. With no authenticated session, two minutes without activity also returns Nano to Wi-Fi. See [Android setup](../android/README.md) and the [GATT packet reference](../android/app/src/main/kotlin/com/ingeniousdigital/jarvisnano/ble/README.md).

---

## Discovery, authentication & transport boundary

- **Discovery:** DHCP hostname `jarvisnano-<hex>` (no mDNS in v5). Read the IP from serial boot log or router DHCP table and open `http://<device-ip>/` or pass `--host <device-ip>` to host CLIs.
- **Pairing:** Hold **BOOT** for 1.5–5 s to show a 6-digit code and open a 60 s window. Claim once via `POST /api/pairing/claim` with `X-JarvisNano-Pair-Code` (3 wrong attempts close the window). Host CLIs (`jarvis-desk.py`, `jarvisctl.py`, `screens.py`, `send-canvas.py`, `board-probe.py`) store the token in **macOS Keychain** or **Windows per-user Registry** (`HKCU\Software\JarvisNano\Desk`) — never in source, logs, or CLI argv.
- **Auth headers:**
  - `X-JarvisNano-Token: <token>` — required on all paired reads and mutating controls.
  - `X-JarvisNano-Control: 1` — additionally required on all mutating `POST` routes.
  - `X-JarvisNano-Lease: <lease_id>` — additionally required on ZeroChat audio & lease renew/release routes.
- **Plaintext LAN boundary:** HTTP on port 80 is plaintext and suitable **only** on an isolated WPA2/WPA3 LAN controlled by the owner. `JR_DEV_OPEN_DIAGNOSTICS` relaxes pairing during development and **must be 0 before any release**.

---

## HTTP route catalog

### Command Deck, glass, timers, stopwatch & notes (Wave 1–3)

| Method | Path | Auth | Purpose |
|---|---|---|---|
| `GET` | `/` | Open (LAN) | Embedded **Wi-Fi Command Deck** (`main/diagnostics.html`) with a live 466×466 mirror, 7 characters, 10 watch dials, timers, stopwatch, NVS notes, Codex Studio, board probe, crash forensics and logs |
| `POST` | `/api/glass` | Token + Control | [Glass controls](#glass-controls) for the saved character, dial, ring screen, sunlight mode, sounds and Home appearance |
| `GET` | `/api/notes` | Token | Read NVS-persisted quick desk notes (`{count, max, notes:[{id, text, created_s}]}`) |
| `POST` | `/api/notes` | Token + Control | Add a note via JSON `{"text":"..."}` (or `?text=...`), delete one (`?delete=<id>`), or clear all (`?clear=1`) |
| `POST` | `/api/debug/timer` | Token + Control | Set/manage on-device timers: `?sec=N[&label=...]`, Pomodoro `?focus=M[&label=...]`, `?cancel=1[&label=...]`, or `?dismiss=1` |
| `POST` | `/api/debug/stopwatch` | Token + Control | Control the 4-lap chronograph: `?action=start\|stop\|lap\|reset` |
| `POST` | `/api/display/canvas` | Token + Control | Push a raw 466×466 RGB565 LE frame (`434,312` bytes) with `?ttl=ms` (default 30,000 ms), or clear a specific upload via `?clear=1&canvas_id=<receipt id>` (409 if stale). Unscoped `?clear=1` remains an explicit operator clear. |

#### Glass controls

Choose **Character** in the paired Command Deck or send `POST /api/glass?character=iris` with the token and control headers. The choice survives a restart. Sending `character` alone keeps the current screen, dial, privacy and lease state intact.

| Query key | Values and effect |
|---|---|
| `character` | Save the Home and Talk character. Use lowercase `cyber` (factory default), `vintage`, `clay`, `nova`, `ruby`, `vega` or `iris`. |
| `style` | Save a watch dial. Choose `jarvis`, `diver`, `dress`, `pilot`, `minimal`, `future`, `skeleton`, `celestial`, `orrery` or `reactor`. |
| `screen` | Open a ring screen. Choose `jarvis` (also `home`), `watch` (also `clock`), `weather`, `status`, `activity` or `desk`. To open the picker, use [Apps → Character](INPUT_MAP.md#character) or [voice navigation](#voice-navigation). |
| `holo` | `1` enables the character on Glass 3 Auto Home. Talk works with either `0` or `1`. |
| `ui_sounds` | `0` disables optional cues and `1` enables them. |
| `hbm` | `0` disables sunlight mode and `1` requests it subject to battery and temperature limits. |

A `200` response includes `ok`, the underlying ring `screen`, `watch_style`, saved `character`, `hbm`, `ui_sounds` and `holo`. An invalid character returns `400`. A busy or failed character save returns `500`.

Nano applies `hbm` last. A `409` refusal includes `reason` and the resulting settings. Other changes in the same request can already be saved.

### Diagnostics, hardware probe & crash forensics

On a paired host, run `python scripts/jarvisctl.py doctor --json` for a read-only health and cockpit summary. Add `--watch 5` to sample frame and flush counters for five seconds. This checks software activity. Only a physical check confirms what the panel shows.

In `/api/cockpit`, `tools.declared` counts voice declarations and `tools.show_expression` reports whether the voice catalogue includes the tool, even during privacy pause. `tools.tour_steps` reports the number of guided lessons.

| Cockpit field | Meaning |
| --- | --- |
| `display.view` · `display.talk_visible` | `talk` and `true` while [Talk](TOUR.md#talk-mode) fills the screen. |
| `display.talk_phase` · `display.talk_mood` | Phase (`ready`, `listening`, `thinking`, `speaking`) and mood (e.g. `wink`). Outside Talk these read `off` and `none`. |
| `display.return_view` · `display.space` | Navigation destination (including `character` for the picker) and underlying ring screen. |
| `display.character` · `display.watch_style` | Saved face and watch dial. Previews and one-off reactions leave both unchanged. |
| `display.expressions` · `display.expression_active` | Renderer support and whether a requested reaction or expression card is active. |

| Method | Path | Auth | Purpose |
|---|---|---|---|
| `GET` | `/api/cockpit` | Token | Full network, voice, tool, display (`watch_style` across all 10 dials, `sun_rise_min`/`sun_set_min`, HBM, timers), touch, Agent Link, and Brain Link state |
| `GET` | `/api/device/health` | Token | Derived health verdict, memory headroom, playback jitter counters (`underruns`, `max_gap_ms`, `low_water_ms`, `dac_failures`, `replies`), OTA slot/probation state |
| `GET` | `/api/gemini/live` | Token | Detailed Gemini WebSocket, audio, tool counters, and transcript tail |
| `GET` | `/api/diag/board` | Token | Live 1.75C hardware probe (`?gyro=1`, `?watch=pwr\|touch`): GPIO13 TE frequency/period, GPIO3 PWR mirror, QMI8658C registers/temp/gyro, CST9217 15-byte touch report, AXP2101 ADC telemetry, QSPI clock |
| `GET` | `/api/diag/crash` | Token | Last reset reason, AXP2101 `pmic_on`/`pmic_off` boot record, flash ELF core dump status & parsed summary (`task`, `exc_pc`, `exc_cause`, `exc_vaddr`, `panic_reason`, `elf_sha`, `bt`) |
| `POST` | `/api/diag/crash?clear=1` | Token + Control | Erase the stored flash core dump |
| `GET` | `/api/diag/coredump.bin` | Token | Stream the raw stored flash core dump (`application/octet-stream`) |
| `GET` | `/api/diag/voiceperf` | Token | Voice-loop per-class FPS/latency (`speaking` vs `other`), tick skips, CPU MHz, `jr_wake` worker timing, and offline bench results |
| `POST` | `/api/diag/voiceperf?bench=1` | Token + Control | Run 64-frame offline AEC + WakeNet9 microbenchmark (read results via `GET`) |
| `GET` | `/api/diag/tasks` | Token | Contiguous internal SRAM, per-task stack high-water marks, and FreeRTOS runtime stats |
| `GET` | `/api/diag/vadlog` | Token | Bounded VAD/barge-in decision CSV |
| `GET` | `/api/logs?tail=N` | Token | 128 KB PSRAM ring log tail |
| `GET` | `/api/sensors` | Open (LAN) | QMI8658C motion and AXP2101 battery/USB telemetry |
| `GET` | `/api/power/charge` | Token | Read-only cached AXP2101 charge-register snapshot (`00..67`) with decoded phase/limits |
| `GET` | `/api/touch` | Open (LAN) | Touch counters and panel challenge state |

### Display mirrors, controls, voice, audio & OTA

| Method | Path | Auth | Purpose |
|---|---|---|---|
| `GET` | `/api/display` | Open (LAN) | Display health, `render_us`/`render_frame_us`, TE wait/timeout stats, and `boot_timing` |
| `GET` | `/api/display/snapshot.json` | Open (LAN) | Submission-mirror metadata and freshness |
| `GET` | `/api/display/snapshot.ppm` | Token | Exact submitted 466×466 frame as PPM (software mirror, not panel readback) |
| `GET` | `/api/display/snapshot.rgb565` | Token | One fresh 466×466 frame as RGB565 LE. Add `?rle=1` to request [compression](#display-mirror). |
| `POST` | `/api/display/test?pattern=...` | Token + Control | Deterministic display diagnostic pattern |
| `POST` | `/api/display/hud?on=0\|1` | Token + Control | HUD frame-cost toggle |
| `POST` | `/api/display/choices?n=0..3` | Token + Control | Static choice-arc rendering diagnostic (`GET /api/display/choices/hit?x=&y=` checks geometry) |
| `POST` | `/api/debug/display?knob=N` | Token + Control | Dev renderer perf knob (`0` = shipped path) |
| `GET/POST` | `/api/device/levels` | Token (+ Control on POST) | Read or persist `volume` (`10..100`) and `brightness` ceiling (`10..100`) |
| `POST` | `/api/voice/depth?mode=fast\|auto` | Token + Control | Set [voice depth](ADAPTIVE_VOICE.md) for this boot. Read `voice.consult` in the cockpit. |
| `GET` | `/api/aquarium` | Token | Read the tank state |
| `POST` | `/api/aquarium?action=...` | Token + Control | Open, close, feed, clean, shake, change biome, add or remove a creature. Targeted feed requires both `x` and `y` inside the circular display and returns 409 if the tank is hidden. |
| `POST` | `/api/voice/control` | Token + Control | `?armed=0` mutes; `?armed=1` or `?resume=1` resumes **only** if physical privacy is not held |
| `POST` | `/api/debug/say?text=...` | Token + Control | Inject a text turn into the live Gemini session (works even when mic is muted) |
| `POST` | `/api/debug/briefing` | Token + Control | Deliver the daily briefing immediately without modifying the once-a-day latch |
| `POST` | `/api/debug/gain?...` | Token + Control | Audio gain, jitter buffer (`preroll=`, `refill=`), AEC mode/filter, and bench CPU gear (`cpu=80\|160\|240\|0`) |
| `POST` | `/api/debug/audio-stats?reset=1` | Token + Control | Zero playback and RX diagnostic counters |
| `GET/POST` | `/api/debug/sleep` | Token (+ Control on POST) | Inspect last wake/armed sources; `?now=1&wake_s=N` forces deep sleep (`409` during OTA probation); `?off=1` soft powers off via PMIC |
| `POST` | `/api/audio/self-test` | Token + Control | Run speaker-to-microphone sonar diagnostic capture |
| `GET` | `/api/audio/taps` · `/api/audio/tap.wav` | Token | Audio tap metadata & bounded WAV (`source=mic-clean\|mic-raw\|reference\|playback`) |
| `POST` | `/api/debug/input?kind=...` · `/api/input/tap` | Token + Control | Inject synthetic touch/swipe/hold (never clears physical privacy or approves consent) |
| `POST` | `/api/ui/shade?action=open\|close\|toggle` | Token + Control | Toggle control shade |
| `POST` | `/api/demo` | Token + Control | Bounded on-device attract reel |
| `POST` | `/api/diag/panel-touch?action=start\|cancel` | Token + Control | Physical panel/touch proof challenge |
| `GET/POST` | `/api/tools/config` | Token + Control | Redacted JarvisMCP status (`GET`) or write-only provisioning (`POST` `{"url","key","project_id"}`) |
| `POST` | `/api/pairing/claim?rotate=1` | Control + Pair Code | Claim pairing token during 60 s BOOT-hold window |
| `POST` | `/api/phone/local` | Token + Control | Queue a [one-boot Bluetooth switch](#android-local-mode) on a muted, idle Nano |
| `POST` | `/api/ota/upload` | Token + Control | Stream `jarvisrobot_v5.bin` into inactive 4 MB OTA slot and reboot into probation |
| `POST` | `/api/ota/assets` | Token + Control | Stream `emote_assets.bin` into art partition and reboot (`409` during app probation) |

### Operator leases, Codex Desk & ZeroChat audio

| Method | Path | Auth | Purpose |
|---|---|---|---|
| `GET/POST` | `/api/operator/lease` | Open (`GET`) / Token + Control (`POST`) | Read `{active, mode, ttl_ms}` or enter/renew/release `?ttl=S&mode=codex\|zerochat` / `?release=1` |
| `GET/POST` | `/api/agent/link` | Token | Bounded coding-status companion rim (`working\|verifying\|waiting\|succeeded\|failed`) |
| `GET` | `/api/brain/outbox?after=N` | Token | Poll physical `surface.action` touch events (8-event monotonic ring) |
| `POST` | `/api/brain/inbox` | Token + Control | Present, update or dismiss a Codex card or [expression](CODEX.md#send-an-expression-or-a-picture) (`surface.present\|update\|dismiss`) |
| `GET` | `/api/companion/audio/in` | Token + Lease | ZeroChat 16 kHz mono PCM16 LE mic stream (`?after=latest\|N&max_samples=512..8192`); returns `423 Locked` while muted |
| `POST` | `/api/companion/audio/out` | Token + Control + Lease | Sequenced 24 kHz mono PCM16 LE speaker upload (`?seq=N&end=0\|1`, monotonic `seq`, idempotent retry of immediate previous `seq`) |

---

## Display mirror

The [Command Deck](CODEX.md) requests `GET /api/display/snapshot.rgb565?rle=1`. Check the response before decoding. A busy display can return 503. The pairing code stays masked.

* With `X-Jarvis-RGB565-Packing: rle1`, each packet starts with one byte. The low seven bits plus one give the pixel count. If the high bit is set, repeat the next two bytes that many times. Otherwise read that many two-byte pixels.
* Without the packing header, read raw RGB565. The server can fall back to raw when scratch space is tight.
* Both paths must produce exactly 434,312 bytes. Discard incomplete frames and reject runs that exceed the output buffer.

## Built-in voice tools

The [catalogue](../main/main.c) holds 32 declarations. Fast starts with 25 local handlers. Auto adds `second_opinion`. A usable JarvisMCP gateway adds six tools in either mode. Gemini Live still handles spoken requests.

### 25 local handlers

| Tool | Arguments | Behavior |
|---|---|---|
| `current_time` | *(none)* | Uses the gateway when available, otherwise SNTP-backed local time |
| `weather_here` | *(none)* | On-device cached forecast (temp, feels-like, hi/lo, humidity, wind) |
| `set_timer` | `seconds?` (`5..43200`), `label?` | Local countdown timer (deep-sleep surviving via RTC snapshot; `'focus'` defaults 25 m, `'break'` 5 m) |
| `cancel_timer` | `label?` | Cancel by label, `'all'`, or nearest timer |
| `list_timers` | *(none)* | List active & ringing timers with remaining seconds |
| `start_focus` | `minutes?` (`1..720`, def 25), `label?` | Start Pomodoro focus timer and switch glass to `WATCH` |
| `stopwatch` | `action` (`start\|stop\|lap\|reset\|status`) | On-device chronograph with up to 4 laps |
| `add_note` | `text` (≤ 64 chars) | Pin a durable NVS desk note (max 6) |
| `list_notes` | *(none)* | Read all pinned NVS desk notes |
| `clear_notes` | `target?` (`'all'`, ID, or keyword) | Remove pinned NVS desk notes |
| `daily_briefing` | *(none)* | Live summary: date, weather, 12 h rain outlook, notes, timers, tasks, battery |
| `set_glass` | `screen?`, `watch_style?` | [Navigate, get help, take a guided tour or choose a dial](#voice-navigation) |
| `device_status` | *(none)* | Battery, charging, Wi-Fi, temperature, levels, screen, saved character, watch style, mute, uptime, timers and [live diagnostics](#voice-diagnostics) |
| `set_volume` | `level` (`10..100`) | Persist speaker volume with on-glass receipt |
| `set_brightness` | `level` (`10..100`) | Persist mood-capped brightness ceiling with on-glass receipt |
| `set_ui_sounds` | `enabled` (`bool`) | Toggle and persist control and expression sounds |
| `set_sunlight` | `enabled` (`bool`) | Toggle CO5300 HBM (`0x66`; 5 min auto-revert; refused if chip > 65 °C or battery < 25% off USB) |
| `ask_user` | `question`, `options[]` | Render interactive rim-arc choice card on glass; returns user's physical tap |
| `set_desk_mode` | `mode`, `minutes?`, `label?`, `silent?` | Choose on_air, focus, breathe or normal |
| `start_breathe` | `pattern?`, `cycles?`, `silent?` | Start a guided breathing session |
| `complete_note` | `target` | Mark a note complete |
| `set_battery_care` | `enable` | Choose the desk or travel charging limit |
| `show_gist` | `kind`, `eyebrow`, `hero`, `detail?`, `footer?` | Show a short reply on the glass |
| `aquarium` | `action`, `species?`, `name?`, `biome?` | Manage Nano Reef or read tank status |
| `show_expression` | `mood`, `style?` | Change the [Talk expression](#voice-expressions) for five seconds without playing a cue |

#### Voice navigation

Use `set_glass` for one action per user turn. Its `screen` values are separate from the HTTP `/api/glass` query parameters.

| Intent | `screen` |
|---|---|
| Go to a view | `home`, `watch`, `weather`, `desk` (Codex), `activity` (Inbox), `status`, `reef` |
| Open a page or panel | `apps`, `apps2`, `apps3`, `character`, `controls`, `details` |
| Move through views | `next`, `previous`, `back` |
| Change watch dial | `next_dial`, `prev_dial` |
| Get help or take the tour | `help`, `tour`, `repeat`, `stop` |

`{"screen":"character"}` opens the [picker](INPUT_MAP.md#character). While it is open, `next` and `previous` cycle previews and `back` returns to Apps. Saving in the picker requires a physical tap on the face. Successful navigation responses report the saved `character` and the current `preview` (`""` outside the picker).

`{"screen":"help"}` explains the current view. `{"screen":"tour"}` starts the [nine-step tour](TOUR.md) at Home. The response also includes `screen`, `watch_style`, `step`, `steps`, `wait` and `tip`. Speak the tip, then let Talk return to the lesson and wait for the user. If the glass is busy, explain briefly and stop.

During a tour, `next` advances one lesson, `previous` or `back` goes back one, `repeat` reopens the current step and `stop` ends the tour in place. The tour expires after three minutes of inactivity. Outside a tour, `next` and `previous` move between Apps pages or ring screens.

`{"watch_style":"orrery"}` opens Watch and saves the [requested dial](#glass-controls). Send dial changes separately from tour commands.

#### Voice expressions

`show_expression` gives the Talk character a silent five-second reaction. Each accepted request restarts the timer. The saved face, conversation phase and navigation target stay intact. A tap during speech interrupts the reply.

| Request | Tool arguments | Result |
|---|---|---|
| “Show me an expression” | `{"mood":"wink"}` | The saved character winks. |
| “Give me an Iris wink” | `{"mood":"wink","style":"iris"}` | Iris appears for this reaction only. |

- `mood` accepts `hello`, `curious`, `thinking`, `happy`, `proud`, `oops`, `sleepy`, `love`, `listening`, `scanning`, `wink`, `laughing`, `alert`, `working`, `success` or `party`.
- `style` accepts any of the [seven character names](#glass-controls). Omit it unless the user names a character. A watch dial supplied as `style` uses the saved character and leaves the dial unchanged. For captions and custom durations, use the [paired surface API](CODEX.md#send-an-expression-or-a-picture).

`{"ok":true,"accepted":true,"mood":"wink","style":"iris","ttl_ms":5000}` confirms compositor acceptance. Privacy, pairing, consent, updates, demos, ringing timers, active cards, choices and operator leases take priority. On `invalid_expression`, `screen_busy`, `display_unavailable` or `stale_session`, skip the reaction for this turn.

#### Voice diagnostics

The paired `GET /api/cockpit` exposes `tools.expression_calls` and `tools.last_expression`. The latter records `none`, `accepted`, `invalid`, `busy`, `unavailable` or `stale`. Other tool calls leave it untouched. The result records the request outcome without retaining its arguments.

`device_status` reads counters without capturing a frame. `screen` identifies the destination under Talk (`jarvis` for Home or `character` for the picker). `character` gives the saved name even during a preview. `watch_style` identifies the dial. `muted` covers manual and face-down privacy.

`tools` counts declarations. Here `show_expression` means the screen can accept a reaction **right now**. `fps`, `render_ms` (mean render time per frame) and `flush_errors` describe display activity. `heap` and `largest_block` give free internal RAM and its largest contiguous block in bytes.

### Auto only

`second_opinion(question)` sends one bounded text question to a separate Gemini 4 Live session at Medium depth. See [privacy and provider usage](ADAPTIVE_VOICE.md).

### 6 JarvisMCP gateway tools (persistent HTTPS keep-alive)

| Tool | Behavior & policy |
|---|---|
| `recall_memory(query)` | Search Jarvis memory |
| `remember(note)` | Save a bounded plain-text note into Jarvis memory |
| `search_tools(query)` | Discover server capabilities with canonical method & parameter order |
| `execute_tool(tool, args_json)` | Run a read/compute method through the device-enforced allowlist (and server policy on `/device/v1/invoke`), projected to ≤ 3 KB |
| `delegate_task(goal)` | Queue a multi-step job (≤ 600 chars) on the coordination board (`project_id` configurable via `/api/tools/config`) |
| `delegated_tasks()` | List queued, running, done, or blocked delegated jobs |

Provision the gateway via `POST /api/tools/config` with `{"url":"https://gateway.example/device/v1/invoke","key":"<dedicated-device-key>","project_id":"jarvisnano-desk"}` (HTTPS `/device/v1/invoke` preferred; legacy `/act` supported with device-side allowlist). Send empty strings to clear. `GET /api/tools/config` never returns secret values.

---

## Physical-state visual invariants

- **Listening halo:** breathing / DAC-synced cyan ring (`r186–193`)
- **Battery rim:** `r215–220`
- **Physical privacy mute:** persistent gold ring (`r221–222`) — microphone frames are zeroed before VAD and uplink
- **Choice / Ask arcs:** `r223–231` (disjoint from battery and privacy rings)
- **Codex / ZeroChat lease:** violet companion rim; physical double-tap exits unconditionally
- **OTA probation:** violet update ring until health confirmation passes (45 s eligible, 120 s hard rollback deadline)
