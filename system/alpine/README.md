# SogouOS 1.0: Alpine edge / AArch64 / musl

`system/alpine/build_rootfs.py`, invoked by native Meson, cross-assembles a signed Alpine package root with host
`apk --arch aarch64 --root ... --initdb --no-scripts`. Neither target programs nor
package scripts execute during assembly. There are no privileged host commands,
mounts, chroots or emulators. Official Alpine public keys are fetched into the work
directory and verified against pinned aports SHA-512 digests; `system/keys` is
read-only input. CERNET falls back to the official Alpine CDN in a clean stage.

```sh
SOGOU_WORK_DIR=/tmp/opencode/sogou-e1-build \
SOGOU_OUT_DIR=/tmp/opencode/sogou-alpine-out \
nix develop --command just rootfs release
```

The stage is `$SOGOU_WORK_DIR/alpine-rootfs-staging`. A kernel release file and
`modules/lib/modules/6.12.69-sogou-e1` must already exist in the selected output/work
directories. All fourteen production payload ELFs must be AArch64/musl; a glibc
payload is rejected before package downloads. Use `--assemble-only` to validate
the real Alpine package root and filesystem packing while app builds are pending.
Such images deliberately omit the apps and are **not flashable**; the OTA packer
rejects them.

Debug is compact ext4 populated by `fakeroot mke2fs -d`, with SSH and USB ADB enabled
by default. Release is immutable LZ4HC EROFS (`mkfs.erofs --all-root`) with both
disabled by default. `/var/lib/sogou/{ssh_enabled,usb_adb}` persist explicit
overrides. Release enabling SSH changes the writable s6 service state under `/run`,
not the EROFS service directory.

`packages/adbd` builds pinned ADB 36.0.1 from `standalone-linux-adbd` with native
musl and USB FunctionFS at `/dev/usb-ffs/adb`. The small daemon-only closure links
its C++/compression support statically and does not install Alpine's TCP-only
`adbd`, ART, Java, Mesa or LLVM runtime packages. Windows discovery uses configfs
`MSFT100` and the FunctionFS WINUSB/DeviceInterfaceGUID descriptors. ADB shell
and file sync are retained; Android authentication/framework integration and
TCP/VSOCK listener startup are omitted. Enabling ADB grants the connected PC root
access. `check-musl-inputs.py` reports ELF/FunctionFS/MS OS descriptor evidence.

USB File Transfer exposes read/write `Recordings` (`/data/recordings`) and `Config`
(`/data/mtp-config`). `Config/wifi/*.psk,*.open` mirrors private iwd profiles;
`Config/ssh/authorized_keys` mirrors persistent `/etc/ssh` and both root/sogou SSH
homes. The sync helper propagates edits and deletions on either side, with USB
edits winning simultaneous conflicts. It runs at boot, USB start/stop, before
Wi-Fi reconnect, and once per second while MTP is active (including disconnect).
Invalid/partial credentials are reported without replacing live profiles.
`Config/README.txt` documents profile/public-key examples; private files are 0600.

## Boot and persistent state

`/sbin/init` mounts kernel filesystems, starts eudev for partition aliases, mounts
`/data` and its state binds, applies the ALSA/battery baseline, and supervises UI,
boot animation and eudev first. Stage 2 then adds the independent background
services to `/run/service` and requests a scan. D-Bus consumers retry until the bus
is responsive. Alpine's BlueALSA executable is **`/usr/bin/bluealsad`**.

The established `/data` → `/var/lib/sogou` mapping is retained for existing device
state. iwd, Bluetooth, chrony, ALSA, RAUC, the appliance home and `/etc/ssh` are
backed by `/data`; logs, cache and temporary files are tmpfs. Host keys and the
machine ID are created on the device, never copied from the builder. The
NM-to-iwd first-boot converter accepts both `/data/nm-connections/*.nmconnection`
and the prior `/data/etc/NetworkManager/system-connections` bind source, preserves
existing iwd profiles and writes mode-0600 credentials.

Normal reboot/poweroff helpers request bounded s6 shutdown; the PID-1 scan finish
hook syncs/unmounts state and calls BusyBox's final kernel operation. The 200 ms
kernel force-feedback haptic runs only for normal OS poweroff. Minimal Mode uses
its own PID 1 and bypasses this hook.

The ~1.8 second boot and image-size ranges are hardware/closure goals, not measured
boot results. Rootless host checks cannot establish framebuffer, Wi-Fi, USB,
Bluetooth, RTC or haptic behavior on the board.

## Assigned host checks

```sh
JOBS=8 nix develop --command just test
JOBS=8 nix develop --command just packages debug
python3 -m unittest system/alpine/test_helpers.py
SOGOU_WORK_DIR=/tmp/opencode/sogou-e1-build \
SOGOU_OUT_DIR=/tmp/opencode/sogou-e1-build/out nix develop --command python3 system/alpine/test_rootless.py
```

The four Meson tests cover UI stress (ASan/UBSan), DSP, Minimal Mode and boot
animation. Helper tests sandbox Wi-Fi, iwd migration, SSH policy and bidirectional
MTP configuration, without touching host network interfaces or services. Rootless
checks pack both real Alpine image profiles using the staged musl payloads.
