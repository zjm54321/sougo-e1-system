#!/usr/bin/env python3
"""Cross-assemble signed Alpine packages without executing target binaries."""

from __future__ import annotations

import argparse
import hashlib
import os
import platform
import re
import shutil
import sys
import tarfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/build"))
from common import (
    REPO_ROOT, capture, copy_tree, install, lock, logging, nonempty, paths,
    remove_tree, require, run, stamp, symlink,
)
from version import export_metadata

PRIMARY = "https://mirrors.cernet.edu.cn/alpine/edge"
FALLBACK = "https://dl-cdn.alpinelinux.org/alpine/edge"
KEYS = {
    "alpine-devel@lists.alpinelinux.org-58199dcc.rsa.pub":
        "e4f9e314f8e506fba2cb3e599c6412a036ec37ce3a54990fc7d80a821d8728f40ee3b4aa8a15218d50341fa785d9ddf7c7471f45018c6a2065ab13664a1aa9e9",
    "alpine-devel@lists.alpinelinux.org-616ae350.rsa.pub":
        "51a5ec21283fe218809b2325202e1f8c9b2551705db48254b9d48a04f4ed0075de51e9886c4704647ffb309fd32d9850d14013848a53038039e85011251fe1cc",
    "alpine-devel@lists.alpinelinux.org-6165ee59.rsa.pub":
        "8b9c2208c904c9f34d9d01d3d68b224208530e684265df214deb8c9e6b4b19633aa48a405e673249c9e93a8ee194a336e951cd82a4e27e5e66e85fdc5e0d495e",
}
PACKAGES = """alpine-base s6 s6-rc s6-linux-init eudev dbus iwd iw wireless-regdb bluez bluez-alsa
    rauc u-boot-tools openssh-server alsa-utils chrony e2fsprogs e2fsprogs-extra erofs-utils
    util-linux zram-init i2c-tools curl tzdata python3 py3-dbus py3-gobject3 ca-certificates
    iproute2 kmod linux-firmware-rtw88 linux-firmware-rtl_bt""".split()


def download(url: str, destination: Path, bounded: bool = False) -> None:
    """Fetch into a temporary file, then atomically publish the download."""
    temporary = destination.with_name(destination.name + ".tmp")
    limits = ["--connect-timeout", "10", "--max-time", "60"] if bounded else []
    run("curl", "-fL", "--retry", "2", *limits, url, "-o", temporary)
    temporary.replace(destination)


def apk_tool(work: Path, keys: Path) -> str:
    """Use host apk-tools or bootstrap its signed host-native static package."""
    installed = shutil.which("apk")
    if installed:
        return installed
    arch = platform.machine()
    require(arch in ("x86_64", "aarch64"), "Install apk-tools for this host.")
    directory = work / "apk-static"
    directory.mkdir(exist_ok=True)
    download(f"{FALLBACK}/main/{arch}/APKINDEX.tar.gz", directory / "index.tar.gz")
    with tarfile.open(directory / "index.tar.gz") as archive:
        index = archive.extractfile("APKINDEX")
        require(index is not None, "APKINDEX missing from archive")
        text = index.read().decode() if index else ""
    version = ""
    for entry in text.split("\n\n"):
        fields = dict(line.split(":", 1) for line in entry.splitlines() if ":" in line)
        if fields.get("P") == "apk-tools-static":
            version = fields["V"]
    require(bool(version), "apk-tools-static missing from index.")
    download(f"{FALLBACK}/main/{arch}/apk-tools-static-{version}.apk", directory / "apk.apk")
    with tarfile.open(directory / "apk.apk") as archive:
        binary = archive.extractfile("sbin/apk.static")
        require(binary is not None, "apk.static missing from package")
        destination = directory / "sbin/apk.static"
        destination.parent.mkdir(exist_ok=True)
        destination.write_bytes(binary.read() if binary else b"")
        destination.chmod(0o755)
    run(destination, "--keys-dir", keys, "verify", directory / "apk.apk")
    return str(destination)


