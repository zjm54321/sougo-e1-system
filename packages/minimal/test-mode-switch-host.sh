#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
python3 - "$PWD/../.." <<'PY'
import json
import os
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path

project = Path(sys.argv[1]).resolve()
source = (project / "system/rootfs/overlay/usr/local/sbin/sogou-mode-switch").read_text()
hardened_path = "export PATH=/usr/sbin:/usr/bin:/sbin:/bin"
assert hardened_path in source
env_lines = [line.split() for line in (project / "system/rootfs/overlay/etc/fw_env.config").read_text().splitlines()
             if line.strip() and not line.startswith("#")]
assert env_lines == [["/dev/disk/by-partlabel/uboot_env", "0x0000", "0x8000"],
                     ["/dev/disk/by-partlabel/uboot_env", "0x8000", "0x8000"]]
hal = (project / "packages/ui/libm3/hw_hal.c").read_text()
assert 'char *argv[] = { MINIMAL_MODE_BIN, "minimal", NULL };' in hal
assert 'run_command(argv, out, sizeof(out), 15000)' in hal
assert 'char *argv[] = { "/bin/systemctl", "--no-block", "reboot", NULL };' in hal
assert 'char *argv[] = { "/bin/systemctl", "--no-block", "poweroff", NULL };' in hal
unit = (project / "system/rootfs/overlay/etc/systemd/system/sogou-m3-ui.service").read_text()
assert "Conflicts=shutdown.target" in unit and "TimeoutStopSec=3s" in unit
assert any(line.startswith("Before=") and "shutdown.target" in line.split("=")[1].split()
           for line in unit.splitlines())
print("PASS: HAL uses clean minimal argv; redundant env uses absolute MMC offsets, not partition-relative offsets")
print("PASS: HAL reboot/poweroff are nonblocking; early UI explicitly conflicts/orders before shutdown with a 3s stop bound")

# Each subprocess sees only these mocks: no real fw_setenv, sync or reboot.
with tempfile.TemporaryDirectory(prefix=".sogou-mode-test.", dir=project / "packages/minimal") as temporary:
    work = Path(temporary)
    binary = work / "sogou-minimal"
    binary.write_text("#!/bin/sh\nexit 0\n")
    binary.chmod(0o755)
    boot = work / "rauc-boot.env"
    command = 'if test "${sogou_mode}" = "minimal"; then setenv bootargs "init=/opt/sogou/sogou-minimal maxcpus=1"; fi'
    boot.write_text(command + "\n")
    script = work / "mode-switch"
    script.write_text(source.replace("/opt/sogou/sogou-minimal", str(binary), 1)
                     .replace("/opt/sogou/rauc-boot.env", str(boot))
                     .replace(hardened_path, f"export PATH={shlex.quote(str(work))}:/usr/sbin:/usr/bin:/sbin:/bin"))
    stub = work / "mock"
    # A heredoc-created mock is not covered by nixpkgs patchShebangs.
    stub.write_text(f"#!{sys.executable}\n" + """
import json
import os
import sys
from pathlib import Path
root = Path(os.environ["MODE_TEST_ROOT"])
name = Path(sys.argv[0]).name
args = sys.argv[1:]
with (root / "calls").open("a") as log:
    log.write(json.dumps([name, *args]) + "\\n")
if name == os.environ.get("FAIL_COMMAND"):
    sys.exit(7)
env = root / "env.json"
values = json.loads(env.read_text())
if name == "fw_setenv":
    values[args[0]] = args[1]
    env.write_text(json.dumps(values))
elif name == "fw_printenv":
    if args[1] not in values:
        sys.exit(1)
    print(values[args[1]])
""")
    stub.chmod(0o755)
    for name in ("fw_printenv", "fw_setenv", "sync", "reboot", "systemctl"):
        (work / name).symlink_to(stub)
    environment = os.environ | {"PATH": f"{work}:{os.environ['PATH']}", "MODE_TEST_ROOT": str(work)}

    def run(mode: str, fail: str = "", installed: str = "old") -> tuple[subprocess.CompletedProcess, list]:
        """Exercise the production shell with a private firmware environment."""
        (work / "env.json").write_text(json.dumps({"rauc_boot": installed, "BOOT_ORDER": "B A"}))
        (work / "calls").write_text("")
        result = subprocess.run(["/bin/sh", str(script), mode], env=environment | {"FAIL_COMMAND": fail},
                                capture_output=True, text=True, check=False)
        calls = [json.loads(line) for line in (work / "calls").read_text().splitlines()]
        return result, calls

    result, calls = run("minimal")
    assert result.returncode == 0, result.stderr
    assert ["fw_setenv", "rauc_boot", command] in calls
    assert calls[-2:] == [["sync"], ["systemctl", "--no-block", "reboot"]], calls
    assert json.loads((work / "env.json").read_text())["BOOT_ORDER"] == "B A"
    print("PASS: minimal migration preserves boot command quoting and BOOT_ORDER; write/readback -> sync -> nonblocking reboot")
    result, calls = run("minimal", installed=command)
    assert result.returncode == 0 and ["fw_setenv", "rauc_boot", command] not in calls
    for failure in ("fw_setenv", "sync", "systemctl"):
        result, calls = run("minimal", failure)
        assert result.returncode == 7 and "failed (exit 7)" in result.stderr
        if failure != "systemctl":
            assert not any(call[0] in ("systemctl", "reboot") for call in calls)
    result, calls = run("normal")
    assert result.returncode == 0 and calls[-2:] == [["sync"], ["reboot"]]
    result, calls = run("invalid")
    assert result.returncode == 2 and not calls
    binary.unlink()
    result, calls = run("minimal")
    assert result.returncode == 1 and not calls and "not executable" in result.stderr
    print("PASS: no redundant migration; failures preserve exit 7 and prevent reboot; normal PID1 path uses reboot; invalid/missing inputs rejected")
PY
