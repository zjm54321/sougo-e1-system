#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"

harness=${1:?Pass the Meson minimal-host-test executable}
repo_root=$(cd ../.. && pwd)
out=${SOGOU_TEST_OUT:-${SOGOU_OUT_DIR:-$repo_root/build/test-output}}
mkdir -p -- "$out"
work=$(mktemp -d -- "$out/minimal-test.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT

mkdir -p -- "$work/sys/block/mmcblk1/mmcblk1p12" "$work/sys/block/mmcblk1/mmcblk1p4" "$work/dev" "$work/led"
printf 'DEVNAME=mmcblk1p12\nPARTNAME=data\n' > "$work/sys/block/mmcblk1/mmcblk1p12/uevent"
printf 'DEVNAME=mmcblk1p4\nPARTNAME=uboot_env\n' > "$work/sys/block/mmcblk1/mmcblk1p4/uevent"
touch -- "$work/dev/mmcblk0p4" "$work/dev/mmcblk1p4" "$work/led/trigger" "$work/led/brightness"
printf '255\n' > "$work/led/max_brightness"
cat > "$work/fw_setenv" <<'SH'
#!/bin/sh
test "$#" = 4 && test "$1" = -c && test -s "$2" &&
test "$3" = sogou_mode && test "$4" = normal || exit 99
exit "${SOGOU_FW_SETENV_EXIT:-0}"
SH
chmod +x -- "$work/fw_setenv"
if grep -Eq 'ioctl.*FBIOBLANK|FB_BLANK_POWERDOWN' sogou_minimal.c; then
    echo "Forbidden VOP powerdown ioctl" >&2
    exit 1
fi
(cd -- "$work" && TZ=UTC "$harness" .)

python3 - "$work" "$out" <<'PY'
import struct
import sys
import zlib
from pathlib import Path

work = Path(sys.argv[1])
out = Path(sys.argv[2])

def ppm_to_png(ppm_path: Path, png_path: Path) -> None:
    raw = ppm_path.read_bytes()
    assert raw.startswith(b"P6\n")
    idx = raw.index(b"\n") + 1
    dims_end = raw.index(b"\n", idx)
    w, h = map(int, raw[idx:dims_end].split())
    max_end = raw.index(b"\n", dims_end + 1)
    assert raw[dims_end + 1:max_end] == b"255"
    rgb = raw[max_end + 1:]
    assert len(rgb) == w * h * 3

    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    scanlines = b"".join(b"\x00" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(scanlines, 9)) + chunk(b"IEND", b"")
    png_path.write_bytes(png)

for name in ("minimal_preview_standby", "minimal_preview_rec", "minimal_preview_paused", "minimal_preview_saved", "minimal_preview_menu"):
    ppm_to_png(work / f"{name}.ppm", out / f"{name}.png")
    print(f"Rendered: {out / f'{name}.png'}")
PY

if [[ ${SOGOU_SKIP_MODE_SWITCH_TEST:-0} != 1 ]]; then
    bash "$PWD/test-mode-switch-host.sh"
fi
