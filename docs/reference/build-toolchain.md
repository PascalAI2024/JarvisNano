# Build toolchain

The [build guide](../BUILD.md) covers the 32 MB Waveshare 1.75C release target.
This page records its dependency versions and how to review changes.

## Pinned contract

| Tool/component | Version | Authority |
|---|---:|---|
| ESP-IDF Docker image | `espressif/idf:v5.5.6` | `scripts/build-v5.sh` |
| `idf-component-manager` | `2.5.3` | `scripts/build-v5.sh` |
| `esp-bmgr-assist` | `0.6.0` | `scripts/build-v5.sh` |
| Board manager | `0.6.1` | `main/idf_component.yml` |
| CO5300 driver | `2.2.0` | `main` and `jr_display` manifests |
| LCD touch | `1.2.1` | `main/idf_component.yml` |
| CST9217 driver | `2.0.0` | `main/idf_component.yml` |
| ESP-SR | `2.6.2` | `main/idf_component.yml` |
| codec-dev | `1.6.2` | `main/idf_component.yml` |
| WebSocket client | `1.8.0` | `main/idf_component.yml` |
| emote-gfx | `3.0.2` | `main` and `jr_display` manifests |

Git tracks the root [`dependencies.lock`](../../dependencies.lock) with LF line
endings. It records the ESP32-S3 target, ESP-IDF, every resolved registry
version, component hashes and the manifest hash. Subproject lockfiles stay
ignored. [`tools/idf-pins.txt`](../../tools/idf-pins.txt) lists the direct pins.

### Compatibility holds · 2026-12-12

- **ESP-IDF 5.5.6** keeps the firmware on the 5.5 line. Treat 6.x as a separate
  port. The 5.5 environment requires Component Manager 2.x, so both build
  paths install 2.5.3.
- **Board manager 0.6.1** resolves the stable `esp_codec_dev` 1.6.2 driver.
  Moving to board manager 0.7.6 would require a beta codec driver. Recheck
  the ES7210 and ES8311 register fixes before changing this pair.
- **emote-gfx 3.0.2** matches the renderer and the source layout used by
  [the managed patches](../../scripts/patch-v5-managed.py). Version 3.0.5
  reorganizes that code. Port and test frame retry, render cadence and
  pipelined strip flushing before upgrading.

### Wake word and memory budget

The release carries one model, `wn9_jarvis_tts`. ESP-SR 2.6.2's generic
selector links the unused WakeNet10 engine too. On this target, binding
the WakeNet9 quantized interface directly frees 10,688 bytes of static
internal RAM. The symbol is private to ESP-SR. Recheck its ABI on each
upgrade. The smoke test checks the linked engine and model selection.

Audio and the display initialise concurrently. ESP-SR 2.6.2 honours
the allocator flags for the echo canceller's filter state. Request PSRAM
explicitly. Using internal RAM here can starve the display of its two
11,184-byte DMA buffers. The three aligned PCM buffers still prefer
internal RAM.

Wi-Fi uses eight static RX and eight static TX buffers. Before creating
WakeNet, the firmware checks for 12 KiB of free internal RAM with a
contiguous block of at least 4 KiB. When memory is scarce, tap wake stays
available. OTA probation still requires a working wake engine and actual
display flushes. Verify both after an update, then run the synthetic
voice benchmark with privacy mute on.

### Reviewing changes

Run `python3 scripts/check-pins.py` from the repository root. It works offline
with the Python standard library. It checks the build tool versions, the
shared pins in [main](../../main/idf_component.yml) and
[jr_display](../../components/jr_display/idf_component.yml), and the lock's
target, SDK and direct dependencies. Review transitive changes in the Git diff.

For a deliberate upgrade, update the manifests, build script and review copy
as needed. Run `RECONFIGURE=1 ./scripts/build-v5.sh` to let Component Manager
regenerate the lock. Review `git diff -- dependencies.lock` for version,
registry and hash changes. Run the smoke and host suites, regenerate notices
with `python3 scripts/generate-third-party-notices.py`, and commit the reviewed
lock alongside the pin changes.

## Canonical build

```bash
./scripts/build-v5.sh
./scripts/smoke-build.sh
```

