#!/usr/bin/env bash
set -Eeuo pipefail
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK_DIR="${SOGOU_WORK_DIR:-${BUILD:-$REPO_ROOT/.work}}"
OUT_DIR="${SOGOU_OUT_DIR:-${SOGOU_WORK_DIR:+$WORK_DIR/out}}"
OUT_DIR="${OUT_DIR:-${BUILD:+$WORK_DIR/out}}"
OUT_DIR="${OUT_DIR:-$REPO_ROOT/out}"
export SOGOU_WORK_DIR="$WORK_DIR" SOGOU_OUT_DIR="$OUT_DIR"
readonly PROJECT=$REPO_ROOT
readonly BUILD=$WORK_DIR
readonly ROOTFS=$BUILD/rootfs-staging
readonly OUT=$OUT_DIR
readonly OVERLAY=$PROJECT/system/rootfs/overlay
readonly IMAGE=$OUT/rootfs.img
readonly PRIMARY_MIRROR=https://mirrors.cernet.edu.cn/debian
readonly PRIMARY_SECURITY=https://mirrors.cernet.edu.cn/debian-security
readonly FALLBACK_MIRROR=http://deb.debian.org/debian
readonly FALLBACK_SECURITY=http://deb.debian.org/debian-security

if [[ ${1:-} != --nix-ready && ${SOGOU_USE_SYSTEM_TOOLS:-0} != 1 ]] &&
    { ! command -v debootstrap >/dev/null || ! command -v mkfs.erofs >/dev/null ||
      { ! command -v qemu-aarch64-static >/dev/null && ! command -v qemu-aarch64 >/dev/null; }; } &&
    command -v nix >/dev/null; then
    export NIXPKGS_ALLOW_UNFREE=1
    exec nix shell --impure \
        nixpkgs#debootstrap nixpkgs#qemu-user nixpkgs#linux-firmware \
        nixpkgs#e2fsprogs nixpkgs#erofs-utils nixpkgs#util-linux nixpkgs#coreutils \
        nixpkgs#zstd nixpkgs#xz nixpkgs#openssl \
        --command bash "$(readlink -f "${BASH_SOURCE[0]}")" --nix-ready "$@"
fi
[[ ${1:-} != --nix-ready ]] || shift
mode=build
profile=${SOGOU_PROFILE:-debug}
while (( $# )); do
    case "$1" in
        --repack) mode=repack; shift ;;
        --profile) profile=${2:?Missing profile}; shift 2 ;;
        *) printf 'Usage: %s [--repack] [--profile debug|release]\n' "$0" >&2; exit 2 ;;
    esac
done
case "$profile" in debug|release) ;; *) echo "Invalid profile: $profile" >&2; exit 2 ;; esac
export SOGOU_PROFILE=$profile
PROFILE=$profile
if [[ -z ${SOGOU_BUILD_ID:-} ]]; then
    version_env=$(bash "$REPO_ROOT/scripts/version.sh" --profile "$PROFILE" --format sh)
else
    # Preserve explicit IDs while obtaining the remaining live metadata.
    version_env=$(SOGOU_BUILD_ID_OVERRIDE="$SOGOU_BUILD_ID" \
        bash "$REPO_ROOT/scripts/version.sh" --profile "$PROFILE" --format sh)
fi
eval "$version_env"
export SOGOU_BUILD_ID SOGOU_BUILD_TYPE SOGOU_BUILD_DATE SOGOU_BASE_TAG SOGOU_GIT_HASH
sudo -n true
exec 9<"${BASH_SOURCE[0]}"
flock -n 9 || { echo "Another rootfs build is running." >&2; exit 1; }
mkdir -p "$BUILD" "$OUT"
exec > >(tee "$OUT/rootfs-$mode.log") 2>&1

