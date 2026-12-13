#!/usr/bin/env python3
"""Build one offline HTML file from the real Command Deck and sample frames.

Requires Python 3, Pillow and NumPy. For a fresh render, prepare the same local
Docker image used by scripts/glass-preview.py (from the repository root):

    docker build -t jarvisnano-hosttests -f scripts/host-tests.Dockerfile .
    python scripts/preview-deck.py --work .build_logs/deck --out .build_logs/Command-Deck.html

Add --build-wasm for a live aquarium (local clang --target=wasm32 and wasm-ld).
Omit both WASM flags to use recorded aquarium frames. Repackage cached renders
without Docker or clang:

    python scripts/preview-deck.py --work .build_logs/deck --reuse --wasm .build_logs/deck/aquarium.wasm

Open the result in a browser with DecompressionStream support. The Voice,
Apps, Update and Expressions tours play locally on demand. No device, pairing key,
server or external assets are needed.
"""

import argparse
import base64
import gzip
import json
import re
import runpy
import subprocess
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
PREVIEW = ROOT / "scripts" / "preview"
DISPLAY = ROOT / "components" / "jr_display"
PROBE = DISPLAY / "tests" / "probe"
INTERACTIONS = PROBE / "preview" / "interactions.script"
WIDTH = 466
FRAME_BYTES = WIDTH * WIDTH * 3
CHARACTERS = ("cyber", "vintage", "clay", "nova", "ruby", "vega", "iris")
PORTRAITS = {"home-" + skin: skin for skin in CHARACTERS[1:]}
SCENES = (
    "home", "watch-jarvis", "watch-diver", "watch-dress", "watch-pilot",
    "watch-minimal", "watch-future", "watch-skeleton", "watch-celestial",
    "weather", "status-74", "desk", "activity", *PORTRAITS,
)
# Each scene settles for 400 ms at 10 fps. The interaction sequence runs at 24 fps.
SCENE_KEYS = {"home": "jarvis", "status-74": "status"}
MOMENTS = {"shade": 57, "reef": 88, "bite": 110, "bubbles": 161, "abyss": 200, "koi": 235}


def render(work):
    glass = runpy.run_path(str(ROOT / "scripts" / "glass-preview.py"))
    scenes = work / "scenes.script"
    scenes.write_text("".join(
        f"scene {'home' if name in PORTRAITS else name}\n"
        f"set character {PORTRAITS.get(name, 'cyber')}\n"
        "set glass auto\nset mute on\nset holo on\nset face muted\nwait 400\n"
        for name in SCENES
    ), encoding="ascii")
    glass["prepare_backgrounds"](work)
    glass["build"](work)
    glass["run_script"](work, scenes, 10, "scenes")
    glass["run_script"](work, INTERACTIONS, 24, "interactions")


def compile_wasm(work):
    wasm = work / "aquarium.wasm"
    src = PREVIEW / "wasm"
    subprocess.run([
        "clang", "--target=wasm32", "-std=c11", "-Oz", "-ffreestanding",
        "-flto", "-nostdlib", "-mbulk-memory",
        "-I", src, "-I", DISPLAY / "include", "-I", DISPLAY / "src",
        "-I", ROOT / "components" / "jr_ports" / "include", "-I", PROBE / "stubs",
        "-Wl,--no-entry,--export-memory,--strip-all",
        "-Wl,--export=step,--export=tap,--export=shake",
        DISPLAY / "src" / "aquarium_gfx.c", src / "bridge.c", "-o", wasm,
    ], check=True)
    return wasm


def encode_frame(rgb):
    """Match the RGB565 byte order returned by the firmware snapshot route."""
    a = np.asarray(rgb, dtype=np.uint16)
    if a.shape != (WIDTH, WIDTH, 3):
        raise ValueError(f"expected a {WIDTH}x{WIDTH} RGB frame, got {a.shape}")
    pixels = ((a[..., 0] >> 3) << 11) | ((a[..., 1] >> 2) << 5) | (a[..., 2] >> 3)
    compressed = gzip.compress(pixels.astype(">u2").tobytes(), compresslevel=3, mtime=0)
    return base64.b64encode(compressed).decode("ascii")


