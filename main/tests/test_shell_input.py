#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run touch, tilt and voice navigation against actual display behavior.

The C template reuses the display suite's actual jr_display.c and IDF stubs.
Static policies are extracted from main.c instead of reimplementing routing.
Voice requests use the firmware's JSON parser, screen helpers and full handler.
Dispatch validation fails closed if the input loop bypasses those policies.
Generated source and binaries are temporary unless --output-dir is supplied.
"""
from pathlib import Path
import argparse
import re
import shutil
import subprocess
import sys
import tempfile


def extract_function(source: str, name: str) -> str:
    match = re.search(r"^(?:static )?(?:void|bool|int) " + re.escape(name) + r"\(", source,
                      re.MULTILINE)
    if not match:
        raise AssertionError(f"missing production helper: {name}")
    start = match.start()
    opening = source.index("{", start)
    # Ignore comments and literals while counting body braces. A future brace
    # inside a caption or comment must not silently truncate the tested body.
    tokens = re.finditer(
        r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|[{}]',
        source[opening:], re.DOTALL)
    depth = 0
    for token in tokens:
        if token.group() == "{":
            depth += 1
        elif token.group() == "}":
            depth -= 1
            if depth == 0:
                return source[start:opening + token.end()]
    raise AssertionError(f"unterminated production helper: {name}")


def validate_dispatch(source: str) -> None:
    if source.count("shell_commit_mute();") != 3:
        raise AssertionError("hold, operator hold and shade mute must supersede an earlier ARM")
    if not re.search(r"case JR_DISPLAY_ACT_START_FOCUS:\s*case JR_DISPLAY_ACT_START_BREATHE:"
                     r"\s*shell_start_preset\(shell_action, physical, \(uint32_t\)now\);", source):
        raise AssertionError("production shortcut dispatch bypasses tested policy")
    swipe_start = source.index("bool style_changed")
    feedback_start = source.index("if (style_changed)", swipe_start)
    swipe_dispatch = source[swipe_start:feedback_start]
    swipe_dispatch = re.sub(r'/\*.*?\*/|//[^\n]*', '', swipe_dispatch,
                            flags=re.DOTALL)
    # A single packed nav state is shared with BOOT and the paired API.
    if not re.search(
        r'\}\s*else\s*\{\s*shell_vertical_navigation\(iev\.direction,\s*iev\.flags\);'
        r'\s*\}\s*\Z', swipe_dispatch):
        raise AssertionError("production swipe dispatch bypasses tested policy")
    feedback_end = source.index('ESP_LOGI(TAG, "ui: nav overlay=%d"',
                                feedback_start)
    feedback = source[feedback_start:feedback_end]
    if not re.search(r'\}\s*else\s*\{\s*shell_caption_space\(\);\s*\}\s*\Z',
                     feedback):
        raise AssertionError("production swipe feedback bypasses tested policy")
    dismiss_dispatch = source[source.index("case JR_DISPLAY_ACT_DISMISS:"):
                              source.index("case JR_DISPLAY_ACT_FOCUS:")]
    if not re.fullmatch(r'case JR_DISPLAY_ACT_DISMISS:\s*shell_dismiss\(\);'
                        r'\s*break;\s*', dismiss_dispatch):
        raise AssertionError("production DISMISS dispatch bypasses tested policy")
    voice = source[source.index("static void voice_task(void *arg)"):]
    if not (voice.index("app_aquarium_sync_active();") < voice.index("app_aquarium_tick(") <
            voice.index("while (input_next(")):
        raise AssertionError("a contended Reef open must retry before the next input batch")
    events = voice[voice.index("while (input_next("):]
    if not (events.index("const bool talk_contact = shell_talk_contact(&iev);") <
            events.index("if (talk_contact) apps_scrub = false;") <
            events.index("s_consent_hold_token = physical && !talk_contact") <
            events.index("if (iev.kind == JR_INPUT_PRESS_UP)") <
            events.index("if (talk_contact) continue;") <
            events.index("if (apps_scrub || jr_display_apps_page() >= 0)") <
            events.index("if (shell_talk_input(&iev, talk_contact, jr_orch_phase(&s_app.orch), now))") <
            events.index("if (atomic_load(&s_touch_challenge_active))") <
            events.index("shell_apps_input(&iev, physical, (uint32_t)now)")):
        raise AssertionError("Talk must keep hold lifecycle and own input ahead of hidden screens")
    if not (voice.index("shell_apps_input(&iev, physical, (uint32_t)now)") <
            voice.index("const bool double_tap =") <
            voice.index("bool style_changed") < voice.index("shell_apps_tilt(")):
        raise AssertionError("launcher must own input before Home and rim, tilt only after touch")
    if not (voice.index("!app_aquarium_is_active() && jr_display_inbox_hit(") <
            voice.index("const bool double_tap =") <
            voice.index("ask: trailing tap swallowed") <
            voice.index("shell_reef_tap(&iev, physical, (uint32_t)now)") <
            voice.index("bool style_changed")):
        raise AssertionError("Reef taps must bypass generic Home and respect ask grace")
    if not re.search(r"while \(input_next\(&s_app.input, &iev\)\) \{\s*"
                     r"/\*.*?\*/\s*poll_tilt = true;\s*tilt_usable = false;", voice, re.DOTALL):
        raise AssertionError("a queued touch must invalidate pending tilt")
    if ("shell_flip_poll(fresh_imu ? &imu : NULL, (uint32_t)now);" not in voice or
            "const bool fresh_imu = shell_imu_fresh(have_imu, &imu);" not in voice or
            "const bool face_down = sim_flip > 0U || physical_face_down;" not in voice):
        raise AssertionError("only physical fresh samples may change flip privacy")
    if not re.search(r"if \(control == VOICE_CONTROL_DISARM\) \{\s*shell_owner_mute\(\);", voice):
        raise AssertionError("owner mute must supersede flip mute")


def run(root: Path, output: Path, mutation: str | None) -> int:
    source = (root / "main/main.c").read_text(encoding="utf-8")
    validate_dispatch(source)
    reef = "\n\n".join(extract_function(source, name) for name in (
        "app_aquarium_publish_locked", "app_aquarium_save_locked", "app_aquarium_feed",
        "app_aquarium_step_biome", "app_aquarium_set_biome", "app_aquarium_sync_active"))
    helpers = "\n\n".join(extract_function(source, name) for name in (
        "shell_caption_space", "shell_vertical_navigation", "shell_dismiss",
        "shell_owner_mute", "shell_commit_mute", "shell_start_preset", "imu_to_panel", "tilt_source",
        "shell_update_light", "shell_imu_fresh", "shell_flip_poll", "shell_apps_blocked",
        "shell_apps_swipe", "shell_apps_tap", "shell_apps_input", "shell_reef_tap",
        "shell_apps_tilt", "shell_stop_reply", "shell_talk_contact", "shell_talk_input"))
    app = (root / "main/app.h").read_text(encoding="utf-8")
    for typename in ("desk_mode_req_t", "voice_control_request_t"):
        end = app.index("} " + typename + ";") + len(typename) + 3
        helpers = app[app.rindex("typedef ", 0, end):end] + "\n" + helpers
    tools = (root / "main/device_tools.c").read_text(encoding="utf-8")
    if not re.search(r"else if \(set_glass\) \{\s*device_navigate\(cmd, slot, now_ms\);", tools):
        raise AssertionError("set_glass bypasses tested voice navigation")
    start = tools.index("const char *device_glass_space_name(")
    parsers = tools[start:tools.index("/* ---- NVS-persisted quick desk notes", start)]
    result = app[app.index("#define LOCAL_TOOL_ERROR_CAP"):
                 app.index("} local_tool_result_t;") + len("} local_tool_result_t;")]
    nav = (root / "main/voice_navigation.c").read_text(encoding="utf-8")
    # Use the test shell's IDF stubs and globals in place of app.h.
    assert nav.count('#include "app.h"') == 1
    helpers += "\n\n" + "\n\n".join((result, parsers, nav.replace('#include "app.h"', "")))
    call = "static void desk_mode_apply_now(const desk_mode_req_t *, uint32_t, bool);"
    helpers = helpers.replace("static void shell_start_preset(", call + "\nstatic void shell_start_preset(")
    if mutation == "detail-down-advances":
        before = "jr_display_nav_down();\n        } else if ((flags & JR_INPUT_FLAG_TOP_EDGE)"
        after = before.replace("jr_display_nav_down", "jr_display_nav_next")
        assert helpers.count(before) == 1
        helpers = helpers.replace(before, after)
    elif mutation == "dismiss-names-a-caption":
        before = "} else {\n        jr_display_nav_down();\n    }"
        after = ("} else {\n        jr_display_caption_set(" + chr(34) + "CONTROLS CLOSED" + chr(34) + ");\n"
                 "        jr_display_nav_down();\n    }")
        assert helpers.count(before) == 1, "shell_dismiss shape changed"
        helpers = helpers.replace(before, after)
    template = (root / "main/tests/test_shell_input.c.in").read_text(
        encoding="utf-8")
    # Aquarium and navigation lock stubs are deliberately separate.
    assert template.count("\n__PRODUCTION_REEF__\n") == 1
    template = template.replace("\n__PRODUCTION_REEF__\n", "\n" + reef + "\n")
    assert template.count("\n__PRODUCTION_HELPERS__\n") == 1
    output.mkdir(parents=True, exist_ok=True)
    generated = output / "test_shell_input.c"
    binary = output / "jr_main_shell_tests"
    generated.write_text(template.replace("\n__PRODUCTION_HELPERS__\n",
                                          "\n" + helpers + "\n"),
                         encoding="utf-8")
    compiler = shutil.which("cc") or shutil.which("gcc")
    if compiler is None:
        raise RuntimeError("no cc/gcc; use scripts/host-tests.sh Docker fallback")
    command = [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
               "-Wno-unused-function", "-D_GNU_SOURCE", str(generated),
               str(root / "components/jr_core/src/aquarium.c"),
               str(root / "components/jr_core/src/echo_gate.c"),
               str(root / "components/jr_core/src/timer.c"),
               str(root / "components/jr_core/src/desk_mode.c"),
               str(root / "components/jr_core/src/mood.c"),
               str(root / "components/jr_transport/vendor/cJSON/cJSON.c"),
               str(root / "components/jr_display/src/hud_render.c"),
               str(root / "components/jr_display/src/showpiece_gfx.c"),
               str(root / "components/jr_display/src/glass3_ring.c"),
               str(root / "components/jr_display/src/glass3_screens.c"),
               str(root / "components/jr_display/src/balance_wheel_data.c"),
               str(root / "components/jr_display/src/glass_font.c"),
               str(root / "components/jr_display/src/glass_draw.c"),
               str(root / "components/jr_display/src/glass_font_data.c"),
               str(root / "components/jr_display/src/glass_icon.c"),
               str(root / "components/jr_display/src/glass_icon_data.c"),
               str(root / "components/jr_display/src/companion.c")]
    for include in (
        "components/jr_display/include", "components/jr_display/src",
        "components/jr_display/tests", "components/jr_ports/include",
        "components/jr_core/include",
        "components/jr_tools/include", "components/jr_transport/vendor/cJSON",
        "components/jr_imu/include", "components/jr_probe/include",
        "components/jr_display/tests/probe/stubs",
    ):
        command += ["-I", str(root / include)]
    command += ["-lm", "-o", str(binary)]
    subprocess.run(command, check=True)
    completed = subprocess.run([str(binary)], check=False,
                               capture_output=True, text=True)
    (output / "result.txt").write_text(completed.stdout + completed.stderr,
                                      encoding="utf-8")
    sys.stdout.write(completed.stdout)
    sys.stderr.write(completed.stderr)
    return completed.returncode


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mutation", choices=(
        "detail-down-advances", "dismiss-names-a-caption"))
    parser.add_argument("--output-dir", type=Path,
                        help="retain generated source/binary/result as evidence")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    if args.output_dir is not None:
        return run(root, args.output_dir.resolve(), args.mutation)
    with tempfile.TemporaryDirectory(prefix="jr-main-shell-tests-") as scratch:
        return run(root, Path(scratch), args.mutation)


if __name__ == "__main__":
    sys.exit(main())
