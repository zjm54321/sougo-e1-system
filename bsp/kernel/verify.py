"""Focused compiled-module and board DTB verification retained from the BSP build."""

import re
import sys
from collections.abc import Iterator
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/build"))
from common import capture, nonempty, require, run

IWD_CRYPTO = (
    "CRYPTO_USER_API", "CRYPTO_USER_API_HASH", "CRYPTO_USER_API_SKCIPHER", "CRYPTO_CBC",
    "CRYPTO_ECB", "CRYPTO_CMAC", "CRYPTO_HMAC", "CRYPTO_SHA256", "CRYPTO_SHA512",
    "CRYPTO_AES", "CRYPTO_DES", "CRYPTO_MD4", "CRYPTO_MD5", "KEY_DH_OPERATIONS",
    "PKCS8_PRIVATE_KEY_PARSER", "ASYMMETRIC_KEY_TYPE",
)


def verify_efuse(module: Path, disassembly: Path) -> None:
    """Verify live-proven efuse defaults and the compiled invalid-MAC fallback."""
    require(module.read_bytes()[:6] == b"\x7fELF\x02\x01", "Expected ELF64 little-endian module")
    body = re.search(r"<__rtw8723x_read_efuse>:\n(.*?)(?=\n[0-9a-f]+ <|\Z)", disassembly.read_text(), re.S)
    require(body is not None, "Missing compiled efuse reader")
    if body is None:
        return
    code = body[1]
    require(bool(re.search(r"\bmov\s+w\d+, #0x20\b", code)), "Missing 0x20 board/XTAL default")
    defaults = list(re.finditer(
        r"\bcmp\s+(w\d+), #0xff\b[^\n]*\n[^\n]*\bcsel\s+\1, (w\d+), \1, eq\b"
        r"(?:[^\n]*\n){1,3}?[^\n]*\bstrb\s+\1,", code,
    ))
    require(len(defaults) == 2, "Missing conditional board/XTAL efuse defaults")
    for default in defaults:
        initializers = re.findall(rf"\bmov\s+{default[2]}, #(0x[0-9a-f]+)\b", code[:default.start()])
        require(initializers[-1:] == ["0x20"], "Conditional efuse default is not 0x20")
    branch = re.search(r"\btbnz\s+w\d+, #0x0, (0x[0-9a-f]+)\b.*?\bcbz\s+w\d+, \1\b", code, re.S)
    require(branch is not None, "Missing multicast/ff and zero-MAC rejection branches")
    if branch is None:
        return
    fallback = re.search(rf"^\s*{branch[1].removeprefix('0x')}:(.*?)(?:\bret\b|\Z)", code, re.M | re.S)
    require(fallback is not None, "Missing compiled MAC fallback block")
    if fallback is None:
        return
    r32 = re.search(r"\bmov\s+(w\d+), #0x5302\b", fallback[1])
    r16 = re.search(r"\bmov\s+(w\d+), #0x833\b", fallback[1])
    require(r32 is not None and r16 is not None, "Missing compiled 02:53:04:06:33:08 MAC immediates")
    if r32 is None or r16 is None:
        return
    require(bool(re.search(rf"\bmovk\s+{r32[1]}, #0x604, lsl #16\b", fallback[1])), "Missing upper MAC halfword")
    require(bool(re.search(rf"\bstr\s+{r32[1]}, \[x\d+, #0x[0-9a-f]+\]", fallback[1])), "Missing 32-bit MAC store")
    require(bool(re.search(rf"\bstrh\s+{r16[1]}, \[x\d+, #0x[0-9a-f]+\]", fallback[1])), "Missing 16-bit MAC store")
    print("PASS compiled rtw88_8723x: invalid-MAC fallback 02:53:04:06:33:08 and efuse 0x20 default")


