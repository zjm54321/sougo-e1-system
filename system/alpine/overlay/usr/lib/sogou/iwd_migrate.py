#!/usr/bin/env python3
"""Convert old NetworkManager keyfiles once, without modifying saved iwd credentials."""

import argparse
import configparser
import re
from pathlib import Path

from iwd_profiles import credentials, profile_name, write_profile


def unescape(value: str) -> str:
    """Decode GLib keyfile escapes used by NetworkManager SSID/password values."""
    escapes = {"s": " ", "n": "\n", "r": "\r", "t": "\t", "\\": "\\", ";": ";"}
    return re.sub(r"\\([snrt\\;])", lambda match: escapes[match[1]], value)


def migrate(source: Path, destination: Path) -> int:
    """Migrate WPA-PSK profiles; skip non-Wi-Fi files and existing networks."""
    count = 0
    for path in sorted(source.glob("*.nmconnection")):
        parser = configparser.ConfigParser(interpolation=None, strict=False)
        try:
            parser.read_string(path.read_text())
            section = "wifi" if parser.has_section("wifi") else "802-11-wireless"
            if not parser.has_option(section, "ssid"):
                continue
            ssid = parser.get(section, "ssid")
            if re.fullmatch(r"(?:[0-9]{1,3};)+", ssid):
                ssid = bytes(int(number) for number in ssid.split(";") if number).decode()
            else:
                ssid = unescape(ssid)
            security = "wifi-security" if parser.has_section("wifi-security") else "802-11-wireless-security"
            if not parser.has_option(security, "psk"):
                continue
            password = unescape(parser.get(security, "psk"))
            if write_profile(destination / profile_name(ssid), credentials(password)):
                count += 1
        except (ValueError, configparser.Error, UnicodeError) as exc:
            print(f"Skipping invalid NM profile {path.name}: {exc}", file=__import__("sys").stderr)
    return count


def main() -> int:
    """Run first-boot migration on both user-exported and old Debian bind paths."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, action="append")
    parser.add_argument("--destination", type=Path, default=Path("/data/iwd"))
    args = parser.parse_args()
    sources = args.source or [Path("/data/nm-connections"), Path("/data/etc/NetworkManager/system-connections")]
    count = sum(migrate(source, args.destination) for source in sources)
    print(f"IWD_MIGRATED={count}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