The full build runs these steps inside the pinned container.

1. Install the two pinned Python build tools.
2. Set the ESP32-S3 target when configuration is absent or explicitly reset.
3. Generate board-manager code for `esp32s3_touch_amoled_1_75c`.
4. Reconfigure and synchronize generated `CONFIG_ESP_BOARD_*` symbols.
5. Apply the managed-component fixes.
6. Build the image and check for configuration and managed-source drift.

`FAST=1` reuses an existing configuration only when the cached input hash
matches. [`compute_cfg_hash`](../../scripts/build-v5.sh) covers the board,
container image, defaults, root lock, component manifests, pin list, board
files and build scripts. Changing any of these triggers the full path.

The smoke gate checks the pins, DIO mode, 80 MHz, 32 MB flash geometry,
partition offsets and the 4 MiB application-slot ceiling. It verifies that the
bootloader, partition table, OTA metadata, application, emote and WakeNet
artifacts exist and contain data.

## Hard constraints

- The release build refuses every board except the 1.75C. A mismatched image can
  black-screen or overrun the original 16 MB board.
- CO5300 QSPI ownership requires **DIO** flash mode. `flash-v5.sh` refuses QIO.
- `sdkconfig.defaults` is the project baseline. The selected board file declares
  variant capability and `sync-v5-sdkconfig.py` bridges generated symbols.
- `components/gen_bmgr_codes/`, `managed_components/`, `sdkconfig` and `build/`
  remain local build outputs. Keep managed fixes in `scripts/patch-v5-managed.py`.
- `main/main.c`, `components/jr_*`, the 1.75C board definition, and
  `partitions_32MB.csv` are canonical.

## Host suites

```bash
./scripts/host-tests.sh          # exits 2 when nothing ran
```

This entry runs display, core, DSP, transport and tool tests, production
routing and board harnesses, and the Python desk and tool-budget suites.
Each suite must report a positive test count. To run the core and tool
suites individually, use these commands.

```bash
cmake -S host -B build-host
cmake --build build-host
ctest --test-dir build-host --output-on-failure

cmake -S components/jr_tools/host -B build-tools-host
cmake --build build-tools-host
ctest --test-dir build-tools-host --output-on-failure
```

These suites intentionally have no ESP-IDF include path. Core/transport/display
code that reaches into a driver or network header fails at compile time.

### Findings & gotchas

**[2026-09-05] Windows: no compiler, and Git Bash rewrites the container paths**
A Windows desk has cmake and ninja but no `cc`/`gcc`. cmake will still
configure there when Visual Studio Build Tools are installed, and the build
then dies on the suites' GCC flags (`cl : command line error D8021: invalid
numeric argument '/Wextra'`), so the gate is `cc`/`gcc` on PATH, not "cmake
found a compiler". Without one, `host-tests.sh`
re-runs its C suites inside the `jarvisnano-hosttests` image (`gcc:14` +
cmake + ninja + python3, recipe in `scripts/host-tests.Dockerfile`, built on
first use) and runs the Python suites natively. `JR_HOST_TESTS_INNER=1` marks
the container run so it cannot recurse. The mount needed a second fix: Git Bash
(MSYS) rewrites any argument that looks like a POSIX path, so `-v "$ROOT:/w"
-w /w` reached docker as `C:/Program Files/Git/w`, and `/project` in
`build-v5.sh` became `C:/Program Files/Git/project`. `MSYS_NO_PATHCONV=1` on
the `docker run` line stops the rewrite and is inert on Linux and macOS;
`scripts/build-v5.sh` exports it for the whole script (commit `7df68ee`),
`host-tests.sh` sets it on its one `docker run`. A build directory configured
on one side of that boundary carries the other side's source path in its
`CMakeCache.txt` (`/w/...` versus the desk's `C:/` path); cmake refuses to reuse it,
so the script compares `CMAKE_HOME_DIRECTORY` and starts that directory over.

## Historical path

`scripts/bootstrap.sh`, `firmware/`, `patches/`, and the ignored `esp-claw/`
checkout preserve the pre-1.75C experiment. They are not release inputs. Its
history is indexed in [`../ARCHIVE/`](../ARCHIVE/README.md).
