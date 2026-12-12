"""Convert local artwork to the round display's exact RGB565 wire format."""
from __future__ import annotations

import os
from pathlib import Path
import struct

SIZE = 466
MAX_FILE_BYTES = 32 * 1024 * 1024
MAX_PIXELS = 50_000_000


def image_to_rgb565(img) -> bytes:
    """Orient, centre-crop and flatten transparency onto black before packing."""
    from PIL import Image, ImageDraw, ImageOps

    upright = ImageOps.exif_transpose(img)
    # Crop before scaling. A wide panorama must never need a gigantic temporary
    # strip, and pixels hidden by transparency should never leave the computer.
    side = min(upright.size)
    x, y = (upright.width - side) // 2, (upright.height - side) // 2
    rgba = upright.crop((x, y, x + side, y + side)).convert("RGBA")
    if side != SIZE:
        rgba = rgba.resize((SIZE, SIZE), Image.Resampling.LANCZOS)
    rgb = Image.new("RGB", (SIZE, SIZE))
    rgb.paste(rgba, mask=rgba.getchannel("A"))
    mask = Image.new("L", rgb.size)
    ImageDraw.Draw(mask).ellipse((0, 0, SIZE - 1, SIZE - 1), fill=255)
    raw = Image.composite(rgb, Image.new("RGB", rgb.size), mask).tobytes()
    out = bytearray(SIZE * SIZE * 2)
    pack = struct.pack_into
    for j, (r, g, b) in enumerate(struct.iter_unpack("BBB", raw)):
        pack("<H", out, j * 2, ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3))
    return bytes(out)


def _local_path(name: str) -> Path:
    if "://" in name or name.replace("\\", "/").startswith("//"):
        raise ValueError("use a local image path")
    path = Path(name)
    if os.name == "nt" and path.resolve().drive.startswith("\\"):
        raise ValueError("use a local image path")
    return path


def load_photo(name: str) -> bytes:
    """Only decode bounded, single-frame PNG, JPEG and WebP files for Codex."""
    from PIL import Image

    path = _local_path(name)
    if not path.is_file() or path.stat().st_size > MAX_FILE_BYTES:
        raise ValueError("use a local image of at most 32 MiB")
    try:
        with Image.open(path, formats=("PNG", "JPEG", "WEBP")) as img:
            if img.width * img.height > MAX_PIXELS or getattr(img, "is_animated", False):
                raise ValueError("use a still image of at most 50 megapixels")
            return image_to_rgb565(img)
    except (Image.DecompressionBombError, OSError, SyntaxError, KeyError, struct.error):
        raise ValueError("cannot decode image, use a still PNG, JPEG or WebP") from None


def save_preview(name: str, frame: bytes) -> None:
    """Rebuild a metadata-free PNG from the exact bytes intended for the panel."""
    from PIL import Image

    path = _local_path(name)
    if path.suffix.lower() != ".png":
        raise ValueError("--save-preview needs a new .png file")
    preview = Image.frombytes("RGB", (SIZE, SIZE), frame, "raw", "BGR;16")
    with path.open("xb") as output:
        preview.save(output, format="PNG")
