#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Sample Nano CPU and Wi-Fi policies. Never changes settings or saves raw telemetry."""

import argparse
import csv
import sys
import time
from urllib.error import URLError

import jarvisctl


def sample(index, extra=False):
    start = time.monotonic()
    c = jarvisctl.get_json("/api/cockpit", timeout=5)
    elapsed_ms = round((time.monotonic() - start) * 1000, 1)
    if extra:
        jarvisctl.get_json("/api/device/health", timeout=5)
        jarvisctl.get_json("/api/device/levels", timeout=5)
    return (index, elapsed_ms, c["voice"]["phase"], c["voice"]["privacy_paused"],
            c["power"]["usb"], c["display"]["space"], c["display"]["actual_fps"],
            c["power"]["cpu_mhz"], c["network"]["ps_level"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", help="paired Nano host, as in jarvisctl.py")
    parser.add_argument("--all", action="store_true", help="also read health and levels after each sample")
    args = parser.parse_args()
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(["sample", "cockpit_ms", "voice", "muted", "usb", "space", "fps", "cpu_mhz", "wifi_ps"])
    start = time.monotonic()
    for i in range(6):
        time.sleep(max(0, start + 4 * i - time.monotonic()))
        try:
            writer.writerow(sample(i, args.all))
        except (URLError, OSError, ValueError, KeyError, TypeError) as exc:
            sys.exit(f"Sample {i} failed ({type(exc).__name__}). Check pairing and Wi-Fi.")
        sys.stdout.flush()


if __name__ == "__main__":
    main()
