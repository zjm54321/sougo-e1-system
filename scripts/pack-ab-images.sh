#!/usr/bin/env bash
set -Eeuo pipefail
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK_DIR="${SOGOU_WORK_DIR:-${BUILD:-$REPO_ROOT/.work}}"
OUT_DIR="${SOGOU_OUT_DIR:-${SOGOU_WORK_DIR:+$WORK_DIR/out}}"
OUT_DIR="${OUT_DIR:-${BUILD:+$WORK_DIR/out}}"
OUT_DIR="${OUT_DIR:-$REPO_ROOT/out}"
export SOGOU_WORK_DIR="$WORK_DIR" SOGOU_OUT_DIR="$OUT_DIR"
PROJECT=$REPO_ROOT
BUILD=$WORK_DIR
OUT=$OUT_DIR
ROOTFS=$BUILD/rootfs-staging
KEYS=$PROJECT/system/keys
if [[ ${1:-} != --nix-ready && ${SOGOU_USE_SYSTEM_TOOLS:-0} != 1 ]] &&
    { ! command -v rauc >/dev/null || ! command -v mksquashfs >/dev/null || ! command -v mkfs.erofs >/dev/null; } &&
    command -v nix >/dev/null; then
    exec nix shell nixpkgs#rauc nixpkgs#openssl nixpkgs#squashfsTools \
        nixpkgs#e2fsprogs nixpkgs#erofs-utils nixpkgs#python3 nixpkgs#util-linux \
        --command bash "$(readlink -f "${BASH_SOURCE[0]}")" --nix-ready "$@"
fi
[[ ${1:-} != --nix-ready ]] || shift
profile=${SOGOU_PROFILE:-debug}
ota_only=0
build_rootfs=0
while (( $# )); do
    case "$1" in
        --profile) profile=${2:?Missing profile}; shift 2 ;;
        --ota-only) ota_only=1; shift ;;
        --build-rootfs) build_rootfs=1; shift ;;
        *) echo "Usage: $0 [--build-rootfs] [--ota-only] [--profile debug|release]" >&2; exit 2 ;;
    esac
done
case "$profile" in debug|release) ;; *) echo "Invalid profile: $profile" >&2; exit 2 ;; esac
export SOGOU_PROFILE=$profile
PROFILE=$profile
if [[ -z ${SOGOU_BUILD_ID:-} ]]; then
    version_env=$(bash "$REPO_ROOT/scripts/version.sh" --profile "$PROFILE" --format sh)
else
    version_env=$(SOGOU_BUILD_ID_OVERRIDE="$SOGOU_BUILD_ID" \
        bash "$REPO_ROOT/scripts/version.sh" --profile "$PROFILE" --format sh)
fi
eval "$version_env"
export SOGOU_BUILD_ID SOGOU_BUILD_TYPE SOGOU_BUILD_DATE SOGOU_BASE_TAG SOGOU_GIT_HASH
if [[ $build_rootfs == 1 ]]; then
    bash "$PROJECT/scripts/build-rootfs.sh" --profile "$profile"
fi
[[ $(cat "$OUT/rootfs.profile") == "$profile" ]] || {
    echo "Packed rootfs profile does not match $profile; rebuild it first." >&2; exit 1;
}
VERSION=$(python3 "$PROJECT/scripts/prepare-ab-payloads.py" --profile "$profile" \
    --build-prop "$ROOTFS/etc/sogou/build.prop" --print-build-id)
