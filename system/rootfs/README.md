# Sogou E1 Debian 13 root filesystem

Run `../../scripts/build-rootfs.sh`. It recreates only the fixed staging directory
`/tmp/opencode/sogou-e1-build/rootfs-staging/` and writes
`/tmp/opencode/sogou-e1-build/out/rootfs.img`. Build and verification logs live
beside this document, outside the overlay.
After a completed build, `../../scripts/build-rootfs.sh --repack` reapplies the
overlay and repacks the existing staging tree without bootstrapping again.

The image is arm64 ext4, labelled `rootfs`, with at least 200 MiB initial
headroom and a maximum raw size of 1.2 GiB. The first-boot service expands the
filesystem to fill the root partition, then records `/var/lib/sogou-rootfs-grown`.
The flasher must provision the root partition to the end of eMMC: filesystem
growth alone does not enlarge a partition.

Debug accounts are deliberately `root:sogou` and `sogou:sogou`, with root SSH
password login enabled. Change these passwords before using untrusted networks.
USB ECM uses device address `192.168.7.2/24`; configure the host USB interface
as `192.168.7.1/24`, then run `ssh root@192.168.7.2`. Host ECM driver support is
required. ADB is added only when a usable device-side `adbd` is available;
Debian's host-side `adb` alone cannot provide a FunctionFS gadget daemon.
Trixie currently provides device-side `adbd` 34.0.5-12. Its standalone gadget
service is masked, because it would compete with the combined ECM/ADB gadget
for the board's single UDC.

The UI executable is supplied by the UI build, not rebuilt here. Its service
disables the framebuffer cursor and unbinds `gpio-vibrator` to stop the motor.
NetworkManager handles Wi-Fi and leaves the statically configured `usb0` alone.
Kernel modules retain the actual release recorded by the kernel builder.
