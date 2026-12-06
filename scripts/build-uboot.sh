#!/usr/bin/env bash
# Build only U-Boot proper: retain the stock eMMC Boot1 and trust firmware.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_ROOT="${SOGOU_WORK_DIR:-${BUILD:-$REPO_ROOT/.work}}"
PIPELINE_OUT="${SOGOU_OUT_DIR:-${SOGOU_WORK_DIR:+$BUILD_ROOT/out}}"
PIPELINE_OUT="${PIPELINE_OUT:-${BUILD:+$BUILD_ROOT/out}}"
PIPELINE_OUT="${PIPELINE_OUT:-$REPO_ROOT/out}"
export SOGOU_WORK_DIR="$BUILD_ROOT" SOGOU_OUT_DIR="$PIPELINE_OUT"
PROJECT_DIR=$REPO_ROOT
export PROJECT_DIR
UBOOT_COMPILER=${UBOOT_COMPILER:-gcc}
case "$UBOOT_COMPILER" in gcc|clang) ;; *) echo "UBOOT_COMPILER must be gcc or clang" >&2; exit 2 ;; esac
if [[ -z ${CROSS_COMPILE:-} ]]; then
    if command -v aarch64-unknown-linux-gnu-gcc >/dev/null; then
        export CROSS_COMPILE=aarch64-unknown-linux-gnu-
    else
        export CROSS_COMPILE=aarch64-linux-gnu-
    fi
fi
if [[ ${1:-} != --inside-nix && ${SOGOU_USE_SYSTEM_TOOLS:-0} != 1 ]] &&
    { ! command -v "${CROSS_COMPILE}gcc" >/dev/null || ! command -v gcc >/dev/null || ! command -v dtc >/dev/null ||
      { [[ $UBOOT_COMPILER == clang ]] && ! command -v clang >/dev/null; }; } &&
    command -v nix-shell >/dev/null; then
    export CROSS_COMPILE=aarch64-unknown-linux-gnu-
    printf -v build_command 'exec bash %q --inside-nix' "$PROJECT_DIR/scripts/build-uboot.sh"
    exec nix-shell -p stdenv.cc pkgsCross.aarch64-multiplatform.stdenv.cc \
        llvmPackages_23.clang \
        bison flex bc openssl pkg-config dtc gnumake perl \
        'python3.withPackages (p: [ p.pyelftools p.setuptools p.pillow ])' \
        --run "$build_command"
