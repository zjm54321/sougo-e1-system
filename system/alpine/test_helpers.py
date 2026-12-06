#!/usr/bin/env python3
"""Rootless coverage for Alpine Wi-Fi, SSH policy and bidirectional USB config."""

import contextlib
import importlib
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

OVERLAY = Path(__file__).parent / "overlay"
sys.path.insert(0, str(OVERLAY / "usr/lib/sogou"))
wifi = importlib.import_module("wifi_ctl")
migration = importlib.import_module("iwd_migrate")
profiles = importlib.import_module("iwd_profiles")
mtp = importlib.import_module("mtp_sync")


class WifiTests(unittest.TestCase):
    """Test stable JSON contracts against representative iwd/iw/ip command data."""

    def setUp(self) -> None:
        self.temporary = tempfile.TemporaryDirectory(prefix="sogou-wifi-", dir="/tmp/opencode")
        self.root = Path(self.temporary.name)
        self.profiles = self.root / "iwd"
        self.profiles.mkdir()
        self.power = True
        self.connected = True
        self.commands = []
        self.patches = [
            patch.object(wifi, "PROFILES", self.profiles),
            patch.object(wifi, "STATE", self.root / "state"),
            patch.object(wifi, "run", self.run_command),
            patch.object(wifi, "synchronize"),
            patch.dict(os.environ, {"SOGOU_RESOLV_CONF": str(self.root / "resolv.conf")}),
        ]
        (self.root / "resolv.conf").write_text("nameserver 192.168.1.1\n")
        for item in self.patches:
            item.start()
        self.addCleanup(self.temporary.cleanup)
        for item in self.patches:
            self.addCleanup(item.stop)

    def run_command(self, *args: str, wait: int = 10) -> str:
        """Emulate commands without invoking any host network tool."""
        self.commands.append(args)
        if args[:2] == ("iwctl", "device"):
            if "set-property" in args:
                self.power = args[-1] == "on"
                return ""
            return f"  Powered              {'on' if self.power else 'off'}\n"
        if args[:4] == ("iw", "dev", "wlan0", "link"):
            return ("Connected to aa:bb:cc:dd:ee:ff\n\tSSID: CMCC-DEDu2\n\tfreq: 2412\n"
                    "\tsignal: -53 dBm\n") if self.connected else "Not connected.\n"
        if args[:4] == ("iw", "dev", "wlan0", "scan"):
            return ("BSS aa:bb\n\tsignal: -53.00 dBm\n\tSSID: CMCC-DEDu2\n\tRSN:\n"
                    "BSS cc:dd\n\tsignal: -78.00 dBm\n\tSSID: CMCC-DEDu2\n\tRSN:\n"
                    "BSS ee:ff\n\tsignal: -40.00 dBm\n\tSSID: Guest\n"
                    "BSS 11:22\n\tsignal: -45.00 dBm\n\tSSID: \n")
        if args[:3] == ("ip", "-j", "address"):
            return json.dumps([{"addr_info": [{"local": "192.168.1.6", "prefixlen": 24, "scope": "global"}]}])
        if args[:3] == ("ip", "-j", "route"):
            return '[{"gateway":"192.168.1.1"}]'
        if args[:3] == ("ip", "-j", "link"):
            return '[{"address":"02:11:22:33:44:55","permaddr":"00:11:22:33:44:55"}]'
        return ""

    def cli(self, *args: str) -> tuple[int, object]:
        """Capture exactly one JSON result from the production dispatcher."""
        output = io.StringIO()
        with patch.object(sys, "argv", ["sogou-wifi-ctl", *args]), contextlib.redirect_stdout(output):
            code = wifi.main()
        return code, json.loads(output.getvalue())

    def test_status_contract(self) -> None:
        self.assertEqual(self.cli("status"), (0, {
            "enabled": True, "connected": True, "ssid": "CMCC-DEDu2", "ip": "192.168.1.6", "signal": 94,
        }))

    def test_iwctl_settable_powered_row(self) -> None:
        for power, expected in (("on", True), ("off", False)):
            with self.subTest(power=power), patch.object(
                wifi, "run", return_value=f"  *  Powered               {power}"
            ) as run:
                self.assertIs(wifi.enabled(), expected)
                run.assert_called_once_with("iwctl", "device", "wlan0", "show")

    def test_disabled_and_disconnect_status(self) -> None:
        self.power = False
        self.assertEqual(self.cli("status"), (0, {
            "enabled": False, "connected": False, "ssid": None, "ip": None, "signal": None,
        }))
        self.power = True
        self.connected = False
        self.assertFalse(self.cli("status")[1]["connected"])

    def test_scan_dedup_active_saved_order(self) -> None:
        profiles.write_profile(self.profiles / "CMCC-DEDu2.psk", profiles.credentials("password"))
        code, networks = self.cli("scan")
        self.assertEqual(code, 0)
        self.assertEqual(len(networks), 2)
        self.assertEqual(networks[0], {
            "ssid": "CMCC-DEDu2", "signal": 94, "security": "WPA2", "active": True, "saved": True,
        })
        self.assertEqual(networks[1]["security"], "open")

    def test_connect_credentials_and_no_shell(self) -> None:
        code, result = self.cli("connect", "a/网络", "pass$word")
        self.assertEqual((code, result), (0, {"ok": True, "message": "Connected", "ip": "192.168.1.6"}))
        path = self.profiles / profiles.profile_name("a/网络")
        self.assertEqual(path.stat().st_mode & 0o777, 0o600)
        self.assertIn("Passphrase=pass$word", path.read_text())
        self.assertIn(("iwctl", "station", "wlan0", "connect", "a/网络"), self.commands)
        self.assertNotIn("nmcli", str(self.commands))
        wifi.synchronize.assert_called_once()

    def test_connect_error_json(self) -> None:
        with patch.object(wifi, "run", side_effect=RuntimeError("connection failed")):
            self.assertEqual(self.cli("connect", "Guest"), (
                1, {"ok": False, "message": "connection failed", "ip": None},
            ))

    def test_toggle_enable_disable(self) -> None:
        self.assertEqual(self.cli("disable"), (0, {"ok": True, "enabled": False}))
        self.assertEqual((self.root / "state/wifi_enabled").read_text(), "0\n")
        self.assertEqual(self.cli("toggle", "on"), (0, {"ok": True, "enabled": True}))
        self.assertEqual(self.cli("enable"), (0, {"ok": True, "enabled": True}))

    def test_details_and_mac_policy(self) -> None:
        profiles.write_profile(self.profiles / "CMCC-DEDu2.psk", profiles.credentials("password"))
        self.assertEqual(self.cli("mac-mode", "CMCC-DEDu2", "random")[0], 0)
        result = self.cli("details")[1]
        self.assertEqual(result["mac_mode"], "random")
        self.assertEqual(result["signal_dbm"], -53)
        self.assertEqual(result["frequency_mhz"], 2412)
        self.assertEqual(result["ipv4"], ["192.168.1.6/24"])
        self.assertEqual(result["gateway"], "192.168.1.1")
        self.assertEqual(result["dns"], ["192.168.1.1"])
        self.assertEqual(self.cli("mac-mode", "CMCC-DEDu2", "permanent")[0], 0)
        self.assertIn("AddressOverride=00:11:22:33:44:55", (self.profiles / "CMCC-DEDu2.psk").read_text())

    def test_forget_and_disconnect(self) -> None:
        profiles.write_profile(self.profiles / "CMCC-DEDu2.psk", profiles.credentials("password"))
        self.assertEqual(self.cli("disconnect"), (0, {"ok": True}))
        self.assertEqual(self.cli("forget", "CMCC-DEDu2"), (0, {"ok": True}))
        self.assertFalse((self.profiles / "CMCC-DEDu2.psk").exists())
        self.assertEqual(self.cli("forget", "missing")[0], 1)


