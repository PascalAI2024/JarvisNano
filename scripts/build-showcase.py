#!/usr/bin/env python3
"""Stage the public showcase and self-contained Command Deck. See docs/SHOWCASE.md."""

import argparse
import base64
import re
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SITE = ROOT / "showcase"
WORK = ROOT / ".build_logs" / "showcase-work"
PAGES = ("index.html", "site.css", "site.js")
MEDIA = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]*\.(?:webp|wav|mp4|png|svg|woff2|jpg)")


def checked_file(path):
    if path.is_symlink() or not path.is_file() or not path.stat().st_size:
        raise ValueError(f"expected a nonempty regular file: {path}")
    return path


def public_files():
    # Media can be selected dynamically. Never recurse or copy an entire tree.
    files = {name: checked_file(SITE / name) for name in PAGES}
    for asset in sorted((SITE / "media").iterdir()):
        if MEDIA.fullmatch(asset.name):
            files[f"media/{asset.name}"] = checked_file(asset)
    for path in files.values():
        if path.resolve() != path:
            raise ValueError(f"linked directories are not allowed: {path}")
    return files


def render_cues(folder):
    folder.mkdir(parents=True, exist_ok=True)
    subprocess.run([
        "docker", "run", "--rm", "--network", "none",
        "-v", f"{ROOT}:/project:ro", "-v", f"{folder}:/cues",
        "jarvisnano-hosttests", "sh", "-ec",
        "cmake -S /project/host -B /tmp/build && "
        "cmake --build /tmp/build --target jr_render_cues && "
        "/tmp/build/jr_render_cues /cues >/dev/null",
    ], check=True)


def render_deck():
    cues = WORK / "cues"
    deck = WORK / "Command-Deck.html"
    if cues.resolve() != cues or deck.resolve() != deck:
        raise ValueError("the renderer's private work path must not contain links")
    render_cues(cues)
    subprocess.run([
        sys.executable, ROOT / "scripts/preview-deck.py", "--build-wasm",
        "--work", WORK, "--cues", cues, "--out", deck,
    ], check=True)
    return deck


def check_deck(path):
    # Catch the live dashboard, an incomplete render or a preview without audio.
    html = checked_file(path).read_bytes()
    if not (b"<title>Offline preview" in html[:512]
            and b"connect-src 'none'" in html[:512] and b"window.fetch=async" in html
            and b"sessionStorage" not in html):
        raise ValueError("expected an isolated offline Command Deck from scripts/preview-deck.py")
    if b"atob('AGFzbQEAAA" not in html or html.count(b'":"UklGR') != 112:
        raise ValueError("the deck needs the WebAssembly aquarium and all 112 expression WAVs")


def portable_archive(files, path):
    """The file protocol blocks fetch of sibling files. Inline only the cue bank."""
    script = files["site.js"].read_bytes()
    url = b"media/cues.wav"
    if script.count(url) != 1:
        raise ValueError("expected a single Studio audio URL")
    data = b"data:audio/wav;base64," + base64.b64encode(files[url.decode()].read_bytes())
    with zipfile.ZipFile(path, "x", compression=zipfile.ZIP_DEFLATED) as archive:
        for name, source in files.items():
            if name == "site.js":
                archive.writestr(name, script.replace(url, data))
            elif name != "media/cues.wav":
                archive.write(source, name)


def build(out, deck, archive=None):
    if out.is_symlink() or (out.exists() and (not out.is_dir() or any(out.iterdir()))):
        raise ValueError(f"choose a new or empty output directory: {out}")
    out = out.resolve()
    if out.is_relative_to(SITE) or out.is_relative_to(WORK) or WORK.is_relative_to(out):
        raise ValueError("keep the public output separate from source and renderer files")
    if archive and (archive.resolve().is_relative_to(out) or archive.exists()):
        raise ValueError("choose a new ZIP path outside the public directory")
    files = public_files()
    if deck is None:
        deck = render_deck()
    check_deck(deck)
    files["deck/index.html"] = deck
    out.mkdir(parents=True, exist_ok=True)
    for name, path in files.items():
        target = out / name
        target.parent.mkdir(exist_ok=True)
        with path.open("rb") as src, target.open("xb") as dst:
            shutil.copyfileobj(src, dst)
    if archive:
        portable_archive(files, archive)
    print(f"Staged {len(files)} public files in {out}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=ROOT / ".build_logs" / "showcase",
                        help="new or empty output directory (default: .build_logs/showcase)")
    parser.add_argument("--deck", type=Path, help="reuse a trusted offline HTML build, skipping rendering")
    parser.add_argument("--archive", type=Path, help="also write a portable ZIP for offline use")
    args = parser.parse_args()
    try:
        build(args.out, args.deck, args.archive)
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