fi
[[ ${1:-} != --inside-nix ]] || shift
[[ $# == 0 ]] || { echo "Usage: $0" >&2; exit 2; }
BUILD=$BUILD_ROOT
SOURCE_DIR=${UBOOT_SOURCE_DIR:-$BUILD/u-boot-rk}
WORK_DIR=${UBOOT_WORK_DIR:-$BUILD/u-boot-work}
OUT_DIR=${UBOOT_OUT_DIR:-$PIPELINE_OUT}
STOCK_IMAGE=${UBOOT_STOCK_IMAGE:-}
export ARCH=arm
export LC_ALL=C
export KBUILD_BUILD_USER=sogou-e1 KBUILD_BUILD_HOST=builder

if [[ ! -d "$WORK_DIR" ]]; then
    cp -a -- "$SOURCE_DIR" "$WORK_DIR"
fi
if [[ $(realpath -- "$SOURCE_DIR") == "$(realpath -- "$WORK_DIR")" ]]; then
    printf 'Source and work trees must be different.\n' >&2
    exit 1
fi
mkdir -p -- "$OUT_DIR"
cd -- "$WORK_DIR"
printf 'Source revision: %s\n' "$(git rev-parse HEAD)"
"${CROSS_COMPILE}gcc" --version

# Unwind applied patches in reverse order before applying the current series.
# Later patches may change earlier patch context (notably cmd/rockusb.c), so
# testing each earlier patch in the fully patched tree is not reliable.
patch_files=("$PROJECT_DIR"/bsp/uboot/patches/*.patch)
applied_dir="$WORK_DIR/.sogou-applied-patches"
for ((index=${#patch_files[@]} - 1; index >= 0; index--)); do
    patch_file=${patch_files[index]}
    # Use the version actually applied, even after a maintained patch changes.
    if [[ -f "$applied_dir/$(basename -- "$patch_file")" ]]; then
        patch_file="$applied_dir/$(basename -- "$patch_file")"
    fi
    if git apply --reverse --check "$patch_file" 2>/dev/null; then
        git apply --reverse "$patch_file"
    fi
done
for patch_file in "${patch_files[@]}"; do
    git apply --check "$patch_file"
    git apply "$patch_file"
done
mkdir -p -- "$applied_dir"
cp -- "${patch_files[@]}" "$applied_dir/"

# Pin the historical C dialect rather than GCC 15+'s default C23. GCC 16
# diagnoses these pre-existing vendor warnings more aggressively; keep them
# visible without turning them into errors or changing unrelated drivers.
target_cflags='-std=gnu11 -Wno-error=maybe-uninitialized -Wno-error=unused-but-set-variable'
if (( $("${CROSS_COMPILE}gcc" -dumpversion | cut -d. -f1) >= 15 )); then
    target_cflags+=' -Wno-error=enum-int-mismatch'
fi
# Legacy Rockchip U-Boot 2017.09 requires GCC: Clang 23 rejects its AArch64
# -ffixed-r9 flag. Reproduce with UBOOT_COMPILER=clang; kernel always uses LLVM.
# Use GCC for host tools too: the legacy -idirafter include ordering conflicts
# with Nix's native Clang libc wrapper.
make_args=("CROSS_COMPILE=$CROSS_COMPILE" "ARCH=$ARCH" "KCFLAGS=$target_cflags" \
    "HOSTCC=gcc" "HOSTCFLAGS=-O2 -std=gnu11")
if [[ $UBOOT_COMPILER == clang ]]; then
    clang --version
    uboot_cc=$(command -v clang)
    clang_prefix=$(cd "$(dirname "$uboot_cc")/.." && pwd)
    if [[ -f $clang_prefix/nix-support/orig-cc ]]; then
        uboot_cc="$(cat "$clang_prefix/nix-support/orig-cc")/bin/clang"
    fi
    make_args+=("CC=$uboot_cc --target=aarch64-linux-gnu" "HOSTCC=clang" "KCFLAGS=-std=gnu11")
fi
make "${make_args[@]}" -n clean > "$WORK_DIR/uboot-clean-dry-run.log"
make "${make_args[@]}" clean
make "${make_args[@]}" rk3308_defconfig
# Merge Rockchip RK3308 display config for early 8080 MCU boot logo
scripts/kconfig/merge_config.sh -m .config configs/rk3308-display.config
# Enable RAUC A/B redundant MMC environment & boot command
scripts/kconfig/merge_config.sh -m .config "$PROJECT_DIR/bsp/uboot/sogou-rauc.config"
make "${make_args[@]}" olddefconfig

for option in CONFIG_ARM64=y \
    CONFIG_USING_KERNEL_DTB=y CONFIG_ANDROID_BOOT_IMAGE=y CONFIG_CMD_BOOT_ROCKCHIP=y \
    CONFIG_ADC_KEY=y CONFIG_POWER_FG_RK816=y CONFIG_USB_GADGET_PRODUCT_NUM=0x330d \
    CONFIG_CMD_ROCKUSB=y CONFIG_USB_FUNCTION_ROCKUSB=y CONFIG_UBOOT_NUM=2 \
    CONFIG_DRM_ROCKCHIP=y CONFIG_DM_I2C=y \
    CONFIG_DM_CHARGE_DISPLAY=y CONFIG_CHARGE_ANIMATION=y; do
    grep -Fx -- "$option" .config
done

# No SPL, DDR loader, trust.img, FIT repacking, kernel or LVGL build is needed.
make -j"${JOBS:-4}" "${make_args[@]}" u-boot.bin
grep -Fx 'CONFIG_SYS_TEXT_BASE=0x00600000' include/autoconf.mk
tools/loaderimage --pack --uboot u-boot.bin "$OUT_DIR/uboot.img" 0x00600000 --size 1024 2
"${CROSS_COMPILE}objdump" -d u-boot > "$WORK_DIR/uboot-disassembly.txt"
# Check both the linked display function and its Loader resource argument.
"${CROSS_COMPILE}nm" u-boot | grep -E ' T rockchip_show_bmp$'
grep -aFq 'logo_loader.bmp' u-boot
if [[ -n $STOCK_IMAGE ]]; then
    python3 "$PROJECT_DIR/bsp/uboot/verify-uboot.py" \
        --image "$OUT_DIR/uboot.img" --stock "$STOCK_IMAGE" \
        --work-tree "$WORK_DIR" --disassembly "$WORK_DIR/uboot-disassembly.txt" \
        | tee "$WORK_DIR/uboot-verification.txt"
else
    # Verify the measured Boot1 container contract without proprietary stock bytes.
    python3 - "$PROJECT_DIR/bsp/uboot/verify-uboot.py" "$OUT_DIR/uboot.img" "$WORK_DIR" <<'PY' | tee "$WORK_DIR/uboot-verification.txt"
import runpy
import struct
import sys
from pathlib import Path

verifier = runpy.run_path(sys.argv[1])
image = Path(sys.argv[2])
work = Path(sys.argv[3])
require = verifier["require"]
verifier["verify_image"](image, "built")
binary = (work / "u-boot.bin").read_bytes()
require(image.read_bytes()[2048:2048 + len(binary)] == binary, "Packed payload != u-boot.bin")
elf = (work / "u-boot").read_bytes()
require(elf[:6] == b"\x7fELF\x02\x01", "Expected little-endian ELF64 U-Boot")
require(struct.unpack_from("<H", elf, 18)[0] == 183, "Expected AArch64 machine type")
require(struct.unpack_from("<Q", elf, 24)[0] == 0x00600000, "Unexpected ELF entry address")
verifier["verify_compiled_changes"]((work / "uboot-disassembly.txt").read_text())
print("UBOOT_VERIFICATION=PASS (repository-only build; no stock comparison)")
PY
fi
git apply --reverse --check "$PROJECT_DIR/bsp/uboot/patches/0004-sogou-e1-offline-charging.patch"
grep -aFq 'Sogou power-on: on=%#x vb=%#x sup=%#x reset=%#x' u-boot.bin
grep -aFq 'boot mode: charging (USB power-on)' u-boot.bin
"${CROSS_COMPILE}nm" u-boot | grep -E ' (t|T) (charge_animation_show|rk816_bat_update_get_chrg_online)$'
python3 "$PROJECT_DIR/bsp/uboot/verify-offline-charging.py" \
    --work-tree "$WORK_DIR" --resource-image "$OUT_DIR/resource.img" \
    --kernel-dtb "$OUT_DIR/rk3308-sogou-e1.dtb" \
    | tee -a "$WORK_DIR/uboot-verification.txt"
printf 'PASS offline charging patch: cleanly applied, cold/warm entry and cable-presence logic linked\n' \
    | tee -a "$WORK_DIR/uboot-verification.txt"
sha256sum "$OUT_DIR/uboot.img" | tee "$WORK_DIR/uboot.img.sha256"
printf 'Built and verified: %s\n' "$OUT_DIR/uboot.img"
