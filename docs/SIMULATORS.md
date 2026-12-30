# Simulators

What can stand in for the board, for people and for coding agents. Last updated: **2026-12-30**.

## What this repository has

| Tool | What it runs | What it can't show |
|---|---|---|
| [Host tests](BUILD.md) (`./scripts/host-tests.sh`) | The plain C logic, compiled for a normal computer | Boot, drivers, timing, Wi-Fi |
| [Command Deck simulator](SHOWCASE.md) | Recorded screens and sample data in a browser. The aquarium runs the device's own C drawing code as WebAssembly | The firmware itself |
| The board | Everything | |

Nothing here runs the whole firmware on a simulated ESP32-S3. The tools below might fill that gap.

## Tools to try

**None of these has been tried with this firmware yet.** The middle column is what each project says about itself.

| Tool | What it says it does | License |
|---|---|---|
| [Espressif QEMU](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-guides/tools/qemu.html) | The chip maker's emulator, started with `idf.py qemu` | Check before use |
| [Velxio](https://github.com/davidmonterocrespo24/velxio) | Runs real firmware on QEMU. Host it yourself with Docker; its docs list an MCP server for agents | AGPLv3, or a paid license for closed products |
| [LabWired](https://github.com/w1ne/labwired-core) | Simulates circuits and firmware for repeatable CI runs | MIT |
| [esp32sim-mcp](https://github.com/stramanu/esp32sim-mcp) | Lets an agent build, boot and test firmware through MCP | MIT |
| [Jumperly MCP](https://github.com/jumperly/mcp) | Lets an agent wire, code and simulate through a web editor | MIT |
| [Tuts ESP32 Simulator](https://github.com/afzalbuilds/tuts-esp32-simulator) | Runs sketches on your own computer | MIT |
| [Wokwi](https://docs.espressif.com/projects/esp-idf/en/stable/third-party-tools/wokwi.html) | A hosted simulator with ESP-IDF and CI support | Not open source |

## How to judge one

1. It starts on a plain Linux machine without an account.
2. A small ESP32-S3 program runs, and a check on its serial output passes and fails when it should.
3. An agent can drive it without anyone clicking.
4. This firmware boots. Write down where it stops: PSRAM, the QSPI AMOLED, touch, audio or Wi-Fi.
5. It can fake a fault, such as a lost connection or a missing I2C device.

Record the version, the exact commands and the result here. A pass in a simulator doesn't replace the checks on the real board in the [release checklist](RELEASE_CHECKLIST.md).
