#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compile the real jr_power.c and charge.c against a fake AXP2101 on I2C.

The fake logs every transaction and can stop answering from the Nth one, so
chip present, chip missing and chip failing halfway run on the host.

--source-root DIR tests the jr_power sources of another checkout (used to show
that the cases fail on the code before the fix).
"""
from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]

# ESP-IDF headers jr_power.c includes; the test file declares what they provide.
STUB_HEADERS = (
    "esp_err.h", "esp_board_manager.h", "esp_log.h", "esp_timer.h",
    "esp_heap_caps.h", "driver/i2c_master.h", "freertos/FreeRTOS.h",
    "freertos/idf_additions.h", "freertos/semphr.h", "freertos/task.h",
)


def build_and_run(source_root: Path, output: Path) -> int:
    compiler = shutil.which("cc") or shutil.which("gcc")
    if not compiler:
        raise RuntimeError("no cc/gcc; use scripts/host-tests.sh Docker fallback")
    component = source_root / "components/jr_power"
    stubs = output / "stubs"
    for name in STUB_HEADERS:
        header = stubs / name
        header.parent.mkdir(parents=True, exist_ok=True)
        header.write_text('#pragma once\n#include "fake_idf.h"\n', encoding="utf-8")
    template = (HERE / "test_power_bringup.c.in").read_text(encoding="utf-8")
    generated = output / "test_power_bringup.c"
    binary = output / "jr_power_bringup_tests"
    generated.write_text(
        template.replace("__PRODUCTION_SOURCE__",
                         (component / "src/jr_power.c").read_text(encoding="utf-8")),
        encoding="utf-8")
    command = [compiler, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror",
               "-Wno-unused-function", "-Wno-unused-parameter",
               "-I", str(HERE), "-I", str(stubs),
               "-I", str(component / "include"),
               "-I", str(source_root / "components/jr_probe/include"),
               str(generated), str(component / "src/charge.c"), "-o", str(binary)]
    header = (component / "include/jr_power/jr_power.h").read_text(encoding="utf-8")
    if "absent;" in header:
        command.append("-DJR_HAS_ABSENT")
    subprocess.run(command, check=True)
    failed = 0
    checks = 0
    # One process per case: jr_power.c keeps its state in file statics.
    cases = subprocess.run([str(binary), "--list"], check=True, text=True,
                           capture_output=True).stdout.split()
    for case in cases:
        result = subprocess.run([str(binary), case], text=True, capture_output=True)
        sys.stdout.write(result.stdout)
        sys.stderr.write(result.stderr)
        if result.returncode != 0:
            failed += 1
            print(f"FAIL: case {case}", file=sys.stderr)
        else:
            checks += int(result.stdout.split("checks=")[1].split()[0])
    if failed:
        print(f"{failed} failure(s) of {len(cases)} checks")
        return 1
    print(f"power bringup passed ({checks} checks)")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-root", type=Path, default=ROOT)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="jr-power-bringup-") as scratch:
        return build_and_run(args.source_root.resolve(), Path(scratch))


if __name__ == "__main__":
    sys.exit(main())
