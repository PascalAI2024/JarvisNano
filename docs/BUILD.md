# Build, Flash, Test & Verify (v5)

> **Waveshare ESP32-S3-Touch-AMOLED-1.75C** · ESP-IDF 5.5.6 in Docker · Updated 2026-12-12

The v5 image uses `main/`, `components/jr_*` and the board configuration in
`boards/waveshare/esp32s3_touch_amoled_1_75c/`. The older `firmware/` tree is
archived. Put persistent configuration changes in `sdkconfig.defaults`.

**No board yet?** [Try the Command Deck offline](CODEX.md#try-the-command-deck-offline)
to explore ten watch faces, Nano Reef and the six Codex Studio presets.

---

## Requirements

- **Docker Desktop** or Linux Docker Engine for firmware builds in `espressif/idf:v5.5.6`. The host C suites can use `jarvisnano-hosttests` when a local compiler is unavailable.
- **Python 3.10+** for the CLI. Install `pillow` for `scripts/send-canvas.py` and `scripts/screens.py`, and `pyserial` for the Windows serial monitor.
- **Node.js** (for `scripts/check-dashboard-js.mjs` when editing `main/diagnostics.html`).
- **USB-C data cable** for initial flashing and recovery.

> **Windows Git Bash note:** Git Bash rewrites POSIX container paths like `/w` into `C:/Program Files/Git/w`. Both `scripts/host-tests.sh` and `scripts/build-v5.sh` handle this automatically; when invoking `docker run` manually from Git Bash, always prefix with **`MSYS_NO_PATHCONV=1`** (see [`docs/reference/build-toolchain.md`](reference/build-toolchain.md)).

---

## 1. Run the 29 host suites

From the repository root, run the [host test runner](../scripts/host-tests.sh)
before building or committing.

```bash
./scripts/host-tests.sh          # uses Docker for C suites if cc and gcc are unavailable
./scripts/host-tests.sh -q       # quiet mode: failures and summary only
```

| Suites | Location | Coverage |
| ---: | --- | --- |
| 13 | `components/jr_display/tests` | HUD, shell and cards, aquarium motion and feeding, frame hashes, expressions, canvas ownership, companion rest, glass primitives, icons, Glass 3 ring and screens, panel transport and vendor retries |
| 10 | `main/tests` | Input, charge, display timing and mirror compression, paired aquarium controls, companion orchestration and integration, sleep, OTA admission, UI cues and board gate |
| 2 | `components/jr_imu/tests` and `components/jr_probe/tests` | Wake-on-motion handshake and board JSON |
| 2 | `host/` and `components/jr_tools/host` | Core, DSP, Gemini transport, tool templates and allowlist |
| 2 | `scripts/` | Desk CLI and tool budgets |

Run the Command Deck syntax and interaction checks separately, along with
the repository checks.

```bash
node scripts/check-dashboard-js.mjs main/diagnostics.html
git diff --check
./scripts/check-secrets.sh
```

---

## 2. Firmware build & smoke validation

```bash
./scripts/build-v5.sh            # pinned to espressif/idf:v5.5.6
./scripts/smoke-build.sh         # verifies 32 MB DIO/80 MHz manifest, offsets, and 4 MB slot limit
```

The firmware image is `build/jarvisrobot_v5.bin`. After changing
`sdkconfig.defaults`, run `RECONFIGURE=1 ./scripts/build-v5.sh`.

---

## 3. Initial USB flash & serial monitor

Flash from the host. Close the serial monitor first. The script looks
for `/dev/cu.usbmodem*` on macOS. Set `PORT` explicitly on Linux or
Windows, using the actual port assigned to your board.

```bash
./scripts/flash-v5.sh                               # 1.75C DIO, verified, NVS preserved
NO_BUILD=1 ./scripts/flash-v5.sh                    # reuse existing build/jarvisrobot_v5.bin
PORT=/dev/ttyACM0 NO_BUILD=1 ./scripts/flash-v5.sh  # Linux example
PORT=COM3 NO_BUILD=1 ./scripts/flash-v5.sh          # Windows Git Bash example
```

> **Preserving NVS:** Normal flashing keeps Wi-Fi, Gemini key, JarvisMCP config, pairing hash, persisted levels, watch style, and NVS desk notes intact. `ERASE_NVS=1 ./scripts/flash-v5.sh` permanently wipes all device secrets and state — use only for blank-device recovery.

Read serial boot logs without toggling DTR/RTS into ROM download mode:

```bash
python3 scripts/usb-monitor.py --seconds 10
```

---

## 4. Pairing, Command Deck & Wi-Fi OTA

Keep the device on a trusted LAN. Its HTTP connection is unencrypted.
Open `http://<device-ip>/` to reach the on-device Command Deck. The Deck
includes a 466×466 display mirror, ten watch faces, Nano Reef, Codex Studio,
timers, notes, canvas and device diagnostics.

### Pair the CLI

On macOS or Windows, hold **BOOT** for about two seconds and release.
Read the six digits on the physical display. The code stays off the
software mirror and expires in 60 seconds. Holding BOOT for five seconds
returns home and cancels pairing.

**Pairing rotates the device credential.** Skip the pairing command if you
already have a working token. Replace `NNNNNN` with the displayed digits.

```bash
export JARVIS_DEVICE_HOST='<device-ip>'
python3 scripts/jarvis-desk.py --host "$JARVIS_DEVICE_HOST" pair --code NNNNNN
```

The CLI saves a token for that host in macOS Keychain
(`com.ingeniousdigital.jarvisnano.desk`) or the current Windows user's
registry (`HKCU\Software\JarvisNano\Desk`). The host scripts share it.
On Linux, provide an existing token in `JARVIS_PAIRING_TOKEN` alongside
the matching `JARVIS_DEVICE_HOST` in the process environment.

### Unlock the browser

Open **KEY → Where do I find the token?** on the device page. Look up
`jarvis-desk@HOST` in the store above, using the same host you paired.
Paste the saved token into **Pairing token** and choose **Unlock**. The
six digits from the physical display are only for the CLI claim. The
browser keeps the token in the tab's session. Use **Forget** to remove it.

### Verify voice setup

In `/api/cockpit`, `voice.model` gives the configured model. The default
is **Gemini 4 Live in fast mode**. `voice.setups` counts received
`setupComplete` acknowledgements since boot. A positive count can persist
after a disconnect. Check `voice.ws_connected` for the current socket and
test a spoken turn separately. See [Gemini Live transport](reference/gemini-live-api-v5.md).

Under **Deck → Voice depth**, **Auto** allows optional second opinions
for harder questions. These use an extra provider session. Choose **Fast**
to disable them until restart. See [Adaptive voice](ADAPTIVE_VOICE.md).

### Daily Wi-Fi OTA & operator commands

Use Wi-Fi updates while the running firmware owns the USB-JTAG port.
Both upload routes can return HTTP 409 when a card or question is active.
Wait for it to close and retry. Keep the device powered through the
application's roughly 45-second probation. A reset during that window can
roll back the image. Only upload art after the app has passed probation.
The art upload rewrites the single `emote_assets` partition in place.

The installed version draws the transfer screen until reboot. When upgrading
from a version that shows the old ring, the new startup check is the first
new screen you will see. Subsequent uploads take over the panel as soon
as they start. Only the transfer shows a percentage. Verification and
restart can be brief. During the startup check, keep power connected and
wait for the regular display to return. Check the running slot, image state
and firmware hash in health before treating an update as complete. If an
update rolls back, check the error and power status before retrying.

```bash
# Dual-slot app update, then optional art update after validation
python3 scripts/jarvisctl.py ota build/jarvisrobot_v5.bin
python3 scripts/jarvisctl.py art

# Health, voice performance, crash forensics & board probe
python3 scripts/jarvisctl.py status                          # exits non-zero if deaf or muted
python3 scripts/jarvisctl.py voiceperf                       # voice loop FPS & WakeNet9 timing
python3 scripts/jarvisctl.py crash                           # reset reason + ELF core dump summary
python3 scripts/jarvisctl.py gestures 40                     # physical input receipts from log ring
python3 scripts/board-probe.py                               # live GPIO13 TE, GPIO3, IMU & PMIC probe

# Live display capture & remote 466x466 OLED canvas
python3 scripts/screens.py --out ring.png                    # capture submitted RGB565 frames
python3 scripts/send-canvas.py photo.png --ttl 60            # push image to 466x466 OLED
python3 scripts/send-canvas.py --banner "DEEP FOCUS" --sub "Back at 3:00 PM" --accent cyan

# Codex Desk operator mode
python3 scripts/jarvisctl.py takeover 300
python3 scripts/jarvisctl.py desk present --id demo --kind choice \
  --title 'BUILD GREEN' --body 'SHIP TO DEVICE?' \
  --action ship=SHIP --action later=LATER --ttl 300
python3 scripts/jarvisctl.py normal                          # or double-tap glass to exit
```

---

## 5. Runtime secrets & release gates

The `app` NVS namespace holds `wifi_ssid`, `wifi_password`, `llm_api_key`, `jarvis_mcp_url`, `jarvis_mcp_key`, and the SHA-256 pairing-token hash. **Current NVS is unencrypted** — use dedicated, revocable keys on a private LAN.

Before any public/non-LAN release, close every gate in [`RELEASE_CHECKLIST.md`](RELEASE_CHECKLIST.md):
1. Set `JR_DEV_OPEN_DIAGNOSTICS=0` and require authenticated TLS on the control plane.
2. Enable offline-key signed OTA verification with positive and wrong-key rejection proof.
3. Complete attended NVS/flash encryption with negative physical-dump verification.
4. Generate the exact dependency license bundle via `scripts/generate-third-party-notices.py`.
