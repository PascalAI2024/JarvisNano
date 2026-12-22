#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compile the device's real dispatch, approval and Brain input handlers."""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from test_board_gate import extract_function


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--mutation', choices=['allow-synthetic'])
    parser.add_argument('--notice-case', choices=['tap', 'panic', 'expiry', 'lit',
                                                   'preempt', 'seen', 'paired', 'start'])
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    app = (root / 'main/app.h').read_text()
    device = (root / 'main/device_tools.c').read_text()
    routes = (root / 'main/http_routes.c').read_text()
    main_source = (root / 'main/main.c').read_text()
    navigation = (root / 'main/voice_navigation.c').read_text()
    declarations = '\n'.join(re.findall(
        r'^#define (?:BRAIN_\w+|LOCAL_TOOL_(?:RESULT|ERROR)_CAP|TOOL_CONSENT_TIMEOUT_MS|SPOKEN_JOB_APPROVAL_MS|BOARD_SAY_CAP)\s+[^\n]+', app, re.M))
    for typedef in ('local_tool_result_t', 'pending_tool_consent_t', 'device_tool_diag_t',
                    'brain_surface_state_t', 'brain_action_event_t', 'tool_consent_outcome_t'):
        declarations += '\n' + re.search(
            r'typedef (?:struct|enum) \{[^{}]*?\} ' + typedef + ';', app).group()
    helpers = '\n'.join(extract_function(device, signature) for signature in (
        'static local_tool_result_t *device_tool_queue_slot(', 'static void device_tool_queue_error(',
        'void device_tool_queue_local_error(',
        'static bool device_show_job_notice_locked(const char *title, const char *body,\n'
        '                                          uint32_t expires_ms)\n{',
        'static void device_job_notice_tick(', 'static bool device_job_voice_open(jr_app_t *a)\n{',
        'static void device_spoken_job_result(', 'void device_tool_resolve_consent_locked(',
        'static bool spoken_job_json_has_nul(', 'bool device_tool_present_consent(',
        'bool device_tool_cancel_pending_consent(', 'void device_tool_abort_pending_consent('))
    notices_start = device.index('typedef struct {\n    const char *title;\n    const char *body;\n    const char *say;')
    notices = device[notices_start:device.index('static bool device_job_voice_open(', notices_start)]
    handlers = '\n'.join(extract_function(routes, signature) for signature in (
        'static void brain_surface_expire_locked(', 'void brain_surface_expire(',
        'bool brain_surface_commit_consent_allow(', 'bool brain_surface_handle_tap(',
        'void panic_home_clear_glass(', 'static esp_err_t brain_inbox_handler('))
    board_start = device.index("/* ---- THE BOARD:")
    board = device[board_start:device.index("void board_maybe_poll(", board_start)]
    # The fixed close helper is absent on the baseline used for the red run.
    close_signature = 'void brain_surface_dismiss_locked(void)\n{'
    if close_signature in routes:
        declarations += '\nvoid brain_surface_dismiss_locked(void);\n'
        handlers = '\n' + extract_function(routes, close_signature) + '\n' + handlers
    handlers += '\n' + extract_function(navigation, 'static bool navigation_busy(')
    if args.mutation:
        # Remove both layers of the provenance check but leave token/age gates.
        for old, new in (('(!physical || !jr_display_consent_token(emitted_ms))',
                          '(!jr_display_consent_token(emitted_ms))'),
                         ('!physical || (int32_t)(emitted_ms - s_tool_consent.presented_ms)',
                          '(int32_t)(emitted_ms - s_tool_consent.presented_ms)')):
            assert handlers.count(old) == 1
            handlers = handlers.replace(old, new)
    start = main_source.index('    case JR_CMD_DISPATCH_TOOL_CALL: {')
    dispatch = main_source[start:main_source.index('        /* Glass 3.7:', start)]
    template = Path(__file__).with_suffix('.c.in').read_text()
    generated = (template.replace('__TYPES__', declarations)
                 .replace('__PRODUCTION__', notices + helpers + '\n' + board + handlers)
                 .replace('__DISPATCH__', dispatch))
    compiler = shutil.which('cc') or shutil.which('gcc')
    assert compiler, 'C compiler required'
    components = root / 'components'
    json = components / 'jr_transport/vendor/cJSON'
    with tempfile.TemporaryDirectory(prefix='jr-spoken-jobs-') as temp:
        src, exe = Path(temp) / 'test.c', Path(temp) / 'test'
        src.write_text(generated)
        command = [compiler, '-std=c11', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror', '-Wno-sign-compare',
                   str(src), str(json / 'cJSON.c'), '-I', str(json),
                   '-I', str(components / 'jr_tools/host/stubs')]
        for name in ('jr_ports', 'jr_core', 'jr_display', 'jr_tools'):
            command.extend(('-I', str(components / name / 'include')))
        subprocess.run(command + ['-lm', '-o', str(exe)], check=True)
        case = [args.notice_case] if args.notice_case else []
        return subprocess.run([str(exe), *case], timeout=10).returncode


if __name__ == '__main__':
    raise SystemExit(main())
