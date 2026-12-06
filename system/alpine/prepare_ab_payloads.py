#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""Extract Android RSCE and create redundant U-Boot environments from the ELF."""

import argparse
import os
import re
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
BUILD = Path(os.environ.get("SOGOU_WORK_DIR") or os.environ.get("BUILD") or REPO_ROOT / ".work")
OUT = Path(os.environ.get("SOGOU_OUT_DIR") or (
    BUILD / "out" if os.environ.get("SOGOU_WORK_DIR") or os.environ.get("BUILD") else REPO_ROOT / "out"
))
ENV_SIZE = 0x8000
BUILD_PROP = BUILD / "alpine-rootfs-staging/etc/sogou/build.prop"


def build_id(path: Path = BUILD_PROP, profile: str = "debug") -> str:
    """Read the bundle version from the release's single source of truth."""
    if path.is_file():
        properties = dict(
            line.split("=", 1) for line in path.read_text().splitlines()
            if "=" in line and not line.startswith("#")
        )
        expected_type = "user" if profile == "release" else "userdebug"
        if properties.get("ro.sogou.build.type") != expected_type:
            raise ValueError("Staged rootfs build profile does not match requested profile")
        version = properties["ro.sogou.build.id"]
        if os.environ.get("SOGOU_BUILD_ID") not in (None, "", version):
            raise ValueError("SOGOU_BUILD_ID differs from staged rootfs; rebuild before packing")
    else:
        version = os.environ.get("SOGOU_BUILD_ID") or subprocess.check_output(
            [sys.executable, str(REPO_ROOT / "tools/build/version.py"), "--profile", profile, "--field", "build_id"],
            text=True,
        ).strip()
    if not re.fullmatch(r"SE1A\.[A-Za-z0-9._-]+", version):
        raise ValueError("Invalid ro.sogou.build.id")
    return version


def pack_boot_from_assets() -> None:
    """Use the measured E1 Android-v0 header contract and repository-only BMPs."""
    project = REPO_ROOT
    OUT.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="boot-header.", dir=BUILD) as directory:
        work = Path(directory)
        # E1 v0 load addresses: kernel=0x10008000, second=0x10f00000,
        # tags=0x10000100, 2048-byte pages, legacy LZ4, no ramdisk/cmdline.
        header = bytearray(2048)
        header[:8] = b"ANDROID!"
        struct.pack_into(
            "<10I", header, 8,
            4, 0x10008000, 0, 0, 0, 0x10F00000, 0x10000100, 2048, 0, 0,
        )
        reference = work / "e1-header-template.img"
        reference.write_bytes(header + b"\x02\x21\x4c\x18")
        resource = work / "empty-resource.img"
        resource.write_bytes(
            struct.pack("<4sHHBBBxI", b"RSCE", 0, 0, 1, 1, 1, 0).ljust(512, b"\0")
        )
        # The existing packer validates every custom BMP, legacy LZ4 round-trip,
        # serialized RSCE table and Linux 6.12.69 marker. No stock payload is used.
        subprocess.run(
            [
                sys.executable, str(project / "bsp/kernel/drivers/pack_boot.py"),
                "--image", str(OUT / "Image"),
                "--dtb", str(OUT / "rk3308-sogou-e1.dtb"),
                "--reference", str(reference),
                "--stock-resource", str(resource),
                "--output", str(OUT / "boot.img"),
            ],
            check=True,
        )


def default_environment(elf: bytes) -> bytes:
    """Read the compiled default_environment ELF64 symbol, preserving boot scripts."""
    if elf[:6] != b"\x7fELF\x02\x01":
        raise ValueError("Expected little-endian ELF64 U-Boot")
    section_offset = struct.unpack_from("<Q", elf, 40)[0]
    section_size, section_count = struct.unpack_from("<HH", elf, 58)
    sections = [
        struct.unpack_from("<IIQQQQIIQQ", elf, section_offset + index * section_size)
        for index in range(section_count)
    ]
    for section in sections:
        if section[1] != 2:
            continue
        strings_section = sections[section[6]]
        strings = elf[strings_section[4] : strings_section[4] + strings_section[5]]
        for offset in range(section[4], section[4] + section[5], section[9]):
            name, _, _, index, address, size = struct.unpack_from("<IBBHQQ", elf, offset)
            if strings[name:].split(b"\0", 1)[0] != b"default_environment":
                continue
            source = sections[index]
            start = source[4] + address - source[3]
            return elf[start : start + size]
    raise ValueError("U-Boot ELF is missing default_environment")


