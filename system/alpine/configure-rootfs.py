#!/usr/bin/env python3
"""Apply Alpine post-install essentials without executing AArch64 programs."""

import subprocess
import sys
from pathlib import Path


def install_busybox_applets(root: Path) -> None:
    """Restore Alpine's packaged applet links without running target BusyBox."""
    directories = ("bin", "sbin", "usr/bin", "usr/sbin")
    existing = set()
    for directory in directories:
        path = root / directory
        path.mkdir(parents=True, exist_ok=True)
        existing.update(entry.name for entry in path.iterdir())
    for applet in (root / "etc/busybox-paths.d/busybox").read_text().splitlines():
        path = Path(applet)
        # Do not shadow an existing executable or symlink in another PATH directory.
        if str(path.parent) in directories and path.name not in existing:
            (root / path).symlink_to("/bin/busybox")
            existing.add(path.name)


def configure(root: Path) -> None:
    """Create real password hashes, applet links, system accounts and writable targets."""
    password = subprocess.check_output(["openssl", "passwd", "-6", "sogou"], text=True).strip()
    accounts = [
        ("root", 0, 0, "/root", "/bin/sh", password),
        ("sogou", 1000, 1000, "/home/sogou", "/bin/sh", password),
        ("messagebus", 100, 100, "/var/lib/dbus", "/sbin/nologin", "!"),
        ("chrony", 101, 101, "/var/lib/chrony", "/sbin/nologin", "!"),
        ("sshd", 102, 102, "/var/empty", "/sbin/nologin", "!"),
        ("bluetooth", 103, 103, "/var/lib/bluetooth", "/sbin/nologin", "!"),
        ("nobody", 65534, 65534, "/", "/sbin/nologin", "!"),
    ]
    (root / "etc/passwd").write_text("".join(
        f"{name}:x:{uid}:{gid}:{name}:{home}:{shell}\n"
        for name, uid, gid, home, shell, _ in accounts
    ))
    (root / "etc/shadow").write_text("".join(
        f"{name}:{secret}:20000:0:99999:7:::\n" for name, _, _, _, _, secret in accounts
    ))
    (root / "etc/shadow").chmod(0o600)
    groups = [(name, gid, "sogou" if name == "bluetooth" else "") for name, _, gid, _, _, _ in accounts]
    groups += [("audio", 18, "sogou"), ("video", 27, "sogou"), ("input", 104, "sogou"),
               ("netdev", 105, "sogou"), ("disk", 6, ""), ("tty", 5, "")]
    (root / "etc/group").write_text("".join(f"{name}:x:{gid}:{members}\n" for name, gid, members in groups))
    for directory in ("root/.ssh", "var/empty", "var/lib/chrony", "etc/ssh", "dev/pts", "sys/kernel/config"):
        (root / directory).mkdir(parents=True, exist_ok=True)
    alpine_release = (root / "etc/alpine-release").read_text().strip()
    (root / "etc/os-release").unlink(missing_ok=True)
    (root / "etc/os-release").write_text(
        f'NAME="Alpine Linux"\nID=alpine\nVERSION_ID="{alpine_release}"\n'
        f'PRETTY_NAME="Alpine Linux {alpine_release} (edge, musl)"\n'
    )
    install_busybox_applets(root)
    # syslog/socket/runtime consumers must never write to the EROFS root.
    for directory in ("var/log", "var/cache", "var/tmp"):
        (root / directory).mkdir(parents=True, exist_ok=True)


if __name__ == "__main__":
    configure(Path(sys.argv[1]))