sudo -n true
HOST_PATH=$PATH
as_root() { sudo -n env PATH="$HOST_PATH" "$@"; }
exec 9<"${BASH_SOURCE[0]}"
flock -n 9 || { echo "Another A/B pack is running." >&2; exit 1; }
mkdir -p "$BUILD" "$OUT"
exec > >(tee "$OUT/pack-ab.log") 2>&1
WORK=$(mktemp -d "$BUILD/ab-pack.XXXXXX")
cleanup() {
    status=$?
    trap - EXIT
    # This unique temporary directory contains only packing stages.
    as_root find "$WORK" -maxdepth 1 -mindepth 1 -printf 'Removing packing stage: %p\n'
    as_root rm -rf --one-file-system -- "$WORK"
    echo "PACK_AB_EXIT_STATUS=$status"
    exit "$status"
}
trap cleanup EXIT
for image in Image rk3308-sogou-e1.dtb boot.img uboot.img resource.img rootfs.img \
    umtprd sogou-m3-ui sogou-audio-dsp lib/librnnoise.so.0 lib/libsogou_m3.so; do
    test -s "$OUT/$image"
done
for image in sogou-m3-ui bin/sogou-audio-dsp lib/librnnoise.so.0 lib/libsogou_m3.so; do
    source=$OUT/$image
    [[ $image != bin/sogou-audio-dsp ]] || source=$OUT/sogou-audio-dsp
    cmp "$source" "$ROOTFS/opt/sogou/$image"
done
diff -qr "$OUT/apps" "$ROOTFS/opt/sogou/apps"
python3 - "$PROJECT/system/rootfs/overlay/etc/sogou/build.prop" "$ROOTFS/etc/sogou/build.prop" "$profile" "$VERSION" <<'PY'
from pathlib import Path
import os
import sys

def properties(path):
    return dict(line.split("=", 1) for line in Path(path).read_text().splitlines()
                if "=" in line and not line.startswith("#"))

expected = properties(sys.argv[1])
expected["ro.sogou.build.type"] = "user" if sys.argv[3] == "release" else "userdebug"
expected["ro.sogou.build.id"] = sys.argv[4]
expected["ro.sogou.build.date"] = os.environ["SOGOU_BUILD_DATE"]
expected["ro.sogou.build.tag"] = os.environ["SOGOU_BASE_TAG"]
expected["ro.sogou.build.commit"] = os.environ["SOGOU_GIT_HASH"]
if properties(sys.argv[2]) != expected:
    raise SystemExit("Staged build properties differ from the chosen profile/version")
PY
cmp "$PROJECT/bsp/assets/boot_logo/boot_anim.sba" "$ROOTFS/opt/sogou/boot_anim.sba"
[[ $(stat -c %s "$OUT/rootfs.img") -le $((2 * 1024**3)) ]]
if findmnt -rn -o TARGET | awk -v root="$ROOTFS" '$0 == root || index($0, root "/") == 1 {found=1} END {exit !found}'; then
    echo "Rootfs staging is mounted; finish build-rootfs.sh first." >&2
    exit 1
fi
signing_key=${RAUC_SIGNING_KEY:-$KEYS/rauc-release.key.pem}
signing_cert=${RAUC_SIGNING_CERT:-$KEYS/rauc-release.cert.pem}
if [[ ! -s $KEYS/rauc-ca.cert.pem || ! -s $signing_cert || ! -s $signing_key ]]; then
    [[ ${CI:-false} != true ]] || { echo "CI signing certificate/key or trust anchor is missing." >&2; exit 1; }
    bash "$PROJECT/scripts/prepare-rauc-keys.sh"
