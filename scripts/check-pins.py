#!/usr/bin/env python3
"""Check the release manifests, build recipe and resolved ESP32-S3 graph offline."""
from __future__ import annotations

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DISPLAY_COMPONENTS = ("espressif/esp_lcd_co5300", "espressif2022/esp_emote_gfx")


def manifest_pins(path: str) -> dict[str, str]:
    """Read our flat, quoted dependency declarations without requiring PyYAML."""
    pins = {}
    for line in (ROOT / path).read_text(encoding="utf-8").splitlines():
        line = line.partition("#")[0].rstrip()
        if not line or line == "dependencies:":
            continue
        match = re.fullmatch(
            r'''  ([\w./-]+):\s+(["'])(==|>=)(\d+\.\d+\.\d+(?:~\d+)?)\2''', line
        )
        if not match:
            raise SystemExit(f"{path}: expected a quoted version pin, got {line!r}")
        name, _, operator, version = match.groups()
        if name in pins or operator != (">=" if name == "idf" else "=="):
            raise SystemExit(f"{path}: duplicate or invalid pin for {name}")
        pins[name] = version
    return pins


def check_lock(expected: dict[str, str]) -> None:
    path = ROOT / "dependencies.lock"
    if not path.is_file():
        raise SystemExit("missing root dependencies.lock, restore the reviewed release lock")
    text = path.read_text(encoding="utf-8")
    if not re.search(r"^target: esp32s3$", text, re.MULTILINE):
        raise SystemExit("dependencies.lock: expected target esp32s3")
    graph, _, metadata = text.partition("\ndirect_dependencies:\n")
    direct = re.findall(r"^- ([\w./-]+)$", metadata, re.MULTILINE)
    if sorted(direct) != sorted(expected):
        raise SystemExit("dependencies.lock: direct dependencies differ from main/idf_component.yml")
    # Four spaces select resolved versions, skipping nested registry constraints.
    versions = {}
    name = None
    for line in graph.splitlines():
        if match := re.fullmatch(r"  ([\w./-]+):", line):
            name = match.group(1)
        elif name and line.startswith("    version:"):
            if name in versions:
                raise SystemExit(f"dependencies.lock: duplicate resolved version for {name}")
            versions[name] = line.partition(":")[2].strip().strip("'\"")
    for name, version in expected.items():
        if versions.get(name) != version:
            raise SystemExit(f"dependencies.lock: expected {name} {version}, "
                             f"got {versions.get(name, 'missing')}")


def main() -> int:
    pins = {}
    for line in (ROOT / "tools/idf-pins.txt").read_text(encoding="utf-8").splitlines():
        match = re.match(r"^([\w./-]+)\s+==\s+([^\s#]+)", line)
        if match:
            if match[1] in pins:
                raise SystemExit(f"tools/idf-pins.txt: duplicate pin for {match[1]}")
            pins[match[1]] = match[2].removeprefix("v")

    expected = manifest_pins("main/idf_component.yml")
    display = manifest_pins("components/jr_display/idf_component.yml")
    for name in sorted({"idf", *DISPLAY_COMPONENTS, *display}):
        if name not in expected or display.get(name) != expected[name]:
            raise SystemExit(f"jr_display: missing or mismatched {name} pin vs main")

    build = (ROOT / "scripts/build-v5.sh").read_text(encoding="utf-8")
    idf = re.search(r'^\s*IMAGE=.*espressif/idf:v(\d+\.\d+\.\d+)\b', build, re.MULTILINE)
    if not idf:
        raise SystemExit("could not resolve ESP-IDF image from build-v5.sh")
    sdk = idf[1]
    minimum = expected.pop("idf")
    if tuple(map(int, sdk.split("."))) < tuple(map(int, minimum.split("."))):
        raise SystemExit(f"ESP-IDF {sdk} below manifest minimum {minimum}")
    check_lock({"idf": sdk, **expected})
    expected["esp-idf"] = sdk
    installs = re.findall(r"^python -m pip install .+$", build, re.MULTILINE)
    for tool in ("idf-component-manager", "esp-bmgr-assist"):
        versions = [re.search(rf'{tool}==(\d+\.\d+\.\d+)"', line) for line in installs]
        if not versions or not all(versions) or len({v[1] for v in versions}) != 1:
            raise SystemExit(f"missing or conflicting {tool} pins in build-v5.sh")
        expected[tool] = versions[0][1]

    if pins != expected:
        missing = sorted(set(expected) - set(pins))
        extra = sorted(set(pins) - set(expected))
        changed = sorted(
            name for name in set(pins) & set(expected)
            if pins[name] != expected[name]
        )
        details = []
        if missing:
            details.append("missing=" + ",".join(missing))
        if extra:
            details.append("extra=" + ",".join(extra))
        if changed:
            details.append(
                "changed=" + ",".join(
                    f"{name}:{pins[name]}!={expected[name]}" for name in changed
                )
            )
        raise SystemExit("tool pin drift: " + " ".join(details))

    print(f"tool pins synchronized ({len(pins)} entries), esp32s3 lock verified")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
