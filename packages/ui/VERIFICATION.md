# Delivery verification · 2026-12-03

Current working directory: `/home/ming/sogou-e1-debian13/packages/ui`.
The results below record the legacy standalone UI delivered on 2026-12-03;
the current entrypoint is `build.sh` (the unused legacy wrapper was removed).

## Cross build — exit 0

```sh
bash build.sh cross
```

The script runs:

```sh
nix-shell -p pkgsCross.aarch64-multiplatform.stdenv.cc gnumake pkg-config patchelf
# In that shell, with NIX_DONT_SET_RPATH=1 and cleared NIX_LDFLAGS:
make -j4 CC=aarch64-unknown-linux-gnu-gcc BUILD_DIR=build/aarch64 \
  OUT=/tmp/opencode/sogou-e1-build/out/sogou-m3-ui \
  LDFLAGS='-Wl,--gc-sections -Wl,--build-id=sha1 -Wl,--dynamic-linker=/lib/ld-linux-aarch64.so.1'
patchelf --remove-rpath /tmp/opencode/sogou-e1-build/out/sogou-m3-ui
file /tmp/opencode/sogou-e1-build/out/sogou-m3-ui
aarch64-unknown-linux-gnu-readelf -d /tmp/opencode/sogou-e1-build/out/sogou-m3-ui
aarch64-unknown-linux-gnu-readelf -l /tmp/opencode/sogou-e1-build/out/sogou-m3-ui
aarch64-unknown-linux-gnu-readelf --version-info /tmp/opencode/sogou-e1-build/out/sogou-m3-ui
```

Compiler: `aarch64-unknown-linux-gnu-gcc (GCC) 16.2.0`.

Verified output:

```text
ELF 64-bit LSB pie executable, ARM aarch64, version 1 (SYSV), dynamically linked
interpreter /lib/ld-linux-aarch64.so.1
BuildID[sha1]=d3b4007faa777f945d856ec00b8bb2ca1bb230b8
NEEDED: libm.so.6
NEEDED: libpthread.so.0
NEEDED: libc.so.6
```

No RPATH or RUNPATH remains. Required GLIBC symbol versions are 2.17, 2.27,
2.34 and 2.38; maximum **GLIBC_2.38**, compatible with Debian 13's glibc 2.41.
The initial wrapper-injected Nix RUNPATH was caught by ELF inspection and is
now removed explicitly by the reproducible build script.

Full final cross log: `/tmp/opencode/sogou-e1-build/ui-cross.log`.

## Host build and real LVGL render — exit 0

```sh
bash build.sh host
# Script uses nix-shell -p stdenv.cc gnumake, then:
make -j4 CC=cc BUILD_DIR=build/host \
  OUT=/tmp/opencode/sogou-e1-build/out/sogou-m3-ui-host
/tmp/opencode/sogou-e1-build/out/sogou-m3-ui-host --smoke-test \
  --preview /tmp/opencode/sogou-e1-build/out/m3_preview.ppm
```

```text
Smoke test passed: four pages built and rendered, both M3 palettes, no hardware writes.
```

Software-rendered 320×320 previews, all under
`/tmp/opencode/sogou-e1-build/out/`:

- `m3_preview.ppm` / `m3_preview.png`: default dark Home.
- `m3_preview_home.ppm` / `m3_preview_home.png`.
- `m3_preview_hardware.ppm` / `m3_preview_hardware.png`.
- `m3_preview_system.ppm` / `m3_preview_system.png`.
- `m3_preview_power.ppm` / `m3_preview_power.png`.
- `m3_preview_light.ppm` / `m3_preview_light.png`: dynamically switched light Home.

PNG conversion — exit 0:

```sh
nix-shell -p imagemagick --run 'for image in /tmp/opencode/sogou-e1-build/out/m3_preview*.ppm; do magick "$image" "${image%.ppm}.png"; done'
```

All four page previews and both Home palettes were visually inspected. The
final application source compile produced no warnings. A full first build
exposed one pre-existing LVGL buttonmatrix unused-variable warning; its
read-only source was left untouched.

Full final host log: `/tmp/opencode/sogou-e1-build/ui-host.log`.

Device-side framebuffer, touch, keys, sysfs, ALSA, networking and reboot actions
were not exercised on physical hardware in this session. The host smoke test
uses explicit fixture telemetry and disables all hardware and power actions.
