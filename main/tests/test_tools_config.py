#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run the production tools-config handlers and typed storage against host ports."""
from pathlib import Path
import argparse
import re
import shutil
import subprocess
import tempfile

from test_companion_main import function


def run(root: Path, out: Path, mutate: bool = False) -> None:
    routes = (root / "main/http_routes.c").read_text(encoding="utf-8")
    entries = re.findall(r'\{\s*\.uri\s*=\s*"/api/tools/config"[^{}]*\}', routes)
    diagnostics = re.search(r"^#define JR_DEV_OPEN_DIAGNOSTICS\b.*$", routes, re.MULTILINE)
    if diagnostics is None:
        raise AssertionError("missing production diagnostic auth configuration")
    routes = diagnostics.group() + "\n" + "\n\n".join(
        function(routes, decl) for decl in (
            "static bool control_intent_required(",
            "static bool json_depth_within(",
            "static bool pairing_token_required(httpd_req_t *req)\n{",
            "static bool agent_require_auth(httpd_req_t *req)\n{",
        )
    ) + "\n" + routes[routes.index("static bool url_ends_with("):
                      routes.index("static bool agent_text_safe(")]
    routes += "\nstatic const httpd_uri_t registered[] = {\n" + ",\n".join(entries) + "\n};\n"
    if mutate:
        guard = "(saw_url ? (JR_CFG_F_JARVIS_MCP_URL | JR_CFG_F_JARVIS_MCP_KEY) : 0U)"
        if routes.count(guard) != 1:
            raise AssertionError("credential-mask mutation target changed")
        routes = routes.replace(guard, "(JR_CFG_F_JARVIS_MCP_URL | JR_CFG_F_JARVIS_MCP_KEY)")
    net = root / "components/jr_net"
    storage = (net / "src/jr_net.c").read_text(encoding="utf-8")
    table_start = storage.index("typedef struct {\n    const char *key;")
    table_end = storage.index("static EventGroupHandle_t", table_start)
    storage = storage[table_start:table_end] + storage[
        storage.index("static bool field_valid("):
        storage.index("esp_err_t jr_cfg_set(")
    ]
    template = Path(__file__).with_suffix(".c.in").read_text(encoding="utf-8")
    src = out / "tools_config.c"
    binary = out / "jr_tools_config_tests"
    (out / "esp_err.h").write_text("typedef int esp_err_t;\n", encoding="utf-8")
    src.write_text(template.replace("__PRODUCTION_STORAGE__", storage)
                   .replace("__PRODUCTION_HANDLER__", routes), encoding="utf-8")
    json = root / "components/jr_transport/vendor/cJSON"
    subprocess.run([shutil.which("cc") or "gcc", "-std=c11", "-D_POSIX_C_SOURCE=200809L",
                    "-O2", "-Wall", "-Wextra", "-Werror", "-I", str(out),
                    "-I", str(net / "include"), "-I", str(json), str(src),
                    str(json / "cJSON.c"), "-lm", "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    args = argparse.ArgumentParser()
    args.add_argument("--mutate-credential-mask", action="store_true")
    with tempfile.TemporaryDirectory(prefix="jr-tools-config-") as scratch:
        run(Path(__file__).resolve().parents[2], Path(scratch),
            args.parse_args().mutate_credential_mask)
