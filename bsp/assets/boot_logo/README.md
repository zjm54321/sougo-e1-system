# Boot assets

`logo.bmp`, `logo_kernel.bmp` and `logo_loader.bmp` are the approved 320×320,
uncompressed 24-bit BMPs. `bsp/kernel/drivers/pack_boot.py` prefers each custom file and
falls back to its stock resource if absent; a missing stock Loader logo is
optional. U-Boot's Loader display is best-effort and never gates Rockusb.

All ten repository BMPs are **true-RGB source images**. The packer swaps their
red/blue channels exactly once when building RSCE: RK3308 VOP Lite ignores the
24-bit BMP `rb_swap` setting with the panel's RGB MADCTL (`0x36=0x40`).
Linux XRGB8888 and SBA RGB565 keep their normal channel order.
`logo.bmp` is expanded from SBA frame 0; `logo_loader.bmp` is the exact
`logo_loader_320.png`, not a redraw. Restore those two sources with:

```sh
nix-shell -p python3Packages.pillow --run 'python3 bsp/assets/boot_logo/restore_approved_logos.py'
```

## `boot_anim.sba` (SBA1)

All integers are little-endian. The 16-byte header is:

| Offset | Type | Value |
| --- | --- | --- |
| 0 | 4 bytes | `SBA1` |
| 4 | uint16 | width = 320 |
| 6 | uint16 | height = 320 |
| 8 | uint32 | fps = 50 |
| 12 | uint32 | frame count = 118 |

Each frame follows as `uint32 compressed_length` then that many bytes of one
independent **zlib-wrapped DEFLATE** stream. `uncompress()` yields exactly
204800 bytes: top-to-bottom rows, left-to-right pixels, little-endian RGB565
(R bits 15–11, G bits 10–5, B bits 4–0), no row padding. Conversion truncates
the lowest RGB channel bits from Chrome's sRGB raster. No palette or alpha.

Present frame `i` for 20 ms. The exact approved renderer is sampled at
`t = 0.34 + i * 0.02`, `i = 0..117` (last sample 2.68 s, total playback 2.36 s).
Chrome rasterizes the unchanged SVG at device scale 1; geometry, colors,
clipping and timing are unchanged. RGB565 quantization is the only color loss.
For RGB565 `/dev/fb0`, copy rows respecting the framebuffer line length and
offset. LVGL can use the same pixel buffer with matching RGB565 byte order.
A player needs only one 204800-byte decoded frame plus the compressed frame.

Regenerate and validate without Python dependencies:

```sh
python3 /home/ming/sogou-e1-debian13/bsp/assets/boot_logo/export_boot_anim.py \
  --source /tmp/opencode/render_boot_exact.html \
  --output /home/ming/sogou-e1-debian13/bsp/assets/boot_logo/boot_anim.sba
```

The exporter uses one headless `google-chrome` process, decodes all 118 frames,
checks exact end-of-file and verifies round trips for frames 0 and 50.
Temporary HTML and the Chrome profile stay under the permitted U-Boot work
directory and are removed on completion.
