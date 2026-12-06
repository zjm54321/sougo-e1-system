#!/usr/bin/env python3
"""Exercise real release/debug image assembly with a Python sudo-call guard."""

from __future__ import annotations

import os
import re
import shutil
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/build"))
from common import REPO_ROOT, capture, copy_tree, install, logging, paths, require, run

IMAGE_FILES = (
    "/sbin/init", "/opt/sogou/bin/adbd", "/opt/sogou/boot_anim.sba", "/usr/bin/rauc",
    "/usr/libexec/iwd", "/usr/lib/bluetooth/bluetoothd", "/usr/bin/bluealsad",
    "/lib/firmware/rtw88/rtw8723d_fw.bin", "/lib/firmware/rtl_bt/rtl8723d_fw.bin",
    "/lib/modules/6.12.69-sogou-e1/modules.dep",
)


def verify_config(root: Path, profile: str) -> None:
    """Retain account, firmware, service, musl closure and production-app checks."""
    shadow = dict((line.split(":")[0], line.split(":")[1]) for line in (root / "etc/shadow").read_text().splitlines())
    assert re.fullmatch(r"\$6\$[^$]+\$[./A-Za-z0-9]{86}", shadow["root"])
    assert shadow["root"] == shadow["sogou"]
    text = (root / "etc/passwd").read_text()
    assert all(f"{name}:x:" in text for name in ("root", "sogou", "messagebus", "chrony", "sshd", "bluetooth"))
    assert (root / "lib/firmware/rtlbt/rtl8723d_config").stat().st_size == 51
    assert (root / "lib/firmware/rtl_bt/rtl8723ds_fw.bin").readlink() == Path("rtl8723d_fw.bin")
    assert (root / "lib/firmware/rtl_bt/rtl8723ds_config.bin").readlink() == Path("../rtlbt/rtl8723d_config")
    assert (root / "etc/localtime").readlink() == Path("/usr/share/zoneinfo/Asia/Shanghai")
    assert (root / "etc/resolv.conf").readlink() == Path("/run/resolv.conf")
    properties = dict(line.split("=", 1) for line in (root / "etc/sogou/build.prop").read_text().splitlines())
    alpine_release = (root / "etc/alpine-release").read_text().strip()
    assert alpine_release
    distro = f"Alpine Linux {alpine_release}"
    assert properties["ro.sogou.os"] == distro
    assert properties["ro.sogou.base"] == f"{distro} (edge, musl)"
    assert (root / "etc/os-release").read_text().splitlines() == [
        'NAME="Alpine Linux"', "ID=alpine", f'VERSION_ID="{alpine_release}"',
        f'PRETTY_NAME="{distro} (edge, musl)"',
    ]
    for applet in ("ls", "uname"):
        assert (root / "bin" / applet).readlink() == Path("/bin/busybox")
    assert properties["ro.sogou.build.id"].endswith("-" + profile)
    assert properties["ro.sogou.build.type"] == ("user" if profile == "release" else "userdebug")
    assert not (root / "usr/lib/art").exists()
    assert "/usr/lib/art" not in (root / "etc/ld-musl-aarch64.path").read_text()
    installed = (root / "lib/apk/db/installed").read_text()
    assert not re.search(r"^P:(?:adbd|art_standalone|mesa[^\n]*|llvm[^\n]*)$", installed, re.M)
    assert "/opt/sogou/sogou-bootanim /opt/sogou/boot_anim.sba" in (root / "etc/s6/services/sogou-bootanim/run").read_text()
    assert "/usr/lib/bluetooth/bluetoothd -n" in (root / "etc/s6/services/bluetoothd/run").read_text()
    mtp = (root / "etc/umtprd/umtprd.conf").read_text()
    assert 'storage "/data/recordings" "Recordings" "rw"' in mtp
    assert 'storage "/data/mtp-config" "Config" "rw"' in mtp
    assert 'firmware_version "Alpine Linux"' in mtp
    assert (root / "usr/local/sbin/sogou-mtp-sync").stat().st_mode & 0o111
    assert "AuthorizedKeysFile .ssh/authorized_keys /etc/ssh/authorized_keys" in (root / "etc/ssh/sshd_config").read_text()
    assert (root / "opt/sogou/sogou-minimal").is_file()
    assert b"/usr/bin/fw_setenv" in (root / "opt/sogou/sogou-minimal").read_bytes()
    assert (root / "usr/bin/fw_setenv").exists() or (root / "usr/bin/fw_setenv").is_symlink()
    assert (root / "etc/s6/services/sshd/down").is_file()
    assert not (root / "etc/systemd").exists()
    print("ROOTFS_CONFIG_PASS=1 BUILD_ID=" + properties["ro.sogou.build.id"])


