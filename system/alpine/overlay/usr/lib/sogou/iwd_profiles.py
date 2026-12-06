"""Shared iwd profile naming and safe credential serialization."""

import configparser
import os
import re
from pathlib import Path


def profile_name(ssid: str, suffix: str = "psk") -> str:
    """Encode SSIDs with iwd's filename convention, including slashes and Unicode."""
    if not ssid or not 1 <= len(ssid.encode()) <= 32 or "\0" in ssid:
        raise ValueError("SSID must contain 1..32 UTF-8 bytes")
    name = ssid if re.fullmatch(r"[A-Za-z0-9 _-]+", ssid) else "=" + ssid.encode().hex()
    return f"{name}.{suffix}"


def profile_ssid(path: Path) -> str:
    """Decode iwd's ASCII or hex-encoded network filename."""
    name = path.stem
    return bytes.fromhex(name[1:]).decode() if name.startswith("=") else name


def credentials(password: str) -> str:
    """Serialize a WPA passphrase or a 64-hex pre-shared key without INI injection."""
    if re.fullmatch(r"[0-9a-fA-F]{64}", password):
        return f"[Security]\nPreSharedKey={password}\n[Settings]\nAutoConnect=true\n"
    if not 8 <= len(password) <= 63 or any(ord(char) < 32 or ord(char) > 126 for char in password):
        raise ValueError("WPA passphrase must contain 8..63 printable ASCII characters")
    escaped = password.replace("\\", "\\\\")
    if escaped.startswith(" "):
        escaped = "\\s" + escaped[1:]
    return f"[Security]\nPassphrase={escaped}\n[Settings]\nAutoConnect=true\n"


def write_profile(path: Path, content: str, *, replace: bool = False) -> bool:
    """Install mode-0600 credentials atomically, never replacing a migrated profile."""
    path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    temporary = path.with_name(f".{path.name}.{os.getpid()}.tmp")
    fd = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    try:
        with os.fdopen(fd, "w") as output:
            output.write(content)
        if replace:
            temporary.replace(path)
        else:
            try:
                path.hardlink_to(temporary)
            except FileExistsError:
                return False
        return True
    finally:
        temporary.unlink(missing_ok=True)


def read_profile(path: Path) -> configparser.ConfigParser:
    """Read iwd settings without interpolation or password expansion."""
    parser = configparser.ConfigParser(interpolation=None)
    parser.optionxform = str
    parser.read(path)
    return parser
