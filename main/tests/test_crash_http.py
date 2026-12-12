#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check the production crash route at the ESP32-S3 24-bit cache boundary."""
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

LIMIT = 1 << 24
SIZE = 320
# Address, fixture, calls to IDF summary/reason and whether flash was read directly.
CASES = [
    (LIMIT - SIZE, "ok", (1, 1, 0)),
    (LIMIT - SIZE + 1, "ok", (0, 0, 1)),
    (LIMIT, "ok", (0, 0, 1)),
    (0x1000, "empty", (1, 1, 1)),
    (0x1000, "absent", (0, 0, 0)),
    (0x1000, "invalid", (0, 0, 0)),
    (0x1000, "zero", (0, 0, 0)),
    (LIMIT, "broken", (0, 0, 1)),
    (LIMIT, "truncated", (0, 0, 1)),
]


def run(out):
    here = Path(__file__).resolve()
    routes = (here.parents[1] / "http_routes.c").read_text(encoding="utf-8")
    start = routes.index("/* RTC slow memory is best effort.")
    production = routes[start:routes.index("/* GET /api/diag/voiceperf", start)]
    template = here.with_suffix(".c.in").read_text(encoding="utf-8")
    source, binary = out / "crash.c", out / "jr_crash_http_tests"
    source.write_text(template.replace("__PRODUCTION_HANDLER__", production), encoding="utf-8")
    subprocess.run([shutil.which("cc") or "gcc", "-std=c11", "-Wall", "-Wextra",
                    "-Werror", str(source), "-o", str(binary)], check=True)
    for addr, mode, expected in CASES:
        output = subprocess.check_output([str(binary), str(addr), mode], text=True)
        calls, body = output.split("\n", 1)
        assert tuple(map(int, calls.split())) == expected, (hex(addr), mode, calls)
        doc = json.loads(body)
        assert doc["dump_present"] is (mode != "absent"), doc
        assert doc["dump_valid"] is (mode not in ("absent", "invalid")), doc
        assert doc["dump_bytes"] == (0 if mode in ("absent", "zero") else SIZE), doc
        assert doc["rom_reset"] == 9
        assert doc["previous"] == {
            "uptime_ms": 700, "phase": "Speaking", "imu_seq": 48, "rx_frames": 0,
            "audio_chunks": 123, "rotation_deg": 90, "cpu_mhz": 160, "target_mhz": 240,
            "muted": 0, "capturing": 1, "playing": 1, "reef": 1,
        }, doc
        summary = doc["summary"]
        if mode not in ("ok", "empty"):
            assert summary is None, doc
        elif expected[2]:
            assert summary["task"] == "render" and summary["exc_pc"] == "0x42001234", doc
            assert summary["bt"] == ["0x42001234"], doc
            assert summary["panic_reason"] == ("idf" if mode == "empty" else "elf"), doc
        else:
            assert summary["task"] == "mapped" and summary["exc_pc"] == "0x42001111", doc
            assert summary["panic_reason"] == "idf", doc
    print(f"crash HTTP passed ({len(CASES)} checks)")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="jr-crash-http-") as temp:
        run(Path(temp))
