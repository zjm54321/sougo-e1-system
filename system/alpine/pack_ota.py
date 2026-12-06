#!/usr/bin/env python3
"""Pack verified A/B images and sign a RAUC verity OTA without shell helpers."""

from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import sys
import tempfile
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/build"))
from common import (
    REPO_ROOT, capture, copy_tree, install, lock, logging, nonempty, paths,
    require, run, stamp, symlink,
)
from version import export_metadata
from prepare_ab_payloads import build_id

FACTORY_IMAGES = (
    "uboot.img", "misc.img", "uboot_env.img", "resource.img", "boot_slot.img",
    "boot_slot_b.img", "oem.img", "log.img", "rootfs_a.img", "data.img",
)


def equal(source: Path, target: Path) -> None:
    """Require byte-identical staged artifacts."""
    require(source.read_bytes() == target.read_bytes(), f"Staged artifact differs: {source} != {target}")


def equal_tree(source: Path, target: Path) -> None:
    """Compare every app filename, link and byte rather than directory mtimes."""
    left = {item.relative_to(source): item for item in source.rglob("*")}
    right = {item.relative_to(target): item for item in target.rglob("*")}
    require(left.keys() == right.keys(), "Staged app tree differs from Meson output")
    for name, item in left.items():
        if item.is_symlink():
            require(right[name].is_symlink() and item.readlink() == right[name].readlink(), f"App link differs: {name}")
        elif item.is_file():
            equal(item, right[name])
        else:
            require(right[name].is_dir(), f"App directory differs: {name}")


def copy_image(source: Path, target: Path) -> None:
    """Copy an image while rejecting redirected output paths."""
    require(not target.is_symlink(), f"Refusing symlinked image: {target}")
    run("cp", "--reflink=auto", source, target)


def make_ext4(image: Path, size: int, label: str, stage: Path) -> None:
    """Use a native Python fakeroot child for all ownership and ext4 creation."""
    require(not image.is_symlink(), f"Refusing symlinked image: {image}")
    if image.exists():
        print(f"Replacing {image} ({image.stat().st_size} bytes)")
    with image.open("wb") as handle:
        handle.truncate(size)
    run("fakeroot", "--", sys.executable, REPO_ROOT / "tools/build/make_ext4.py",
        "--stage", stage, "--image", image, "--label", label)


