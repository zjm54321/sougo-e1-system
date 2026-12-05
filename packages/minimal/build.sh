#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"

if [[ ${1:-} != --inside-nix && ${SOGOU_USE_SYSTEM_TOOLS:-0} != 1 ]] && command -v nix-shell >/dev/null; then
    # nix-shell exports CC=cc for its build host; retain the caller's cross
    # compiler choice before entering it instead of accidentally compiling x86.
    export SOGOU_MINIMAL_CC=${CC:-aarch64-unknown-linux-gnu-gcc}
    export SOGOU_MINIMAL_PREFIX=${CROSS_COMPILE:-aarch64-unknown-linux-gnu-}
    printf -v command 'exec bash %q --inside-nix' "$PWD/build.sh"
    exec nix-shell -p pkgsCross.aarch64-multiplatform.stdenv.cc patchelf --run "$command"
fi

out=${BUILD:-/tmp/opencode/sogou-e1-build}/out
mkdir -p -- "$out"
candidate=$(mktemp -- "$out/.sogou-minimal.XXXXXXXX")
trap 'rm -f -- "$candidate"' EXIT
export NIX_DONT_SET_RPATH=1 NIX_LDFLAGS= NIX_LDFLAGS_FOR_TARGET= LC_ALL=C
if [[ ${SOGOU_USE_SYSTEM_TOOLS:-0} == 1 ]] || ! command -v nix-shell >/dev/null; then
    cc=${CC:-aarch64-linux-gnu-gcc}
    prefix=${CROSS_COMPILE:-aarch64-linux-gnu-}
else
    cc=${SOGOU_MINIMAL_CC:-aarch64-unknown-linux-gnu-gcc}
    prefix=${SOGOU_MINIMAL_PREFIX:-aarch64-unknown-linux-gnu-}
fi
readelf=${prefix}readelf
"$cc" -std=c11 -march=armv8-a+crc+crypto -mtune=cortex-a35 -O3 -flto -fno-math-errno -Wall -Wextra -Werror -fPIE -pie \
    -Wl,-z,relro,-z,now,--dynamic-linker=/lib/ld-linux-aarch64.so.1 \
    sogou_minimal.c -o "$candidate"
patchelf --remove-rpath "$candidate"
"${prefix}strip" --strip-unneeded "$candidate"

"$readelf" -h "$candidate" | grep -E 'Machine: +AArch64$'
"$readelf" -l "$candidate" | grep -F '[Requesting program interpreter: /lib/ld-linux-aarch64.so.1]'
dynamic=$("$readelf" -d "$candidate")
[[ $dynamic != *'(RPATH)'* && $dynamic != *'(RUNPATH)'* ]]
needed=$(sed -n '/(NEEDED)/s/.*\[\(.*\)\].*/\1/p' <<< "$dynamic")
[[ $needed == libc.so.6 ]]
maximum=$("$readelf" --version-info "$candidate" |
    sed -n 's/.*Name: \(GLIBC_[0-9.]*\).*/\1/p' | sort -V | tail -1)
[[ -n $maximum && $(printf '%s\n' "$maximum" GLIBC_2.38 | sort -V | tail -1) == GLIBC_2.38 ]] ||
    { echo "Unsupported libc ABI: $maximum" >&2; exit 1; }
chmod 0755 "$candidate"
mv -f -- "$candidate" "$out/sogou-minimal"
printf 'PASS NEEDED=%s RPATH/RUNPATH=none maximum=%s\n' "$needed" "$maximum"
printf 'Built: %s\n' "$out/sogou-minimal"
