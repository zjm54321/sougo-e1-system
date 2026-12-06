# Debian 13 v3 A/B factory flash and OTA

After configuring the signing keys, build the release OTA and pack the factory images:

```sh
nix develop --command just ota release
SOGOU_STOCK_OEM=/path/to/oem.img nix develop --command python3 system/alpine/pack_ota.py --profile release
```

Meson builds Alpine, installs the UI executable, shared library and `apps/`,
then packs A/B images, signs the bundle and generates the hash-pinned flash plan.
Outputs in repo-relative `out/` (or `$SOGOU_OUT_DIR`) include `rootfs_a.img`,
`uboot_env.img`, `sogou-e1-<build-id>.raucb`, and
`sogou-e1-debian13-v3-windows.zip`. `rootfs.img` remains a legacy build alias.
Extract the Windows ZIP; its explicit file set excludes signing private keys.
The existing Debian launcher now defaults to `plans/debian13_ab.json`.

Preflight (no USB access):

```powershell
.\rk_safe_flasher.exe --plan .\plans\debian13_ab.json --dry-run
.\flash_debian13.ps1 -DryRun
```

The 12-partition GPT is supplied as a SHA256-pinned primary/backup pair.
`build_gpt=false` avoids the legacy executable's seven-partition in-memory
builder; native CRC32, geometry, overlap, protected-range and pair validation
still apply. Payloads precede backup GPT and primary GPT. Stock IDB sectors
34..0x1FFF and stock trust sectors 0x3000..0x3FFF are never written.

Factory flashing **erases data** and seeds only rootfs A. The separate boot B
image has label BOOT_B, but rootfs B becomes usable after the first OTA.
Do not select slot B before installing a signed bundle. A/B recovery requires
two populated rootfs slots; keep Loader recovery available for initial bring-up.

OTA over USB NCM (device 192.168.7.2, Windows 11 inbox driver):

```sh
scp sogou-e1-debian13-v3.raucb sogou@192.168.7.2:/data/
ssh sogou@192.168.7.2
sudo rauc install /data/sogou-e1-debian13-v3.raucb
sudo reboot
sudo rauc status
```

The signed verity bundle updates the inactive rootfs and its child boot slot.
It never includes U-Boot, environment, resource, OEM, log, or data. Healthy
UI/network/SSH boots mark the active slot good. Only p12's filesystem is grown
at first boot; GPT already fills the disk and no partition geometry is changed.
SSH configuration/host keys, Wi-Fi profiles and home persist via `/data` binds.

MTP exposes `/data/recordings`; ADB and MTP descriptors must be ready before USB
binding. Missing either fails Mode 1 rather than claiming a complete composite.
Check `/run/sogou-usb-{adb,mtp}.log` for daemon failures.

`sudo sogou-usb-gadget uac2-hid` switches to UAC2 microphone
(mono USB IN, 48 kHz, packed 24-bit with explicit 16-bit fallback if rejected),
eight-byte HID boot keyboard and NCM. Both `p_ssize` and `c_ssize` are set to 3;
`p_*` is the host microphone direction, while `c_chmask=0` disables host playback.
`sudo sogou-usb-gadget start` restores Mode 1. Switching disconnects USB briefly.
The Mode 2 owner must feed the gadget's ALSA playback PCM and activate the
presenter's `/run/sogou/mode2_active` marker. The current DSP streams S16_LE:
advertised 24-bit USB transport does not make that source 24-bit lossless.
Do not advertise end-to-end lossless 24-bit audio until the DSP source supports it.

Signing private keys stay under project `system/keys/` with mode 0600; do not put
them in a flasher archive or firmware. Back them up securely for future releases.
On a host without this device's RAUC system.conf, verify with
`rauc info --confopt=keyring:check-purpose=codesign --keyring=system/keys/rauc-ca.cert.pem BUNDLE`;
unconfigured host RAUC otherwise defaults to S/MIME rather than Code Signing.
The development image retains the existing `sogou` passwords for root/sogou;
change them before deployment.
