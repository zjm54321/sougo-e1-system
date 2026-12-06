#!/usr/bin/env python3
"""Verify the E1 offline-charge entry and control paths in linked U-Boot."""

import argparse
import io
import re
import runpy
import struct
import zlib
from pathlib import Path

from PIL import Image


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
            "Power-long does not store BOOT_NORMAL")
    require(re.search(r"(?:tbn?z[^\n]*#6|#[^\n]*0x40)", gate) is not None,
             "Entry gate does not test physical PLUG_IN_STS bit 6")
    require("<pmic_reg_read>" in gate and "<pmic_reg_write>" in gate and
             "#0xf2" in gate and "#0x5a" in gate,
             "Entry gate lacks battery-backed DATA18 read/clear and 0x5a poweroff magic")
    require("<uclass_first_device_check>" in gate and "<uclass_next_device_check>" in gate and
            "<of_machine_is_compatible>" not in gate,
            "Entry depends on the early EVB machine FDT instead of RK816")
    mode_source = (work / "arch/arm/mach-rockchip/boot_mode.c").read_text()
    mode = mode_source.split("int rockchip_get_boot_mode(void)", 1)[1]
    require(mode.index("sogou_charger_power_on()") <
            mode.index("if (boot_mode[PH] != -EINVAL)") and
            "boot mode: charging (late RK816 DATA18)" in mode,
            "Late RK816 detection cannot override the early cached normal mode")
    require("<pmic_reg_read>" in physical and
             re.search(r"(?:#6|#0x40)", physical) is not None,
             "Fuel gauge lacks the independent physical cable test")
    require("#0xa0" in gate and "#0xa0" in physical,
            "Entry/fuel-gauge cable tests omit SUP_STS")
    trace = function(disassembly, "sogou_e1_charge_trace")
    require("<pmic_reg_write>" in trace and "#0xf2" in trace,
            "DATA18 stage trace is not linked")
    require("sup & (BIT(1) | BIT(0))" in mode_source,
            "Entry gate omits SUP_STS USB_EXIST/USB_EFF")
    fg_source = (work / "drivers/power/fuel_gauge/fg_rk816.c").read_text()
    require("sup & (USB_EXIST | USB_EFF)" in fg_source and
            "di->voltage_k && rk816_bat_get_avg_voltage(di) > 2800" in fg_source,
            "Fuel gauge still rejects SUP_STS-only cable or calibrated real battery")
    charge_source = (work / "drivers/power/charge_animation.c").read_text()
    for stage in (0x21, 0x22, 0x23, 0x24, 0x30, 0x31, 0x32):
        require(f", 0x{stage:02x});" in charge_source,
                f"Missing charge-animation stage trace {stage:#x}")
    shutdown = charge_source.split("static int sys_shutdown(", 1)[1].split("\nstatic ", 1)[0]
    require("sogou_e1_charge_boot_complete" not in shutdown,
            "Unplug/shutdown must not authorize normal Linux boot if PMIC shutdown returns")
    require("<sogou_e1_charge_boot_complete>" in show,
            "Long Power press does not consume the shutdown marker")
    require("<key_read>" in show and "<rockchip_get_boot_mode>" in display,
            "Physical Power/retry gates are absent")
    for message in (
        b"boot mode: charging (shutdown/cold cable)",
        b"boot mode: charging (late RK816 DATA18)",
        b"Sogou offline charge blocked Linux boot: ret=%d; retrying",
        b"screen on (Power, 10 seconds)",
    ):
        require(message in binary, f"Missing linked diagnostic: {message!r}")
    require(b"setenv sogou_mode normal; saveenv;" in binary,
            "One-shot minimal-mode reset is not linked")
    print("OFFLINE_LINKED=PASS: VB_MON or SUP_STS cable gate, real-cell BAT_EXS override, "
          "DATA18 read/clear 0x5a marker + stage trace, "
          "RK816 probe independent of early EVB FDT + late cached-mode upgrade, "
          "0x5242c30b retained tag, "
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
    validate = runpy.run_path(str(project / "bsp/kernel/drivers/pack_boot.py"))["uboot_bmp"]
    names = ["logo.bmp", "logo_kernel.bmp", "logo_loader.bmp",
             *(f"battery_{index}.bmp" for index in range(6)), "battery_fail.bmp"]
    for name in names:
        require(entries.get(name) == validate((project / "bsp/assets/boot_logo" / name).read_bytes()),
                  f"Resource uses stale/swizzled BMP: {name}")
    assets = project / "bsp/assets/boot_logo"
    with Image.open(assets / "logo_loader_320.png") as expected:
        with Image.open(io.BytesIO(entries["logo_loader.bmp"])) as actual:
            require(actual.convert("RGB").tobytes() == expected.convert("RGB").tobytes(),
                    "Packed Loader differs from the approved PNG pixels")
    animation = (assets / "boot_anim.sba").read_bytes()
    require(struct.unpack_from("<4sHH", animation) == (b"SBA1", 320, 320),
            "Invalid approved animation")
    size = struct.unpack_from("<I", animation, 16)[0]
    frame = zlib.decompress(animation[20:20 + size])
    require(len(frame) == 320 * 320 * 2, "Invalid SBA frame zero")
    expected = bytearray()
    for (pixel,) in struct.iter_unpack("<H", frame):
        r, g, b = (pixel >> 11) & 31, (pixel >> 5) & 63, pixel & 31
        expected.extend(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)))
    with Image.open(io.BytesIO(entries["logo.bmp"])) as actual:
        require(actual.convert("RGB").tobytes() == bytes(expected),
                "Packed logo differs from approved SBA frame zero pixels")
    print(f"OFFLINE_RESOURCE=PASS: exact maintained DTB + {len(names)} lossless standard RGB 24-bit BMPs (zero R/B swap)")
    print("APPROVED_PACKED_LOGOS=PASS: Loader=approved PNG pixels; logo=approved SBA frame zero pixels")
    vop = (work / "drivers/video/drm/rockchip_vop.c").read_text()
    for name in ("rockchip_vop_set_plane", "rockchip_vop_enable"):
        source = vop.split(f"static int {name}(", 1)[1].split("\nstatic ", 1)[0]
        require("VOP_CTRL_SET(vop, mcu_frame_st," not in source and
                "VOP_CTRL_SET(vop, mcu_hold_mode, 1);" not in source,
                f"Mid-frame MCU-8080 retrigger in {name}")
        if name == "rockchip_vop_enable":
            require("VOP_CTRL_SET(vop, mcu_hold_mode, 0);" in source,
                    "Stock free-running MCU enable missing")
    print("OFFLINE_MCU_FRAME=PASS: stock free-running VOP; no plane/enable frame retriggers")


if __name__ == "__main__":
    main()
