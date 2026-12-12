#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compile the production aquarium POST, coordinate parser and both guards."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from test_companion_main import function


def run(root: Path, out: Path) -> None:
    routes = (root / "main/http_routes.c").read_text(encoding="utf-8")
    if not re.search(r'\.uri\s*=\s*"/api/aquarium"\s*,\s*\.method\s*=\s*HTTP_POST'
                     r'\s*,\s*\.handler\s*=\s*aquarium_post_handler\b', routes):
        raise AssertionError("missing aquarium POST registration")
    declarations = (
        "static int hex_nibble(",
        "static bool url_decode_in_place(",
        "static bool pairing_token_required(httpd_req_t *req)\n{",
        "static bool agent_require_auth(httpd_req_t *req)\n{",
        "static bool control_intent_required(",
        "static bool aquarium_feed_point(",
        "static esp_err_t aquarium_post_handler(",
    )
    diagnostics = re.findall(r"^#define JR_DEV_OPEN_DIAGNOSTICS\b.*$", routes, re.MULTILINE)
    if len(diagnostics) != 1:
        raise AssertionError("missing or ambiguous diagnostic auth configuration")
    production = diagnostics[0] + "\n" + "\n\n".join(function(routes, decl) for decl in declarations)
    template = Path(__file__).with_suffix(".c.in").read_text(encoding="utf-8")
    source = out / "aquarium_http.c"
    binary = out / "jr_aquarium_http_tests"
    source.write_text(template.replace("__PRODUCTION_HANDLER__", production), encoding="utf-8")
    core = root / "components/jr_core"
    subprocess.run([shutil.which("cc") or "gcc", "-std=c11", "-O2", "-Wall", "-Wextra",
                    "-Werror", "-I", str(core / "include"), "-I", str(root / "main"), str(source),
                    str(core / "src/aquarium.c"), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="jr-aquarium-http-") as scratch:
        run(Path(__file__).resolve().parents[2], Path(scratch))