fi
cmp "$KEYS/rauc-ca.cert.pem" "$ROOTFS/etc/rauc/keyring.pem"
# Do not silently replace a freshly packed LOADER resource with stale boot bytes.
cp "$OUT/resource.img" "$WORK/resource.img"
python3 "$PROJECT/scripts/prepare-ab-payloads.py" --profile "$profile" --build-prop "$ROOTFS/etc/sogou/build.prop"
cmp "$WORK/resource.img" "$OUT/resource.img" || {
    cp "$WORK/resource.img" "$OUT/resource.img"
    echo "resource.img differs from boot.img RSCE; repack matching kernel resources first." >&2
    exit 1
}
[[ ! -L $OUT/rootfs_a.img ]]
cp --reflink=auto "$OUT/rootfs.img" "$OUT/rootfs_a.img"
mkdir -p "$WORK/boot" "$WORK/data" "$WORK/bundle"
install -m 0644 "$OUT/Image" "$WORK/boot/Image"
install -m 0644 "$OUT/rk3308-sogou-e1.dtb" "$WORK/boot/rk3308-sogou-e1.dtb"
make_ext4() {
    image=$1; size=$2; label=$3; stage=$4
    [[ ! -L $image ]]
    [[ ! -e $image ]] || stat -c 'Replacing %n (%s bytes)' "$image"
    truncate -s "$size" "$image"
    extra_opts=()
    if [[ $label == BOOT_* ]]; then extra_opts=(-O ^orphan_file,^metadata_csum_seed,^metadata_csum,^64bit); fi
    as_root mke2fs -F -t ext4 -b 4096 -L "$label" -m 0 "${extra_opts[@]}" \
        -E lazy_itable_init=0,lazy_journal_init=0 -d "$stage" "$image"
}
make_ext4 "$OUT/boot_slot.img" 32M BOOT_A "$WORK/boot"
[[ ! -L $OUT/boot_a.img ]]
cp --reflink=auto "$OUT/boot_slot.img" "$OUT/boot_a.img"
as_root e2fsck -fn "$OUT/boot_slot.img"
if [[ $profile == release ]]; then
    as_root fsck.erofs "$OUT/rootfs.img"
else
    as_root e2fsck -fn "$OUT/rootfs.img"
fi
if [[ $ota_only == 0 ]]; then
cp --reflink=auto "$OUT/boot_slot.img" "$OUT/boot_slot_b.img"
tune2fs -L BOOT_B -U random "$OUT/boot_slot_b.img"
# Factory data is seeded from this release, including all SSH configuration,
# not just keys: bind-mounting an empty /etc/ssh would hide sshd_config.
as_root mkdir -p "$WORK/data/Sogou-E1" "$WORK/data/recordings" "$WORK/data/rauc" \
    "$WORK/data/etc/NetworkManager/system-connections" "$WORK/data/home" \
    "$WORK/data/var/lib/NetworkManager" "$WORK/data/var/lib/alsa" \
    "$WORK/data/var/lib/systemd" "$WORK/data/var/log/journal"
as_root install -d -m 0700 "$WORK/data/var/lib/bluetooth"
as_root cp -a "$ROOTFS/etc/ssh" "$WORK/data/etc/"
as_root cp -a "$ROOTFS/home/." "$WORK/data/home/"
as_root mkdir -p "$WORK/data/home/sogou"
as_root chown -R 1000:1000 "$WORK/data/home/sogou" "$WORK/data/Sogou-E1"
as_root chown 1000:1000 "$WORK/data/recordings"
as_root ln -s ../recordings "$WORK/data/Sogou-E1/Recordings"
as_root chmod 0700 "$WORK/data/etc/NetworkManager/system-connections"
make_ext4 "$OUT/data.img" 64M SOGOU_DATA "$WORK/data"
stock_oem=${SOGOU_STOCK_OEM:?Full factory pack requires SOGOU_STOCK_OEM; use --ota-only for repository-only OTA}
echo '54d1027a41a22d0fd11cdc5f87d25fe8dc3371a180570720c34f99b48c8f7e37  '"$stock_oem" | sha256sum -c -
cp --reflink=auto "$stock_oem" "$OUT/oem.img"
for image in data.img; do
    as_root e2fsck -fn "$OUT/$image"
    echo "E2FSCK_$image=0"
done
python3 "$PROJECT/tools/flasher/gen_gpt_ab.py" --out "$OUT"
fi
cat > "$WORK/bundle/manifest.raucm" <<MANIFEST
[update]
compatible=sogou,rk3308-e1
version=$VERSION
description=Sogou E1 Debian 13 RAUC A/B + Linux 6.12.69

[bundle]
format=verity

[image.rootfs]
filename=rootfs.img

