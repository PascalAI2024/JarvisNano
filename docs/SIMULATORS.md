# Simulators

What can stand in for the board, for people and for coding agents. Last updated: **2026-12-30**.

## What this repository has

| Tool | What it runs | What it can't show |
|---|---|---|
| [Host tests](BUILD.md) (`./scripts/host-tests.sh`) | The plain C logic, compiled for a normal computer | Boot, drivers, timing, Wi-Fi |
| [Command Deck simulator](SHOWCASE.md) | Recorded screens and sample data in a browser. The aquarium runs the device's own C drawing code as WebAssembly | The firmware itself |
| The board | Everything | |

## Which one to use

**Use [esp32sim](https://github.com/mikroverk/esp32sim) v0.5.0 (MIT).** On December 30, 2026 it started our unmodified release image and reached `boot complete` in about 3.5 seconds, with an exit code that says pass or fail. It adds to the board and doesn't replace it.

A cloud agent ran all of this on Linux. Nobody has repeated it, or compared it with a real board.

| Good for | Still needs the board |
|---|---|
| A start-up check on every build | Microphone, speaker and echo cancelling |
| Screenshots and scripted touches | Wake word: a synthetic "Jarvis" never triggered it |
| `jarvisctl.py` and HTTP checks | Battery, sleep and power-off |
| Wrong Wi-Fi password, missing network, missing chips | Radio quality, screen tearing, timing, memory margins, 1.75C wiring |

With `--wifi`, the simulated device reaches the real internet. **Never load real keys into it.**

### Commands

Build first (`./scripts/build-v5.sh`), then run these from the folder above the checkout, here called `repo`:

```bash
npx -y esp32sim-mcp@0.2.6 setup   # fetches the chip ROMs into ~/.esp32sim/roms
curl -sL https://github.com/mikroverk/esp32sim/releases/download/v0.5.0/esp32sim-0.5.0-linux-x86_64.tar.gz | tar xz
docker run --rm -v "$PWD/repo:/project" -w /project/build espressif/idf:v5.5.6 bash -lc 'python -m esptool --chip esp32s3 merge_bin --fill-flash-size 32MB -o full32.bin @flash_args'
ESP32SIM_ROM_DIR=~/.esp32sim/roms ./esp32sim-0.5.0-linux-x86_64/esp32sim --board waveshare-amoled175 --flash-mb 32 --psram-mb 8 --boot rom --flash-image repo/build/full32.bin --no-dump --max-seconds 30 --exit-on 'boot complete' --tft-png screen.png
```

- **Touch:** `--script touch.txt`, with lines such as `20.0 touch 233 327 1` and `20.12 touch 233 327 0`.
- **Wi-Fi and HTTP:** `--realtime --wifi ssid=simnet,psk=simpass123 --hostfwd tcp:127.0.0.1:8099-10.0.2.15:80 --flash-at 0x9000=nvs.bin`. Build `nvs.bin` with ESP-IDF's `nvs_partition_gen.py` (size 0x6000), namespace `app`, keys `wifi_ssid`, `wifi_password` and `pair_token_h` (SHA-256 of a made-up token).
- **Missing chips:** `--board custom --device 2:466:466:6:co5300` in place of the board.

### The check on every build

The [Firmware boot check](../.github/workflows/firmware-boot.yml) job builds the release image, merges it into a 32 MB flash image and runs [`scripts/sim-boot.sh`](../scripts/sim-boot.sh), which starts it twice:

| Run | Board | Passes when |
|---|---|---|
| `board` | `waveshare-amoled175` | `boot complete` appears, and `AXP2101 online` |
| `no-i2c-chips` | Bare module and screen, no I2C chips | `boot complete` appears, the log warns `AXP2101 @0x34 not answering`, and never says `AXP2101 online` |

- The script downloads esp32sim v0.5.0 and Espressif's chip ROMs (`esp-rom-elfs` 20260528) and checks both against a SHA-256 written in the script.
- The simulator gets no `--wifi` and runs in an empty network namespace, so the simulated device can't reach anything. No secrets are used.
- The log and screenshot of each run are kept as the job's `sim-boot` artifact.

To run it on Linux x86_64, after the build and merge commands above:

```bash
./scripts/sim-boot.sh build/full32.bin sim-out
```

A pass means the image starts in the simulator. It says nothing about the real board.

### A firmware bug it found (fixed)

The firmware used to log `AXP2101 online` even when no power chip was there, because `power_bring_up()` ignored the I2C errors. QEMU and Jumperly showed the same message. Now it asks the chip for its address before writing anything and reads it again after setup. If either fails it warns once, carries on starting, and reports the power state as unknown (`components/jr_power/src/jr_power.c`). Checked in host tests and esp32sim, not on a real board.

## All the tools tried

"16 MB copy" means a test build with smaller flash and a UART console, not our release image.

| Tool and version | License | Small S3 test | An agent can drive it | This firmware |
|---|---|---|---|---|
| **esp32sim** v0.5.0 | MIT | Run through esp32sim-mcp | Yes, command line | **Release image starts**, with screen, touch and Wi-Fi |
| [Jumperly MCP](https://github.com/jumperly/mcp) `e66886cf` | Bridge MIT, hosted part not checked | Pass | Yes, MCP, after one "Allow" click on its website | Release image starts. No audio, touch or motion chips |
| [Espressif QEMU](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-guides/tools/qemu.html) 9.2.2 | Not checked | Serial passes, a pin always reads 0 | Yes, command line | Refuses 32 MB flash. 16 MB copy stalls after Wi-Fi starts |
| [esp32sim-mcp](https://github.com/stramanu/esp32sim-mcp) v0.2.6 | MIT | Pass, 4 of 4 | Yes, MCP | Fails: it seems to write the app at the wrong address |
| [LabWired](https://github.com/w1ne/labwired-core) v0.28.0 | MIT | Pass, only with `--rom-boot` | Command line yes, MCP no | Refuses 32 MB flash. 16 MB copy goes silent after I2C setup |
| [Velxio](https://github.com/davidmonterocrespo24/velxio) `dcb86dd9` | AGPLv3, or paid | Pass through a raw WebSocket | Compiles only; running needs the browser | Restarts in a loop |
| [Tuts](https://github.com/afzalbuilds/tuts-esp32-simulator) v0.2.0 | MIT | No S3 support | Yes, MCP | Not possible: no ESP-IDF |
| [Wokwi](https://docs.espressif.com/projects/esp-idf/en/stable/third-party-tools/wokwi.html) CLI v0.29.1 | Simulator closed | Not tested: needs an account token | Not tested | Not tested |

**For other projects:** esp32sim-mcp for ESP-IDF projects with a standard layout, Tuts for Arduino on the classic ESP32 (it has the best ready-made fault tests), QEMU for logic and serial output up to 16 MB flash.

**Not checked:** voice conversations, updates over the air, deep sleep, Bluetooth, Wi-Fi dropping during a run, and whether Jumperly uploads the firmware you load.

## How to judge one

1. It starts on a plain Linux machine without an account.
2. A small ESP32-S3 program runs, and a check on its serial output passes and fails when it should.
3. An agent can drive it without anyone clicking.
4. This firmware boots. Write down where it stops: PSRAM, the QSPI AMOLED, touch, audio or Wi-Fi.
5. It can fake a fault, such as a lost connection or a missing I2C device.

Record the version, the exact commands and the result here. A pass in a simulator doesn't replace the checks on the real board in the [release checklist](RELEASE_CHECKLIST.md).
