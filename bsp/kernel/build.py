#!/usr/bin/env python3
"""Build the maintained E1 Linux BSP with LLVM 23.1.5 and verify its artifacts."""

from __future__ import annotations

import argparse
import datetime as dt
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/build"))
from common import (
    REPO_ROOT, capture, install, logging, merge_config, nonempty, paths, raw_clang,
    require, run, stamp, verify_config,
)
from verify import verify_kernel


def timestamp() -> str:
    """Honor explicit Kbuild time; ignore Nix's dummy 1980 source epoch."""
    explicit = os.environ.get("KBUILD_BUILD_TIMESTAMP")
    if explicit:
        return explicit
    epoch = os.environ.get("SOURCE_DATE_EPOCH")
    if epoch and epoch != "315532800":
        now = dt.datetime.fromtimestamp(int(epoch), dt.timezone.utc)
    else:
        os.environ.pop("SOURCE_DATE_EPOCH", None)
        now = dt.datetime.now(dt.timezone.utc)
    return now.strftime("%a %b") + f" {now.day:2d} " + now.strftime("%H:%M:%S UTC %Y")


def patch(source: Path, filename: Path, *args: str | Path) -> None:
    """Dry-run each maintained patch before changing a disposable work source."""
    run("patch", "--batch", "--dry-run", *args, cwd=source, input_file=filename)
    run("patch", "--batch", *args, cwd=source, input_file=filename)


def regenerate(source: Path, stage: Path, names: list[str], patch_file: Path, single: bool = False) -> None:
    """Rebuild maintained source files from HEAD so patch updates are incremental."""
    for name in names:
        destination = stage / (Path(name).name if single else name)
        destination.parent.mkdir(parents=True, exist_ok=True)
        run("git", "-C", source, "show", f"HEAD:{name}", output=destination)
    if single:
        patch(stage, patch_file, stage / Path(names[0]).name)
    else:
        patch(stage, patch_file, "-p1")
    for name in names:
        replacement = stage / (Path(name).name if single else name)
        if replacement.read_bytes() != (source / name).read_bytes():
            install(replacement, source / name)


