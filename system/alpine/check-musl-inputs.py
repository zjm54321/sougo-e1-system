#!/usr/bin/env python3
"""Reject incomplete, host-native or glibc production payloads."""

import json
import struct
import subprocess
import sys
from pathlib import Path


def check_inputs(out: Path) -> None:
    """Check all fourteen AArch64 ELFs, FunctionFS descriptors and app manifests."""
    paths = [out / name for name in (
        "sogou-m3-ui", "sogou-led-haptic", "sogou-audio-dsp", "sogou-minimal",
        "sogou-bootanim", "umtprd", "bin/adbd", "lib/libsogou_m3.so", "lib/librnnoise.so.0",
    )]
    for name in ("recorder", "library", "bt-mic", "settings", "presenter"):
        paths.append(out / "apps" / name / "app.so")
        json.loads((out / "apps" / name / "manifest.json").read_text())
    for path in paths:
        data = path.read_bytes()
        if data[:6] != b"\x7fELF\x02\x01" or struct.unpack_from("<H", data, 18)[0] != 183:
            raise ValueError(f"Not a little-endian AArch64 ELF: {path}")
        if b"ld-linux-aarch64" in data or b"libc.so.6" in data or b"GLIBC_" in data:
            raise ValueError(f"glibc ELF cannot be installed in Alpine musl rootfs: {path}")
        if (path.parent == out or path == out / "bin/adbd") and b"/lib/ld-musl-aarch64.so.1" not in data:
            raise ValueError(f"Missing musl AArch64 interpreter: {path}")
        elf = subprocess.check_output(["readelf", "-W", "-l", "-d", str(path)], text=True)
        if any("/nix/store/" in line for line in elf.splitlines() if "RPATH" in line or "RUNPATH" in line):
            raise ValueError(f"Nix runtime search path in Alpine ELF: {path}")
        print(f"MUSL_ELF_PASS={path}")
    adbd = out / "bin/adbd"
    elf = subprocess.check_output(["readelf", "-W", "-h", "-l", "-d", "-V", str(adbd)], text=True)
    stack = next(line for line in elf.splitlines() if "GNU_STACK" in line)
    if int(stack.split()[5], 16) != 2097152:
        raise ValueError(f"adbd requires 2 MiB GNU_STACK: {stack}")
    data = adbd.read_bytes()
    for marker in (b"/dev/usb-ffs/adb", b"ep0", b"ep1", b"ep2", b"WINUSB",
                   b"DeviceInterfaceGUID", b"{F72FE0D4-CBCB-407D-8814-9ED673D0DD6B}"):
        if marker not in data:
            raise ValueError(f"Missing adbd FunctionFS/MS OS descriptor: {marker!r}")
    print("ADBD_READELF_BEGIN\n" + elf + "ADBD_READELF_END")
    ascii_strings = subprocess.check_output(["strings", "-a", str(adbd)], text=True)
    unicode_strings = subprocess.check_output(["strings", "-a", "-e", "l", str(adbd)], text=True)
    print("ADBD_STRINGS_BEGIN")
    for line in (ascii_strings + unicode_strings).splitlines():
        if any(marker in line for marker in ("/dev/usb-ffs/adb", "WINUSB", "DeviceInterfaceGUID", "F72FE0D4")):
            print(line)
    print("ADBD_STRINGS_END\nADBD_FUNCTIONFS_PASS=1")


if __name__ == "__main__":
    try:
        check_inputs(Path(sys.argv[1]))
    except (OSError, ValueError) as exc:
        raise SystemExit(str(exc)) from exc
