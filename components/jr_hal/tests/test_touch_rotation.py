#!/usr/bin/env python3
"""Run the CST9217 gesture worker with scripted post-mirror panel samples."""
from pathlib import Path
import shutil
import subprocess
import tempfile


def main():
    root = Path(__file__).resolve().parents[3]
    source = (root / "components/jr_hal/src/input_touch.c").read_text(encoding="utf-8")
    # Keep the worker, classifiers, queue publication and injection intact.
    # The host fixture supplies the IDF driver, timer, IRQ and queue operations.
    code = (source[source.index("#define TOUCH_EVENT_QUEUE_LEN"):
                   source.index("static esp_lcd_touch_handle_t touch_resolve_board_handle(")]
            + source[source.index("static void touch_worker("):
                     source.index("static bool hal_input_poll(")]
            + source[source.index("esp_err_t jr_hal_input_inject("):])
    template = Path(__file__).with_suffix(".c.in").read_text(encoding="utf-8")
    compiler = shutil.which("cc") or shutil.which("gcc")
    if not compiler:
        raise RuntimeError("no C compiler; use scripts/host-tests.sh Docker fallback")
    with tempfile.TemporaryDirectory(prefix="jr-touch-rotation-") as scratch:
        path = Path(scratch)
        (path / "test.c").write_text(template.replace("__PRODUCTION__", code), encoding="utf-8")
        binary = path / "test"
        subprocess.run([compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-I", str(root / "components/jr_ports/include"),
                        str(path / "test.c"), "-o", str(binary)], check=True)
        return subprocess.run([str(binary)], timeout=10).returncode


if __name__ == "__main__":
    raise SystemExit(main())