def verify_dtb(dtb: Path) -> None:
    """Check display, Bluetooth, PMIC-only wake and suspend rail contracts."""
    def get(path: str, prop: str, kind: str = "x") -> str:
        return capture("fdtget", "-t", kind, dtb, path, prop)

    def properties(path: str) -> list[str]:
        return capture("fdtget", "-p", dtb, path).split()

    def nodes(path: str = "/") -> Iterator[str]:
        yield path
        for child in capture("fdtget", "-l", dtb, path).split():
            yield from nodes(path.rstrip("/") + "/" + child)

    sequence = get("/rgb/mcu-panel", "panel-init-sequence").split()
    require(sequence[sequence.index("136") + 1] == "1000148", "Panel MADCTL is not live-proven 0x48")
    require(get("/sdio-pwrseq", "clock-names", "s") == "ext_clock", "Missing SDIO ext_clock")
    pmic = "/i2c@ff050000/pmic@1a"
    require(get("/sdio-pwrseq", "clocks").split() == [get(pmic, "phandle"), "1"], "Incorrect rk816 CLKOUT2")
    require(get(pmic, "compatible", "s") == "rockchip,rk816", "Incorrect PMIC")
    print("DISPLAY_BT_DTB=PASS: 0x136 0x1000148; sdio-pwrseq ext_clock = rk816 CLKOUT2 (index 1)")
    require([path for path in nodes() if "wakeup-source" in properties(path)] == [pmic], "Wake is not PMIC-only")
    require("keep-power-in-suspend" not in properties("/mmc@ff4a0000"), "SDIO must lose power in suspend")
    require(get("/i2c@ff060000/touchscreen@55", "vdd-supply") == get("/vcc-touch", "phandle"), "Incorrect touch rail")
    require(get("/vcc-touch", "gpio").split() == [get("/pinctrl/gpio@ff220000", "phandle"), "d", "0"],
            "Incorrect touch power GPIO")
    require(get("/serial@ff0e0000", "pinctrl-0").split() == [
        get("/pinctrl/uart4/" + pin, "phandle") for pin in ("uart4-xfer", "uart4-cts", "uart4-rts")
    ], "Incorrect UART4 flow-control mux")
    require(get("/pinctrl/uart4/uart4-rts", "rockchip,pins").split()[:3] == ["4", "7", "1"], "Incorrect UART4 RTS")
    require("uart-has-rtscts" in properties("/serial@ff0e0000"), "Missing UART4 RTS/CTS")
    require(get("/rockchip-suspend", "status", "s") == "okay", "Suspend disabled")
    require(get("/rockchip-suspend", "rockchip,sleep-mode-config") == "408", "Incorrect sleep mode")
    require(get("/rockchip-suspend", "rockchip,wakeup-config") == "40000", "Incorrect wake mode")
    for rail in ("DCDC_REG1", "LDO_REG1", "LDO_REG3", "LDO_REG4", "LDO_REG5", "LDO_REG6"):
        require(properties(pmic + "/regulators/" + rail + "/regulator-state-mem") == ["regulator-off-in-suspend"],
                f"Incorrect suspended rail: {rail}")
    for rail, voltage in (("DCDC_REG2", 1000000), ("DCDC_REG4", 3000000), ("LDO_REG2", 1800000)):
        path = pmic + "/regulators/" + rail + "/regulator-state-mem"
        require("regulator-on-in-suspend" in properties(path), f"Missing retained rail: {rail}")
        require(int(get(path, "regulator-suspend-microvolt"), 16) == voltage, f"Incorrect retained voltage: {rail}")
    require("regulator-always-on" in properties(pmic + "/regulators/DCDC_REG3"), "DDR rail is not retained")
    print("SUSPEND_BT_DTB=PASS: PMIC-only wake; touch GPIO0_B5 switched; SDIO power loss/reprobe; UART4 RTS/CTS muxed")
    print("SUSPEND_RAILS_DTB=PASS: core/LDO1/LDO3-6 off; logic 1.0V/IO 3.0V/LDO2 1.8V/DDR retained; GPIO0-only firmware wake")


def verify_kernel(kout: Path, modules: Path, out: Path, release: str) -> None:
    """Verify produced modules, configuration, Image, DTB and boot image."""
    modroot = modules / "lib/modules" / release
    for name in ("kernel/drivers/net/wireless/realtek/rtw88/rtw88_8723x.ko",
                 "kernel/drivers/net/wireless/realtek/rtw88/rtw88_8723ds.ko",
                 "kernel/sound/soc/codecs/ac107/snd-soc-ac107.ko"):
        module = modroot / name
        nonempty(module)
        run("file", module)
        for line in capture("modinfo", module).splitlines():
            if re.match(r"^(filename|name|vermagic|alias|depends):", line):
                print(line)
    nonempty(modroot / "modules.dep")
    rtw_module = modroot / "kernel/drivers/net/wireless/realtek/rtw88/rtw88_8723x.ko"
    disassembly = out / "rtw88_8723x.disassembly"
    run("llvm-objdump", "-dr", "--print-imm-hex", rtw_module, output=disassembly)
    verify_efuse(rtw_module, disassembly)
    config = set((kout / ".config").read_text().splitlines())
    require("# CONFIG_FRAMEBUFFER_CONSOLE is not set" in config, "Framebuffer console must remain disabled")
    builtin = """DRM DRM_ROCKCHIP ROCKCHIP_VOP ROCKCHIP_RGB DRM_FBDEV_EMULATION PM SUSPEND
        ROCKCHIP_SUSPEND_MODE REGULATOR_FIXED_VOLTAGE BT_HCIUART_3WIRE BT_HCIUART_RTL BT_HCIUART_SERDEV
        BACKLIGHT_PWM PWM_ROCKCHIP TOUCHSCREEN_ST1232 LEDS_AW2013 INPUT_GPIO_VIBRA USB_GADGET
        USB_CONFIGFS USB_CONFIGFS_F_FS USB_CONFIGFS_ECM USB_CONFIGFS_MASS_STORAGE CGROUPS MEMCG
        TMPFS_POSIX_ACL DEVTMPFS FHANDLE INOTIFY_USER AUTOFS_FS EXT4_FS SQUASHFS VFAT_FS OVERLAY_FS
        IKCONFIG IKCONFIG_PROC PSTORE PSTORE_RAM PSTORE_BLK""".split()
    for setting in builtin + list(IWD_CRYPTO):
        require(f"CONFIG_{setting}=y" in config, f"Missing CONFIG_{setting}=y")
        print(f"CONFIG_{setting}=y")
    for setting in "CFG80211 MAC80211 RTW88 RTW88_CORE RTW88_SDIO RTW88_8723DS BT BT_HCIUART SND_SOC_AC107 ZRAM".split():
        require(f"CONFIG_{setting}=m" in config, f"Missing CONFIG_{setting}=m")
        print(f"CONFIG_{setting}=m")
    print("IWD_CRYPTO_CONFIG=PASS (16/16 built-in requirements)")
    dtb = out / "rk3308-sogou-e1.dtb"
    for path, prop, kind in (("/chosen", "bootargs", "s"), ("/memory@200000", "reg", "x"),
                             ("/rgb/mcu-panel", "bus-format", "x")):
        print(capture("fdtget", "-t", kind, dtb, path, prop))
    run(kout / "scripts/dtc/dtc", "-I", "dtb", "-O", "dts", dtb, "-o", out / "rk3308-sogou-e1.verified.dts")
    verify_dtb(dtb)
    run("file", out / "Image", dtb, out / "boot.img")
    print("FOCUSED_VERIFICATION=PASS")