def pack(args: argparse.Namespace, build: Path, out: Path, work: Path) -> None:
    """Verify the staged identity and image closure before creating the bundle."""
    root = build / "alpine-rootfs-staging"
    keys = REPO_ROOT / "system/keys"
    require((out / "rootfs.profile").read_text().strip() == args.profile,
            f"Packed rootfs profile does not match {args.profile}; rebuild it first.")
    version = build_id(root / "etc/sogou/build.prop", args.profile)
    require((out / "rootfs.assembly-only").read_text().strip() == "0" and not (root / "etc/sogou/assembly-only").exists(),
            "Assembly-only validation images cannot be signed or flashed.")
    for image in ("Image", "rk3308-sogou-e1.dtb", "boot.img", "uboot.img", "resource.img", "rootfs.img",
                  "umtprd", "sogou-m3-ui", "sogou-audio-dsp", "lib/librnnoise.so.0", "lib/libsogou_m3.so"):
        nonempty(out / image)
    for name in ("sogou-m3-ui", "bin/sogou-audio-dsp", "lib/librnnoise.so.0", "lib/libsogou_m3.so"):
        source = out / ("sogou-audio-dsp" if name == "bin/sogou-audio-dsp" else name)
        equal(source, root / "opt/sogou" / name)
    equal_tree(out / "apps", root / "opt/sogou/apps")
    properties = dict(line.split("=", 1) for line in (root / "etc/sogou/build.prop").read_text().splitlines()
                      if "=" in line and not line.startswith("#"))
    alpine_release = (root / "etc/alpine-release").read_text().strip()
    distro = f"Alpine Linux {alpine_release}"
    expected = {"ro.sogou.os": distro, "ro.sogou.base": f"{distro} (edge, musl)",
                "ro.sogou.build.type": "user" if args.profile == "release" else "userdebug", "ro.sogou.build.id": version}
    require(all(properties.get(key) == value for key, value in expected.items()),
            "Staged build properties differ from the chosen profile/version")
    equal(REPO_ROOT / "bsp/assets/boot_logo/boot_anim.sba", root / "opt/sogou/boot_anim.sba")
    require((out / "rootfs.img").stat().st_size <= 256 * 1024**2, "Rootfs exceeds 256 MiB slot budget.")
    mounts = capture("findmnt", "-rn", "-o", "TARGET").splitlines()
    require(not any(mount == str(root) or mount.startswith(str(root) + "/") for mount in mounts),
            "Rootfs staging is mounted; finish build_rootfs.py first.")
    signing_key = Path(os.environ.get("RAUC_SIGNING_KEY") or keys / "rauc-release.key.pem")
    signing_cert = Path(os.environ.get("RAUC_SIGNING_CERT") or keys / "rauc-release.cert.pem")
    for identity in (keys / "rauc-ca.cert.pem", signing_cert, signing_key):
        require(identity.is_file() and identity.stat().st_size > 0,
                "Existing RAUC signing certificate/key or trust anchor is missing; keys are never generated by the packer.")
    equal(keys / "rauc-ca.cert.pem", root / "etc/rauc/ca.cert.pem")
    install(out / "resource.img", work / "resource.img")
    run(sys.executable, REPO_ROOT / "system/alpine/prepare_ab_payloads.py", "--profile", args.profile,
        "--build-prop", root / "etc/sogou/build.prop")
    if (work / "resource.img").read_bytes() != (out / "resource.img").read_bytes():
        install(work / "resource.img", out / "resource.img")
        raise ValueError("resource.img differs from boot.img RSCE; repack matching kernel resources first.")
    copy_image(out / "rootfs.img", out / "rootfs_a.img")
    for name in ("boot", "data", "bundle"):
        (work / name).mkdir()
    install(out / "Image", work / "boot/Image")
    install(out / "rk3308-sogou-e1.dtb", work / "boot/rk3308-sogou-e1.dtb")
    make_ext4(out / "boot_slot.img", 32 * 1048576, "BOOT_A", work / "boot")
    copy_image(out / "boot_slot.img", out / "boot_a.img")
    run("e2fsck", "-fn", out / "boot_slot.img")
    run("fsck.erofs" if args.profile == "release" else "e2fsck",
        *([] if args.profile == "release" else ["-fn"]), out / "rootfs.img")
    if not args.ota_only:
        copy_image(out / "boot_slot.img", out / "boot_slot_b.img")
        run("tune2fs", "-L", "BOOT_B", "-U", "random", out / "boot_slot_b.img")
        for name in ("Sogou-E1", "recordings", "rauc", "etc", "home", "alsa", "chrony", "bluetooth", "iwd"):
            (work / "data" / name).mkdir()
        for name in ("bluetooth", "iwd"):
            (work / "data" / name).chmod(0o700)
        copy_tree(root / "etc/ssh", work / "data/etc/ssh")
        copy_tree(root / "home", work / "data/home")
        (work / "data/home/sogou").mkdir(exist_ok=True)
        (work / "data/Sogou-E1/Recordings").symlink_to("../recordings")
        make_ext4(out / "data.img", 64 * 1048576, "SOGOU_DATA", work / "data")
        stock = os.environ.get("SOGOU_STOCK_OEM")
        require(bool(stock), "Full factory pack requires SOGOU_STOCK_OEM; use --ota-only for repository-only OTA")
        oem = Path(stock or "")
        require(hashlib.sha256(oem.read_bytes()).hexdigest() ==
                "54d1027a41a22d0fd11cdc5f87d25fe8dc3371a180570720c34f99b48c8f7e37", "Stock OEM digest mismatch")
        copy_image(oem, out / "oem.img")
        run("e2fsck", "-fn", out / "data.img")
        print("E2FSCK_data.img=0")
        run(sys.executable, REPO_ROOT / "tools/flasher/gen_gpt_ab.py", "--out", out)
    (work / "bundle/manifest.raucm").write_text(
        f"[update]\ncompatible=sogou,rk3308-e1\nversion={version}\n"
        f"description={distro} (edge, musl) RAUC A/B + Linux 6.12.69\n\n"
        "[bundle]\nformat=verity\n\n[image.rootfs]\nfilename=rootfs.img\n\n[image.boot]\nfilename=boot.ext4\n")
    os.link(out / "rootfs.img", work / "bundle/rootfs.img")
    os.link(out / "boot_slot.img", work / "bundle/boot.ext4")
    config = work / "host-rauc.conf"
    config.write_text("[system]\ncompatible=sogou,rk3308-e1\nbootloader=uboot\nbundle-formats=verity\n"
                      f"[keyring]\npath={keys}/rauc-ca.cert.pem\ncheck-purpose=any\n")
    bundle = out / f"sogou-e1-{version}.raucb"
    require(not bundle.is_symlink(), f"Refusing symlinked bundle: {bundle}")
    if bundle.exists():
        print(f"Replacing signed bundle: {bundle} ({bundle.stat().st_size} bytes)")
        bundle.unlink()
    run("rauc", "bundle", "-c", config, "--mksquashfs-args=-comp zstd -Xcompression-level 6",
        f"--cert={signing_cert}", f"--key={signing_key}", f"--signing-keyring={keys}/rauc-ca.cert.pem",
        work / "bundle", bundle)
    symlink(bundle.name, out / "sogou-e1-debian13-v3.raucb")
    bundle.with_name(bundle.name + ".sha256").write_text(f"{hashlib.sha256(bundle.read_bytes()).hexdigest()}  {bundle.name}\n")
    with logging(out / "rauc-bundle-info.txt"):
        run("rauc", "info", "--confopt=keyring:check-purpose=any", f"--keyring={keys}/rauc-ca.cert.pem", bundle)
    print("RAUC_INFO_EXIT_STATUS=0")
    if args.ota_only:
        print(f"Ready ({args.profile} OTA only): {bundle}; {out}/boot_a.img; {out}/rootfs_a.img; {out}/resource.img; {out}/uboot.img")
        return
    flasher = REPO_ROOT / "tools/flasher"
    (flasher / "images").mkdir(exist_ok=True)
    for name in FACTORY_IMAGES:
        copy_image(out / name, flasher / "images" / name)
    package = work / "sogou-e1-debian13-v3-windows"
    for name in ("images", "generated", "plans"):
        (package / name).mkdir(parents=True)
    for name in ("flash_common.ps1", "flash_debian13.ps1", "rk_safe_flasher.exe", "rk_safe_flasher.cs",
                 "rk3308_471_ddr_stock_v129.bin", "rk3308_472_usbplug_nolimit.bin", "README_AB.md",
                 "点我刷入_Debian13新固件.bat"):
        install(flasher / name, package / name)
    install(flasher / "plans/debian13_ab.json", package / "plans/debian13_ab.json")
    for name in ("gpt_ab_primary.bin", "gpt_ab_backup.bin"):
        install(out / name, package / "generated" / name)
    for name in FACTORY_IMAGES:
        copy_image(out / name, package / "images" / name)
    copy_image(bundle, package / bundle.name)
    archive = out / "sogou-e1-debian13-v3-windows.zip"
    require(not archive.is_symlink(), f"Refusing symlinked archive: {archive}")
    with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as zipper:
        for item in sorted(package.rglob("*")):
            zipper.write(item, item.relative_to(work))
    print(f"Ready: {bundle}; rootfs: {out}/rootfs_a.img; Windows package: {archive}")


def main() -> None:
    """Hold the packing lock and remove only the unique temporary packing stage."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", choices=("debug", "release"), default=os.environ.get("SOGOU_PROFILE", "debug"))
    parser.add_argument("--ota-only", action="store_true")
    parser.add_argument("--build-rootfs", action="store_true")
    parser.add_argument("--stamp", type=Path)
    args = parser.parse_args()
    export_metadata(args.profile)
    build, out = paths()
    build.mkdir(parents=True, exist_ok=True)
    out.mkdir(parents=True, exist_ok=True)
    if args.build_rootfs:
        run(sys.executable, REPO_ROOT / "system/alpine/build_rootfs.py", "--profile", args.profile)
    with lock(build / "ab-pack.lock", "Another A/B pack is running."):
        with logging(out / "pack-ab.log"), tempfile.TemporaryDirectory(prefix="ab-pack.", dir=build) as temporary:
            try:
                pack(args, build, out, Path(temporary))
            except BaseException:
                print("PACK_AB_EXIT_STATUS=1")
                raise
            finally:
                for item in Path(temporary).iterdir():
                    print(f"Removing packing stage: {item}")
            print("PACK_AB_EXIT_STATUS=0")
    stamp(args.stamp)


if __name__ == "__main__":
    main()
