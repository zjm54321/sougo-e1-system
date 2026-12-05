#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
export LVGL_DIR="${LVGL_DIR:-/tmp/opencode/sogou-e1-build/lvgl}"
export UI_OUT="${UI_OUT:-/tmp/opencode/sogou-e1-build/out}"
export UI_JOBS="${UI_JOBS:-4}"
case "${1:-cross}" in
  cross)
    # Some cross-wrapper versions inject RUNPATH despite environment overrides.
    # Strip it after linking and explicitly select Debian's standard ELF loader.
    nix-shell -p pkgsCross.aarch64-multiplatform.stdenv.cc gnumake pkg-config patchelf --run '
      export NIX_DONT_SET_RPATH=1 NIX_LDFLAGS= NIX_LDFLAGS_FOR_TARGET=
      make -j"$UI_JOBS" CC=aarch64-unknown-linux-gnu-gcc BUILD_DIR=build/aarch64 \
        OUT="$UI_OUT/sogou-m3-ui" LDFLAGS="-Wl,--gc-sections -Wl,--build-id=sha1 -Wl,--dynamic-linker=/lib/ld-linux-aarch64.so.1"
      patchelf --remove-rpath "$UI_OUT/sogou-m3-ui"
      test -z "$(patchelf --print-rpath "$UI_OUT/sogou-m3-ui")"
      file "$UI_OUT/sogou-m3-ui"
      aarch64-unknown-linux-gnu-readelf -d "$UI_OUT/sogou-m3-ui"
      aarch64-unknown-linux-gnu-readelf -l "$UI_OUT/sogou-m3-ui" | grep interpreter
    '
    ;;
  host)
    nix-shell -p stdenv.cc gnumake --run '
      make -j"$UI_JOBS" CC=cc BUILD_DIR=build/host OUT="$UI_OUT/sogou-m3-ui-host"
      "$UI_OUT/sogou-m3-ui-host" --smoke-test --preview "$UI_OUT/m3_preview.ppm"
    '
    ;;
  *) printf 'Usage: %s [cross|host]\n' "$0" >&2; exit 2 ;;
esac