def rauc_boot_environment(patch: Path) -> str:
    """Extract the maintained boot command without modifying A/B retry state."""
    lines: list[str] = []
    active = False
    for line in patch.read_text().splitlines():
        if re.match(r'^\+\s*"rauc_boot=', line):
            active = True
        if not active:
            continue
        line = re.sub(r'^\+\s*"', "", line)
        line = re.sub(r'" \\$', "", line)
        terminal = line.endswith(r'\0"')
        line = re.sub(r'\\0"$', "", line).replace(r'\"', '"').removeprefix("rauc_boot=")
        lines.append(line)
        if terminal:
            break
    result = "".join(lines) + "\n"
    require("init=/opt/sogou/sogou-minimal maxcpus=1" in result, "Missing minimal init in RAUC boot command")
    return result


def assemble(args: argparse.Namespace, work: Path, out: Path) -> None:
    """Assemble packages, overlay, kernel modules and Meson-owned applications."""
    root = work / "alpine-rootfs-staging"
    overlay = REPO_ROOT / "system/alpine/overlay"
    image = out / "rootfs.img"
    keys, cache = work / "alpine-keys", work / "alpine-cache"
    info = export_metadata(args.profile)
    if args.meson_build_dir:
        run("meson", "install", "-C", args.meson_build_dir, "--destdir", out, "--no-rebuild", "--strip")
    for tool in ("fakeroot", "mke2fs", "e2fsck", "mkfs.erofs", "fsck.erofs", "depmod", "openssl", "curl", "zstd"):
        require(shutil.which(tool) is not None, f"Missing host tool: {tool}")
    if not args.assemble_only:
        run(sys.executable, REPO_ROOT / "system/alpine/check-musl-inputs.py", out)
    keys.mkdir(exist_ok=True)
    cache.mkdir(exist_ok=True)
    for name, digest in KEYS.items():
        destination = keys / name
        if not destination.is_file() or not destination.stat().st_size:
            download("https://raw.githubusercontent.com/alpinelinux/aports/master/main/alpine-keys/"
                     + name.replace("@", "%40"), destination, bounded=True)
        require(hashlib.sha512(destination.read_bytes()).hexdigest() == digest, f"Alpine key digest mismatch: {name}")
        print(f"{destination}: OK")
    apk = apk_tool(work, keys)
    if not args.repack:
        for mirror in (PRIMARY, FALLBACK):
            remove_tree(root, work)
            (root / "etc/apk/keys").mkdir(parents=True)
            (root / "var/cache/apk").mkdir(parents=True)
            for key in keys.glob("*.pub"):
                install(key, root / "etc/apk/keys" / key.name)
            (root / "etc/apk/repositories").write_text("".join(f"{mirror}/{name}\n" for name in ("main", "community", "testing")))
            if run("fakeroot", "-s", work / "alpine.fakeroot", "--", apk, "--root", root, "--arch", "aarch64",
                   "--keys-dir", keys, "--cache-dir", cache, "--initdb", "--no-scripts", "add", *PACKAGES, check=False) == 0:
                break
            require(mirror != FALLBACK, "Alpine package assembly failed via both mirrors.")
            print("CERNET assembly failed; retrying a clean tree via Alpine CDN.")
    else:
        require("ID=alpine" in (root / "etc/os-release").read_text().splitlines(),
                "Repack requires a completed Alpine staging tree.")
    copy_tree(overlay, root)
    directories = """proc sys dev run tmp data opt/sogou/bin opt/sogou/lib opt/sogou/apps home/sogou
        var/log var/cache var/tmp var/lib/sogou var/lib/iwd var/lib/bluetooth var/lib/chrony var/lib/dbus
        var/lib/rauc var/lib/alsa etc/ssh etc/rauc etc/sogou lib/modules""".split()
    for name in directories:
        (root / name).mkdir(parents=True, exist_ok=True)
    for name in ("tmp", "var/tmp"):
        (root / name).chmod(0o1777)
    for name in ("var/lib/iwd", "var/lib/bluetooth"):
        (root / name).chmod(0o700)
    run(sys.executable, REPO_ROOT / "system/alpine/configure-rootfs.py", root)
    ca = REPO_ROOT / "system/keys/rauc-ca.cert.pem"
    require(ca.is_file() and ca.stat().st_size > 0,
            "Missing existing RAUC public trust anchor; system/keys is never modified by this builder.")
    install(ca, root / "etc/rauc/ca.cert.pem")
    symlink("ca.cert.pem", root / "etc/rauc/keyring.pem")
    alpine_release = (root / "etc/alpine-release").read_text().strip()
    distro = f"Alpine Linux {alpine_release}"
    properties = {
        "ro.sogou.os": distro, "ro.sogou.base": f"{distro} (edge, musl)",
        "ro.sogou.model": "Sogou E1", "ro.sogou.device": "rk3308b",
        "ro.sogou.ota.repo": "zjm54321/sougo-e1-system", "ro.sogou.build.id": info["build_id"],
        "ro.sogou.build.type": info["build_type"], "ro.sogou.build.date": info["build_date"],
        "ro.sogou.build.tag": info["tag"], "ro.sogou.build.commit": info["git_hash"],
    }
    (root / "etc/sogou/build.prop").write_text("".join(f"{name}={value}\n" for name, value in properties.items()))
    for destination, target in {
        "etc/localtime": "/usr/share/zoneinfo/Asia/Shanghai", "etc/resolv.conf": "/run/resolv.conf",
        "etc/machine-id": "/var/lib/sogou/machine-id", "var/lib/dbus/machine-id": "/etc/machine-id",
        "var/lib/chrony/chrony.id": "/var/lib/sogou/machine-id",
    }.items():
        symlink(target, root / destination)
    (root / "etc/ld-musl-aarch64.path").write_text("/lib:/usr/local/lib:/usr/lib:/opt/sogou/lib\n")
    (root / "etc/sogou/profile").write_text(args.profile + "\n")
    release_file = Path(os.environ.get("SOGOU_KERNEL_RELEASE_FILE") or out / "kernel.release")
    if not release_file.is_file() or not release_file.stat().st_size:
        release_file = work / "out/kernel.release"
    release = release_file.read_text().strip()
    require(release == "6.12.69-sogou-e1", f"Unexpected kernel release: {release}")
    modules = Path(os.environ.get("SOGOU_MODULES_DIR") or work / "modules/lib/modules") / release
    nonempty(modules / "modules.dep")
    copy_tree(modules, root / "lib/modules" / release)
    for name in ("build", "source"):
        target = root / "lib/modules" / release / name
        if target.is_symlink():
            print(f"Removing module source link: {target}")
            target.unlink()
    run("depmod", "-b", root, release)
    for name in ("kernel/drivers/net/wireless/realtek/rtw88/rtw88_8723ds.ko",
                 "kernel/sound/soc/codecs/ac107/snd-soc-ac107.ko"):
        nonempty(root / "lib/modules" / release / name)
    for name in ("rtlbt", "rtl_bt"):
        (root / "lib/firmware" / name).mkdir(parents=True, exist_ok=True)
    config = root / "lib/firmware/rtlbt/rtl8723d_config"
    install(overlay / "lib/firmware/rtlbt/rtl8723d_config", config)
    require(config.stat().st_size == 51, "Incorrect RTL8723D firmware config size")
    symlink("rtl8723d_fw.bin", root / "lib/firmware/rtl_bt/rtl8723ds_fw.bin")
    symlink("../rtlbt/rtl8723d_config", root / "lib/firmware/rtl_bt/rtl8723ds_config.bin")
    for name in ("rtw88/rtw8723d_fw.bin", "rtl_bt/rtl8723d_fw.bin"):
        firmware = root / "lib/firmware" / name
        if not firmware.is_file() or not firmware.stat().st_size:
            run("zstd", "-dc", firmware.with_name(firmware.name + ".zst"), output=firmware)
        nonempty(firmware)
    if not args.assemble_only:
        remove_tree(root / "opt/sogou/apps", root / "opt/sogou")
        (root / "opt/sogou/apps").mkdir()
        (root / "etc/sogou/assembly-only").unlink(missing_ok=True)
        for name in ("sogou-m3-ui", "sogou-bootanim", "sogou-minimal", "umtprd"):
            install(out / name, root / "opt/sogou" / name, 0o755)
        install(out / "sogou-audio-dsp", root / "opt/sogou/bin/sogou-audio-dsp", 0o755)
        install(out / "bin/adbd", root / "opt/sogou/bin/adbd", 0o755)
        install(out / "share/licenses/adbd/adbd-licenses.txt", root / "opt/sogou/share/licenses/adbd/adbd-licenses.txt")
        install(out / "sogou-led-haptic", root / "usr/local/sbin/sogou-led-haptic", 0o755)
        for name in ("libsogou_m3.so", "librnnoise.so.0"):
            install(out / "lib" / name, root / "opt/sogou/lib" / name)
        copy_tree(out / "apps", root / "opt/sogou/apps")
        install(REPO_ROOT / "bsp/assets/boot_logo/boot_anim.sba", root / "opt/sogou/boot_anim.sba")
        (root / "opt/sogou/rauc-boot.env").write_text(rauc_boot_environment(
            REPO_ROOT / "bsp/uboot/patches/0002-sogou-e1-rauc-ab-and-redundant-env.patch"))
    else:
        print("ASSEMBLY_ONLY=1: production app ELFs deliberately omitted; image is NOT flashable.")
        (root / "etc/sogou/assembly-only").touch()
    for directory in ("etc/s6", "sbin", "usr/local/sbin"):
        for item in (root / directory).rglob("*"):
            if item.is_file() and not item.is_symlink() and (
                item.name in ("run", "finish", "init", "rc.shutdown") or item.name.startswith(("SIG", "sogou-"))
            ):
                item.chmod(0o755)
    (root / "usr/sbin/resolvconf").chmod(0o755)
    for name in ("sbin/init", "usr/bin/rauc", "usr/libexec/iwd", "usr/lib/bluetooth/bluetoothd", "usr/bin/bluealsad"):
        require(os.access(root / name, os.X_OK), f"Missing target executable: /{name}")
    require(not (root / "etc/systemd").exists() and not (root / "usr/lib/systemd/system").exists(),
            "Unexpected systemd service tree in Alpine staging.")
    used = int(capture("du", "-s", "--block-size=1", root).split()[0])
    size_mib = max(192, (used + 48 * 1048576 + 16 * 1048576 - 1) // (16 * 1048576) * 16)
    require(not image.is_symlink(), f"Refusing symlinked image: {image}")
    if image.exists():
        print(f"Replacing {image} ({image.stat().st_size} bytes)")
    print(f"STAGING_BYTES={used}")
    if args.profile == "release":
        with image.open("wb"):
            pass
        run("mkfs.erofs", "-d0", "--all-root", "-zlz4hc,9", "-E", "fragments,ztailpacking", image, root)
        run("fsck.erofs", image)
        filesystem, check = "erofs", "FSCK_EROFS_EXIT_STATUS=0"
    else:
        require(size_mib <= 256, f"Debug rootfs needs {size_mib} MiB (maximum 256 MiB).")
        with image.open("wb") as handle:
            handle.truncate(size_mib * 1048576)
        run("fakeroot", "--", sys.executable, REPO_ROOT / "tools/build/make_ext4.py",
            "--stage", root, "--image", image, "--label", "ROOTFS_A")
        run("e2fsck", "-fn", image)
        filesystem, check = "ext4", "E2FSCK_EXIT_STATUS=0"
    size = image.stat().st_size
    require(size <= 256 * 1048576, "Rootfs exceeds 256 MiB slot budget.")
    with logging(out / "rootfs-verification.log"):
        print(f"ROOTFS_PROFILE={args.profile}\nROOTFS_FILESYSTEM={filesystem}\n{check}\nKERNEL_RELEASE={release}"
              f"\nIMAGE_SIZE_BYTES={size}\nASSEMBLY_ONLY={int(args.assemble_only)}\nROOTFS_VERIFICATION=PASS")
    for name, value in (("build-id", info["build_id"]), ("rootfs.profile", args.profile),
                        ("rootfs.assembly-only", str(int(args.assemble_only)))):
        (out / name).write_text(value + "\n")
    print(f"Rootfs ready: {image} ({size} bytes, {filesystem})")


def main() -> None:
    """Run the locked rootfs stage and record its actual exit status."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", choices=("debug", "release"), default=os.environ.get("SOGOU_PROFILE", "debug"))
    parser.add_argument("--repack", action="store_true")
    parser.add_argument("--assemble-only", action="store_true")
    parser.add_argument("--meson-build-dir", type=Path)
    parser.add_argument("--stamp", type=Path)
    args = parser.parse_args()
    work, out = paths()
    work.mkdir(parents=True, exist_ok=True)
    out.mkdir(parents=True, exist_ok=True)
    with lock(work / "alpine-rootfs.lock", "Another Alpine rootfs build is running."):
        with logging(out / f"rootfs-{'repack' if args.repack else 'build'}.log"):
            try:
                assemble(args, work, out)
            except BaseException:
                print("BUILD_EXIT_STATUS=1")
                raise
            print("BUILD_EXIT_STATUS=0")
    stamp(args.stamp)


if __name__ == "__main__":
    main()
