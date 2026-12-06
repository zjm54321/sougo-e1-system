#!/usr/bin/env python3
"""Control iwd Wi-Fi on wlan0 while preserving the appliance's JSON CLI."""

import argparse
import io
import json
import os
import re
import subprocess
from pathlib import Path

from iwd_profiles import credentials, profile_name, profile_ssid, read_profile, write_profile
from mtp_sync import synchronize

IFACE = "wlan0"
PROFILES = Path(os.environ.get("SOGOU_IWD_DIR", "/var/lib/iwd"))
STATE = Path(os.environ.get("SOGOU_WIFI_STATE_DIR", "/var/lib/sogou"))


def run(*args: str, wait: int = 10) -> str:
    """Run a bounded command without shell interpretation or localized output."""
    try:
        result = subprocess.run(args, env={**os.environ, "LC_ALL": "C", "TERM": "dumb"},
                                capture_output=True, text=True, timeout=wait)
    except subprocess.TimeoutExpired as exc:
        raise RuntimeError("iwd command timed out") from exc
    if result.returncode:
        raise RuntimeError(result.stderr.strip() or result.stdout.strip() or f"{args[0]} failed ({result.returncode})")
    return re.sub(r"\x1b\[[0-9;]*[A-Za-z]", "", result.stdout).rstrip("\n")


def saved_profiles() -> dict[str, Path]:
    """Map saved WPA/open networks to their actual SSIDs."""
    profiles = {}
    for path in sorted(PROFILES.glob("*")):
        if path.suffix in (".psk", ".open", ".8021x"):
            profiles[profile_ssid(path)] = path
    return profiles


def addresses() -> list[str]:
    """Read IPv4/IPv6 addresses using iproute2's stable JSON representation."""
    records = json.loads(run("ip", "-j", "address", "show", "dev", IFACE))
    return [f"{address['local']}/{address['prefixlen']}" for record in records
            for address in record.get("addr_info", []) if address.get("scope") == "global"]


def ip_address() -> str | None:
    """Return the first IPv4 address, or IPv6 for an IPv6-only network."""
    values = addresses()
    values.sort(key=lambda value: ":" in value)
    return values[0].split("/")[0] if values else None


def link() -> dict:
    """Parse the kernel's live SSID, frequency and signal (not a cached scan)."""
    text = run("iw", "dev", IFACE, "link")
    result = {"connected": "Connected to " in text, "ssid": None, "signal_dbm": None, "frequency_mhz": None}
    for field, pattern, convert in (
        ("ssid", r"^\s*SSID: (.*)$", str),
        ("signal_dbm", r"^\s*signal: (-?\d+)", int),
        ("frequency_mhz", r"^\s*freq: (\d+)", int),
    ):
        match = re.search(pattern, text, re.MULTILINE)
        if match:
            result[field] = convert(match[1])
    return result


def quality(dbm: int | None) -> int | None:
    """Convert dBm to the UI's 0..100 signal percentage."""
    return max(0, min(100, 2 * (dbm + 100))) if dbm is not None else None


def enabled() -> bool:
    """Query iwd's actual device power rather than a persisted preference."""
    return bool(re.search(r"^\s*(?:\*\s+)?Powered\s+on\s*$", run("iwctl", "device", IFACE, "show"), re.MULTILINE))


def status() -> dict:
    """Return exactly the legacy status keys and null behavior."""
    result = {"enabled": enabled(), "connected": False, "ssid": None, "ip": None, "signal": None}
    if result["enabled"]:
        current = link()
        if current["connected"]:
            result.update(connected=True, ssid=current["ssid"], ip=ip_address(), signal=quality(current["signal_dbm"]))
    return result


def scan() -> list[dict]:
    """Ask iwd to scan, then merge iwd known scan results with kernel BSS dump."""
    try:
        run("iwctl", "station", IFACE, "scan", wait=20)
    except RuntimeError:
        pass
    active = link()["ssid"]
    saved = saved_profiles()
    networks = {}
    try:
        dump = run("iw", "dev", IFACE, "scan", "dump")
        for block in re.split(r"(?m)^BSS ", dump)[1:]:
            match = re.search(r"^\s*SSID: (.*)$", block, re.MULTILINE)
            if not match or not match[1]:
                continue
            ssid = match[1]
            signal = re.search(r"signal: (-?\d+)", block)
            security = "WPA2" if "RSN:" in block else "WPA1" if "WPA:" in block else "WEP" if "Privacy" in block else "open"
            ap = {"ssid": ssid, "signal": quality(int(signal[1])) if signal else 0,
                  "security": security, "active": ssid == active, "saved": ssid in saved}
            previous = networks.get(ssid)
            if previous is None or (ap["active"], ap["signal"]) > (previous["active"], previous["signal"]):
                networks[ssid] = ap
    except RuntimeError:
        pass
    try:
        table = run("iwctl", "station", IFACE, "get-networks", wait=10)
        for line in table.splitlines():
            m = re.match(r"^\s*(?:>\s+)?(.+?)\s{2,}(psk|open|8021x|wep)\s+(\*+)\s*$", line, re.IGNORECASE)
            if not m:
                continue
            ssid = m.group(1).strip()
            if not ssid or ssid == "Network name":
                continue
            sec_raw = m.group(2).lower()
            security = "WPA2" if sec_raw == "psk" else "802.1X" if sec_raw == "8021x" else sec_raw.upper() if sec_raw == "wep" else "open"
            stars = len(m.group(3))
            sig = min(100, stars * 25)
            ap = {"ssid": ssid, "signal": sig, "security": security,
                  "active": ssid == active, "saved": ssid in saved}
            if ssid not in networks:
                networks[ssid] = ap
    except RuntimeError:
        pass
    return sorted(networks.values(), key=lambda ap: (not ap["active"], -ap["signal"], ap["ssid"].casefold()))