readonly HOST_PATH=$PATH
if ! command -v qemu-aarch64-static >/dev/null; then
    readonly QEMU=$(readlink -f "$(command -v qemu-aarch64)")
    if [[ -n ${SOGOU_FIRMWARE_DIR:-} ]]; then
        readonly FIRMWARE=$SOGOU_FIRMWARE_DIR
    elif [[ -d /lib/firmware/rtw88 ]]; then
        readonly FIRMWARE=/lib/firmware
    else
        readonly FIRMWARE=$(nix eval --impure --raw nixpkgs#linux-firmware.outPath)/lib/firmware
    fi
    readonly NIX_QEMU=1
else
    readonly QEMU=$(readlink -f "$(command -v qemu-aarch64-static)")
    readonly FIRMWARE=${SOGOU_FIRMWARE_DIR:-/lib/firmware}
    readonly NIX_QEMU=0
fi
as_root() { sudo -n env PATH="$HOST_PATH" "$@"; }
in_rootfs() {
    as_root chroot "$ROOTFS" /usr/bin/env \
        PATH=/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C \
        DEBIAN_FRONTEND=noninteractive "$@"
}
unmount_rootfs() {
    local target
    local -a targets=()
    mapfile -t targets < <(findmnt -rn -o TARGET | while IFS= read -r target; do
        if [[ $target == "$ROOTFS" || $target == "$ROOTFS/"* ]]; then
            printf '%s\n' "$target"
        fi
    done | sort -r)
    for target in "${targets[@]}"; do
        as_root umount "$target" || return
    done
}
cleanup() {
    local status=$?
    trap - EXIT
    if ! unmount_rootfs; then
        echo "Staging mounts remain; do not pack this rootfs." >&2
        status=1
    fi
    printf 'BUILD_EXIT_STATUS=%s\n' "$status"
    exit "$status"
}
trap cleanup EXIT

reset_rootfs() {
    unmount_rootfs
    [[ ! -L $ROOTFS && $(readlink -m "$ROOTFS") == "$ROOTFS" ]] || {
        printf 'Refusing a symlinked staging path: %s\n' "$ROOTFS" >&2
        exit 1
    }
    printf 'Recreating fixed staging tree: %s\n' "$ROOTFS"
    if [[ -d $ROOTFS ]]; then
        # Show the exact deletion target before touching an existing tree.
        as_root du -sh "$ROOTFS"
        as_root find "$ROOTFS" -mindepth 1 -maxdepth 1 -printf '%p\n'
    fi
    as_root rm -rf --one-file-system -- "$ROOTFS"
    as_root mkdir -p "$ROOTFS"
    if [[ $NIX_QEMU == 1 ]]; then
        # Dynamic Nix QEMU needs its interpreter/libraries inside the chroot.
        as_root mkdir -p "$ROOTFS/nix/store"
        as_root mount --bind /nix/store "$ROOTFS/nix/store"
        as_root mount --make-slave "$ROOTFS/nix/store"
        as_root mount -o remount,bind,ro "$ROOTFS/nix/store"
    fi
}

apply_overlay() {
    # Check every release input before changing the configured tree.
    for source in "$OUT/sogou-m3-ui" "$OUT/sogou-audio-dsp" "$OUT/sogou-minimal" \
        "$OUT/lib/librnnoise.so.0" "$OUT/lib/libsogou_m3.so" "$OUT/sogou-led-haptic" "$OUT/umtprd" "$OUT/sogou-bootanim" "$PROJECT/bsp/assets/boot_logo/boot_anim.sba"; do
        test -s "$source" || { echo "Missing production input: $source" >&2; exit 1; }
    done
    test -d "$OUT/apps"
    # Building a rootfs requires public trust, never the CA's private key.
    if [[ ! -s $PROJECT/system/keys/rauc-ca.cert.pem ]]; then
        bash "$PROJECT/scripts/prepare-rauc-keys.sh"
    fi
    as_root cp -a --no-preserve=ownership --remove-destination "$OVERLAY/." "$ROOTFS/"
    as_root install -D -m 0644 "$PROJECT/system/keys/rauc-ca.cert.pem" "$ROOTFS/etc/rauc/keyring.pem"
    as_root install -D -m 0755 "$OUT/umtprd" "$ROOTFS/usr/local/sbin/umtprd"
    as_root install -D -m 0755 "$OUT/sogou-m3-ui" "$ROOTFS/opt/sogou/sogou-m3-ui"
    as_root install -D -m 0755 "$OUT/sogou-audio-dsp" "$ROOTFS/opt/sogou/bin/sogou-audio-dsp"
    as_root install -D -m 0755 "$OUT/sogou-minimal" "$ROOTFS/opt/sogou/sogou-minimal"
    as_root install -D -m 0755 "$OUT/sogou-bootanim" "$ROOTFS/opt/sogou/sogou-bootanim"
    as_root install -D -m 0755 "$OUT/sogou-led-haptic" "$ROOTFS/usr/local/sbin/sogou-led-haptic"
    as_root chmod +x "$ROOTFS/usr/local/sbin/sogou-mode-switch"
    # Install the same rauc_boot as the compiled default for saved MMC env migration.
    local rauc_boot
    rauc_boot=$(sed -n '/^+[[:space:]]*"rauc_boot=/,/\\0"$/ {
        s/^+[[:space:]]*"//
        s/" \\$//
        s/\\0"$//
        s/\\"/"/g
        s/^rauc_boot=//
        p
    }' "$PROJECT/bsp/uboot/patches/0002-sogou-e1-rauc-ab-and-redundant-env.patch" | tr -d '\n')
    [[ $rauc_boot == *'init=/opt/sogou/sogou-minimal maxcpus=1'* ]]
    printf '%s\n' "$rauc_boot" | as_root tee "$ROOTFS/opt/sogou/rauc-boot.env" >/dev/null
    as_root install -D -m 0644 "$OUT/lib/librnnoise.so.0" "$ROOTFS/opt/sogou/lib/librnnoise.so.0"
    as_root install -D -m 0644 "$OUT/lib/libsogou_m3.so" "$ROOTFS/opt/sogou/lib/libsogou_m3.so"
    # The build output is the complete app set; repack must not retain old apps.
    [[ ! -L $ROOTFS/opt/sogou/apps ]] || { echo "Refusing symlinked app staging directory." >&2; exit 1; }
    as_root mkdir -p "$ROOTFS/opt/sogou/apps"
    as_root find "$ROOTFS/opt/sogou/apps" -mindepth 1 -maxdepth 1 -printf 'Replacing app: %p\n'
    as_root rm -rf --one-file-system -- "$ROOTFS/opt/sogou/apps"
    as_root cp -r --preserve=mode,timestamps --no-preserve=ownership "$OUT/apps" "$ROOTFS/opt/sogou/apps"
    as_root install -D -m 0644 "$PROJECT/bsp/assets/boot_logo/boot_anim.sba" "$ROOTFS/opt/sogou/boot_anim.sba"
    printf '/opt/sogou/lib\n' | as_root tee "$ROOTFS/etc/ld.so.conf.d/sogou.conf" >/dev/null
    if [[ $mode == build ]]; then
        in_rootfs ldconfig
    else
        # Debian ldconfig is static; explicit host QEMU avoids a Nix bind mount.
        as_root "$QEMU" "$ROOTFS/usr/sbin/ldconfig" -r "$ROOTFS"
    fi
    as_root find "$ROOTFS/usr/local/sbin" -maxdepth 1 -type f -name 'sogou-*' -exec chmod 0755 {} +
    as_root mkdir -p "$ROOTFS/etc/systemd/system/sysinit.target.wants"
    as_root ln -snf ../sogou-bootanim.service \
        "$ROOTFS/etc/systemd/system/sysinit.target.wants/sogou-bootanim.service"
    as_root rm -f "$ROOTFS/etc/systemd/system/multi-user.target.wants/sogou-grow-rootfs.service" \
        "$ROOTFS/etc/systemd/system/sogou-grow-rootfs.service" "$ROOTFS/usr/local/sbin/sogou-grow-rootfs"
    as_root mkdir -p "$ROOTFS/data" "$ROOTFS/etc/NetworkManager/system-connections"
    as_root chmod 0700 "$ROOTFS/etc/NetworkManager/system-connections"
    as_root find "$ROOTFS/etc/NetworkManager/system-connections" -type f -exec chmod 0600 {} +
    as_root mkdir -p "$ROOTFS/etc/systemd/system/multi-user.target.wants" \
        "$ROOTFS/etc/systemd/system/poweroff.target.wants" "$ROOTFS/etc/systemd/system/halt.target.wants"
    as_root rm -f "$ROOTFS/etc/systemd/system/multi-user.target.wants/sogou-boot-diag.service"
    # The final system-shutdown hook owns haptics. Remove stale oneshot
    # units and enable links when repacking an older existing rootfs.
    for legacy in "$ROOTFS"/etc/systemd/system/sogou-*haptic.service \
        "$ROOTFS"/etc/systemd/system/{poweroff,halt}.target.wants/sogou-*haptic.service; do
        [[ -e $legacy || -L $legacy ]] || continue
        printf 'Removing obsolete haptic unit/link: %s\n' "$legacy"
        as_root rm -f -- "$legacy"
    done
    # Repack must also remove the old resident Python daemon and its enable.
    as_root rm -f "$ROOTFS/etc/systemd/system/multi-user.target.wants/sogou-battery-guard.service" \
        "$ROOTFS/etc/systemd/system/sogou-battery-guard.service" "$ROOTFS/usr/local/sbin/sogou-battery-guard"
    for service in sogou-grow-data sogou-status-led sogou-bt-presenter \
        sogou-usb-gadget sogou-m3-ui sogou-ssh-policy rauc-mark-good sogou-rauc-mark-good; do
        [[ -f $ROOTFS/etc/systemd/system/$service.service ]] || continue
        as_root ln -snf "../$service.service" "$ROOTFS/etc/systemd/system/multi-user.target.wants/$service.service"
    done
    # Debian adbd.service creates its own g1 gadget and competes for the UDC.
    # Only sogou-usb-gadget may configure it; sogou-adbd runs the daemon alone.
    as_root rm -f "$ROOTFS/etc/systemd/system/multi-user.target.wants/adbd.service"
    as_root ln -snf /dev/null "$ROOTFS/etc/systemd/system/adbd.service"
    # The persistent daemon registers audio roles even outside Mode 2.
    if [[ -L $ROOTFS/etc/systemd/system/bluealsa.service ]]; then
        as_root rm -f "$ROOTFS/etc/systemd/system/bluealsa.service"
    fi
    as_root ln -snf /usr/lib/systemd/system/bluealsa.service \
        "$ROOTFS/etc/systemd/system/multi-user.target.wants/bluealsa.service"
    as_root ln -snf /dev/null "$ROOTFS/etc/systemd/system/bluealsa-aplay.service"
    # RAUC remains available through its D-Bus activation file, not boot enablement.
    as_root rm -f "$ROOTFS/etc/systemd/system/multi-user.target.wants/rauc.service"
    # These units have no role in the three-function USB architecture or the
    # appliance's boot path. Remove old enables before applying each fixed mask.
    for unit in e2scrub_reap.service e2scrub_all.timer systemd-networkd.service \
        systemd-networkd.socket systemd-networkd-wait-online.service \
        NetworkManager-wait-online.service sogou-boot-diag.service apt-daily.timer \
        apt-daily-upgrade.timer dpkg-db-backup.timer man-db.timer; do
        as_root find "$ROOTFS/etc/systemd/system" -mindepth 2 -maxdepth 2 \
            -type l -name "$unit" -print -delete
        as_root ln -snf /dev/null "$ROOTFS/etc/systemd/system/$unit"
    done
}

configure_profile() {
    local build_type=$SOGOU_BUILD_TYPE storage=persistent
    [[ $profile != release ]] || storage=volatile
    # Edit only staging: the checked-in properties remain the local debug defaults.
    [[ $SOGOU_BUILD_ID =~ ^SE1A\.[A-Za-z0-9._-]+$ ]] || {
        echo "Invalid SOGOU_BUILD_ID: $SOGOU_BUILD_ID" >&2; exit 2;
    }
    as_root sed -i '/^ro\.sogou\.build\.\(id\|type\|date\|tag\|commit\)=/d' "$ROOTFS/etc/sogou/build.prop"
    printf 'ro.sogou.build.id=%s\nro.sogou.build.type=%s\nro.sogou.build.date=%s\nro.sogou.build.tag=%s\nro.sogou.build.commit=%s\n' \
        "$SOGOU_BUILD_ID" "$SOGOU_BUILD_TYPE" "$SOGOU_BUILD_DATE" "$SOGOU_BASE_TAG" "$SOGOU_GIT_HASH" |
        as_root tee -a "$ROOTFS/etc/sogou/build.prop" >/dev/null
    printf '[Journal]\nStorage=%s\nSystemMaxUse=64M\nRuntimeMaxUse=16M\n' "$storage" |
        as_root tee "$ROOTFS/etc/systemd/journald.conf.d/10-sogou.conf" >/dev/null
    as_root mkdir -p "$ROOTFS/var/lib/sogou" "$ROOTFS/var/lib/bluetooth" \
        "$ROOTFS/var/lib/rauc" "$ROOTFS/var/lib/NetworkManager" "$ROOTFS/var/lib/alsa" \
        "$ROOTFS/var/lib/systemd" "$ROOTFS/var/tmp"
    # These tmpfiles/provisioning paths must already exist on an immutable root.
    as_root install -d -m 0700 "$ROOTFS/var/lib/private" "$ROOTFS/root/.ssh" \
        "$ROOTFS/etc/credstore" "$ROOTFS/etc/credstore.encrypted"
    # Existing /data partitions need new bind sources before local-fs mounts,
    # not after multi-user.target. This migration never overwrites user state.
    as_root tee "$ROOTFS/usr/local/sbin/sogou-data-state" >/dev/null <<'STATE'
#!/bin/sh
set -eu
mountpoint -q /data
install -d -m 0755 /data/var/lib/NetworkManager /data/var/lib/alsa \
    /data/var/lib/systemd /data/var/log/journal /data/rauc /data/home
install -d -m 0700 /data/var/lib/bluetooth /data/etc/NetworkManager/system-connections
if [ ! -d /data/etc/ssh ]; then
    cp -a /etc/ssh /data/etc/ssh
fi
if [ ! -d /data/home/sogou ]; then
    cp -a /home/sogou /data/home/sogou
fi
STATE
    as_root chmod 0755 "$ROOTFS/usr/local/sbin/sogou-data-state"
    as_root tee "$ROOTFS/etc/systemd/system/sogou-data-state.service" >/dev/null <<'STATE_UNIT'
[Unit]
Description=Initialize persistent data mount sources without overwriting user state
DefaultDependencies=no
RequiresMountsFor=/data
After=data.mount
Before=local-fs.target
[Service]
Type=oneshot
ExecStart=/usr/local/sbin/sogou-data-state
RemainAfterExit=yes
STATE_UNIT
    as_root sed -i '/^\/data .* none bind/! {
        /^\/data\//s/bind,/bind,x-systemd.requires=sogou-data-state.service,/
    }
    /^\/data .* none bind/s/bind,/bind,x-systemd.requires=sogou-data-state.service,/' "$ROOTFS/etc/fstab"
    if [[ $profile == release ]]; then
        printf '/dev/root / erofs ro,noatime 0 0\ntmpfs /var/log tmpfs defaults,nosuid,nodev,size=32M 0 0\ntmpfs /var/cache tmpfs defaults,nosuid,nodev,size=32M 0 0\n' |
            as_root tee -a "$ROOTFS/etc/fstab" >/dev/null
        for unit in systemd-machine-id-commit.service logrotate.timer; do
            as_root ln -snf /dev/null "$ROOTFS/etc/systemd/system/$unit"
        done
    else
        printf '/dev/root / ext4 defaults,noatime 0 1\n/data/var/log /var/log none bind,x-systemd.requires=sogou-data-state.service,x-systemd.requires-mounts-for=/data 0 0\n' |
            as_root tee -a "$ROOTFS/etc/fstab" >/dev/null
        for unit in systemd-machine-id-commit.service logrotate.timer; do
            if [[ -L $ROOTFS/etc/systemd/system/$unit &&
                  $(readlink "$ROOTFS/etc/systemd/system/$unit") == /dev/null ]]; then
                as_root rm -f "$ROOTFS/etc/systemd/system/$unit"
            fi
        done
    fi
    # Both profiles use raw rootfs slots; only boot slots remain ext4 handlers.
    as_root sed -i '/^\[slot\.rootfs\./,/^$/ {
        s/^type=ext4$/type=raw/
        /^resize=/d
    }' "$ROOTFS/etc/rauc/system.conf"
    # NetworkManager writes runtime DNS information, not immutable /etc.
    as_root ln -snf /run/NetworkManager/resolv.conf "$ROOTFS/etc/resolv.conf"
    # Enabling/disabling at runtime is forbidden on EROFS. Both profiles boot
    # through one policy service, including explicit persisted debug opt-out.
    as_root systemctl --root="$ROOTFS" disable ssh.service ssh.socket
    as_root ln -snf /dev/null "$ROOTFS/etc/systemd/system/ssh.socket"
    as_root systemctl --root="$ROOTFS" enable sogou-ssh-policy.service
    # Never ship staging-machine identity, SSH keys, Wi-Fi profiles or UI state.
    as_root find "$ROOTFS/etc/ssh" -maxdepth 1 -name 'ssh_host_*' -print -delete
    as_root find "$ROOTFS/etc/NetworkManager/system-connections" -type f -print -delete
    as_root find "$ROOTFS/root" "$ROOTFS/home" -type f \
        \( -name authorized_keys -o -name 'id_*' \) -print -delete
    as_root find "$ROOTFS/var/lib/sogou" -mindepth 1 -maxdepth 1 -print
    as_root rm -rf --one-file-system -- "$ROOTFS/var/lib/sogou"
    as_root mkdir -p "$ROOTFS/var/lib/sogou"
    # Only the appliance account may have a normal login UID.
    as_root awk -F: '$3 >= 1000 && $3 < 65534 && $1 != "sogou" {bad=1; print "Unexpected user: " $1} END {exit bad}' \
        "$ROOTFS/etc/passwd"
    printf 'ROOTFS_PROFILE=%s BUILD_TYPE=%s JOURNAL_STORAGE=%s\n' "$profile" "$build_type" "$storage"
}

