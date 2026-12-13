#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Exercise character persistence, the voice catalog and the local face tool."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from test_companion_main import function


def run(root: Path, out: Path) -> None:
    main = (root / "main/main.c").read_text(encoding="utf-8")
    app = (root / "main/app.h").read_text(encoding="utf-8")
    tools = (root / "main/device_tools.c").read_text(encoding="utf-8")
    display = (root / "components/jr_display/src/jr_display.c").read_text(encoding="utf-8")
    dispatch = function(tools, "bool device_try_local_tool(")
    assert 'strcmp(cmd->tool_name, "show_expression") == 0' in dispatch
    assert "!expression" in dispatch[:dispatch.index("device_tool_queue_slot(")]
    assert "device_show_expression(cmd, slot, now_ms);" in function(dispatch, "if (expression) {")
    status = function(dispatch, "if (dev_status) {")
    assert r'\"character\":\"%s\"' in status
    assert "jr_display_character_name(jr_display_character())" in status
    assert "jr_display_character_set(jr_settings_load_character());" in function(main, "void app_main(void)")
    assert "a->cfg.fn_count = DEVICE_TOOL_DECL_COUNT - (app_auto_depth() ? 0U : 1U);" in main
    production = [
        re.search(r"^#define DEVICE_TOOL_DECL_COUNT .*", app, re.M).group(),
        app[app.index("#define LOCAL_TOOL_ERROR_CAP"):app.index("} local_tool_result_t;")] +
        "} local_tool_result_t;",
        app[app.index("#define BRAIN_SESSION_CAP"):app.index("} brain_surface_state_t;")] +
        "} brain_surface_state_t;",
        "static brain_surface_state_t s_brain_surface;",
        function(main, "const jr_gemini_fn_decl_t s_device_tool_fns[] =") + ";",
        main[main.index("#define SYS_INSTR_CAP"):main.index("static void *cjson_psram_malloc(")],
        function(main, "static uint8_t jr_settings_load_character("),
        function(main, "static esp_err_t jr_settings_save_character("),
        function(main, "bool shell_set_character("),
        display[display.index("static _Atomic uint32_t s_character;"):
                display.index("int jr_display_character_index(")],
        function(display, "int jr_display_character_index("),
        function(tools, "bool device_parse_watch_style("),
        function(tools, "static bool voice_expression_name("),
        function(tools, "static bool voice_expression_available("),
        function(tools, "static void device_show_expression("),
    ]
    template = Path(__file__).with_suffix(".c.in").read_text(encoding="utf-8")
    source, binary = out / "faces.c", out / "faces"
    source.write_text(template.replace("__PRODUCTION__", "\n\n".join(production)), encoding="utf-8")
    components = root / "components"
    includes = ["jr_tools/host/stubs", "jr_transport/vendor/cJSON", "jr_transport/include",
                "jr_tools/include", "jr_ports/include", "jr_core/include", "jr_display/include"]
    sources = ["jr_transport/src/gemini_live.c", "jr_transport/vendor/cJSON/cJSON.c",
               "jr_core/src/monitors.c", "jr_core/src/session.c", "jr_core/src/tool_policy.c"]
    subprocess.run([shutil.which("cc") or "gcc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    *(f"-I{components / folder}" for folder in includes), str(source),
                    *(str(components / name) for name in sources), "-lm", "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="jr-voice-face-") as scratch:
        run(Path(__file__).resolve().parents[2], Path(scratch))
