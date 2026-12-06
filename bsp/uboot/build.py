#!/usr/bin/env python3
"""Build and verify U-Boot proper; retain stock eMMC Boot1 and trust firmware."""

from __future__ import annotations

import argparse
import hashlib
import importlib.util
import os
import re
import shutil
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/build"))
from common import REPO_ROOT, capture, install, logging, merge_config, paths, raw_clang, require, run, stamp


def build() -> None:
    """Refresh the patch series, compile the historical GCC BSP and verify packing."""
    root, pipeline = paths()
    source = Path(os.environ.get("UBOOT_SOURCE_DIR") or root / "u-boot-rk").absolute()
    work = Path(os.environ.get("UBOOT_WORK_DIR") or root / "u-boot-work").absolute()
    out = Path(os.environ.get("UBOOT_OUT_DIR") or pipeline).absolute()
    compiler = os.environ.get("UBOOT_COMPILER", "gcc")
    require(compiler in ("gcc", "clang"), "UBOOT_COMPILER must be gcc or clang")
    cross = os.environ.get("CROSS_COMPILE") or (
        "aarch64-unknown-linux-gnu-" if shutil.which("aarch64-unknown-linux-gnu-gcc") else "aarch64-linux-gnu-"
    )
    require(source.resolve() != work.resolve(), "Source and work trees must be different.")
    if not work.exists():
        shutil.copytree(source, work, symlinks=True)
    out.mkdir(parents=True, exist_ok=True)
    os.environ.update(ARCH="arm", LC_ALL="C", KBUILD_BUILD_USER="sogou-e1", KBUILD_BUILD_HOST="builder",
                      PROJECT_DIR=str(REPO_ROOT), CROSS_COMPILE=cross)
    patches = sorted((REPO_ROOT / "bsp/uboot/patches").glob("*.patch"))
    applied = work / ".sogou-applied-patches"
    print(f"Source revision: {capture('git', '-C', work, 'rev-parse', 'HEAD')}")
    run(cross + "gcc", "--version")
    for maintained in reversed(patches):
        previous = applied / maintained.name
        patch = previous if previous.is_file() else maintained
        if run("git", "apply", "--reverse", "--check", patch, cwd=work, check=False) == 0:
            run("git", "apply", "--reverse", patch, cwd=work)
    for patch in patches:
        run("git", "apply", "--check", patch, cwd=work)
        run("git", "apply", patch, cwd=work)
    for patch in patches:
        install(patch, applied / patch.name)
    flags = "-std=gnu11 -Wno-error=maybe-uninitialized -Wno-error=unused-but-set-variable"
    if int(capture(cross + "gcc", "-dumpversion").split(".")[0]) >= 15:
        flags += " -Wno-error=enum-int-mismatch"
    make = ["make", f"CROSS_COMPILE={cross}", "ARCH=arm", f"KCFLAGS={flags}", "HOSTCC=gcc", "HOSTCFLAGS=-O2 -std=gnu11"]
    if compiler == "clang":
        run("clang", "--version")
        make += [f"CC={raw_clang()} --target=aarch64-linux-gnu", "HOSTCC=clang", "KCFLAGS=-std=gnu11"]
    run(*make, "-n", "clean", cwd=work, output=work / "uboot-clean-dry-run.log")
    run(*make, "clean", cwd=work)
    run(*make, "rk3308_defconfig", cwd=work)
    merge_config(work / ".config", work / "configs/rk3308-display.config", REPO_ROOT / "bsp/uboot/sogou-rauc.config")
    run(*make, "olddefconfig", cwd=work)
    config = set((work / ".config").read_text().splitlines())
    for option in """CONFIG_ARM64=y CONFIG_USING_KERNEL_DTB=y CONFIG_ANDROID_BOOT_IMAGE=y
        CONFIG_CMD_BOOT_ROCKCHIP=y CONFIG_ADC_KEY=y CONFIG_POWER_FG_RK816=y CONFIG_USB_GADGET_PRODUCT_NUM=0x330d
        CONFIG_CMD_ROCKUSB=y CONFIG_USB_FUNCTION_ROCKUSB=y CONFIG_UBOOT_NUM=2 CONFIG_DRM_ROCKCHIP=y
        CONFIG_DM_I2C=y CONFIG_DM_CHARGE_DISPLAY=y CONFIG_CHARGE_ANIMATION=y""".split():
        require(option in config, f"Missing U-Boot option: {option}")
        print(option)
    run(*make, f"-j{os.environ.get('JOBS', '4')}", "u-boot.bin", cwd=work)
    require("CONFIG_SYS_TEXT_BASE=0x00600000" in (work / "include/autoconf.mk").read_text().splitlines(),
            "Unexpected U-Boot text base")
    run(work / "tools/loaderimage", "--pack", "--uboot", work / "u-boot.bin", out / "uboot.img",
        "0x00600000", "--size", "1024", "2", cwd=work)
    disassembly = work / "uboot-disassembly.txt"
    run(cross + "objdump", "-d", work / "u-boot", output=disassembly)
    symbols = capture(cross + "nm", work / "u-boot")
    require(bool(re.search(r" T rockchip_show_bmp$", symbols, re.M)), "Missing linked display function")
    require(b"logo_loader.bmp" in (work / "u-boot").read_bytes(), "Missing loader logo argument")
    with logging(work / "uboot-verification.txt"):
        stock = os.environ.get("UBOOT_STOCK_IMAGE")
        if stock:
            run(sys.executable, REPO_ROOT / "bsp/uboot/verify-uboot.py", "--image", out / "uboot.img",
                "--stock", stock, "--work-tree", work, "--disassembly", disassembly)
        else:
            spec = importlib.util.spec_from_file_location("uboot_verifier", REPO_ROOT / "bsp/uboot/verify-uboot.py")
            require(spec is not None and spec.loader is not None, "Missing U-Boot verifier")
            if spec is None or spec.loader is None:
                return
            verifier = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(verifier)
            verifier.verify_image(out / "uboot.img", "built")
            binary = (work / "u-boot.bin").read_bytes()
            require((out / "uboot.img").read_bytes()[2048:2048 + len(binary)] == binary, "Packed payload != u-boot.bin")
            elf = (work / "u-boot").read_bytes()
            require(elf[:6] == b"\x7fELF\x02\x01", "Expected little-endian ELF64 U-Boot")
            require(struct.unpack_from("<H", elf, 18)[0] == 183, "Expected AArch64 machine type")
            require(struct.unpack_from("<Q", elf, 24)[0] == 0x00600000, "Unexpected ELF entry address")
            verifier.verify_compiled_changes(disassembly.read_text())
            print("UBOOT_VERIFICATION=PASS (repository-only build; no stock comparison)")
        run("git", "apply", "--reverse", "--check",
            REPO_ROOT / "bsp/uboot/patches/0004-sogou-e1-offline-charging.patch", cwd=work)
        for marker in (b"Sogou power-on: on=%#x vb=%#x sup=%#x reset=%#x", b"boot mode: charging (USB power-on)"):
            require(marker in (work / "u-boot.bin").read_bytes(), f"Missing charging marker: {marker!r}")
        for symbol in ("charge_animation_show", "rk816_bat_update_get_chrg_online"):
            require(bool(re.search(rf" (t|T) {symbol}$", symbols, re.M)), f"Missing linked {symbol}")
        run(sys.executable, REPO_ROOT / "bsp/uboot/verify-offline-charging.py", "--work-tree", work,
            "--resource-image", out / "resource.img", "--kernel-dtb", out / "rk3308-sogou-e1.dtb")
        print("PASS offline charging patch: cleanly applied, cold/warm entry and cable-presence logic linked")
    (work / "uboot.img.sha256").write_text(f"{hashlib.sha256((out / 'uboot.img').read_bytes()).hexdigest()}  {out / 'uboot.img'}\n")
    print(f"Built and verified: {out}/uboot.img")


def main() -> None:
    """Publish native Meson's completion stamp only after all verification."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stamp", type=Path)
    args = parser.parse_args()
    build()
    stamp(args.stamp)


if __name__ == "__main__":
    main()