install_bt_aliases() {
    local name source
    for name in fw config; do
        source=rtlbt/rtl8723d_$name
        if [[ $name == fw ]]; then
            # Public project-9 patches support the UART RTL8723DS. Do not
            # inherit proprietary firmware from an older staging tree.
            source=rtl8723d_fw.bin
        elif as_root test -s "$ROOTFS/usr/lib/firmware/$source"; then
            source=../$source
        else
            source=rtl8723d_$name.bin
        fi
        if [[ $name == config ]]; then
            [[ $(as_root stat -Lc %s "$ROOTFS/usr/lib/firmware/rtl_bt/$source") == 51 ]] || {
                echo "RTL8723DS requires the board-specific 51-byte UART config." >&2; exit 1;
            }
        fi
        as_root test -s "$ROOTFS/usr/lib/firmware/rtl_bt/$source"
        as_root ln -snf "$source" "$ROOTFS/usr/lib/firmware/rtl_bt/rtl8723ds_$name.bin"
    done
}

build_tree() {
test -d "$OVERLAY"
for source in "$OUT/sogou-m3-ui" "$OUT/sogou-audio-dsp" "$OUT/sogou-minimal" "$OUT/lib/librnnoise.so.0" "$OUT/lib/libsogou_m3.so" \
    "$OUT/sogou-led-haptic" "$OUT/umtprd" "$OUT/sogou-bootanim" "$PROJECT/bsp/assets/boot_logo/boot_anim.sba"; do
    test -s "$source" || { echo "Missing production input: $source" >&2; exit 1; }
done
test -d "$OUT/apps"
if ! mountpoint -q /proc/sys/fs/binfmt_misc; then
    as_root mount -t binfmt_misc binfmt_misc /proc/sys/fs/binfmt_misc
fi
if [[ -f /proc/sys/fs/binfmt_misc/qemu-aarch64 ]]; then
    if ! grep -q '^enabled$' /proc/sys/fs/binfmt_misc/qemu-aarch64 ||
       ! grep -q '^flags:.*F' /proc/sys/fs/binfmt_misc/qemu-aarch64; then
        printf '%s\n' -1 | as_root tee /proc/sys/fs/binfmt_misc/qemu-aarch64 >/dev/null
    fi
fi
if [[ ! -f /proc/sys/fs/binfmt_misc/qemu-aarch64 ]]; then
    printf ':qemu-aarch64:M::%s:%s:%s:OCF\n' \
        '\x7fELF\x02\x01\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x02\x00\xb7\x00' \
        '\xff\xff\xff\xff\xff\xff\xff\x00\xff\xff\xff\xff\xff\xff\xff\xff\xfe\xff\xff\xff' \
        "$QEMU" | as_root tee /proc/sys/fs/binfmt_misc/register >/dev/null
fi
grep -q '^flags:.*F' /proc/sys/fs/binfmt_misc/qemu-aarch64

MIRROR=$PRIMARY_MIRROR
SECURITY=$PRIMARY_SECURITY
reset_rootfs
if ! as_root debootstrap --arch=arm64 --variant=minbase \
    --components=main,contrib,non-free-firmware --include=ca-certificates \
    trixie "$ROOTFS" "$MIRROR"; then
    echo "CERNET bootstrap failed; retrying the fallback in a clean tree."
    MIRROR=$FALLBACK_MIRROR
    SECURITY=$FALLBACK_SECURITY
    reset_rootfs
    as_root debootstrap --arch=arm64 --variant=minbase \
        --components=main,contrib,non-free-firmware --include=ca-certificates \
        trixie "$ROOTFS" "$MIRROR"
fi
as_root mkdir -p "$ROOTFS/proc" "$ROOTFS/sys" "$ROOTFS/dev"
as_root mount -t proc proc "$ROOTFS/proc"
as_root mount --rbind /dev "$ROOTFS/dev"
as_root mount --make-rslave "$ROOTFS/dev"
as_root mount --bind /sys "$ROOTFS/sys"
as_root mount --make-slave "$ROOTFS/sys"
as_root mount -o remount,bind,ro "$ROOTFS/sys"

in_rootfs /bin/sh -eu <<'CHROOT'
printf '#!/bin/sh\nexit 101\n' > /usr/sbin/policy-rc.d
chmod 0755 /usr/sbin/policy-rc.d
mkdir -p /etc/ssh
touch /etc/ssh/sshd_not_to_be_run
cat > /etc/apt/apt.conf.d/90-sogou-build <<'APT'
APT::Install-Recommends "false";
APT::Install-Suggests "false";
Acquire::Retries "3";
APT
CHROOT
write_sources() {
    printf 'deb %s trixie main contrib non-free-firmware\ndeb %s trixie-updates main contrib non-free-firmware\ndeb %s trixie-security main contrib non-free-firmware\n' \
        "$MIRROR" "$MIRROR" "$SECURITY" |
        as_root tee "$ROOTFS/etc/apt/sources.list" >/dev/null
}
use_fallback() {
    MIRROR=$FALLBACK_MIRROR
    SECURITY=$FALLBACK_SECURITY
    write_sources
    in_rootfs apt-get -o APT::Update::Error-Mode=any update
}
write_sources
if ! in_rootfs apt-get -o APT::Update::Error-Mode=any update; then
    [[ $MIRROR != "$FALLBACK_MIRROR" ]] || exit 1
    echo "CERNET apt update failed; switching to deb.debian.org."
    use_fallback
fi
readonly PACKAGES=(
    systemd systemd-sysv udev dbus kmod ca-certificates locales tzdata sudo
    iproute2 iputils-ping openssh-server network-manager wpasupplicant bluez
    rfkill alsa-utils zram-tools usbutils i2c-tools evtest curl nano htop
    e2fsprogs parted wireless-regdb
    rauc rauc-service libubootenv-tool util-linux-extra systemd-timesyncd squashfs-tools erofs-utils sox
    python3 python3-dbus python3-gi gir1.2-glib-2.0 bluez-alsa-utils
    libasound2-plugin-bluez zlib1g adbd
)
if ! in_rootfs apt-get install -y --no-install-recommends "${PACKAGES[@]}"; then
    [[ $MIRROR != "$FALLBACK_MIRROR" ]] || exit 1
    echo "CERNET package download failed; retrying with deb.debian.org."
    use_fallback
    in_rootfs apt-get install -y --no-install-recommends "${PACKAGES[@]}"
fi
apply_overlay
for firmware in rtw88/rtw8723d_fw.bin rtl_bt/rtl8723d_fw.bin rtl_bt/rtl8723d_config.bin; do
    source=$FIRMWARE/$firmware
    destination=$ROOTFS/usr/lib/firmware/$firmware
    as_root mkdir -p "$(dirname "$destination")"
    if [[ -s $source ]]; then
        as_root install -m 0644 "$source" "$destination"
    elif [[ -s $source.zst ]]; then
        zstd -dc "$source.zst" | as_root tee "$destination" >/dev/null
    elif [[ -s $source.xz ]]; then
        xz -dc "$source.xz" | as_root tee "$destination" >/dev/null
    else
        printf 'Required firmware missing: %s\n' "$source" >&2
        exit 1
    fi
    as_root chmod 0644 "$destination"
done
# The generic firmware package's 10-byte config is not the E1 UART contract.
# This approved 51-byte board-only configuration is a checked-in input.
# UART entry 0x000c retains 0x04928002 (1.5 Mbps), with data[12] BIT(2)
# cleared: this board's H5 transport stalls fc20 with host RTS/CTS enabled.
source=$OVERLAY/usr/lib/firmware/rtlbt/rtl8723d_config
[[ $(stat -c %s "$source") == 51 ]] || {
    echo "Missing 51-byte repository RTL8723D UART config: $source" >&2; exit 1;
}
as_root install -D -m 0644 "$source" "$ROOTFS/usr/lib/firmware/rtlbt/rtl8723d_config"
install_bt_aliases

in_rootfs /bin/sh -eu <<'CHROOT'
ln -snf /usr/share/zoneinfo/Asia/Shanghai /etc/localtime
printf 'Asia/Shanghai\n' > /etc/timezone
printf 'en_US.UTF-8 UTF-8\n' > /etc/locale.gen
locale-gen
update-locale LANG=en_US.UTF-8
for group in sudo audio video input netdev bluetooth; do
    getent group "$group" >/dev/null || groupadd --system "$group"
done
useradd -m -s /bin/bash -G sudo,audio,video,input,netdev,bluetooth sogou
printf 'root:sogou\nsogou:sogou\n' | chpasswd
rm -f /etc/ssh/sshd_not_to_be_run /etc/ssh/ssh_host_*
systemctl disable ssh.service ssh.socket
systemctl enable sogou-ssh-policy.service NetworkManager.service bluetooth.service \
    zramswap.service serial-getty@ttyFIQ0.service systemd-timesyncd.service bluealsa.service
ln -snf /dev/null /etc/systemd/system/getty@tty1.service
mkdir -p /etc/systemd/system/multi-user.target.wants /var/log/journal
for service in sogou-grow-data sogou-usb-gadget sogou-m3-ui sogou-bt-presenter sogou-status-led rauc-mark-good; do
    ln -snf "../$service.service" "/etc/systemd/system/multi-user.target.wants/$service.service"
done
rm -f /usr/sbin/policy-rc.d /var/lib/dbus/machine-id
ln -s /etc/machine-id /var/lib/dbus/machine-id
: > /etc/machine-id
CHROOT

# boot.img is produced after modules_install: never copy a still-being-written
# module tree. Preserve its real release/vermagic rather than renaming modules.
deadline=$((SECONDS + 300))
while :; do
    release=
    if [[ -s $OUT/kernel.release && -s $OUT/boot.img ]]; then
        read -r release < "$OUT/kernel.release"
        if [[ $release =~ ^6\.12\.69(-sogou-e1)?$ &&
              -s $BUILD/modules/lib/modules/$release/modules.dep ]]; then
            break
        fi
    fi
    if (( SECONDS >= deadline )); then
        echo "Kernel inputs not ready after 5 minutes: kernel.release, boot.img, modules.dep." >&2
        exit 1
    fi
    echo "Waiting for the kernel module tree and boot.img (up to 5 minutes)."
    sleep 5
done
printf 'Using actual kernel release: %s\n' "$release"
as_root mkdir -p "$ROOTFS/usr/lib/modules"
as_root cp -a --no-preserve=ownership "$BUILD/modules/lib/modules/." "$ROOTFS/usr/lib/modules/"
# modules_install's build/source links refer to host-only source trees.
as_root find "$ROOTFS/usr/lib/modules" -maxdepth 2 -type l \
    \( -name build -o -name source \) -print -delete
in_rootfs depmod -a "$release"
for module in kernel/drivers/net/wireless/realtek/rtw88/rtw88_8723ds.ko \
              kernel/sound/soc/codecs/ac107/snd-soc-ac107.ko; do
    as_root test -s "$ROOTFS/usr/lib/modules/$release/$module"
done

in_rootfs /bin/sh -eu <<'CHROOT'
apt-get clean
find /var/cache/apt/archives /var/lib/apt/lists -mindepth 1 -maxdepth 1 -print -exec rm -rf -- {} +
find /tmp -mindepth 1 -maxdepth 1 -print -exec rm -rf -- {} +
CHROOT
unmount_rootfs
if [[ $NIX_QEMU == 1 ]]; then
    as_root rmdir "$ROOTFS/nix/store" "$ROOTFS/nix"
fi
}

