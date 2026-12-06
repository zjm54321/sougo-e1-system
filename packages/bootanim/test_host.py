#!/usr/bin/env python3
"""Exercise the native boot animation player, timing and final framebuffer."""

import argparse
import os
import struct
import subprocess
import tempfile
import zlib
from pathlib import Path


def verify(binary: Path, work: Path, asset: Path) -> None:
    """Retain the complete frame trace, timing, SBA and loader-logo checks."""
    ready, done, framebuffer = (work / name for name in ("ui-ready", "bootanim.done", "framebuffer"))
    trace: list[int] = []
    timestamps: list[int] = []
    with subprocess.Popen([str(binary), str(asset), str(ready), str(done), str(framebuffer)],
                          stdout=subprocess.PIPE, text=True) as player:
        try:
            assert player.stdout is not None
            for line in player.stdout:
                frame, timestamp = map(int, line.split())
                trace.append(frame)
                timestamps.append(timestamp)
                if len(trace) == 43:
                    assert not done.exists()
                    ready.touch()
            assert player.wait(timeout=3) == 0
        finally:
            if player.poll() is None:
                player.kill()
    assert trace == list(range(38)) + list(range(118)), trace
    assert done.is_file()
    print(f"PASS: {len(trace)} frames: 0..37, 0..37, 38..117; done published after outro")
    idle_intervals = [(timestamps[i + 1] - timestamps[i]) / 1e6 for i in range(75) if i != 38]
    outro_intervals = [(timestamps[i + 1] - timestamps[i]) / 1e6 for i in range(76, len(trace) - 1)]
    idle_average = sum(idle_intervals) / len(idle_intervals)
    outro_average = sum(outro_intervals) / len(outro_intervals)
    rest = (timestamps[39] - timestamps[38]) / 1e6
    assert 35 <= idle_average <= 50, idle_average
    assert 15 <= outro_average <= 30, outro_average
    assert 260 <= rest <= 330, rest
    print(f"PASS timing: idle={idle_average:.2f} ms/frame (25 fps), "
          f"f000 rest={rest - 40:.2f} ms, outro={outro_average:.2f} ms/frame (50 fps)")
    first = b""
    packed = b""
    with asset.open("rb") as sba:
        magic, width, height, fps, frames = struct.unpack("<4sHHII", sba.read(16))
        assert (magic, width, height, fps, frames) == (b"SBA1", 320, 320, 50, 118)
        for i in range(frames):
            size, = struct.unpack("<I", sba.read(4))
            packed = sba.read(size)
            if i == 0:
                first = zlib.decompress(packed)
        last = zlib.decompress(packed)
    xrgb = bytearray()
    for pixel, in struct.iter_unpack("<H", last):
        r, g, b = pixel >> 11, (pixel >> 5) & 63, pixel & 31
        xrgb.extend(((b << 3) | (b >> 2), (g << 2) | (g >> 4), (r << 3) | (r >> 2), 255))
    assert framebuffer.read_bytes() == xrgb
    print(f"PASS: all {width * height} final framebuffer pixels match SBA1 frame 117 as XRGB8888")
    bmp = asset.with_name("logo.bmp").read_bytes()
    offset, = struct.unpack_from("<I", bmp, 10)
    bmp_width, bmp_height = struct.unpack_from("<ii", bmp, 18)
    assert (bmp_width, abs(bmp_height)) == (width, height) and bmp[28:30] == b"\x18\x00"
    stride, diff = (3 * width + 3) & ~3, 0
    for y in range(height):
        row = height - 1 - y if bmp_height > 0 else y
        for x in range(width):
            pos = offset + row * stride + 3 * x
            b, g, r = bmp[pos:pos + 3]
            rgb565 = (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3)
            diff += rgb565 != struct.unpack_from("<H", first, 2 * (y * width + x))[0]
    print(f"U-Boot logo comparison: {diff}/{width * height} RGB565 pixels differ from SBA1 frame 0")


def main() -> None:
    """Use a private temporary directory with automatic Python cleanup."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    args = parser.parse_args()
    repo = Path(__file__).resolve().parents[2]
    with tempfile.TemporaryDirectory(prefix="sogou-bootanim-test.", dir=os.environ.get("TMPDIR") or "/tmp/opencode") as directory:
        verify(args.binary.absolute(), Path(directory), repo / "bsp/assets/boot_logo/boot_anim.sba")


if __name__ == "__main__":
    main()