def connect(ssid: str, password: str | None) -> dict:
    """Persist credentials securely and let iwd negotiate the connection."""
    profile_name(ssid)
    synchronize()
    if password is not None:
        write_profile(PROFILES / profile_name(ssid), credentials(password), replace=True)
    run("iwctl", "station", IFACE, "connect", ssid, wait=35)
    return {"ok": True, "message": "Connected", "ip": ip_address()}


def details(ssid: str | None = None) -> dict:
    """Preserve detailed JSON keys, including the old cloned-MAC policy field."""
    result = status()
    selected = ssid or result["ssid"]
    active = selected == result["ssid"] and result["connected"]
    result.update(ssid=selected, signal_dbm=None, frequency_mhz=None, security=None,
                  ipv4=[], gateway=None, dns=[], mac=None, mac_mode="permanent",
                  **{"cloned-mac-address": "permanent"})
    if not active:
        result.update(connected=False, ip=None, signal=None)
    profile = saved_profiles().get(selected)
    if profile:
        settings = read_profile(profile)
        randomized = settings.getboolean("Settings", "AlwaysRandomizeAddress", fallback=False)
        result.update(profile_uuid=profile.name, mac_mode="random" if randomized else "permanent")
        result["cloned-mac-address"] = result["mac_mode"]
        result["security"] = "open" if profile.suffix == ".open" else "WPA2"
    if active:
        current = link()
        result.update(signal_dbm=current["signal_dbm"], frequency_mhz=current["frequency_mhz"])
        result["ipv4"] = [value for value in addresses() if ":" not in value]
        routes = json.loads(run("ip", "-j", "route", "show", "default", "dev", IFACE))
        result["gateway"] = next((route["gateway"] for route in routes if "gateway" in route), None)
        records = json.loads(run("ip", "-j", "link", "show", "dev", IFACE))
        result["mac"] = records[0].get("address") if records else None
        resolv = Path(os.environ.get("SOGOU_RESOLV_CONF", "/etc/resolv.conf"))
        result["dns"] = [line.split()[1] for line in resolv.read_text().splitlines()
                         if line.startswith("nameserver ") and len(line.split()) > 1]
    return result


def mac_mode(ssid: str, mode: str) -> dict:
    """Set iwd's per-network address override, then reconnect the active network."""
    profile = saved_profiles().get(ssid)
    if profile is None:
        raise RuntimeError(f"no saved profile for {ssid}")
    settings = read_profile(profile)
    if not settings.has_section("Settings"):
        settings.add_section("Settings")
    if mode == "random":
        settings.remove_option("Settings", "AddressOverride")
        settings["Settings"]["AlwaysRandomizeAddress"] = "true"
    else:
        records = json.loads(run("ip", "-j", "link", "show", "dev", IFACE))
        settings["Settings"]["AddressOverride"] = records[0].get("permaddr", records[0]["address"])
        settings["Settings"]["AlwaysRandomizeAddress"] = "false"
    output = io.StringIO()
    settings.write(output, space_around_delimiters=False)
    write_profile(profile, output.getvalue(), replace=True)
    if link()["ssid"] == ssid:
        run("iwctl", "station", IFACE, "disconnect")
        run("iwctl", "station", IFACE, "connect", ssid, wait=35)
    return {"ok": True, "ssid": ssid, "mac_mode": mode, "cloned-mac-address": mode}


def toggle(value: bool) -> dict:
    """Persist radio preference and apply it without restarting iwd."""
    STATE.mkdir(parents=True, exist_ok=True)
    (STATE / "wifi_enabled").write_text("1\n" if value else "0\n")
    run("rfkill", "unblock" if value else "block", "wifi")
    run("iwctl", "device", IFACE, "set-property", "Powered", "on" if value else "off")
    return {"ok": True, "enabled": enabled()}


def main() -> int:
    """Dispatch the existing CLI plus enable/disable aliases; failures remain JSON."""
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    for command in ("status", "scan", "disconnect", "enable", "disable"):
        commands.add_parser(command)
    commands.add_parser("details").add_argument("ssid", nargs="?")
    commands.add_parser("forget").add_argument("ssid")
    commands.add_parser("toggle").add_argument("state", choices=("on", "off"))
    join = commands.add_parser("connect")
    join.add_argument("ssid")
    join.add_argument("password", nargs="?")
    mac = commands.add_parser("mac-mode")
    mac.add_argument("ssid")
    mac.add_argument("mode", choices=("random", "permanent"))
    args = parser.parse_args()
    try:
        match args.command:
            case "status": result = status()
            case "scan": result = scan()
            case "details": result = details(args.ssid)
            case "connect": result = connect(args.ssid, args.password)
            case "mac-mode": result = mac_mode(args.ssid, args.mode)
            case "enable" | "disable" | "toggle":
                result = toggle(args.command == "enable" or (args.command == "toggle" and args.state == "on"))
            case "disconnect":
                run("iwctl", "station", IFACE, "disconnect")
                result = {"ok": True}
            case "forget":
                profile = saved_profiles().get(args.ssid)
                if profile is None:
                    raise RuntimeError(f"no saved profile for {args.ssid}")
                run("iwctl", "known-networks", args.ssid, "forget")
                profile.unlink(missing_ok=True)
                result = {"ok": True}
        print(json.dumps(result, ensure_ascii=False))
        return 0
    except (OSError, RuntimeError, ValueError) as exc:
        result = {"ok": False, "message": str(exc)}
        if args.command == "connect":
            result["ip"] = None
        print(json.dumps(result, ensure_ascii=False))
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