class MigrationTests(unittest.TestCase):
    """Validate existing-device auto-connect, idempotency and credential safety."""

    def test_migration_idempotent_special_and_raw_key(self) -> None:
        with tempfile.TemporaryDirectory(prefix="sogou-migrate-", dir="/tmp/opencode") as directory:
            root = Path(directory)
            source, destination = root / "nm", root / "iwd"
            source.mkdir()
            (source / "wifi.nmconnection").write_text(
                "[connection]\ntype=wifi\n[wifi]\nssid=CMCC-DEDu2\n[wifi-security]\npsk=pass$word\n"
            )
            self.assertEqual(migration.migrate(source, destination), 1)
            network = destination / "CMCC-DEDu2.psk"
            self.assertIn("Passphrase=pass$word", network.read_text())
            self.assertEqual(network.stat().st_mode & 0o777, 0o600)
            network.write_text("[Security]\nPassphrase=new-password\n")
            self.assertEqual(migration.migrate(source, destination), 0)
            self.assertIn("new-password", network.read_text())
            (source / "special.nmconnection").write_text(
                "[802-11-wireless]\nssid=a/b\n[802-11-wireless-security]\npsk=" + "a" * 64 + "\n"
            )
            self.assertEqual(migration.migrate(source, destination), 1)
            self.assertIn("PreSharedKey=" + "a" * 64, (destination / "=612f62.psk").read_text())
            self.assertFalse(list(destination.glob(".*.tmp")))

    def test_keyfile_byte_ssid_and_escaping(self) -> None:
        with tempfile.TemporaryDirectory(prefix="sogou-migrate-", dir="/tmp/opencode") as directory:
            root = Path(directory)
            (root / "input").mkdir()
            (root / "input/one.nmconnection").write_text(
                "[wifi]\nssid=67;77;67;67;\n[wifi-security]\npsk=\\spass\\\\word\n"
            )
            self.assertEqual(migration.migrate(root / "input", root / "iwd"), 1)
            self.assertIn(r"Passphrase=\spass\\word", (root / "iwd/CMCC.psk").read_text())
            with self.assertRaises(ValueError):
                profiles.credentials("bad\npassword")


