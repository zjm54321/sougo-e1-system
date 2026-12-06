#!/usr/bin/env bash
set -euo pipefail

# Use an existing LLVM environment unchanged (including nix develop).
if [[ ${1:-} != --inside-nix && ${SOGOU_USE_SYSTEM_TOOLS:-0} != 1 ]] &&
    { ! command -v clang >/dev/null || ! command -v ld.lld >/dev/null || ! command -v dtc >/dev/null; } &&
    command -v nix >/dev/null; then
    exec nix shell \
        nixpkgs#llvmPackages_23.clang nixpkgs#llvmPackages_23.lld nixpkgs#llvmPackages_23.bintools \
        nixpkgs#bison nixpkgs#flex nixpkgs#bc nixpkgs#openssl \
        nixpkgs#perl nixpkgs#dtc nixpkgs#gnumake nixpkgs#pkg-config \
        nixpkgs#elfutils nixpkgs#rsync nixpkgs#openssl.dev nixpkgs#elfutils.dev \
        nixpkgs#kmod nixpkgs#file nixpkgs#lz4 nixpkgs#python3 nixpkgs#patch \
        -c bash "$(realpath "$0")" --inside-nix "$@"
fi
[[ ${1:-} != --inside-nix ]] || shift
if (( $# )); then
    printf 'Usage: %s\n' "$0" >&2
    exit 2
fi

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK_DIR="${SOGOU_WORK_DIR:-${BUILD:-$REPO_ROOT/.work}}"
OUT_DIR="${SOGOU_OUT_DIR:-${SOGOU_WORK_DIR:+$WORK_DIR/out}}"
OUT_DIR="${OUT_DIR:-${BUILD:+$WORK_DIR/out}}"
OUT_DIR="${OUT_DIR:-$REPO_ROOT/out}"
export SOGOU_WORK_DIR="$WORK_DIR" SOGOU_OUT_DIR="$OUT_DIR"
PROJECT=$REPO_ROOT
BUILD=$WORK_DIR
SOURCE=${SOURCE:-$BUILD/kernel-6.12}
KOUT=$BUILD/kernel-out
MODULES=$BUILD/modules
OUT=$OUT_DIR
DTS=rk3308-sogou-e1
REFERENCE=${REFERENCE:-}
STOCK_RESOURCE=${STOCK_RESOURCE:-}
export LLVM=1 LLVM_IAS=1
export ARCH=arm64
export LOCALVERSION=
export HOSTCC=clang HOSTCXX=clang++ HOSTPKG_CONFIG=pkg-config
export KBUILD_BUILD_USER=sogou-e1 KBUILD_BUILD_HOST=builder
export KBUILD_BUILD_TIMESTAMP='Thu Dec 3 00:00:00 UTC 2026'
export KCONFIG_NOTIMESTAMP=1

for input in "$SOURCE/Makefile" "$PROJECT/bsp/kernel/dts/$DTS.dts" \
    "$PROJECT/bsp/kernel/config/sogou-e1.fragment"; do
    [[ -f $input ]] || { printf 'Missing input: %s\n' "$input" >&2; exit 1; }
done
command -v clang
command -v ld.lld
command -v llvm-objdump
command -v "$HOSTCC"
# Kbuild provides its own freestanding headers and --target. Nix's native
# cc-wrapper injects libc flags (-nostdlibinc) that conflict with these flags;
# keep that wrapper for HOSTCC, but use its original Clang for target objects.
kernel_cc=$(command -v clang)
clang_prefix=$(cd "$(dirname "$kernel_cc")/.." && pwd)
if [[ -f $clang_prefix/nix-support/orig-cc ]]; then
    kernel_cc="$(cat "$clang_prefix/nix-support/orig-cc")/bin/clang"
    # `nix shell` adds tools to PATH but does not run pkg-config setup hooks.
    # A full `nix develop` already supplies these host development paths.
    if ! pkg-config --exists openssl; then
        openssl_dev=$(nix eval --raw nixpkgs#openssl.dev)
        export PKG_CONFIG_PATH="$openssl_dev/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
    fi
    if ! pkg-config --exists libelf; then
        elfutils_dev=$(nix eval --raw nixpkgs#elfutils.dev)
        export PKG_CONFIG_PATH="$elfutils_dev/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
    fi
fi
mkdir -p "$KOUT" "$MODULES" "$OUT"
exec > >(tee "$BUILD/build.log") 2>&1
printf 'Kernel source: %s\n' "$(git -C "$SOURCE" rev-parse HEAD)"
clang --version
ld.lld --version

# Install the maintained port into the disposable BSP work source, idempotently.
if ! grep -Fq 'SCLK_UART4_SRC' "$SOURCE/include/dt-bindings/clock/rk3308-cru.h"; then
    patch --batch --dry-run -d "$SOURCE" -p1 < "$PROJECT/bsp/kernel/drivers/rk3308-uart4-clock.patch"
    patch --batch -d "$SOURCE" -p1 < "$PROJECT/bsp/kernel/drivers/rk3308-uart4-clock.patch"
fi
mkdir -p "$SOURCE/sound/soc/codecs/ac107"
install -m644 "$PROJECT/bsp/kernel/drivers/ac107/"{ac107.c,ac107.h,Kconfig,Makefile} \
    "$SOURCE/sound/soc/codecs/ac107/"
if ! grep -Fq 'source "sound/soc/codecs/ac107/Kconfig"' "$SOURCE/sound/soc/codecs/Kconfig"; then
    printf '\nsource "sound/soc/codecs/ac107/Kconfig"\n' >> "$SOURCE/sound/soc/codecs/Kconfig"
fi
if ! grep -Fq 'obj-$(CONFIG_SND_SOC_AC107) += ac107/' "$SOURCE/sound/soc/codecs/Makefile"; then
    printf '\nobj-$(CONFIG_SND_SOC_AC107) += ac107/\n' >> "$SOURCE/sound/soc/codecs/Makefile"
fi
if ! grep -Fq 'PTR_ERR_OR_ZERO(mcu_panel->enable_gpio) == -ENOENT' \
    "$SOURCE/drivers/gpu/drm/rockchip/rockchip_rgb.c"; then
    patch --batch -d "$SOURCE" -p1 < "$PROJECT/bsp/kernel/drivers/rockchip-rgb-optional-enable.patch"
fi
# Rebuild both handoff files from BSP base, including on incremental builds.
display_stage=$KOUT/display-handoff
mkdir -p "$display_stage/drivers/gpu/drm/rockchip"
for name in rockchip_drm_fbdev.c rockchip_drm_vop.c; do
    source=drivers/gpu/drm/rockchip/$name
    git -C "$SOURCE" show "HEAD:$source" > "$display_stage/$source"
done
patch --batch --dry-run -d "$display_stage" -p1 < "$PROJECT/bsp/kernel/drivers/rockchip-drm-fbdev-preserve-logo.patch"
patch --batch -d "$display_stage" -p1 < "$PROJECT/bsp/kernel/drivers/rockchip-drm-fbdev-preserve-logo.patch"
for name in rockchip_drm_fbdev.c rockchip_drm_vop.c; do
    source=drivers/gpu/drm/rockchip/$name
    if ! cmp -s "$display_stage/$source" "$SOURCE/$source"; then
        install -m644 "$display_stage/$source" "$SOURCE/$source"
    fi
done
# Regenerate this one maintained codec from the BSP base so patch updates also
# reach an already-patched disposable tree. Dry-run before replacing the source.
git -C "$SOURCE" show HEAD:sound/soc/codecs/rk3308_codec.c > "$KOUT/rk3308_codec.c"
patch --batch --dry-run "$KOUT/rk3308_codec.c" < "$PROJECT/bsp/kernel/drivers/rk3308-codec-allow-ver-b.patch"
patch --batch "$KOUT/rk3308_codec.c" < "$PROJECT/bsp/kernel/drivers/rk3308-codec-allow-ver-b.patch"
if ! cmp -s "$KOUT/rk3308_codec.c" "$SOURCE/sound/soc/codecs/rk3308_codec.c"; then
    install -m644 "$KOUT/rk3308_codec.c" "$SOURCE/sound/soc/codecs/rk3308_codec.c"
fi
# Regenerate the maintained battery driver so unplug fixes update patched trees.
rk816_battery_source=drivers/power/supply/rk816_battery.c
git -C "$SOURCE" show "HEAD:$rk816_battery_source" > "$KOUT/rk816_battery.c"
patch --batch --dry-run "$KOUT/rk816_battery.c" < "$PROJECT/bsp/kernel/drivers/rk816-battery-charge-protect.patch"
patch --batch "$KOUT/rk816_battery.c" < "$PROJECT/bsp/kernel/drivers/rk816-battery-charge-protect.patch"
if ! cmp -s "$KOUT/rk816_battery.c" "$SOURCE/$rk816_battery_source"; then
    install -m644 "$KOUT/rk816_battery.c" "$SOURCE/$rk816_battery_source"
fi
multicodecs_source=sound/soc/rockchip/rockchip_multicodecs.c
git -C "$SOURCE" show "HEAD:$multicodecs_source" > "$KOUT/rockchip_multicodecs.c"
patch --batch --dry-run "$KOUT/rockchip_multicodecs.c" < "$PROJECT/bsp/kernel/drivers/rockchip-multicodecs-shutdown-mute.patch"
patch --batch "$KOUT/rockchip_multicodecs.c" < "$PROJECT/bsp/kernel/drivers/rockchip-multicodecs-shutdown-mute.patch"
if ! cmp -s "$KOUT/rockchip_multicodecs.c" "$SOURCE/$multicodecs_source"; then
    install -m644 "$KOUT/rockchip_multicodecs.c" "$SOURCE/$multicodecs_source"
fi
h5_source=drivers/bluetooth/hci_h5.c
git -C "$SOURCE" show "HEAD:$h5_source" > "$KOUT/hci_h5.c"
patch --batch --dry-run "$KOUT/hci_h5.c" < "$PROJECT/bsp/kernel/drivers/hci-h5-cpu-latency-qos.patch"
patch --batch "$KOUT/hci_h5.c" < "$PROJECT/bsp/kernel/drivers/hci-h5-cpu-latency-qos.patch"
if ! cmp -s "$KOUT/hci_h5.c" "$SOURCE/$h5_source"; then
    install -m644 "$KOUT/hci_h5.c" "$SOURCE/$h5_source"
fi
rk816_power_off_source=drivers/mfd/rk808.c
git -C "$SOURCE" show "HEAD:$rk816_power_off_source" > "$KOUT/rk808.c"
patch --batch --dry-run "$KOUT/rk808.c" < "$PROJECT/bsp/kernel/drivers/rk816-power-off-prepare.patch"
patch --batch "$KOUT/rk808.c" < "$PROJECT/bsp/kernel/drivers/rk816-power-off-prepare.patch"
if ! cmp -s "$KOUT/rk808.c" "$SOURCE/$rk816_power_off_source"; then
    install -m644 "$KOUT/rk808.c" "$SOURCE/$rk816_power_off_source"
fi
if grep -Fq 'if (chipid != AW2013_RSTR_CHIP_ID) {' \
    "$SOURCE/drivers/leds/leds-aw2013.c"; then
    patch --batch -d "$SOURCE" -p1 < "$PROJECT/bsp/kernel/drivers/leds-aw2013-allow-aw2015-id.patch"
fi
# Regenerate from BSP base: updated efuse fixes must reach patched work trees.
rtw8723x_source=drivers/net/wireless/realtek/rtw88/rtw8723x.c
git -C "$SOURCE" show "HEAD:$rtw8723x_source" > "$KOUT/rtw8723x.c"
patch --batch --dry-run "$KOUT/rtw8723x.c" < "$PROJECT/bsp/kernel/drivers/rtw88-8723x-unprogrammed-efuse.patch"
patch --batch "$KOUT/rtw8723x.c" < "$PROJECT/bsp/kernel/drivers/rtw88-8723x-unprogrammed-efuse.patch"
if ! cmp -s "$KOUT/rtw8723x.c" "$SOURCE/$rtw8723x_source"; then
    install -m644 "$KOUT/rtw8723x.c" "$SOURCE/$rtw8723x_source"
fi
if ! grep -Fq 'u32 pending_key;' \
    "$SOURCE/drivers/input/keyboard/adc-keys.c"; then
    patch --batch -d "$SOURCE" -p1 < "$PROJECT/bsp/kernel/drivers/adc-keys-debounce.patch"
fi

make_kernel() { make -C "$SOURCE" O="$KOUT" LLVM=1 LLVM_IAS=1 CC="$kernel_cc" "$@"; }
if [[ ${CLEAN_BUILD:-1} == 1 ]]; then
    make_kernel -n clean > "$BUILD/kernel-clean-dry-run.log"
    make_kernel clean
fi
make_kernel rk3308_linux_defconfig
(
    cd "$KOUT"
    "$SOURCE/scripts/kconfig/merge_config.sh" -m -O "$KOUT" \
        "$KOUT/.config" "$PROJECT/bsp/kernel/config/sogou-e1.fragment"
)
make_kernel olddefconfig

# Reject dependency-induced drops before spending time compiling.
while IFS= read -r setting; do
    if [[ $setting == '# CONFIG_FRAMEBUFFER_CONSOLE is not set' ]]; then
        expected=$setting
    elif [[ $setting != CONFIG_*=* ]]; then
        continue
    elif [[ $setting == *=n ]]; then
        expected="# ${setting%=*} is not set"
    else
        expected=$setting
    fi
    grep -Fxq -- "$expected" "$KOUT/.config" || {
        printf 'Unmet kernel configuration request: %s\n' "$setting" >&2
        exit 1
    }
done < "$PROJECT/bsp/kernel/config/sogou-e1.fragment"
make_kernel syncconfig
release=$(make_kernel -s kernelrelease)
[[ $release == 6.12.69-sogou-e1 ]] || { printf 'Unexpected kernel release: %s\n' "$release"; exit 1; }

# Compile only this board's DTB, not the entire vendor board matrix.
"$kernel_cc" --target=aarch64-linux-gnu -E -nostdinc -undef -D__DTS__ -x assembler-with-cpp \
    -I "$SOURCE/scripts/dtc/include-prefixes" \
    -I "$SOURCE/arch/arm64/boot/dts/rockchip" \
    "$PROJECT/bsp/kernel/dts/$DTS.dts" -o "$KOUT/$DTS.pp.dts"
make_kernel -j"${JOBS:-4}" scripts_dtc
"$KOUT/scripts/dtc/dtc" -I dts -O dtb -o "$OUT/$DTS.dtb" "$KOUT/$DTS.pp.dts"
make_kernel -j"${JOBS:-4}" Image modules
make_kernel -j"${JOBS:-4}" INSTALL_MOD_PATH="$MODULES" INSTALL_MOD_STRIP=1 modules_install
cp "$KOUT/arch/arm64/boot/Image" "$OUT/Image"
cp "$KOUT/.config" "$OUT/kernel.config"
cp "$KOUT/System.map" "$OUT/System.map"
printf '%s\n' "$release" > "$OUT/kernel.release"

if [[ -n $REFERENCE || -n $STOCK_RESOURCE ]]; then
    # Optional local comparison route; CI is entirely repository-asset based.
    test -s "$REFERENCE" && test -s "$STOCK_RESOURCE"
    python3 "$PROJECT/bsp/kernel/drivers/pack_boot.py" \
        --image "$OUT/Image" --dtb "$OUT/$DTS.dtb" \
        --reference "$REFERENCE" --stock-resource "$STOCK_RESOURCE" \
        --output "$OUT/boot.img" | tee "$OUT/verify-boot.log"
else
    python3 "$PROJECT/scripts/prepare-ab-payloads.py" --pack-boot-from-assets |
        tee "$OUT/verify-boot.log"
fi

{
    modroot="$MODULES/lib/modules/$release"
    for module in \
        kernel/drivers/net/wireless/realtek/rtw88/rtw88_8723x.ko \
        kernel/drivers/net/wireless/realtek/rtw88/rtw88_8723ds.ko \
        kernel/sound/soc/codecs/ac107/snd-soc-ac107.ko; do
        test -s "$modroot/$module"
        file "$modroot/$module"
        modinfo "$modroot/$module" | grep -E '^(filename|name|vermagic|alias|depends):'
    done
    grep -Fx '# CONFIG_FRAMEBUFFER_CONSOLE is not set' "$KOUT/.config"
    test -s "$modroot/modules.dep"
    rtw_module="$modroot/kernel/drivers/net/wireless/realtek/rtw88/rtw88_8723x.ko"
    test -s "$rtw_module"
    llvm-objdump -dr --print-imm-hex "$rtw_module" > "$OUT/rtw88_8723x.disassembly"
    python3 - "$rtw_module" "$OUT/rtw88_8723x.disassembly" <<'PY'
import pathlib
import re
import sys

module = pathlib.Path(sys.argv[1]).read_bytes()
disassembly = pathlib.Path(sys.argv[2]).read_text()
assert module[:6] == b"\x7fELF\x02\x01", "Expected ELF64 little-endian module"
body = re.search(
    r"<__rtw8723x_read_efuse>:\n(.*?)(?=\n[0-9a-f]+ <|\Z)",
    disassembly, re.S
)
assert body, "Missing compiled efuse reader"
code = body[1]
assert re.search(r"\bmov\s+w\d+, #0x20\b", code), "Missing 0x20 board/XTAL default"
defaults = list(re.finditer(
    r"\bcmp\s+(w\d+), #0xff\b[^\n]*\n[^\n]*"
    r"\bcsel\s+\1, (w\d+), \1, eq\b"
    r"(?:[^\n]*\n){1,3}?[^\n]*\bstrb\s+\1,",
    code,
))
assert len(defaults) == 2, "Missing conditional board/XTAL efuse defaults"
for default in defaults:
    initializers = re.findall(
        rf"\bmov\s+{default[2]}, #(0x[0-9a-f]+)\b", code[:default.start()]
    )
    assert initializers[-1:] == ["0x20"], "Conditional efuse default is not 0x20"
# LLVM folds ether_addr_copy() into little-endian 16-bit + 32-bit stores.
mac = re.search(
    r"^\s*([0-9a-f]+):[^\n]*\bmov\s+(w\d+), #0x5302\b.*?"
    r"\bmov\s+(w\d+), #0x833\b.*?\bmovk\s+\2, #0x604, lsl #16\b.*?"
    r"\bstrh\s+\3, \[x\d+, #0x[0-9a-f]+\].*?"
    r"\bstr\s+\2, \[x\d+, #0x[0-9a-f]+\]",
    code, re.M | re.S,
)
assert mac, "Missing compiled 02:53:04:06:33:08 fallback stores"
fallback = f"0x{int(mac[1], 16):x}"
assert re.search(rf"\btbnz\s+w\d+, #0x0, {fallback}\b", code), "Missing multicast/ff rejection"
assert re.search(rf"\bcbz\s+w\d+, {fallback}\b", code), "Missing zero-MAC rejection"
print("PASS compiled rtw88_8723x: invalid-MAC fallback 02:53:04:06:33:08 and efuse 0x20 default")
PY
    for setting in DRM DRM_ROCKCHIP ROCKCHIP_VOP ROCKCHIP_RGB DRM_FBDEV_EMULATION \
        BACKLIGHT_PWM PWM_ROCKCHIP TOUCHSCREEN_ST1232 LEDS_AW2013 INPUT_GPIO_VIBRA \
        USB_GADGET USB_CONFIGFS USB_CONFIGFS_F_FS USB_CONFIGFS_ECM USB_CONFIGFS_MASS_STORAGE \
        CGROUPS MEMCG TMPFS_POSIX_ACL DEVTMPFS FHANDLE INOTIFY_USER AUTOFS_FS \
        EXT4_FS SQUASHFS VFAT_FS OVERLAY_FS IKCONFIG IKCONFIG_PROC PSTORE PSTORE_RAM PSTORE_BLK; do
        grep -Fx "CONFIG_$setting=y" "$KOUT/.config"
    done
    for setting in CFG80211 MAC80211 RTW88 RTW88_CORE RTW88_SDIO RTW88_8723DS \
        BT BT_HCIUART SND_SOC_AC107 ZRAM; do
        grep -Fx "CONFIG_$setting=m" "$KOUT/.config"
    done
    fdtget -t s "$OUT/$DTS.dtb" /chosen bootargs
    fdtget -t x "$OUT/$DTS.dtb" /memory@200000 reg
    fdtget -t x "$OUT/$DTS.dtb" /rgb/mcu-panel bus-format
    "$KOUT/scripts/dtc/dtc" -I dtb -O dts "$OUT/$DTS.dtb" -o "$OUT/$DTS.verified.dts"
    python3 - "$OUT/$DTS.dtb" <<'PY'
import subprocess
import sys

def get(path, prop, kind="x"):
    return subprocess.check_output(["fdtget", "-t", kind, sys.argv[1], path, prop], text=True).strip()

sequence = get("/rgb/mcu-panel", "panel-init-sequence").split()
assert sequence[sequence.index("136") + 1] == "1000148", "Panel MADCTL is not live-proven 0x48"
assert get("/sdio-pwrseq", "clock-names", "s") == "ext_clock"
assert get("/sdio-pwrseq", "clocks").split() == [get("/i2c@ff050000/pmic@1a", "phandle"), "1"]
assert get("/i2c@ff050000/pmic@1a", "compatible", "s") == "rockchip,rk816"
print("DISPLAY_BT_DTB=PASS: 0x136 0x1000148; sdio-pwrseq ext_clock = rk816 CLKOUT2 (index 1)")
PY
    file "$OUT/Image" "$OUT/$DTS.dtb" "$OUT/boot.img"
    printf 'FOCUSED_VERIFICATION=PASS\n'
} | tee "$OUT/verify-kernel.log"
printf 'Built %s\nBoot: %s/boot.img\nDTB: %s/%s.dtb\nModules: %s/lib/modules/%s\n' \
    "$release" "$OUT" "$OUT" "$DTS" "$MODULES" "$release"