if [[ $mode == build ]]; then
    build_tree
else
    # Repack only an already configured tree from a completed build. This keeps
    # overlay fixes from needlessly downloading/bootstraping Debian again.
    unmount_rootfs
    [[ ! -L $ROOTFS && $(readlink -m "$ROOTFS") == "$ROOTFS" ]] || exit 1
    read -r release < "$OUT/kernel.release"
    [[ $release =~ ^6\.12\.69(-sogou-e1)?$ ]] || exit 1
    as_root grep -qxF 'PRETTY_NAME="Debian GNU/Linux 13 (trixie)"' "$ROOTFS/usr/lib/os-release"
    as_root test -s "$ROOTFS/usr/lib/modules/$release/modules.dep"
    as_root test -x "$ROOTFS/opt/sogou/sogou-m3-ui"
    [[ ! -e $ROOTFS/nix ]] || { echo "Nix staging files remain." >&2; exit 1; }
    printf 'Reusing completed Debian staging tree: %s\n' "$ROOTFS"
    apply_overlay
    install_bt_aliases
    as_root rm -rf "$ROOTFS/usr/lib/modules/$release"
    as_root cp -a --no-preserve=ownership "$BUILD/modules/lib/modules/." "$ROOTFS/usr/lib/modules/"
    as_root find "$ROOTFS/usr/lib/modules" -maxdepth 2 -type l \
        \( -name build -o -name source \) -print -delete
    as_root ln -snf /dev/null "$ROOTFS/etc/systemd/system/getty@tty1.service"
    as_root mkdir -p "$ROOTFS/etc/systemd/system/multi-user.target.wants" \
        "$ROOTFS/etc/systemd/system/sockets.target.wants" \
        "$ROOTFS/etc/systemd/system/network-online.target.wants" \
        "$ROOTFS/var/log/journal"
    as_root depmod -b "$ROOTFS/usr" "$release" || true
