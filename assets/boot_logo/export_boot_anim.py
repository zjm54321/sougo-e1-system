#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""Rasterize the approved SVG animation in Chrome and export SBA1 RGB565 frames."""

import argparse
import base64
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import time
import zlib

WIDTH = HEIGHT = 320
FPS = 50
FRAME_COUNT = 118
FRAME_BYTES = WIDTH * HEIGHT * 2

# Preserve renderAt() and the SVG verbatim; only append an offscreen export.
EXPORT_SCRIPT = """
<script>
(async () => {
  const output = document.createElement('pre');
  output.id = 'sba-output';
  document.body.appendChild(output);
  try {
    const canvas = document.createElement('canvas');
    canvas.width = canvas.height = 320;
    const ctx = canvas.getContext('2d', {willReadFrequently: true});
    const frames = [];
    for (let i = 0; i < 118; i++) {
      window.renderAt(0.34 + i * 0.02);
      const svg = new XMLSerializer().serializeToString(document.getElementById('bootSvg'));
      const image = new Image();
      image.src = 'data:image/svg+xml;base64,' + btoa(svg);
      await image.decode();
      ctx.fillStyle = '#000000';
      ctx.fillRect(0, 0, 320, 320);
      ctx.drawImage(image, 0, 0);
      const rgba = ctx.getImageData(0, 0, 320, 320).data;
      const rgb565 = new Uint8Array(320 * 320 * 2);
      for (let p = 0; p < 320 * 320; p++) {
        const v = ((rgba[p*4] >> 3) << 11) |
                  ((rgba[p*4+1] >> 2) << 5) | (rgba[p*4+2] >> 3);
        rgb565[p*2] = v & 255;
        rgb565[p*2+1] = v >> 8;
      }
      const compressed = new Uint8Array(await new Response(
        new Blob([rgb565]).stream().pipeThrough(new CompressionStream('deflate'))
      ).arrayBuffer());
      let binary = '';
      for (const byte of compressed) binary += String.fromCharCode(byte);
      frames.push(btoa(binary));
    }
    output.textContent = JSON.stringify(frames);
  } catch (error) {
    output.textContent = 'ERROR: ' + error.stack;
  }
})();
</script>
"""


def verify_sba(data: bytes) -> list[bytes]:
    """Decode every frame, rejecting incorrect dimensions or trailing data."""
    if len(data) < 16 or struct.unpack_from("<4sHHII", data) != (
        b"SBA1", WIDTH, HEIGHT, FPS, FRAME_COUNT
    ):
        raise ValueError("invalid SBA1 header")
    offset = 16
    frames = []
    for index in range(FRAME_COUNT):
        if offset + 4 > len(data):
            raise ValueError(f"missing frame {index} length")
        size = struct.unpack_from("<I", data, offset)[0]
        offset += 4
        compressed = data[offset : offset + size]
        if len(compressed) != size:
            raise ValueError(f"truncated frame {index}")
        decoder = zlib.decompressobj()
        frame = decoder.decompress(compressed)
        if not decoder.eof or decoder.unused_data or len(frame) != FRAME_BYTES:
            raise ValueError(f"invalid frame {index} zlib stream or RGB565 size")
        frames.append(frame)
        offset += size
    if offset != len(data):
        raise ValueError("trailing SBA1 bytes")
    return frames


def main() -> None:
    """Export in one Chrome process, verify all frames and print reproducible evidence."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=Path("/tmp/opencode/render_boot_exact.html"))
    parser.add_argument("--output", type=Path, default=Path(__file__).with_name("boot_anim.sba"))
    parser.add_argument("--chrome", default="google-chrome")
    parser.add_argument(
        "--work-dir", type=Path, default=Path("/tmp/opencode/sogou-e1-build/u-boot-work")
    )
    args = parser.parse_args()
    source = args.source.read_text()
    if "</body>" not in source or "window.renderAt" not in source:
        raise ValueError("source lacks the approved animation renderer")
    start = time.monotonic()
    with tempfile.TemporaryDirectory(prefix="sba-render-", dir=args.work_dir) as directory:
        work = Path(directory)
        page = work / "export.html"
        page.write_text(source.replace("</body>", EXPORT_SCRIPT + "</body>"))
        result = subprocess.run(
            [
                args.chrome, "--headless", "--no-sandbox", "--disable-gpu",
                "--disable-background-networking", "--disable-dev-shm-usage",
                "--no-first-run", "--force-device-scale-factor=1",
                f"--user-data-dir={work / 'profile'}", "--virtual-time-budget=10000",
                "--dump-dom", page.as_uri(),
            ],
            capture_output=True, text=True, check=True, timeout=30,
        )
        match = re.search(r'<pre id="sba-output">(.*?)</pre>', result.stdout, re.DOTALL)
        if match is None:
            raise ValueError(f"Chrome did not export frames: {result.stderr[-2000:]}")
        encoded_frames = json.loads(match.group(1))
    if len(encoded_frames) != FRAME_COUNT:
        raise ValueError(f"Chrome exported {len(encoded_frames)} frames, expected {FRAME_COUNT}")
    data = bytearray(struct.pack("<4sHHII", b"SBA1", WIDTH, HEIGHT, FPS, FRAME_COUNT))
    for encoded in encoded_frames:
        # Normalize compression with Python zlib for straightforward reproducibility.
        compressed = zlib.compress(zlib.decompress(base64.b64decode(encoded, validate=True)), level=9)
        data.extend(struct.pack("<I", len(compressed)))
        data.extend(compressed)
    verify_sba(bytes(data))
    args.output.write_bytes(data)
    frames = verify_sba(args.output.read_bytes())
    print(f"SBA_HEADER=SBA1 WIDTH={WIDTH} HEIGHT={HEIGHT} FPS={FPS} FRAME_COUNT={len(frames)}")
    print(f"SBA_SIZE={len(data)} SHA256={hashlib.sha256(data).hexdigest()}")
    print(f"SOURCE_SHA256={hashlib.sha256(args.source.read_bytes()).hexdigest()}")
    for index in (0, 50):
        frame = frames[index]
        if zlib.decompress(zlib.compress(frame)) != frame:
            raise ValueError(f"frame {index} round-trip failed")
        print(f"FRAME={index} RGB565_BYTES={len(frame)} SHA256={hashlib.sha256(frame).hexdigest()} ROUNDTRIP=PASS")
    print(f"SBA_VERIFICATION=PASS ELAPSED_SECONDS={time.monotonic() - start:.2f}")


if __name__ == "__main__":
    main()