class SshTests(unittest.TestCase):
    """Run the production shell with only a fake s6 control binary."""

    def test_debug_release_persistence_and_failures(self) -> None:
        with tempfile.TemporaryDirectory(prefix="sogou-ssh-", dir="/tmp/opencode") as directory:
            root = Path(directory)
            mock = root / "s6-svc"
            mock.write_text("#!/bin/sh\nprintf '%s\\n' \"$*\" >> \"$SSH_TEST_LOG\"\nexit \"${SSH_TEST_FAIL:-0}\"\n")
            mock.chmod(0o755)
            properties = root / "build.prop"
            environment = os.environ | {
                "PATH": f"{root}:{os.environ['PATH']}", "SOGOU_SSH_STATE_DIR": str(root / "state"),
                "SOGOU_BUILD_PROP": str(properties), "SOGOU_SSH_SERVICE_DIR": "/sandbox/sshd",
                "SSH_TEST_LOG": str(root / "calls"),
            }
            def run(command: str, **extra: str) -> subprocess.CompletedProcess:
                return subprocess.run(["sh", str(OVERLAY / "usr/local/sbin/sogou-ssh-ctl"), command],
                                      env=environment | extra, text=True, capture_output=True)
            properties.write_text("ro.sogou.build.type=userdebug\n")
            self.assertEqual(run("status").stdout, "1\n")
            self.assertEqual(run("apply").returncode, 0)
            self.assertEqual((root / "calls").read_text(), "-u /sandbox/sshd\n")
            self.assertEqual(run("disable").returncode, 0)
            self.assertEqual(run("status").stdout, "0\n")
            properties.write_text("ro.sogou.build.type=user\n")
            self.assertEqual(run("status").stdout, "0\n")
            self.assertEqual(run("enable").returncode, 0)
            self.assertEqual((root / "state/ssh_enabled").stat().st_mode & 0o777, 0o600)
            self.assertEqual(run("disable", SSH_TEST_FAIL="7").returncode, 7)
            (root / "state/ssh_enabled").write_text("broken\n")
            self.assertEqual(run("status").returncode, 2)