def verify_environment(image: bytes) -> None:
    """Check both complete redundant CRC32 payloads and their selection flags."""
    for offset, flag in ((0, 1), (0x8000, 0)):
        crc, actual_flag = struct.unpack_from("<IB", image, offset)
        payload = image[offset + 5 : offset + ENV_SIZE]
        if actual_flag != flag or zlib.crc32(payload) != crc:
            raise ValueError(f"Invalid redundant environment at 0x{offset:x}")
        pairs = payload.split(b"\0\0", 1)[0].split(b"\0")
        values = dict(pair.split(b"=", 1) for pair in pairs)
        for name, value in ((b"BOOT_ORDER", b"A B"), (b"BOOT_A_LEFT", b"3"), (b"BOOT_B_LEFT", b"0")):
            if values[name] != value:
                raise ValueError(f"Unexpected {name!r}")
        if values.get(b"bootcmd") != b"run rauc_boot" or b"rauc_boot" not in values:
            raise ValueError("Seeded environment would lose RAUC boot command")
        print(f"ENV PASS offset=0x{offset:x} flags=0x{flag:02x} crc32=0x{crc:08x} "
              "BOOT_ORDER=A B BOOT_A_LEFT=3 BOOT_B_LEFT=0 bootcmd=run rauc_boot")


def main() -> int:
    """Prepare non-filesystem payloads, with no device access."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--print-build-id", action="store_true")
    parser.add_argument("--build-prop", type=Path, default=BUILD_PROP)
    parser.add_argument("--profile", choices=("debug", "release"), default=os.environ.get("SOGOU_PROFILE", "debug"))
    parser.add_argument("--pack-boot-from-assets", action="store_true")
    args = parser.parse_args()
    if args.profile not in ("debug", "release"):
        parser.error("SOGOU_PROFILE must be debug or release")
    if args.pack_boot_from_assets:
        pack_boot_from_assets()
        return 0
    version = build_id(args.build_prop, args.profile)
    if args.print_build_id:
        print(version)
        return 0
    print(f"Preparing A/B payloads for {version} ({args.profile})")
    boot = (OUT / "boot.img").read_bytes()
    if boot[:8] != b"ANDROID!":
        raise ValueError("Expected Android boot image")
    kernel_size, _, ramdisk_size, _, second_size, _, _, page_size = struct.unpack_from("<8I", boot, 8)
    align = lambda size: (size + page_size - 1) // page_size * page_size
    offset = page_size + align(kernel_size) + align(ramdisk_size)
    resource = boot[offset : offset + second_size]
    if resource[:4] != b"RSCE" or len(resource) != second_size or len(resource) > 4 * 1024**2:
        raise ValueError("Invalid RSCE second-stage image")
    (OUT / "resource.img").write_bytes(resource)
    print(f"RSCE PASS offset={offset} bytes={len(resource)}")
    work = Path(os.environ.get("UBOOT_WORK_DIR") or BUILD / "u-boot-work")
    binary = (work / "u-boot.bin").read_bytes()
    packed = (OUT / "uboot.img").read_bytes()
    if packed[0x800 : 0x800 + len(binary)] != binary:
        raise ValueError("U-Boot ELF/binary does not match supplied packed uboot.img")
    default = default_environment((work / "u-boot").read_bytes())
    if default not in binary:
        raise ValueError("Compiled default environment not found in packed U-Boot payload")
    # Factory flash populates rootfs_a only; keep BOOT_B_LEFT=0 until first signed RAUC OTA populates Slot B.
    pairs = [p for p in default.split(b"\0\0", 1)[0].split(b"\0") if p]
    pairs = [b"BOOT_B_LEFT=0" if p.startswith(b"BOOT_B_LEFT=") else p for p in pairs]
    default = b"\0".join(pairs) + b"\0\0"
    if len(default) > ENV_SIZE - 5:
        raise ValueError("Default environment exceeds redundant env payload")
    payload = default.ljust(ENV_SIZE - 5, b"\0")
    image = bytearray(b"\xff" * 1024**2)
    for offset, flag in ((0, 1), (0x8000, 0)):
        image[offset : offset + ENV_SIZE] = struct.pack("<IB", zlib.crc32(payload), flag) + payload
    verify_environment(bytes(image))
    (OUT / "uboot_env.img").write_bytes(image)
    (OUT / "misc.img").write_bytes(bytes(1024**2))
    (OUT / "log.img").write_bytes(bytes(4 * 1024**2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
