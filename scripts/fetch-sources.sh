#!/usr/bin/env bash
# Fetch only the immutable BSP trees; Meson wraps own Tier-1 dependencies.
set -euo pipefail
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK_DIR="${SOGOU_WORK_DIR:-${BUILD:-$REPO_ROOT/.work}}"
[[ $# == 0 ]] || { echo "Usage: $0" >&2; exit 2; }
source "$REPO_ROOT/sources.lock"
mkdir -p "$WORK_DIR"
fetch_locked() {
    local repo=$1 revision=$2 name=$3 target="$WORK_DIR/$3"
    [[ $revision =~ ^[0-9a-f]{40}$ ]] || { echo "Invalid locked revision: $name" >&2; exit 1; }
    if [[ -e $target ]]; then
        [[ -d $target/.git && ! -L $target ]] || { echo "Not a source checkout: $target" >&2; exit 1; }
        [[ $(git -C "$target" remote get-url origin) == "$repo" ]] || {
            echo "Source origin differs from sources.lock: $target" >&2; exit 1;
        }
        if [[ $(git -C "$target" rev-parse HEAD) == "$revision" ]]; then
            printf 'PINNED %s %s\n' "$name" "$revision"
            return
        fi
        [[ -z $(git -C "$target" status --porcelain) ]] || {
            echo "Refusing to replace modified source at another revision: $target" >&2; exit 1;
        }
    else
        git init "$target"
        git -C "$target" remote add origin "$repo"
    fi
    git -C "$target" fetch --depth=1 origin "$revision"
    git -C "$target" checkout --detach "$revision"
    [[ $(git -C "$target" rev-parse HEAD) == "$revision" ]]
    printf 'PINNED %s %s\n' "$name" "$revision"
}
fetch_locked "$KERNEL_REPO" "$KERNEL_REV" kernel-6.12
fetch_locked "$UBOOT_REPO" "$UBOOT_REV" u-boot-rk
printf 'SOURCES_VERIFICATION=PASS\n'