def main() -> None:
    """Build both profiles with a guard that rejects and records every sudo call."""
    if any(shutil.which(tool) is None for tool in ("dump.erofs", "debugfs", "readelf")):
        os.execvp("nix", ["nix", "develop", str(REPO_ROOT), "--command", "python3", str(Path(__file__).resolve())])
    os.environ.setdefault("SOGOU_WORK_DIR", "/tmp/opencode/sogou-e1-build")
    os.environ.setdefault("SOGOU_OUT_DIR", "/tmp/opencode/sogou-alpine-test-out")
    work, out = paths()
    work.mkdir(parents=True, exist_ok=True)
    out.mkdir(parents=True, exist_ok=True)
    trace = out / "sudo-invocations.log"
    trace.write_text("")
    os.environ["SOGOU_SUDO_TRACE"] = str(trace)
    with tempfile.TemporaryDirectory(prefix="sudo-guard.", dir=work) as directory:
        guard = Path(directory)
        binary = guard / "sudo"
        binary.write_text(f"#!{sys.executable}\nimport os, sys\n"
                          "with open(os.environ['SOGOU_SUDO_TRACE'], 'a') as log:\n"
                          "    log.write(' '.join(sys.argv[1:]) + '\\n')\n"
                          "raise SystemExit(99)\n")
        binary.chmod(0o755)
        os.environ["PATH"] = f"{guard}:{os.environ['PATH']}"
        try:
            require(not (REPO_ROOT / "system/alpine/prune-adbd-closure.py").exists(), "Unexpected adbd closure pruning")
            if not (out / "bin/adbd").is_file():
                for name in ("sogou-m3-ui", "sogou-led-haptic", "sogou-audio-dsp", "sogou-minimal", "sogou-bootanim",
                             "umtprd", "lib", "apps", "bin", "share"):
                    source = REPO_ROOT / "out" / name
                    if source.is_dir():
                        copy_tree(source, out / name)
                    else:
                        install(source, out / name, source.stat().st_mode & 0o777)
            root = work / "alpine-rootfs-staging"
            for profile in ("release", "debug"):
                with logging(out / f"validation-{profile}.log"):
                    run(sys.executable, REPO_ROOT / "system/alpine/build_rootfs.py", "--profile", profile)
                install(out / "rootfs-verification.log", out / f"rootfs-{profile}-verification.log")
                for name in IMAGE_FILES:
                    if profile == "release":
                        result = capture("dump.erofs", f"--path={name}", out / "rootfs.img")
                        assert "regular file" in result and "Uid: 0   Gid: 0" in result
                    else:
                        result = capture("debugfs", "-R", f"stat {name}", out / "rootfs.img")
                        assert "Type: regular" in result and re.search(r"User:\s+0\s+Group:\s+0", result)
                    print(f"IMAGE_FILE_PASS={name} PROFILE={profile} ROOT_UID_GID=0:0")
                verify_config(root, profile)
                destination = out / f"rootfs-{profile}.img"
                require(not destination.is_symlink(), f"Refusing symlinked image: {destination}")
                run("cp", "--reflink=auto", out / "rootfs.img", destination)
                print(f"VALIDATED_IMAGE={destination} SIZE_BYTES={destination.stat().st_size}")
        finally:
            require(not trace.stat().st_size, f"Forbidden sudo invocation: {trace.read_text()}")
            print("SUDO_INVOCATIONS=0")


if __name__ == "__main__":
    main()
