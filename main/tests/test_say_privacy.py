#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compile the production say endpoint and voice-task mailbox with host fakes."""
from pathlib import Path
import shutil
import subprocess
import tempfile

from test_companion_main import function


def main():
    root = Path(__file__).resolve().parents[1]
    http = (root / "http_routes.c").read_text(encoding="utf-8")
    voice = (root / "main.c").read_text(encoding="utf-8")
    start = voice.index("/* 3) diag say-mailbox")
    end = voice.index("/* 4) mic uplink", start)
    production = [
        function(http, "static int hex_nibble("),
        function(http, "static bool url_decode_in_place("),
        function(http, "static esp_err_t say_get_handler("),
        function(voice, "static bool owner_speaker_muted("),
        "static void poll_mailbox(void) { char say[200];",
        voice[start:end],
        "}",
    ]
    template = Path(__file__).with_suffix(".c.in").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="jr-say-privacy-") as scratch:
        path = Path(scratch)
        source, binary = path / "test.c", path / "test"
        source.write_text(template.replace("__PRODUCTION__", "\n".join(production)), encoding="utf-8")
        subprocess.run([shutil.which("cc") or "gcc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                        str(source), "-o", str(binary)], check=True)
        return subprocess.run([str(binary)]).returncode


if __name__ == "__main__":
    raise SystemExit(main())