fi

configure_profile
used=$(as_root du -s --block-size=1 "$ROOTFS" | cut -f1)
readonly MIB=1048576
size_mib=$(( (used + 264 * MIB + 16 * MIB - 1) / (16 * MIB) * 16 ))
[[ $profile == release ]] || (( size_mib <= 1228 )) || {
    printf 'Rootfs needs %s MiB, exceeding the 1.2 GiB raw-image limit.\n' "$size_mib" >&2
    exit 1
}
[[ ! -L $IMAGE && $(readlink -m "$IMAGE") == "$IMAGE" ]] || {
    printf 'Refusing a symlinked image output: %s\n' "$IMAGE" >&2
    exit 1
}
printf 'Packing %s: %s MiB raw; staging uses %s bytes.\n' "$IMAGE" "$size_mib" "$used"
if [[ -e $IMAGE ]]; then
    stat -c 'Replacing %n (%s bytes)' "$IMAGE"
fi
if [[ $profile == release ]]; then
    # Keep image ownership with the builder so OTA staging can hard-link it.
    truncate -s 0 "$IMAGE"
    as_root mkfs.erofs -zlz4hc,9 -E fragments,ztailpacking "$IMAGE" "$ROOTFS"
    as_root fsck.erofs "$IMAGE"
    (( $(stat -c %s "$IMAGE") <= 1228 * MIB )) || {
        echo "Compressed EROFS exceeds the 1.2 GiB raw-image limit." >&2; exit 1;
    }
    printf 'ROOTFS_PROFILE=release\nROOTFS_FILESYSTEM=erofs\nFSCK_EROFS_EXIT_STATUS=0\nKERNEL_RELEASE=%s\nROOTFS_VERIFICATION=PASS\n' \
        "$release" | tee "$OUT/rootfs-verification.log"
