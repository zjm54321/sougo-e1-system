# Sogou E1 legacy U-Boot

Build Rockchip `next-dev` (`rk3308_defconfig`, AArch64) for the existing
stock eMMC Boot1 and trust firmware. No device is flashed by these scripts.

```sh
nix develop --command just uboot debug
```

Native `bsp/uboot/meson.build` invokes `bsp/uboot/build.py` in the supplied Nix
cross-build environment, copies the source tree if needed, applies `patches/*.patch`
idempotently, builds `u-boot.bin`, and
packs and verifies `/tmp/opencode/sogou-e1-build/out/uboot.img`.

Default source: `/tmp/opencode/sogou-e1-build/u-boot-rk` (branch `next-dev`, tested
revision `1c535d65b8509f388d09e49fb6961f49fda35a1d`). Work tree:
`/tmp/opencode/sogou-e1-build/u-boot-work`. The source tree is not modified.
`UBOOT_SOURCE_DIR`, `UBOOT_WORK_DIR`, `UBOOT_OUT_DIR`, `UBOOT_STOCK_IMAGE`,
`CROSS_COMPILE`, and `JOBS` can override defaults.

The tested Nix shell provides GCC 16.2.0. The script selects GNU C11 and
retains, but does not promote to errors, the vendor tree's existing
`maybe-uninitialized`, `enum-int-mismatch`, and `unused-but-set-variable`
diagnostics. These compatibility flags do not modify unrelated vendor code.

## Changes

- `rk_board_init`: select GPIO muxing and drive GPIO0_C0 (active-high vibrator)
  and GPIO0_A7 (active-high red record-key LED) low before GPIO0_A4 setup.
- `do_rkusb`: reassert GPIO0_C0 low, light GPIO0_A7 before USB setup, and clear
  both on `cleanup_rkusb`, including abort and initialization-failure paths.
- `rkusb_read_sector`: use `blk_dread` without the 32 MiB limit / `0xCC` filler.
- Build the existing `tools/rockchip/loaderimage.c` as a native host tool.
- Declare the previously missing `USB_FUNCTION_ROCKUSB` Kconfig option,
  default it on with `CMD_ROCKUSB`, and use it for the existing RockUSB
  function inclusions in `f_mass_storage.c`.
- Preserve base defconfig behavior, including kernel DTB, Android/Rockchip
  boot commands, ADC key, RK816 fuel gauge, USB PID `0x330d`, and explicitly
  enable the RockUSB command and USB function.

## Stock Boot1 container

Packing command, executed in the work tree:

```sh
tools/loaderimage --pack --uboot u-boot.bin \
  /tmp/opencode/sogou-e1-build/out/uboot.img 0x00600000 --size 1024 2
```

The `--size 1024 2` override is required: this branch's host tool otherwise
defaults to **four** 1 MiB copies, regardless of `CONFIG_UBOOT_NUM=2`.
Each of the two identical 1 MiB slots contains a 2048-byte `LOADER  ` header,
4-byte-aligned U-Boot payload, then zero padding. Load address is `0x00600000`.
The unversioned header contains Rockchip CRC-32 and
`SHA256(payload + load_addr_le32 + size_le32 + hash_len_le32)`.
`verify-uboot.py` independently checks both images and both redundant copies,
including the stock backup:

`<stock_backup>/raw/part_00_uboot_lba0x2000_cnt0x1000.img`.

The build writes `uboot-verification.txt`, `uboot-disassembly.txt`, and
`uboot.img.sha256` beside the image. The ELF with symbols is
`/tmp/opencode/sogou-e1-build/u-boot-work/u-boot`.
No SPL, DDR loader, trust image, kernel, or LVGL tree is changed or built.
