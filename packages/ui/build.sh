#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"

export LVGL_DIR="${LVGL_DIR:-/tmp/opencode/sogou-e1-build/lvgl}"
export UI_OUT="${UI_OUT:-/tmp/opencode/sogou-e1-build/out}"
export PREVIEW_DIR="${PREVIEW_DIR:-/tmp/opencode/sogou-e1-build/ui-previews-v5}"
export UI_JOBS="${UI_JOBS:-4}"

verify_aarch64_elf() {
  local target="$1"
  local is_exe="${2:-0}"

  patchelf --set-rpath /opt/sogou/lib "$target"
  local rpath
  rpath="$(patchelf --print-rpath "$target")"
  if [ "$rpath" != "/opt/sogou/lib" ]; then
    echo "ERROR: $target unexpected RPATH/RUNPATH: '$rpath'" >&2
    exit 1
  fi
  if echo "$rpath" | grep -q "/nix/store"; then
    echo "ERROR: $target contains /nix/store RPATH!" >&2
    exit 1
  fi

  local fdesc
  fdesc="$(file "$target")"
  echo "$fdesc"
  echo "$fdesc" | grep -q "ARM aarch64" || { echo "ERROR: $target is not aarch64" >&2; exit 1; }

  if [ "$is_exe" = "1" ]; then
    local interp
    interp="$(aarch64-unknown-linux-gnu-readelf -l "$target" | grep "Requesting program interpreter")"
    echo "  $interp"
    echo "$interp" | grep -q "/lib/ld-linux-aarch64.so.1" || { echo "ERROR: bad interpreter on $target" >&2; exit 1; }
  fi

  aarch64-unknown-linux-gnu-readelf -d "$target" | grep -E "NEEDED|RPATH|RUNPATH" || true

  local max_glibc
  max_glibc="$(aarch64-unknown-linux-gnu-readelf -V "$target" \
    | grep -oE 'GLIBC_[0-9]+\.[0-9]+' | sort -uV | tail -n 1 || true)"
  echo "  max GLIBC: ${max_glibc:-none}"
  if [ -n "$max_glibc" ]; then
    local ver="${max_glibc#GLIBC_}"
    local maj="${ver%%.*}"
    local min="${ver#*.}"
    if [ "$maj" -gt 2 ] || { [ "$maj" -eq 2 ] && [ "$min" -gt 38 ]; }; then
      echo "ERROR: $target requires $max_glibc (> GLIBC_2.38)!" >&2
      exit 1
    fi
  fi
}

export -f verify_aarch64_elf

build_cross_all() {
  echo "=== Building aarch64 modular Wear OS 6 M3 Expressive UI ==="
  nix-shell -p pkgsCross.aarch64-multiplatform.stdenv.cc \
               pkgsCross.aarch64-multiplatform.zlib \
               gnumake patchelf file --run '
    set -euo pipefail
    ZLIB_INC="$(printf "%s" "$NIX_CFLAGS_COMPILE" | tr " " "\n" | grep -A1 -- "-isystem" | grep zlib | head -n 1 || true)"
    ZLIB_LIB="$(printf "%s" "$NIX_LDFLAGS" | tr " " "\n" | grep -E "^-L.*zlib" | head -n 1 || true)"
    export NIX_DONT_SET_RPATH=1 NIX_LDFLAGS= NIX_LDFLAGS_FOR_TARGET=

    make -j"$UI_JOBS" \
      CC=aarch64-unknown-linux-gnu-gcc \
      BUILD_DIR=build/aarch64 \
      OUT_ROOT="$UI_OUT" \
      SHELL_BIN="$UI_OUT/sogou-m3-ui" \
      LIBM3_SO="$UI_OUT/lib/libsogou_m3.so" \
      APPS_OUT="$UI_OUT/apps" \
      RPATH_DIR=/opt/sogou/lib \
      EXTRA_CPPFLAGS="${ZLIB_INC:+-I$ZLIB_INC}" \
      EXTRA_LDFLAGS="${ZLIB_LIB} -Wl,--dynamic-linker=/lib/ld-linux-aarch64.so.1" \
      all

    echo "=== Verifying aarch64 ELF ABI / RUNPATH / GLIBC <= 2.38 ==="
    verify_aarch64_elf "$UI_OUT/lib/libsogou_m3.so" 0
    verify_aarch64_elf "$UI_OUT/sogou-m3-ui" 1
    verify_aarch64_elf "$UI_OUT/sogou-led-haptic" 1
    for a in recorder library bt-mic settings presenter; do
      verify_aarch64_elf "$UI_OUT/apps/$a/app.so" 0
    done
  '
}