def build() -> None:
    """Install board changes, build only its DTB and kernel, then verify output."""
    work, out = paths()
    source = Path(os.environ.get("SOURCE") or work / "kernel-6.12").absolute()
    kout, modules = work / "kernel-out", work / "modules"
    drivers = REPO_ROOT / "bsp/kernel/drivers"
    fragment = REPO_ROOT / "bsp/kernel/config/sogou-e1.fragment"
    dts = "rk3308-sogou-e1"
    for item in (source / "Makefile", REPO_ROOT / f"bsp/kernel/dts/{dts}.dts", fragment):
        nonempty(item)
    os.environ.update(
        LLVM="1", LLVM_IAS="1", ARCH="arm64", LOCALVERSION="", HOSTCC="clang",
        HOSTCXX="clang++", HOSTPKG_CONFIG="pkg-config", KBUILD_BUILD_USER="sogou-e1",
        KBUILD_BUILD_HOST="builder", KBUILD_BUILD_TIMESTAMP=timestamp(), KCONFIG_NOTIMESTAMP="1",
        LC_ALL="C",
    )
    require("23.1.5" in capture("clang", "--version"), "Kernel requires Clang 23.1.5")
    require("23.1.5" in capture("ld.lld", "--version"), "Kernel requires LLD 23.1.5")
    compiler = raw_clang()
    for directory in (kout, modules, out):
        directory.mkdir(parents=True, exist_ok=True)
    with logging(work / "build.log"):
        print(f"Kernel source: {capture('git', '-C', source, 'rev-parse', 'HEAD')}")
        run("clang", "--version")
        run("ld.lld", "--version")
        print(f"KBUILD_BUILD_TIMESTAMP={os.environ['KBUILD_BUILD_TIMESTAMP']}")
        if "SCLK_UART4_SRC" not in (source / "include/dt-bindings/clock/rk3308-cru.h").read_text():
            patch(source, drivers / "rk3308-uart4-clock.patch", "-p1")
        for name in ("ac107.c", "ac107.h", "Kconfig", "Makefile"):
            install(drivers / "ac107" / name, source / "sound/soc/codecs/ac107" / name)
        for name, line in (
            ("Kconfig", 'source "sound/soc/codecs/ac107/Kconfig"'),
            ("Makefile", "obj-$(CONFIG_SND_SOC_AC107) += ac107/"),
        ):
            target = source / "sound/soc/codecs" / name
            if line not in target.read_text():
                with target.open("a") as handle:
                    handle.write(f"\n{line}\n")
        conditional = (
            ("drivers/gpu/drm/rockchip/rockchip_rgb.c", "PTR_ERR_OR_ZERO(mcu_panel->enable_gpio) == -ENOENT",
             "rockchip-rgb-optional-enable.patch", False),
            ("drivers/leds/leds-aw2013.c", "if (chipid != AW2013_RSTR_CHIP_ID) {",
             "leds-aw2013-allow-aw2015-id.patch", True),
            ("drivers/input/keyboard/adc-keys.c", "u32 pending_key;", "adc-keys-debounce.patch", False),
        )
        for name, marker, filename, when_present in conditional:
            if (marker in (source / name).read_text()) == when_present:
                patch(source, drivers / filename, "-p1")
        regenerate(source, kout / "display-handoff", [
            "drivers/gpu/drm/rockchip/rockchip_drm_fbdev.c", "drivers/gpu/drm/rockchip/rockchip_drm_vop.c"
        ], drivers / "rockchip-drm-fbdev-preserve-logo.patch")
        for name, filename in (
            ("sound/soc/codecs/rk3308_codec.c", "rk3308-codec-allow-ver-b.patch"),
            ("drivers/power/supply/rk816_battery.c", "rk816-battery-charge-protect.patch"),
            ("sound/soc/rockchip/rockchip_multicodecs.c", "rockchip-multicodecs-shutdown-mute.patch"),
            ("drivers/bluetooth/hci_h5.c", "hci-h5-cpu-latency-qos.patch"),
            ("drivers/mfd/rk808.c", "rk816-power-off-prepare.patch"),
            ("drivers/net/wireless/realtek/rtw88/rtw8723x.c", "rtw88-8723x-unprogrammed-efuse.patch"),
        ):
            regenerate(source, kout, [name], drivers / filename, single=True)
        regenerate(source, kout / "suspend-power", [
            "drivers/input/touchscreen/st1232.c", "drivers/mmc/core/sdio.c"
        ], drivers / "sogou-e1-suspend-power.patch")

        make = ["make", "-C", str(source), f"O={kout}", "LLVM=1", "LLVM_IAS=1",
                f"CC={compiler}", "KCFLAGS=-mtune=cortex-a35"]
        if os.environ.get("CLEAN_BUILD", "1") == "1":
            run(*make, "-n", "clean", output=work / "kernel-clean-dry-run.log")
            run(*make, "clean")
        run(*make, "rk3308_linux_defconfig")
        merge_config(kout / ".config", fragment)
        run(*make, "olddefconfig")
        verify_config(kout / ".config", fragment)
        run(*make, "syncconfig")
        release = capture(*make, "-s", "kernelrelease")
        require(release == "6.12.69-sogou-e1", f"Unexpected kernel release: {release}")
        run(compiler, "--target=aarch64-linux-gnu", "-E", "-nostdinc", "-undef", "-D__DTS__",
            "-x", "assembler-with-cpp", "-I", source / "scripts/dtc/include-prefixes",
            "-I", source / "arch/arm64/boot/dts/rockchip", REPO_ROOT / f"bsp/kernel/dts/{dts}.dts",
            "-o", kout / f"{dts}.pp.dts")
        jobs = f"-j{os.environ.get('JOBS', '4')}"
        run(*make, jobs, "scripts_dtc")
        run(kout / "scripts/dtc/dtc", "-I", "dts", "-O", "dtb", "-o", out / f"{dts}.dtb", kout / f"{dts}.pp.dts")
        run(*make, jobs, "Image", "modules")
        run(*make, jobs, f"INSTALL_MOD_PATH={modules}", "INSTALL_MOD_STRIP=1", "modules_install")
        for name, origin in (("Image", kout / "arch/arm64/boot/Image"), ("kernel.config", kout / ".config"),
                             ("System.map", kout / "System.map")):
            install(origin, out / name)
        (out / "kernel.release").write_text(release + "\n")
        with logging(out / "verify-boot.log"):
            reference, resource = os.environ.get("REFERENCE"), os.environ.get("STOCK_RESOURCE")
            if reference or resource:
                require(bool(reference and resource), "REFERENCE and STOCK_RESOURCE must both be supplied")
                run(sys.executable, drivers / "pack_boot.py", "--image", out / "Image", "--dtb", out / f"{dts}.dtb",
                    "--reference", reference or "", "--stock-resource", resource or "", "--output", out / "boot.img")
            else:
                run(sys.executable, REPO_ROOT / "system/alpine/prepare_ab_payloads.py", "--pack-boot-from-assets")
        # U-Boot's offline-charging verifier consumes the matching loader resource.
        boot = (out / "boot.img").read_bytes()
        import struct
        size, _, ramdisk, _, second, _, _, page = struct.unpack_from("<8I", boot, 8)
        offset = page + (size + page - 1) // page * page + (ramdisk + page - 1) // page * page
        (out / "resource.img").write_bytes(boot[offset:offset + second])
        with logging(out / "verify-kernel.log"):
            verify_kernel(kout, modules, out, release)
        print(f"Built {release}\nBoot: {out}/boot.img\nDTB: {out}/{dts}.dtb\nModules: {modules}/lib/modules/{release}")


def main() -> None:
    """Build firmware and publish the optional native Meson completion stamp."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stamp", type=Path)
    args = parser.parse_args()
    build()
    stamp(args.stamp)


if __name__ == "__main__":
    main()
