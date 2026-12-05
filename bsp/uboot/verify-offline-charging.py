#!/usr/bin/env python3
"""Verify the E1 offline-charge entry and control paths in linked U-Boot."""

import argparse
import re
import struct
from pathlib import Path


def require(condition: bool, message: str) -> None:
    """Reject an artifact whose linked behavior is missing."""
    if not condition:
        raise ValueError(message)


def function(disassembly: str, name: str) -> str:
    """Read one linked function from GNU objdump output."""
    match = re.search(
        rf"^[0-9a-f]+ <{re.escape(name)}>:\n(.*?)(?=^[0-9a-f]+ <|\Z)",
        disassembly,
        re.MULTILINE | re.DOTALL,
    )
    require(match is not None, f"Missing linked function: {name}")
    return match.group(1)


def main() -> None:
    """Check linked charger gates and the actual resource DTB/logo payloads."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work-tree", type=Path, required=True)
    parser.add_argument("--resource-image", type=Path, required=True)
    parser.add_argument("--kernel-dtb", type=Path, required=True)
    args = parser.parse_args()
    work = args.work_tree
    disassembly = (work / "uboot-disassembly.txt").read_text()
    binary = (work / "u-boot.bin").read_bytes()
    gate = function(disassembly, "sogou_charger_power_on")
    complete = function(disassembly, "sogou_e1_charge_boot_complete")
    show = function(disassembly, "charge_animation_show")
    display = function(disassembly, "charge_display")
    physical = function(disassembly, "rk816_bat_update_get_chrg_online")
    require("#0xc30b" in disassembly and "#0x5242" in disassembly,
            "BOOT_CHARGING 0x5242c30b is not linked")
    require("#0xc300" in complete and "#0x5242" in complete and "\tstr" in complete,
            "Power-long/unplug does not store BOOT_NORMAL")
    require(re.search(r"(?:tbn?z[^\n]*#6|#[^\n]*0x40)", gate) is not None,
            "Entry gate does not test physical PLUG_IN_STS bit 6")
    require("<pmic_reg_read>" in physical and
            re.search(r"(?:#6|#0x40)", physical) is not None,
            "Fuel gauge lacks the independent physical cable test")
    require("<sogou_e1_charge_boot_complete>" in show,
            "Long Power press does not consume the shutdown marker")
    require("<key_read>" in show and "<rockchip_get_boot_mode>" in display,
            "Physical Power/retry gates are absent")
    for message in (
        b"boot mode: charging (shutdown/cold cable)",
        b"Sogou offline charge blocked Linux boot: ret=%d; retrying",
        b"screen on (Power, 10 seconds)",
    ):
        require(message in binary, f"Missing linked diagnostic: {message!r}")
    require(b"setenv sogou_mode normal; saveenv;" in binary,
            "One-shot minimal-mode reset is not linked")
    print("OFFLINE_LINKED=PASS: physical cable gate, 0x5242c30b retained tag, "
          "Power-long clear, short refresh, failure retry, minimal one-shot")

    resource = args.resource_image.read_bytes()
    require(resource[:4] == b"RSCE", "Resource image lacks RSCE magic")
    _, _, _, table_offset, entry_blocks, count = struct.unpack_from("<HHBBBxI", resource, 4)
    entries = {}
    for index in range(count):
        offset = (table_offset + index * entry_blocks) * 512
        require(resource[offset:offset + 4] == b"ENTR", "Bad resource table")
        name = resource[offset + 4:offset + 260].split(b"\0", 1)[0].decode("ascii")
        block, size = struct.unpack_from("<II", resource, offset + 260)
        content = resource[block * 512:block * 512 + size]
        require(len(content) == size, f"Truncated resource {name}")
        entries[name] = content
    require(entries.get("rk-kernel.dtb") == args.kernel_dtb.read_bytes(),
            "U-Boot resource DTB differs from the compiled maintained E1 DTB")
    project = Path(__file__).resolve().parents[2]
    names = ["logo.bmp", "logo_kernel.bmp", "logo_loader.bmp",
             *(f"battery_{index}.bmp" for index in range(6)), "battery_fail.bmp"]
    for name in names:
        require(entries.get(name) == (project / "bsp/assets/boot_logo" / name).read_bytes(),
                f"Resource uses stale/swizzled BMP: {name}")
    print(f"OFFLINE_RESOURCE=PASS: exact maintained DTB + {len(names)} standard BMPs")


if __name__ == "__main__":
    main()
