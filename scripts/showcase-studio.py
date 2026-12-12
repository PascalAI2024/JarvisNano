#!/usr/bin/env python3
"""Refresh the showcase Studio assets using only the Python standard library.

    python scripts/showcase-studio.py --cues .build_logs/showcase-work/cues --check

Omit --check to write showcase/media/{poses.webp,cues.wav}. Use the cue folder
from scripts/build-showcase.py or run host/build/jr_render_cues DIR at its
default volume (100). See host/render_cues.c for the host build instructions.

Android's 8 x 14 WebP already has 144 px tiles in NanoExpressions order.
Copy it unchanged. Each matching mono PCM16 cue (24 kHz, up to 260 ms) gets
an independent 300 ms slot at 16 kHz and 8x gain, including silence at the end.
"""

import argparse
import io
import math
import re
import struct
import wave
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / "android/app/src/main"
MEDIA = ROOT / "showcase/media"
SLOT = 4800


def expression_ids():
    source = APP / "kotlin/com/ingeniousdigital/jarvisnano/data/NanoClient.kt"
    studio = source.read_text(encoding="utf-8").partition("object NanoExpressions {")[2]

    def names(key, count):
        match = re.search(rf"val {key}\s*=\s*listOf\(([^)]*)\)", studio)
        items = re.findall(r'"([A-Za-z]+)"', match[1]) if match else []
        if len(items) != count or len(set(items)) != count:
            raise ValueError(f"expected {count} distinct {key} in {source}")
        return items

    themes, moods = names("themes", 7), names("moods", 16)
    return [m if t == "Cyber" else f"{t.lower()}.{m}" for t in themes for m in moods]


def filter_phases():
    """61-tap Kaiser-windowed sinc, equivalent to resample_poly(2, 3, beta=9.5)."""
    taps = []
    for n in range(-30, 31):
        x = math.pi * n / 3
        # The common I0(beta) denominator cancels when normalizing the taps.
        z = (9.5 / 2) ** 2 * (1 - (n / 30) ** 2)
        term = window = 1.0
        for k in range(1, 32):
            term *= z / (k * k)
            window += term
        taps.append(window * (math.sin(x) / x if n else 1))
    scale = 2 * 8 / sum(taps)  # 2x interpolation, 8x listening gain
    return [[v * scale for v in taps[phase::2]] for phase in (0, 1)]


def cue_slot(path, phases):
    with wave.open(str(path), "rb") as wav:
        n = wav.getnframes()
        if wav.getparams()[:3] != (1, 2, 24000) or not 0 < n <= 6240:
            raise ValueError(f"expected a 24 kHz mono PCM16 cue up to 260 ms: {path}")
        pcm = struct.unpack(f"<{n}h", wav.readframes(n))
    padded = (0,) * 15 + pcm + (0,) * 15
    slot = [0] * SLOT
    # Sample every third point of the doubled rate. The odd phase is one tap shorter.
    for i in range((2 * n + 2) // 3):
        start, phase = divmod(3 * i, 2)
        taps = phases[phase]
        start += phase
        slot[i] = round(sum(v * w for v, w in zip(padded[start:start + len(taps)], taps)))
    if not any(slot) or max(map(abs, slot)) > 32767:
        raise ValueError(f"silent or clipping cue: {path}")
    return struct.pack(f"<{SLOT}h", *slot)


def soundtrack(folder):
    phases = filter_phases()
    out = io.BytesIO()
    with wave.open(out, "wb") as wav:
        wav.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
        for name in expression_ids():
            wav.writeframesraw(cue_slot(folder / f"cue-{name}.wav", phases))
    return out.getvalue()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cues", type=Path, required=True, help="folder of WAVs from jr_render_cues")
    parser.add_argument("--check", action="store_true", help="compare both assets without writing")
    args = parser.parse_args()
    try:
        atlas = (APP / "res/drawable-nodpi/nano_expressions.webp").read_bytes()
        if (atlas[8:16] != b"WEBPVP8 " or atlas[23:26] != b"\x9d\x01\x2a"
                or struct.unpack_from("<HH", atlas, 26) != (1152, 2016)):
            raise ValueError("expected the 1152 x 2016 VP8 Android atlas")
        assets = {"poses.webp": atlas, "cues.wav": soundtrack(args.cues)}
        if args.check:
            stale = [key for key, data in assets.items() if (MEDIA / key).read_bytes() != data]
            if stale:
                raise ValueError("outdated showcase assets: " + ", ".join(stale))
        else:
            MEDIA.mkdir(parents=True, exist_ok=True)
            for key, data in assets.items():
                (MEDIA / key).write_bytes(data)
    except (OSError, ValueError, EOFError, wave.Error, struct.error) as exc:
        parser.error(str(exc))
    print(("Verified" if args.check else "Wrote") + " 112 poses and cues in showcase/media")


if __name__ == "__main__":
    main()