def samples(work):
    frames = {}
    scenes = {SCENE_KEYS.get(name, name): 4 * i + 3 for i, name in enumerate(SCENES)}
    for filename, indices in (("scenes.rgb", scenes), ("interactions.rgb", MOMENTS)):
        path = work / filename
        count, remainder = divmod(path.stat().st_size, FRAME_BYTES)
        if remainder or count <= max(indices.values()) or (indices is scenes and count != 4 * len(SCENES)):
            raise ValueError(f"{path} has an unexpected frame count or size. Render again without --reuse.")
        with path.open("rb") as raw:
            for key, index in indices.items():
                raw.seek(index * FRAME_BYTES)
                rgb = np.frombuffer(raw.read(FRAME_BYTES), dtype=np.uint8)
                frames[key] = encode_frame(rgb.reshape(WIDTH, WIDTH, 3))
    # Native-size captures from the device. Keep the dial names in board order.
    dials = ("jarvis", "diver", "dress", "pilot", "minimal",
             "future", "skeleton", "celestial", "orrery", "reactor")
    with Image.open(ROOT / "images" / "showcase" / "watches.png") as sheet:
        if sheet.size != (5 * WIDTH, 2 * WIDTH):
            raise ValueError("expected ten full-size watch captures in two rows of five")
        for i, name in enumerate(dials):
            x, y = (i % 5) * WIDTH, (i // 5) * WIDTH
            dial = sheet.crop((x, y, x + WIDTH, y + WIDTH))
            frames[f"watch-{name}"] = encode_frame(dial.convert("RGB"))
    if len({frames[key] for key in ("jarvis", *PORTRAITS)}) != len(CHARACTERS):
        raise ValueError("expected seven distinct Home character frames")
    return frames


def replace_once(text, anchor, value):
    if text.count(anchor) != 1:
        raise ValueError(f"offline template expects one occurrence of {anchor!r}")
    return text.replace(anchor, value, 1)


def expression_cues(folder):
    """Only embed the 112 named expression WAVs from the host renderer."""
    if not folder:
        return {}
    header = (ROOT / "components/jr_ports/include/jr_ports/expression.h").read_text(encoding="utf-8")
    names = re.findall(r'\[EX_[A-Z]+\] = "([a-z]+)"', header)
    if len(set(names)) != 16:
        raise ValueError("unexpected expression vocabulary")
    cues = {}
    for character in CHARACTERS:
        prefix = "" if character == "cyber" else character + "."
        for mood in names:
            key = prefix + mood
            path = folder / f"cue-{key}.wav"
            wav = path.read_bytes()
            if not (wav.startswith(b"RIFF") and wav[8:12] == b"WAVE" and 44 < len(wav) <= 12524):
                raise ValueError(f"invalid cue: {path}")
            cues[key] = base64.b64encode(wav).decode("ascii")
    return cues


def assemble(frames, wasm, cues=None):
    page = (ROOT / "main" / "diagnostics.html").read_text(encoding="utf-8")
    mock = (PREVIEW / "offline.html").read_text(encoding="utf-8")
    mock = replace_once(mock, "__SHOTS__", json.dumps(frames, separators=(",", ":")))
    mock = replace_once(mock, "__WASM__", base64.b64encode(wasm).decode("ascii"))
    mock = replace_once(mock, "__CUES__", json.dumps(cues or {}, separators=(",", ":")))
    for name in ("presence", "apps", "update", "reactions"):
        reel = (ROOT / "images" / "showcase" / f"{name}.gif").read_bytes()
        mock = replace_once(mock, f"__{name.upper()}__", base64.b64encode(reel).decode("ascii"))
    # The demo must never contact a device or read/write the live pairing store.
    page = replace_once(page, "<head>", """<head><meta http-equiv="Content-Security-Policy"
content="connect-src 'none'; form-action 'none'; object-src 'none'; base-uri 'none'">""")
    page = replace_once(page, "<title>JarvisNano", "<title>Offline preview · JarvisNano")
    page = replace_once(page, "sessionStorage.getItem(TK)", "''")
    page = replace_once(page, "try{t?sessionStorage.setItem(TK,t):sessionStorage.removeItem(TK)}catch{}", "")
    page = replace_once(page, "T('lWrd','LIVE')", "T('lWrd','DEMO')")
    page = replace_once(page, "Saved on Nano", "Preview on Jarvis")
    page = replace_once(page, "saved on Nano", "selected in demo")
    return replace_once(page, "<header>", mock + "\n<header>")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--work", type=Path, default=ROOT / ".build_logs" / "deck",
                        help="private build and RGB cache directory")
    parser.add_argument("--out", type=Path, help="HTML output (default: WORK/Command-Deck.html)")
    parser.add_argument("--reuse", action="store_true", help="use existing scenes.rgb and interactions.rgb")
    parser.add_argument("--cues", type=Path, help="folder of WAV files from jr_render_cues")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--wasm", type=Path, help="embed an existing aquarium.wasm")
    group.add_argument("--build-wasm", action="store_true", help="build the aquarium locally with clang")
    args = parser.parse_args()
    work = args.work.resolve()
    out = args.out or work / "Command-Deck.html"
    try:
        work.mkdir(parents=True, exist_ok=True)
        module = compile_wasm(work) if args.build_wasm else args.wasm
        wasm = module.read_bytes() if module else b""
        if module and not wasm.startswith(b"\0asm\1\0\0\0"):
            raise ValueError(f"invalid WebAssembly module: {module}")
        if not args.reuse:
            render(work)
        frames = samples(work)
        page = assemble(frames, wasm, expression_cues(args.cues))
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_bytes(page.encode("utf-8"))
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        parser.error(str(exc))
    print(f"Built {out} with {len(frames)} frames and {'live' if wasm else 'sampled'} aquarium")


if __name__ == "__main__":
    main()