class MtpTests(unittest.TestCase):
    """Use real files to test edits/deletions, validation, SSH mirrors and permissions."""

    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory(prefix="sogou-mtp-", dir="/tmp/opencode")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.data = self.root / "data"
        self.root_home, self.user_home = self.root / "root", self.root / "home/sogou"
        self.sync()
        self.private = self.data / "iwd"
        self.public = self.data / "mtp-config/wifi"

    def sync(self) -> None:
        mtp.synchronize(self.data, self.root_home, self.user_home)

    def test_wifi_edits_deletions_and_conflict(self) -> None:
        private, public = self.private / "MyWiFi.psk", self.public / "MyWiFi.psk"
        private.write_text("[Security]\nPassphrase=first-password\n")
        self.sync()
        self.assertEqual(private.read_bytes(), public.read_bytes())
        public.write_text("[Security]\nPassphrase=usb-password\n")
        self.sync()
        self.assertIn("usb-password", private.read_text())
        self.assertEqual(private.stat().st_mode & 0o777, 0o600)
        private.write_text("[Security]\nPassphrase=local-password\n")
        public.write_text("[Security]\nPassphrase=conflict-password\n")
        self.sync()
        self.assertIn("conflict-password", private.read_text())
        public.unlink()
        self.sync()
        self.assertFalse(private.exists())
        (self.public / "Guest.open").write_text("[Settings]\nAutoConnect=true\n")
        self.sync()
        self.assertTrue((self.private / "Guest.open").exists())
        (self.private / "Guest.open").unlink()
        self.sync()
        self.assertFalse((self.public / "Guest.open").exists())
        self.assertIn("# MyWiFi.psk", (self.data / "mtp-config/README.txt").read_text())

    def test_partial_credentials_do_not_replace_live_profile(self) -> None:
        private, public = self.private / "MyWiFi.psk", self.public / "MyWiFi.psk"
        private.write_text("[Security]\nPassphrase=valid-password\n")
        self.sync()
        public.write_text("[Security]\nPassphrase=short\n")
        with contextlib.redirect_stderr(io.StringIO()) as errors:
            self.sync()
        self.assertIn("rejected", errors.getvalue())
        self.assertIn("valid-password", private.read_text())
        public.unlink()
        public.symlink_to(private)
        with self.assertRaises(ValueError):
            self.sync()

    def test_ssh_usb_local_edit_and_clear(self) -> None:
        public = self.data / "mtp-config/ssh/authorized_keys"
        private = self.data / "etc/ssh/authorized_keys"
        # Valid public-key wire blob for a deterministic Ed25519 key.
        import base64
        key = "ssh-ed25519 " + base64.b64encode(b"\0\0\0\x0bssh-ed25519\0\0\0\x20" + b"x" * 32).decode() + " USB-PC\n"
        public.write_text(key)
        self.sync()
        for path in (private, self.root_home / ".ssh/authorized_keys",
                     self.user_home / ".ssh/authorized_keys"):
            self.assertEqual(path.read_text(), key)
            self.assertEqual(path.stat().st_mode & 0o777, 0o600)
        for directory in (self.root_home / ".ssh", self.user_home / ".ssh"):
            self.assertEqual(directory.stat().st_mode & 0o777, 0o700)
        if os.geteuid() == 0:
            self.assertEqual(private.stat().st_uid, 0)
            self.assertEqual((self.user_home / ".ssh/authorized_keys").stat().st_uid, 1000)
        private.write_text(key.replace("USB-PC", "local-PC"))
        self.sync()
        self.assertIn("local-PC", public.read_text())
        public.unlink()
        self.sync()
        self.assertEqual((self.root_home / ".ssh/authorized_keys").read_bytes(), b"")
        self.assertEqual((self.user_home / ".ssh/authorized_keys").read_bytes(), b"")
        self.assertIn("AuthorizedKeysFile .ssh/authorized_keys /etc/ssh/authorized_keys",
                      (OVERLAY / "etc/ssh/sshd_config").read_text())


if __name__ == "__main__":
    unittest.main(verbosity=2)
