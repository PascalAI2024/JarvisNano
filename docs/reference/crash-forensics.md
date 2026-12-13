# Crash forensics

**What it is** — The reset reason read at boot plus the ESP-IDF flash coredump (`espcoredump`, IDF v5.5.6, ELF format, partition `coredump`, 64 KiB), exposed over HTTP so an unexplained restart can be read after the fact.

**How we use it here** — `crash_note_boot()` (`main/http_routes.c`) logs `boot: reset reason=<name>` as the first line of `app_main` and `/api/device/health` carries it as `"reset"`. `GET /api/diag/crash` reports the reset reason and the stored dump's summary. Nothing erases the dump except an explicit `POST /api/diag/crash?clear=1`: the dump survives OTA and reboots, so read it before clearing.

---

## Reading a restart

| Evidence | What it tells you |
| --- | --- |
| `reset` and `rom_reset` | ESP-IDF classification and the raw CPU 0 reset code for this boot |
| `previous` | Last intact voice task sample before a panic or watchdog, when RTC memory survives |
| `summary.elf_sha` | Which binary produced the flash dump. Compare with `fw.elf_sha` from health before attributing an error |

The [voice loop](../../main/main.c) calls `crash_checkpoint()` to record its
phase, counters, microphone and playback flags, CPU gears, IMU sequence
and Reef state. New samples report zero in `previous.rotation_deg`.
Earlier reports can contain the screen angle from that build.
The [two RTC slots](../../main/http_routes.c#L1066) use 80 bytes in total.
The newer intact sample wins. Boot discards both slots after reading, ignores
samples from other builds and returns `null` when there is no usable sample.
There are no audio samples, transcripts or flash writes in this path.

A sample describes recent activity. It cannot identify the interrupted
instruction. An [interrupt watchdog](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/system/wdts.html#interrupt-watchdog-timer-iwdt)
can reset the chip before a fresh dump reaches flash. A previous dump may
even have the same build ID. Save the reset report before rebooting again.

### 2026-12-12 on-device check

| Check | Result |
| --- | --- |
| Before update | `int_wdt` during reported speech. The stored 34,596-byte dump came from a different image. No matching backtrace. |
| After OTA | `sw`, ROM code 12, `previous` null. The running image matched the build and passed validation. |
| Home and Reef under load | Three synthetic echo cancellation and wake-word runs per scene during rotation. No reset or display transfer error. |

The stress check used `POST /api/diag/voiceperf?bench=1` during the
[rotation preview](../evidence/rotation-preview-2026-12-12.svg) in build
[`4f950d4`](https://github.com/PascalAI2024/JarvisNano/blob/4f950d4689437d649f9f672d85aef64028dd82f8/docs/reference/display-emote-gfx.md#L11).
The preview has since been removed.
Microphone capture remained off. This check covers concurrent rendering and
audio processing only. The live conversation failure remains unconfirmed.

## Routes

| Route | Auth | Result |
|-------|------|--------|
| `GET /api/device/health` | as before | new key `reset` |
| `GET /api/diag/crash` | agent auth, read-only | JSON below |
| `GET /api/diag/coredump.bin` | agent auth, read-only | raw stored image, 4 KB chunks; 404 when absent |
| `POST /api/diag/crash?clear=1` | agent auth + `X-JarvisNano-Control: 1` | `esp_core_dump_image_erase()` |

`/api/diag/crash` keys: `reset`, `rom_reset`, `previous`, `dump_present`, `dump_valid`, `dump_bytes`, `summary`. `summary` is `null` without a valid dump, else: `task`, `exc_pc`, `exc_cause`, `exc_vaddr`, `elf_sha`, `version`, `bt_corrupted`, `bt_depth`, `bt` (hex strings, at most 16).

Reset names: poweron, ext, sw, panic, int_wdt, task_wdt, wdt, deepsleep, brownout, sdio, usb, jtag, unknown.

Host side: `scripts/jarvisctl.py crash` (summary), `crash dump [out.bin]` (raw image), `crash clear`.

## Turning a backtrace into lines

Run `python scripts/jarvisctl.py crash decode` first. It prints the last reset and any retained sample separately from the dump, then compares the dump with the running image if health is available. It checks the reported SHA prefix against the contents of archived ELF files and the local build. If the prefix is ambiguous, pass `--elf PATH` for the exact build. A **different build** label in a flight report means the dump belongs to another firmware image. It survives a successful update.

Use the ELF from the exact build that crashed. Compare `elf_sha` with the prefix of the build's `esp_app_desc` ELF SHA. Another build can produce plausible but wrong line numbers. Run the command below in the matching IDF image, currently `espressif/idf:v5.5.6`.

```
xtensa-esp32s3-elf-addr2line -pfiaC -e build/jarvisrobot_v5.elf <exc_pc> <bt...>
```

If the short report ends at `panic_abort`, run `python scripts/jarvisctl.py crash decode --full`. This requires a matching ELF and a local Docker engine. The CLI streams the paired dump into a temporary filesystem inside a container with networking disabled. Its stack listing shows only function names and source lines for the crashed task. Keep raw dumps private. They can contain application data.

---

## Findings & gotchas

**[2026-12-12] Reading a dump above 16 MiB**

On the 1.75C, the dump starts at `0x1000000`, just outside the default
24-bit cache window. Both IDF summary helpers try to map that memory.
The Nano checks the image checksum first, then reads the ELF notes and
task name directly from the partition when the image falls outside the
window. This leaves the dump in place. The short backtrace can contain
only the fault PC. Use `crash decode --full` for the call stack.

See `main/http_routes.c` (`crash_can_map`, `crash_parse_elf_fallback`) and
the pinned IDF 5.5.6 sources in `components/spi_flash/flash_mmap.c:268`
and `components/espcoredump/src/core_dump_elf.c:918`.

**[2026-11-11] Heap, not stack**
`esp_core_dump_summary_t` (about 300 bytes with the Xtensa extra info) and the JSON buffer are PSRAM allocations: the httpd task has about 1500 bytes of free stack.

**[2026-11-11] The summary needs no new Kconfig**
`esp_core_dump_get_summary()` is compiled when `CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH` and `CONFIG_ESP_COREDUMP_DATA_FORMAT_ELF` are both set, which `sdkconfig.defaults:123` already does. `elf_sha` is `CONFIG_APP_RETRIEVE_LEN_ELF_SHA` (9) characters.

**[2026-11-11] Reset reason is not a crash proof**
`panic`, `int_wdt`, `task_wdt` and `brownout` point at a fault; `sw` is `esp_restart`, `deepsleep` a wake. A dump in flash may predate the current boot: compare `elf_sha` and the device uptime before trusting it.

---

## Primary sources

| Source | Notes |
|--------|-------|
| `main/http_routes.c` (`crash_get_handler`, `crash_clear_handler`, `coredump_bin_handler`) | the routes |
| `sdkconfig.defaults:123` | coredump to flash, ELF format |
| `partitions_32MB.csv:20` | the 64 KiB `coredump` partition |
| IDF `components/espcoredump/include/esp_core_dump.h` | summary and image API |

## Open questions

- Not exercised on a device: whether the 64 KiB partition holds a full dump of this firmware, and what the real summary reads.

## See also

- [build-toolchain.md](./build-toolchain.md) — the Docker build that produces the ELF.

## The PMIC's own record (added 2026-11-11)

`/api/diag/crash` also carries `pmic_ok`, `pmic_on` and `pmic_off`: AXP2101
registers 0x20 (power-on source) and 0x21 (power-off source), raw, read by
`jr_power_boot_status` (`components/jr_power/src/jr_power.c`). A restart the
PMIC did not cause leaves them as they were, so `reset` and these two together
separate a PMIC shutdown (`reset` = `poweron`, `pmic_off` says why) from a
brownout or watchdog inside the ESP32 (`reset` names it, the PMIC record is
old). Bit names per XPowersLib (not fetch-verified): on, bit 0 power key,
bit 2 VBUS inserted; off, bit 0 key held, bit 1 software, bit 3 system
under-voltage, bit 7 over-temperature. First reading on the device: on 0x01,
off 0x02, no dump stored.
