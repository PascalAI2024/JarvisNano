# Live device debugging

Use this guide against the primary 1.75C firmware. The route authority is
[`PROTOCOL.md`](PROTOCOL.md); `/api/cockpit` and `/api/gemini/live` are the
combined runtime surfaces. Old overlay routes such as `/api/display/face`,
`/api/audio/level`, and `/api/ui/snapshot.ppm` are not v5 contracts.

A successful flash is not a successful boot. Prefer USB serial first, then use
Wi-Fi diagnostics after the device is visibly running.

## Connect

```bash
export JARVIS_DEVICE_HOST='<device-ip>'

python3 scripts/usb-monitor.py --seconds 10 --send status
python3 scripts/jarvisctl.py status
python3 scripts/jarvisctl.py doctor
python3 scripts/jarvis-desk.py --host "$JARVIS_DEVICE_HOST" doctor
```

**Power before OTA.** Below 30% on battery, `doctor` gives an advisory and
`ship` normally stops. Connect USB power or charge to at least 30%.

The firmware does not advertise mDNS. Keep host addresses and all captured
logs outside the repository.

## Core commands

Use a paired host for voice commands. **Before `say` or `gemini-cycle`, turn
Nano face up.** If still muted, hold the centre of the glass for one second
and wait for Listening. A hold while already listening will mute it.

```bash
# Timestamped health/report capture
python3 scripts/live-device.py report --host "$JARVIS_DEVICE_HOST"

# Local PPM/PNG submission mirror; never panel readback
python3 scripts/live-device.py screen --host "$JARVIS_DEVICE_HOST"
python3 scripts/jarvisctl.py screen

# Physical input receipt ring
python3 scripts/jarvisctl.py gestures 80

# Bounded incident log
python3 scripts/jarvisctl.py logs 131072

# Audio metadata
python3 scripts/live-device.py audio --host "$JARVIS_DEVICE_HOST" --seconds 5

# Quick check between turns. Wait for Listening before sending text.
python3 scripts/jarvisctl.py listen
python3 scripts/jarvisctl.py say 'Say one short sentence.'

# Alternatively, check a full turn and save a report
python3 scripts/live-device.py gemini-cycle \
  --host "$JARVIS_DEVICE_HOST" \
  --text 'Say one short sentence.' \
  --report

# Observe without mutating
python3 scripts/live-device.py watch --host "$JARVIS_DEVICE_HOST"
```

`listen` checks readiness and can resume an idle session. `say` waits up to
30 seconds for fresh reply audio. `gemini-cycle --text` also waits for the
session to return to Listening and leaves it awake. All three stop on privacy
mute. The firmware rejects a muted `POST /api/debug/say` with HTTP 409.
`jarvisctl.py mute` deliberately sets the privacy latch. Resume on the glass.

Reports and local display captures land under `.build_logs/live-device/`, which
is ignored. Redact addresses, SSIDs, MACs, tokens, endpoints, and device-specific
logs before promoting any artifact to `docs/evidence/`.

## What to inspect

### Voice and transport

`/api/gemini/live` should show a live session, capture enabled while listening,
server activity detection, and stable generations. During a clean natural turn:

- codec reads and transmitted frames increase;
- `tx_drops`, transport deaths, parse errors, and allocation failures do not;
- `audio_chunks` increases during the answer;
- the device returns to Listening after completion or interruption;
- deliberate hold/flip privacy remains set across reconnect, operator, and
  repair actions.

`/api/diag/vadlog` is a bounded PSRAM CSV ring. It records mic RMS, floor, gate,
playback peak, phase, and decisions. The 1.75C has no SD mirror, so fetch the
ring before reboot when it is evidence.

### Audio proof boundary

`/api/audio/taps` and `/api/audio/tap.wav?source=...` prove samples at firmware
seams: raw mic, AEC-clean mic, echo reference, and playback write. They do not
prove that the speaker was audible. Close acoustic-output claims with a human
listen, microphone capture, or documented loopback.

### Display proof boundary

- `/api/display/snapshot.json` reports source, owner, freshness, and
  `panel_readback:false`.
- `/api/display/snapshot.ppm` and `.rgb565` are the same submitted software
  mirror in different encodings.
- A mirror proves renderer/control behavior, not CO5300 glass output.
- Use `/api/diag/panel-touch?action=start` and the randomized physical challenge
  when a human must bind software state to the panel and touch hardware.

**Which FPS should I trust?** Open **Device status → Render rate** while the
animation is running. Both `/api/display` and `/api/cockpit` (under `display`)
expose the counters below.

| Signal | How to read it |
|---|---|
| `render_fps_x10` | Frame starts over the last sample, about one second. Divide by ten. A quiet screen can legitimately read zero. |
| `render_frames` | For a longer run, divide the change in this counter by elapsed seconds. Skip the opening transition. |
| `render_frame_us` | Time spent composing one frame, averaged across a short window. It excludes time waiting for the panel. |
| `actual_fps` | Legacy engine rate over 100 handler calls. It can lag behind a screen change. Health and OTA checks still use it. |

### Catch a hitch during motion

Open **Apps → Reef** and let the water settle. On a paired host, run a
read-only watch for 1–60 seconds. Repeat while speaking to Nano. In
[`/api/cockpit`](PROTOCOL.md), check that `display.view` changes from `reef`
to `talk` and `display.return_view` stays `reef`. Watch `display.talk_phase`
and `display.talk_mood` separately when requesting a wink.

```bash
python3 scripts/jarvisctl.py doctor --watch 10
python3 scripts/jarvisctl.py doctor --watch 10 --json
```

