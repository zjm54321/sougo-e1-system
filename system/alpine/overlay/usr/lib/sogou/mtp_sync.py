#!/usr/bin/env python3
"""Reconcile USB-editable Wi-Fi/SSH files with private persistent configuration."""

import argparse
import base64
import configparser
import fcntl
import hashlib
import json
import os
import sys
import time
from pathlib import Path

README = """Sogou E1 USB configuration

Recordings contains read/write session folders and audio files.
Config/wifi mirrors iwd's *.psk and *.open profiles. Example MyWiFi.psk:
# MyWiFi.psk (SSID = MyWiFi)
[Security]
Passphrase=your-password

Use an 8..63-character WPA passphrase, or PreSharedKey= followed by 64 hex digits.
An open network's MyWiFi.open can contain [Settings] and AutoConnect=true.
For non-ASCII SSIDs or names containing punctuation, use = followed by the
hex-encoded UTF-8 SSID, for example =612f62.psk for a/b.

Config/ssh/authorized_keys accepts one OpenSSH public key per line, for example:
ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAI... your-PC
Never put a private key here. The same keys authorize root and sogou.

Completed edits are applied while MTP is active, on USB disconnect, on boot,
and before Wi-Fi reconnect. Deleting a profile forgets it; an empty or deleted
authorized_keys clears USB-provided keys. If both copies changed, Config wins.
Private iwd/key files use 0600; SSH directories use 0700.
ADB (when enabled) and USB File Transfer give the connected PC root/config access.
"""


def snapshot(directory: Path, *, wifi: bool) -> dict[str, bytes]:
    """Read only regular profiles or authorized_keys, never following PC symlinks."""
    result = {}
    for path in directory.iterdir():
        if (wifi and path.suffix not in {".psk", ".open"}) or (not wifi and path.name != "authorized_keys"):
            continue
        if path.is_symlink() or not path.is_file():
            raise ValueError(f"Configuration must be a regular file: {path}")
        result[path.name] = path.read_bytes()
    return result


def validate(name: str, content: bytes, *, wifi: bool) -> None:
    """Reject malformed or partially copied credentials without replacing live files."""
    text = content.decode("utf-8")
    if "\0" in text:
        raise ValueError(f"NUL in configuration: {name}")
    if wifi:
        settings = configparser.ConfigParser(interpolation=None)
        settings.optionxform = str
        settings.read_string(text)
        if name.endswith(".psk"):
            password = settings.get("Security", "Passphrase", fallback=None)
            key = settings.get("Security", "PreSharedKey", fallback=None)
            if password is None and key is None:
                raise ValueError(f"Missing [Security] credentials: {name}")
            if password is not None and not 8 <= len(password) <= 63:
                raise ValueError(f"Invalid WPA passphrase length: {name}")
            if key is not None and (len(key) != 64 or any(c not in "0123456789abcdefABCDEF" for c in key)):
                raise ValueError(f"Invalid WPA pre-shared key: {name}")
        elif not settings.sections():
            raise ValueError(f"Missing iwd section: {name}")
    else:
        for line in text.splitlines():
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            # OpenSSH also accepts options before the key type.
            fields = line.split()
            index = next((i for i, field in enumerate(fields)
                          if field.startswith(("ssh-", "ecdsa-", "sk-"))), None)
            if index is None or index + 1 >= len(fields):
                raise ValueError("Expected an OpenSSH public key in authorized_keys")
            base64.b64decode(fields[index + 1], validate=True)


def install(path: Path, content: bytes, mode: int, uid: int, gid: int) -> None:
    """Replace changed bytes atomically and enforce ownership even on unchanged files."""
    if path.is_symlink():
        raise ValueError(f"Configuration must not be a symlink: {path}")
    if not path.exists() or path.read_bytes() != content:
        temporary = path.with_name(f".{path.name}.{os.getpid()}.tmp")
        fd = os.open(temporary, os.O_CREAT | os.O_EXCL | os.O_WRONLY, mode)
        try:
            with os.fdopen(fd, "wb") as output:
                output.write(content)
                output.flush()
                os.fsync(output.fileno())
            temporary.replace(path)
        finally:
            temporary.unlink(missing_ok=True)
    path.chmod(mode)
    if os.geteuid() == 0:
        os.chown(path, uid, gid)


