#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run the production gateway POST and response parser against fake sockets."""
from pathlib import Path
import shutil
import subprocess
import tempfile

from test_board_gate import extract_function


def main():
    root = Path(__file__).resolve().parents[2]
    components = root / 'components'
    tools = components / 'jr_tools'
    source = (tools / 'src/jr_tools.c').read_text()
    types = source[source.index('typedef struct {\n    uint32_t call_id;'):
                   source.index('} owned_job_t;') + len('} owned_job_t;')]
    handlers = '\n'.join(extract_function(source, f) for f in (
        'static jr_tool_status_t receive_mcp_body(', 'static char *build_request_body(',
        'static jr_tool_status_t post_tool('))
    template = Path(__file__).with_suffix('.c.in').read_text()
    compiler = shutil.which('cc') or shutil.which('gcc')
    assert compiler, 'C compiler required'
    json = components / 'jr_transport/vendor/cJSON'
    with tempfile.TemporaryDirectory(prefix='jr-spoken-transport-') as temp:
        path, exe = Path(temp) / 'test.c', Path(temp) / 'test'
        path.write_text(template.replace('__OWNED_JOB__', types).replace('__PRODUCTION__', handlers))
        subprocess.run([compiler, '-std=c11', '-Wall', '-Wextra', '-Werror', '-D_GNU_SOURCE',
                        '-I', str(tools / 'include'), '-I', str(tools / 'host/stubs'),
                        '-I', str(components / 'jr_core/include'), '-I', str(json), str(path),
                        str(tools / 'src/jr_tools_templates.c'), str(json / 'cJSON.c'),
                        '-lm', '-o', str(exe)], check=True)
        return subprocess.run([str(exe)], timeout=10).returncode


if __name__ == '__main__':
    raise SystemExit(main())