| Line | What it measures | What to check |
|---|---|---|
| **Motion** | Frames, flushes and sampled rates | A steady average can hide a pause. If frames stop, check the screen is awake. |
| **Pacing** | `motion_slow` of `motion_intervals` | Nano counts consecutive frame starts in the same active animation type. Gaps **≥ 200 ms** count as slow, including scheduling and transfer waits. |
| **Sync** | `te_waits` and `te_timeouts` | Look for new waits with few or no timeouts on a moving tank. Quiet screens can skip waits. |

The host samples the firmware counters at most once a second. JSON shows
changes under `watch`. Only the tank, expressions (including Talk) and live voice wave count
towards **Pacing**. Switching between these types or entering low-rate rest
breaks the run.

**No Pacing line?** Check for a still scene, a restart or older firmware.
**Zero slow intervals?** Shorter hitches can still occur. A long gap only
registers when the next eligible frame starts.

Investigate rising `flush_errors` or a steadily shrinking internal memory block.
The board probe measures the panel pulse rate separately. Check the glass for
tearing and brightness.

![Zen Koi with six fish on USB at 240 MHz. Render rate rose from 8.16 to 8.97 FPS. No new intervals reached 200 ms.](evidence/zen-koi-pacing-2026-12-12.svg)

<details>
<summary>Reproduce the six-fish comparison</summary>

Use the 1.75C on USB at 240 MHz, privacy muted. Open **Zen Koi** with
six elder fish. Let the scene settle, then run
`python3 scripts/jarvisctl.py doctor --watch 12 --json` three times per build.
Keep the mirror off and leave the tank untouched during each run.

| Firmware ELF prefix | Run 1 | Run 2 | Run 3 | Total frames / elapsed time |
|---|---:|---:|---:|---:|
| `847974b24` | 99 / 12.067 s | 98 / 12.031 s | 98 / 12.041 s | 295 / 36.139 s |
| `b73cf054a` | 108 / 12.101 s | 109 / 12.068 s | 108 / 12.075 s | 325 / 36.244 s |

The rate uses total frames divided by total elapsed seconds. Both builds
recorded zero panel sync timeouts and zero flush errors. Only the second
build counted gaps of 200 ms or longer. Shorter hitches remain possible.

</details>

### Input proof

Keep `jarvisctl gestures 80` visible while exercising:

1. PWR short → `LISTENING`, never privacy mute.
2. PWR long → power off completely (hold PWR 1 s to start). `POST /api/debug/sleep?off=1` takes the same road from a desk.
3. BOOT short after boot → controls open/close.
4. Left-edge vertical from every space → persisted volume ±5.
5. Right-edge vertical from every space → persisted brightness ±5.
6. Centre vertical swipe → the ring: Jarvis/Watch/Weather/Status/(Desk while live)/Activity, wrapping; horizontal → Watch peek; `scripts/screens.py` photographs the whole walk.
7. Top-edge down → controls; double tap → Jarvis Home.
8. Glass hold and flip → physical privacy; remote resume must refuse to clear it.
9. [Nano Reef](INPUT_MAP.md#nano-reef) → tap opposite sides quickly for two feeds.
   Double-tap one spot for one feed and an exit. Reopen and swipe down to leave
   without feeding.

HTTP input injection proves queue routing only. It cannot prove PWR, BOOT,
physical touch, motion orientation, audio, or panel output.

## Release-shaped acceptance circuit

After a clean build/flash or OTA:

```bash
python3 scripts/jarvisctl.py status
python3 scripts/jarvis-desk.py --host "$JARVIS_DEVICE_HOST" doctor
python3 scripts/live-device.py screen --host "$JARVIS_DEVICE_HOST"
python3 scripts/live-device.py gemini-cycle \
  --host "$JARVIS_DEVICE_HOST" \
  --text 'Use current_time, then answer in one sentence.' \
  --report
python3 scripts/jarvisctl.py gestures 80
python3 scripts/jarvisctl.py logs 131072
```

Then perform one physical conversation: speak, interrupt mid-reply, accept a
choice arc, navigate every space, use both edge levels, open controls with BOOT,
enter/leave hold privacy, flip privacy, and press PWR. Close only what the
captured evidence actually observed.

## Security boundary

The root page and coarse hardware counters are intended for a trusted
development LAN. Cockpit/session detail, logs, audio taps, Agent Link, and
display pixels require the host-bound pairing token. Mutating control routes
also require `X-JarvisNano-Control: 1`. Plain HTTP does not encrypt either
header; never use these surfaces on an untrusted network.

## Windows screenshot capture

For an already paired device, the existing Windows client resolves its bound
pairing credential internally. Do not paste that credential into shell arguments
or published logs. Supply the device address locally, and save outside the repo:

```powershell
python scripts/jarvisctl.py --host '<device-ip>' screen '<local-output.png>'
```

PNG conversion uses Pillow when already available. If no converter is present,
the command retains `<local-output.png>.ppm` and exits nonzero even though the
pixel download succeeded. An existing FFmpeg installation can convert that PPM
losslessly; no new software is required when FFmpeg is already installed:

```powershell
ffmpeg -i '<local-output.png>.ppm' -frames:v 1 '<local-output.png>'
```

Check `/api/display/snapshot.json` for source and freshness and preserve request
timestamps beside the capture. A framebuffer capture over LAN does not verify
USB or the physical panel. Synthetic swipes can expose STATUS addresses or
ACTIVITY/DESK task text; inspect and redact pixels before publication.
See the [2026-10-02 example](evidence/20261002-live/README.md).
