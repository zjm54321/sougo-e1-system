#!/usr/bin/env python3
"""Run the minimal-mode harness and preserve its PNG preview artifacts."""

import argparse
import os
import re
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path


def ppm_to_png(ppm_path: Path, png_path: Path) -> None:
    """Convert the harness's RGB PPM frames using only the Python standard library."""
    raw = ppm_path.read_bytes()
    assert raw.startswith(b"P6\n")
    idx = raw.index(b"\n") + 1
    dims_end = raw.index(b"\n", idx)
    width, height = map(int, raw[idx:dims_end].split())
    max_end = raw.index(b"\n", dims_end + 1)
    assert raw[dims_end + 1:max_end] == b"255"
    rgb = raw[max_end + 1:]
    assert len(rgb) == width * height * 3

    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    scanlines = b"".join(b"\x00" + rgb[y * width * 3:(y + 1) * width * 3] for y in range(height))
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    png_path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr)
                         + chunk(b"IDAT", zlib.compress(scanlines, 9)) + chunk(b"IEND", b""))


def fake_fw_setenv() -> int:
    """Replace the host test's shell stub with the same strict argv contract."""
    args = sys.argv[2:]
    if not (len(args) == 4 and args[0] == "-c" and Path(args[1]).is_file()
            and Path(args[1]).stat().st_size and args[2:] == ["sogou_mode", "normal"]):
        return 99
    return int(os.environ.get("SOGOU_FW_SETENV_EXIT", "0"))


def main() -> None:
    """Create isolated fake sysfs/dev nodes, run the harness and render previews."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("harness", type=Path)
    args = parser.parse_args()
    repo = Path(__file__).resolve().parents[2]
    out = Path(os.environ.get("SOGOU_TEST_OUT") or os.environ.get("SOGOU_OUT_DIR") or repo / "build/test-output")
    out.mkdir(parents=True, exist_ok=True)
    assert not re.search(r"ioctl.*FBIOBLANK|FB_BLANK_POWERDOWN", (Path(__file__).parent / "sogou_minimal.c").read_text()), \
        "Forbidden VOP powerdown ioctl"
    with tempfile.TemporaryDirectory(prefix="minimal-test.", dir=out) as directory:
        work = Path(directory)
        for part, label in (("mmcblk1p12", "data"), ("mmcblk1p4", "uboot_env")):
            node = work / "sys/block/mmcblk1" / part
            node.mkdir(parents=True)
            (node / "uevent").write_text(f"DEVNAME={part}\nPARTNAME={label}\n")
        for name in ("dev", "led"):
            (work / name).mkdir()
        # The harness checks real writes to these files, then removes pattern to exercise fallback.
        for name in ("dev/mmcblk0p4", "dev/mmcblk1p4", "led/trigger", "led/brightness", "led/pattern", "led/repeat"):
            (work / name).touch()
        (work / "led/max_brightness").write_text("255\n")
        stub = work / "fw_setenv"
        stub.write_text(f"#!{sys.executable}\nimport runpy, sys\n"
                        f"sys.argv.insert(1, '--fake-fw-setenv')\n"
                        f"runpy.run_path({str(Path(__file__).resolve())!r}, run_name='__main__')\n")
        stub.chmod(0o755)
        subprocess.run([str(args.harness.absolute()), "."], cwd=work, env=os.environ | {"TZ": "UTC"}, check=True)
        assert (work / "led/trigger").read_text().splitlines()[0] == "none"
        assert int((work / "led/brightness").read_text().splitlines()[0]) == 0
        for name in ("minimal_preview_standby", "minimal_preview_rec", "minimal_preview_paused",
                     "minimal_preview_saved", "minimal_preview_menu"):
            ppm_to_png(work / f"{name}.ppm", out / f"{name}.png")
            print(f"Rendered: {out / f'{name}.png'}")


if __name__ == "__main__":
    if sys.argv[1:2] == ["--fake-fw-setenv"]:
        raise SystemExit(fake_fw_setenv())
    main()