[image.boot]
filename=boot.ext4
MANIFEST
ln "$OUT/rootfs.img" "$WORK/bundle/rootfs.img"
ln "$OUT/boot_slot.img" "$WORK/bundle/boot.ext4"
cat > "$WORK/host-rauc.conf" <<CONFIG
[system]
compatible=sogou,rk3308-e1
bootloader=uboot
bundle-formats=verity
[keyring]
path=$KEYS/rauc-ca.cert.pem
check-purpose=codesign
CONFIG
bundle=$OUT/sogou-e1-$VERSION.raucb
[[ ! -L $bundle ]]
if [[ -e $bundle ]]; then
    stat -c 'Replacing signed bundle: %n (%s bytes)' "$bundle"
    rm -f -- "$bundle"
fi
rauc bundle -c "$WORK/host-rauc.conf" --mksquashfs-args='-comp zstd -Xcompression-level 6' \
    --cert="$signing_cert" --key="$signing_key" \
    --signing-keyring="$KEYS/rauc-ca.cert.pem" "$WORK/bundle" "$bundle"
compat_bundle=$OUT/sogou-e1-debian13-v3.raucb
if [[ -e $compat_bundle || -L $compat_bundle ]]; then
    ls -ld -- "$compat_bundle"
    rm -f -- "$compat_bundle"
fi
ln -s "$(basename "$bundle")" "$compat_bundle"
(cd "$OUT"; sha256sum "$(basename "$bundle")" > "$(basename "$bundle").sha256")
# Without a config, host RAUC defaults to S/MIME, which rejects the required
# Code Signing certificate. Use the same purpose as the installed system.conf.
rauc info --confopt=keyring:check-purpose=codesign \
    --keyring="$KEYS/rauc-ca.cert.pem" "$bundle" | tee "$OUT/rauc-bundle-info.txt"
echo 'RAUC_INFO_EXIT_STATUS=0'
if [[ $ota_only == 1 ]]; then
    echo "Ready ($profile OTA only): $bundle; $OUT/boot_a.img; $OUT/rootfs_a.img; $OUT/resource.img; $OUT/uboot.img"
    exit 0
fi
# The plan is portable: images/ is the exact image directory copied to Windows.
mkdir -p "$PROJECT/tools/flasher/images"
for image in uboot.img misc.img uboot_env.img resource.img boot_slot.img boot_slot_b.img \
    oem.img log.img rootfs_a.img data.img; do
    destination=$PROJECT/tools/flasher/images/$image
    [[ ! -L $destination ]]
    cp --reflink=auto "$OUT/$image" "$destination"
done
# Explicit allowlist excludes signing keys, stock backups and old image sets.
package=$WORK/sogou-e1-debian13-v3-windows
mkdir -p "$package/images" "$package/generated" "$package/plans"
for file in flash_common.ps1 flash_debian13.ps1 rk_safe_flasher.exe rk_safe_flasher.cs \
    rk3308_471_ddr_stock_v129.bin rk3308_472_usbplug_nolimit.bin README_AB.md \
    点我刷入_Debian13新固件.bat; do
    cp "$PROJECT/tools/flasher/$file" "$package/$file"
done
cp "$PROJECT/tools/flasher/plans/debian13_ab.json" "$package/plans/"
cp "$OUT/gpt_ab_primary.bin" "$OUT/gpt_ab_backup.bin" "$package/generated/"
for image in uboot.img misc.img uboot_env.img resource.img boot_slot.img boot_slot_b.img \
    oem.img log.img rootfs_a.img data.img; do
    cp --reflink=auto "$OUT/$image" "$package/images/$image"
done
cp --reflink=auto "$bundle" "$package/"
archive=$OUT/sogou-e1-debian13-v3-windows.zip
[[ ! -L $archive ]]
[[ ! -e $archive ]] || stat -c 'Replacing Windows package: %n (%s bytes)' "$archive"
(cd "$WORK"; python3 -m zipfile -c "$archive" sogou-e1-debian13-v3-windows)
echo "Ready: $bundle; rootfs: $OUT/rootfs_a.img; Windows package: $archive"