build_single_app() {
  local app_id="$1"
  if [ ! -d "apps/$app_id" ]; then
    echo "ERROR: unknown app '$app_id' (expected dir packages/ui/apps/$app_id)" >&2
    exit 2
  fi
  echo "=== Independent Single-App Rebuild: $app_id ==="
  nix-shell -p pkgsCross.aarch64-multiplatform.stdenv.cc gnumake patchelf file --run "
    set -euo pipefail
    export NIX_DONT_SET_RPATH=1 NIX_LDFLAGS= NIX_LDFLAGS_FOR_TARGET=
    make -j\"\$UI_JOBS\" \
      CC=aarch64-unknown-linux-gnu-gcc \
      BUILD_DIR=build/aarch64 \
      OUT_ROOT=\"\$UI_OUT\" \
      LIBM3_SO=\"\$UI_OUT/lib/libsogou_m3.so\" \
      APPS_OUT=\"\$UI_OUT/apps\" \
      RPATH_DIR=/opt/sogou/lib \
      APP=\"$app_id\" app
    verify_aarch64_elf \"\$UI_OUT/apps/$app_id/app.so\" 0
  "
  if [ -f "$UI_OUT/host/lib/libsogou_m3.so" ]; then
    nix-shell -p stdenv.cc gnumake --run "
      set -euo pipefail
      make -j\"\$UI_JOBS\" \
        CC=cc \
        BUILD_DIR=build/host \
        OUT_ROOT=\"\$UI_OUT/host\" \
        LIBM3_SO=\"\$UI_OUT/host/lib/libsogou_m3.so\" \
        APPS_OUT=\"\$UI_OUT/host/apps\" \
        RPATH_DIR=\"\$UI_OUT/host/lib\" \
        APP=\"$app_id\" app
    "
  fi
}

build_host_and_previews() {
  echo "=== Building host preview shell + plugins ==="
  nix-shell -p stdenv.cc zlib gnumake --run '
    set -euo pipefail
    make -j"$UI_JOBS" \
      CC=cc \
      BUILD_DIR=build/host \
      OUT_ROOT="$UI_OUT/host" \
      SHELL_BIN="$UI_OUT/host/sogou-m3-ui-host" \
      LIBM3_SO="$UI_OUT/host/lib/libsogou_m3.so" \
      APPS_OUT="$UI_OUT/host/apps" \
      RPATH_DIR="$UI_OUT/host/lib" \
      all
  '

  mkdir -p "$PREVIEW_DIR"
  rm -f "$PREVIEW_DIR"/*.ppm "$PREVIEW_DIR"/*.png
  echo "=== Rendering 320x320 Wear OS 6 M3 Expressive v5 previews into $PREVIEW_DIR ==="
  LD_LIBRARY_PATH="$UI_OUT/host/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
    "$UI_OUT/host/sogou-m3-ui-host" \
    --smoke-test \
    --apps-dir "$UI_OUT/host/apps" \
    --preview-dir "$PREVIEW_DIR"

  python3 - "$PREVIEW_DIR" <<'PY'
import glob, os, struct, sys, zlib

def ppm_to_png(ppm_path, png_path):
    with open(ppm_path, "rb") as f:
        magic = f.readline().strip()
        assert magic == b"P6", f"Unexpected PPM header: {magic}"
        line = f.readline()
        while line.startswith(b"#"):
            line = f.readline()
        w, h = map(int, line.split())
        maxv = int(f.readline().strip())
        assert maxv == 255
        raw = f.read(w * h * 3)
        assert len(raw) == w * h * 3

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    rows = b"".join(b"\x00" + raw[y * w * 3 : (y + 1) * w * 3] for y in range(h))
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b"")
    with open(png_path, "wb") as f:
        f.write(png)

pdir = sys.argv[1]
for ppm in sorted(glob.glob(os.path.join(pdir, "*.ppm"))):
    png = os.path.splitext(ppm)[0] + ".png"
    ppm_to_png(ppm, png)
    os.remove(ppm)
    print(f"Converted PNG: {png} ({os.path.getsize(png)} bytes)")
PY
}

build_host_stress() {
  echo "=== Building ASan + UBSan host shell, shared library and all plugins ==="
  nix-shell -p stdenv.cc zlib gnumake --run '
    set -euo pipefail
    make -j"$UI_JOBS" CC=cc BUILD_DIR=build/host-stress \
      OUT_ROOT="$UI_OUT/host-stress" \
      SHELL_BIN="$UI_OUT/host-stress/sogou-m3-ui-host" \
      LIBM3_SO="$UI_OUT/host-stress/lib/libsogou_m3.so" \
      APPS_OUT="$UI_OUT/host-stress/apps" RPATH_DIR="$UI_OUT/host-stress/lib" \
      EXTRA_CFLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -g" \
      EXTRA_LDFLAGS="-fsanitize=address,undefined" all
  '
  ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
    "$UI_OUT/host-stress/sogou-m3-ui-host" --stress-test \
    --apps-dir "$UI_OUT/host-stress/apps"
}

case "${1:-all}" in
  --app)
    if [ $# -lt 2 ]; then
      echo "Usage: $0 --app <recorder|library|bt-mic|settings|presenter>" >&2
      exit 2
    fi
    build_single_app "$2"
    ;;
  cross)
    build_cross_all
    ;;
  host)
    build_host_and_previews
    ;;
  stress)
    build_host_stress
    ;;
  fonts)
    nix-shell -p 'python3.withPackages (ps: [ ps.pillow ps.fonttools ps.brotli ])' --run 'python3 gen_cjk_fonts.py'
    ;;
  all)
    build_cross_all
    build_host_and_previews
    ;;
  *)
    printf 'Usage: %s [all|cross|host|stress|fonts|--app <id>]\n' "$0" >&2
    exit 2
    ;;
esac
