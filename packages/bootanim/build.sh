#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
export BOOTANIM_OUT="${BOOTANIM_OUT:-/tmp/opencode/sogou-e1-build/out/sogou-bootanim}"
mkdir -p -- "$(dirname -- "$BOOTANIM_OUT")"

if [[ ${SOGOU_USE_SYSTEM_TOOLS:-0} == 1 ]] || ! command -v nix-shell >/dev/null; then
    cc=${CC:-aarch64-linux-gnu-gcc}
    "$cc" -std=c11 -march=armv8-a+crc+crypto -mtune=cortex-a35 -O3 -flto -fno-math-errno -Wall -Wextra -Werror \
        -Wl,--dynamic-linker=/lib/ld-linux-aarch64.so.1 -s \
        sogou_bootanim.c -lz -o "$BOOTANIM_OUT"
    patchelf --remove-rpath "$BOOTANIM_OUT"
    printf 'Built: %s\n' "$BOOTANIM_OUT"
    exit 0
fi
nix-shell -p pkgsCross.aarch64-multiplatform.stdenv.cc \
             pkgsCross.aarch64-multiplatform.zlib patchelf file --run '
  set -euo pipefail
  export NIX_DONT_SET_RPATH=1
  aarch64-unknown-linux-gnu-gcc -std=c11 -march=armv8-a+crc+crypto -mtune=cortex-a35 -O3 -flto -fno-math-errno -Wall -Wextra -Werror \
    -Wl,--dynamic-linker=/lib/ld-linux-aarch64.so.1 -s \
    sogou_bootanim.c -lz -o "$BOOTANIM_OUT"
  patchelf --remove-rpath "$BOOTANIM_OUT"
  description=$(file "$BOOTANIM_OUT")
  printf "%s\n" "$description"
  [[ $description == *"ARM aarch64"* ]]
  interp=$(patchelf --print-interpreter "$BOOTANIM_OUT")
  rpath=$(patchelf --print-rpath "$BOOTANIM_OUT")
  printf "interpreter=%s\nrpath=<%s>\n" "$interp" "$rpath"
  [[ $interp == /lib/ld-linux-aarch64.so.1 && -z $rpath ]]
  aarch64-unknown-linux-gnu-readelf -d "$BOOTANIM_OUT" | grep NEEDED
  max_glibc=$(aarch64-unknown-linux-gnu-readelf -V "$BOOTANIM_OUT" |
    grep -oE "GLIBC_[0-9]+\.[0-9]+(\.[0-9]+)?" | sort -Vu | tail -n 1)
  printf "max GLIBC=%s\n" "$max_glibc"
  [[ $(printf "%s\n" "$max_glibc" GLIBC_2.38 | sort -V | tail -n 1) == GLIBC_2.38 ]]
'
