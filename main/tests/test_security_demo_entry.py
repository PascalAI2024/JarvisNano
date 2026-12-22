#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Exercise the paired POST and the deferred reboot against host ports."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from test_companion_main import function


def run(root: Path, scratch: Path) -> None:
    routes = (root / "main/http_routes.c").read_text(encoding="utf-8")
    assert re.search(r'\.uri\s*=\s*"/api/security/demo"\s*,\s*\.method\s*=\s*HTTP_POST'
                     r'\s*,\s*\.handler\s*=\s*security_demo_handler\b', routes)
    demo = (root / "main/security_demo.c").read_text(encoding="utf-8")
    production = [function(demo, name) for name in (
        "static uint32_t demo_now(", "bool security_demo_request_pending(",
        "bool security_demo_request(", "void security_demo_check_request(",
    )] + [function(routes, name) for name in (
        "static bool pairing_token_required(httpd_req_t *req)\n{",
        "static bool control_intent_required(", "static esp_err_t security_demo_handler(",
    )]
    fixture = Path(__file__).with_suffix(".c.in").read_text(encoding="utf-8")
    source = scratch / "entry.c"
    source.write_text(fixture.replace("__PRODUCTION__", "\n\n".join(production)), encoding="utf-8")
    binary = scratch / "entry"
    subprocess.run([shutil.which("cc") or "gcc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-I", str(root / "main"), str(source), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="jr-security-demo-") as tmp:
        run(Path(__file__).resolve().parents[2], Path(tmp))
