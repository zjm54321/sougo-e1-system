#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = ["pillow"]
# ///
"""Restore lossless standard RGB BMPs; never compensate or swap R/B channels."""

import struct
import zlib
from pathlib import Path

from PIL import Image


def main() -> None:
    """Use only approved SBA frame zero and the exact approved Loader PNG."""
    assets = Path(__file__).resolve().parent
    data = (assets / "boot_anim.sba").read_bytes()
    magic, width, height, _, _ = struct.unpack_from("<4sHHII", data)
    if (magic, width, height) != (b"SBA1", 320, 320):
        raise ValueError("Invalid approved SBA header")
    size = struct.unpack_from("<I", data, 16)[0]
    frame = zlib.decompress(data[20:20 + size])
    if len(frame) != width * height * 2:
        raise ValueError("Invalid approved SBA frame zero")
    rgb = bytearray()
    for (pixel,) in struct.iter_unpack("<H", frame):
        r, g, b = (pixel >> 11) & 31, (pixel >> 5) & 63, pixel & 31
        rgb.extend(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)))
    Image.frombytes("RGB", (width, height), bytes(rgb)).save(assets / "logo.bmp")
    with Image.open(assets / "logo_loader_320.png") as approved:
        if approved.size != (320, 320):
            raise ValueError("Approved Loader PNG must be 320x320")
        approved.convert("RGB").save(assets / "logo_loader.bmp")
    expected = Image.frombytes("RGB", (width, height), bytes(rgb))
    with Image.open(assets / "logo.bmp") as actual:
        if actual.convert("RGB").tobytes() != expected.tobytes():
            raise ValueError("logo.bmp differs from approved SBA frame zero")
    with Image.open(assets / "logo_loader_320.png") as approved:
        with Image.open(assets / "logo_loader.bmp") as actual:
            if actual.convert("RGB").tobytes() != approved.convert("RGB").tobytes():
                raise ValueError("logo_loader.bmp differs from approved Loader PNG")
    names = ["logo.bmp", "logo_kernel.bmp", "logo_loader.bmp",
             *(f"battery_{index}.bmp" for index in range(6)), "battery_fail.bmp"]
    for name in names:
        path = assets / name
        with Image.open(path) as source:
            source.convert("RGB").save(path, format="BMP")
    print("APPROVED_LOGOS=PASS: logo.bmp=SBA frame 0; logo_loader.bmp=logo_loader_320.png (true RGB)")


if __name__ == "__main__":
    main()
