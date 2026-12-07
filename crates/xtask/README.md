# Native E1 firmware tools

The root workspace's `cargo xtask` is the non-Nix build entrypoint. Classic
`just` targets are `test`, `check`, `preview`, `fetch`, `packages`, `kernel`,
`uboot`, `rootfs`, `ota`, `all`, and `clean`.

## Sources and metadata

`cargo xtask fetch [--dry-run]` parses `flake.lock` JSON directly and checks out
the exact locked kernel, U-Boot, uMTP Responder, adbd and ODAS revisions.
adbd's shallow vendor sources come from `packages/adbd/vendor.json`.
The development shell supplies the same sources through `E1_KERNEL_SRC`,
`E1_UBOOT_SRC`, `E1_UMTPRD_SRC`, `E1_ADBD_SRC` and `E1_ODAS_SRC`.

`board/rk3308-e1.toml` owns identity, paths, USB IDs, GPT geometry and redundant
U-Boot environment placement. The eight partitions are `uboot_env`, U-Boot A/B,
boot A/B, rootfs A/B and `data`. RAUC installs the inactive three-image group by
PARTLABEL; stock IDB/trust regions are not install targets.

`E1_WORK_DIR` and `E1_OUT_DIR` override repository-relative `.work` and `out`.
Upstream sources are copied into private build stages before patching.
Native compiler wrappers use Clang, LLD, LLVM runtime libraries and musl.
There are no Python, GCC, Zig or Meson build-helper entrypoints.

## Build and release

`packages` builds `system-server`, `system-ui`, `bootanim`, `minimal`, adbd,
uMTP Responder and ODAS. `kernel` builds the Linux image/modules/DTB.
`uboot --bl31 FILE` builds the SPL/FIT and boot script using stock BL31.
`rootfs --profile debug|release [--prebuilt]` assembles signed Alpine packages,
the standard s6 overlay and the native application closure. Applications go in
`/usr/bin`, models/assets in `/usr/share/e1`, persistent state in `/data`, and
runtime files in `/run`, with paths derived from the board.

`ota` checks matching artifact manifests, prepares redundant environment and
boot filesystem images, and signs a verity RAUC bundle. Approved loader/charging
BMPs are stored in the A/B boot filesystems, not a separate resource partition.
Signing requires `RAUC_SIGNING_CERT` and `RAUC_SIGNING_KEY`; private keys never
enter Nix derivations.

Nix exports native `checks.<system>.workspace-tests` and
`packages.<system>.{xtask,packages-aarch64}`. CI runs these first, then explicitly
assembles Alpine and signs outside the Nix store using an ephemeral secret.

`cargo xtask test` prepares SHA-256-verified fixtures from
`crates/rec-core/models.json` and runs `cargo test --workspace`.
`E1_MODEL_DIR` selects an existing verified model directory; Nix checks and the
development shell supply fixed-output fixtures automatically.
