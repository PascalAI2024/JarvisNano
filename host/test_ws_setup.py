#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run the real framer, device send path and managed fragment writer with a fake socket."""
import argparse
import importlib.util
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument('--source', type=Path, default=root,
                    help='compile the framer and device adapter from another revision')
args = parser.parse_args()
components = args.source.resolve() / 'components'
transport = components / 'jr_transport'
device = (transport / 'src/gemini_device_ws.c').read_text()


def between(start, end):
    i = device.index(start)
    return device[i:device.index(end, i)]


spec = importlib.util.spec_from_file_location('managed_patch', root / 'scripts/patch-v5-managed.py')
patch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(patch)
with tempfile.TemporaryDirectory() as scratch:
    scratch = Path(scratch)
    (scratch / 'production.inc').write_text(
        between('#define JR_WS_DEV_SEND_TO_MS', '/* A reassembled inbound') +
        between('static struct {\n    esp_websocket_client_handle_t', 'static void *rx_alloc') +
        patch.SETUP_SEND +
        between('static void dev_close', 'static int dev_recv_frame'))
    source = scratch / 'test.c'
    source.write_text((root / 'host/test_ws_setup.c.in').read_text())
    binary = scratch / 'test'
    argv = shlex.split(os.environ.get('CC', 'cc')) + ['-std=c11', '-Wall', '-Wextra', '-Werror']
    for include in (transport / 'include', transport / 'src', transport / 'vendor/cJSON',
                    components / 'jr_ports/include', components / 'jr_core/include'):
        argv += ['-I', str(include)]
    core_sources = components / 'jr_core/src'
    subprocess.run(argv + [str(source), str(transport / 'src/gemini_live.c'),
                            str(transport / 'vendor/cJSON/cJSON.c'),
                            str(core_sources / 'monitors.c'), str(core_sources / 'session.c'),
                            str(core_sources / 'tool_policy.c'), '-lm', '-o', str(binary)],
                   check=True)
    raise SystemExit(subprocess.run([binary]).returncode)