else
    truncate -s "$((size_mib * MIB))" "$IMAGE"
    as_root mke2fs -F -t ext4 -b 4096 -L ROOTFS_A -m 0 -N 65536 \
    -E lazy_itable_init=0,lazy_journal_init=0 -d "$ROOTFS" "$IMAGE"

{
    echo '=== e2fsck -fn ==='
    as_root e2fsck -fn "$IMAGE"
    echo 'E2FSCK_EXIT_STATUS=0'
    echo '=== ext4 image contents ==='
    files=(
        /opt/sogou/sogou-m3-ui /opt/sogou/bin/sogou-audio-dsp
        /opt/sogou/sogou-minimal /usr/local/sbin/sogou-mode-switch /opt/sogou/rauc-boot.env
        /usr/local/sbin/sogou-led-haptic
        /opt/sogou/lib/librnnoise.so.0 /opt/sogou/lib/libsogou_m3.so /opt/sogou/boot_anim.sba
        /usr/lib/firmware/rtw88/rtw8723d_fw.bin
        "/usr/lib/modules/$release/modules.dep"
        "/usr/lib/modules/$release/kernel/drivers/net/wireless/realtek/rtw88/rtw88_8723ds.ko"
        "/usr/lib/modules/$release/kernel/sound/soc/codecs/ac107/snd-soc-ac107.ko"
    )
    for file in "${files[@]}"; do
        result=$(as_root debugfs -R "stat $file" "$IMAGE" 2>&1)
        printf '%s\n%s\n' "$file" "$result"
        [[ $result == *'Type: regular'* ]] || exit 1
    done
    for service in sogou-grow-data sogou-usb-gadget sogou-m3-ui sogou-bt-presenter rauc-mark-good; do
        path=/etc/systemd/system/multi-user.target.wants/$service.service
        result=$(as_root debugfs -R "stat $path" "$IMAGE" 2>&1)
        printf '%s\n%s\n' "$path" "$result"
        [[ $result == *"Fast link dest: \"../$service.service\""* ]] || exit 1
    done
    # Debian usr-merge exposes the verified /usr/lib paths through /lib.
    as_root debugfs -R 'stat /lib' "$IMAGE"
    as_root debugfs -R 'stat /etc/os-release' "$IMAGE"
    result=$(as_root debugfs -R 'stat /etc/systemd/system/adbd.service' "$IMAGE" 2>&1)
    printf '%s\n' "$result"
    [[ $result == *'Fast link dest: "/dev/null"'* ]] || exit 1
    as_root debugfs -R 'cat /usr/lib/os-release' "$IMAGE" 2>/dev/null
    os_release=$(as_root debugfs -R 'cat /usr/lib/os-release' "$IMAGE" 2>/dev/null)
    [[ $os_release == *'PRETTY_NAME="Debian GNU/Linux 13 (trixie)"'* ]] || exit 1
    stat -c 'IMAGE=%n SIZE_BYTES=%s' "$IMAGE"
    as_root dumpe2fs -h "$IMAGE" 2>/dev/null |
        grep -E 'Filesystem volume name:|Filesystem state:|Block count:|Free blocks:|Block size:'
    free_blocks=$(as_root dumpe2fs -h "$IMAGE" 2>/dev/null | awk '/^Free blocks:/ {print $3}')
    (( free_blocks * 4096 >= 200 * MIB )) || {
        echo "Less than 200 MiB free headroom remains." >&2
        exit 1
    }
    printf 'FREE_BYTES=%s\n' "$((free_blocks * 4096))"
    echo "KERNEL_RELEASE=$release"
    echo 'ROOTFS_VERIFICATION=PASS'
} | tee "$OUT/rootfs-verification.log"
fi
python3 "$PROJECT/scripts/prepare-ab-payloads.py" --profile "$profile" \
    --build-prop "$ROOTFS/etc/sogou/build.prop" --print-build-id > "$OUT/build-id"
printf '%s\n' "$profile" > "$OUT/rootfs.profile"
printf 'Rootfs ready: %s\n' "$IMAGE"