def digest(content: bytes | None) -> str | None:
    """Represent missing files separately from empty files for deletion propagation."""
    return hashlib.sha256(content).hexdigest() if content is not None else None


def reconcile(private: Path, public: Path, previous: dict, *, wifi: bool) -> dict:
    """Propagate edits/deletions on either side; USB edits win simultaneous conflicts."""
    left, right = snapshot(private, wifi=wifi), snapshot(public, wifi=wifi)
    result = {}
    for name in sorted(left.keys() | right.keys() | previous.keys()):
        old = previous.get(name)
        exported = right.get(name)
        local = left.get(name)
        selected = exported if digest(exported) != old else local
        if selected is None:
            (private / name).unlink(missing_ok=True)
            (public / name).unlink(missing_ok=True)
            continue
        try:
            validate(name, selected, wifi=wifi)
        except (ValueError, configparser.Error) as exc:
            print(f"sogou-mtp-sync: rejected {public / name}: {exc}", file=sys.stderr, flush=True)
            if old is not None:
                result[name] = old
            continue
        install(private / name, selected, 0o600, 0, 0)
        install(public / name, selected, 0o600, 1000, 1000)
        result[name] = digest(selected)
    return result


def synchronize(data: Path = Path("/data"), root_home: Path = Path("/root"),
                user_home: Path = Path("/home/sogou")) -> None:
    """Synchronize profiles/keys under one lock and update both SSH home copies."""
    exported = data / "mtp-config"
    private_wifi, public_wifi = data / "iwd", exported / "wifi"
    private_ssh, public_ssh = data / "etc/ssh", exported / "ssh"
    for directory in (private_wifi, public_wifi, private_ssh, public_ssh, data / "recordings"):
        directory.mkdir(parents=True, exist_ok=True)
    for directory in (private_wifi, public_wifi, public_ssh):
        directory.chmod(0o700)
        if os.geteuid() == 0:
            os.chown(directory, 1000 if directory in (public_wifi, public_ssh) else 0,
                     1000 if directory in (public_wifi, public_ssh) else 0)
    lock = os.open(data / ".mtp-sync.lock", os.O_CREAT | os.O_RDWR, 0o600)
    with os.fdopen(lock, "rb") as locked:
        fcntl.flock(locked, fcntl.LOCK_EX)
        manifest = data / ".mtp-sync.json"
        previous = json.loads(manifest.read_text()) if manifest.exists() else {}
        current = {
            "wifi": reconcile(private_wifi, public_wifi, previous.get("wifi", {}), wifi=True),
            "ssh": reconcile(private_ssh, public_ssh, previous.get("ssh", {}), wifi=False),
        }
        keys = private_ssh / "authorized_keys"
        content = keys.read_bytes() if keys.exists() else b""
        if not content and not previous.get("ssh") and not keys.exists():
            install(keys, b"", 0o600, 0, 0)
            install(public_ssh / "authorized_keys", b"", 0o600, 1000, 1000)
            current["ssh"] = {"authorized_keys": digest(b"")}
        for home, uid in ((root_home, 0), (user_home, 1000)):
            directory = home / ".ssh"
            directory.mkdir(parents=True, exist_ok=True)
            directory.chmod(0o700)
            if os.geteuid() == 0:
                os.chown(directory, uid, uid)
            install(directory / "authorized_keys", content, 0o600, uid, uid)
        install(exported / "README.txt", README.encode(), 0o644, 1000, 1000)
        install(manifest, (json.dumps(current, sort_keys=True) + "\n").encode(), 0o600, 0, 0)


def main() -> int:
    """Run once at boot/USB transitions, or monitor completed MTP edits continuously."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--watch", action="store_true")
    args = parser.parse_args()
    while True:
        try:
            synchronize()
        except (OSError, ValueError, configparser.Error) as exc:
            print(f"sogou-mtp-sync: {exc}", file=sys.stderr, flush=True)
            if not args.watch:
                return 1
        if not args.watch:
            return 0
        time.sleep(1)


if __name__ == "__main__":
    raise SystemExit(main())
