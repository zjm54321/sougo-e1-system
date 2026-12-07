# Resident E1 backend

`system-server` is one resident Rust process. Hardware discovery, board metadata,
runtime paths and typed newline-delimited JSON IPC are shared through `e1-core`.
The default socket is `/run/system-server.sock`.

## Modules

- `audio_recorder`: in-process `rec-core` FLAC/session/ODAS recording and native
  neural denoisers; pure-Rust mono packed 24-bit UAC2 at 48 or 96 kHz.
- `audio_playback`: Rust FLAC decoding, pause/resume/stop and discovered ALSA volume.
- `connectivity`: iwd Wi-Fi, BlueZ DisplayYesNo passkey events/replies and async
  BLE HOGP physical-key/relative-pointer reports, all controlled through IPC.
- `usb`: independent charge/MTP/audio selection and ADB toggle, ConfigFS and s6
  supervision of FunctionFS services; device-specific serial and suspend inhibit.
- `power`: battery/USB netlink events, backlight, LED patterns, haptics, sleep,
  watchdog heartbeat and orderly normal/minimal/loader/reboot/poweroff switching.
- `updater`: rustls GitHub Releases, SHA-256 verification and RAUC D-Bus progress.
- `config`: persistent MTP Wi-Fi/SSH reconciliation and ed25519 key bootstrap.
- `ipc_server`: async local request/response and event subscriptions.

## CLI and boot

`system-server --oneshot-usb` performs early USB setup without another binary.
`system-server ctl status` or `system-server ctl 'JSON'` talks to the resident.
`sync-config` and `migrate-iwd` are boot-stage helpers in the same executable.
`--reboot-loader` is the final orderly-shutdown RESTART2 loader operation.
`--record OPTIONS` is the recorder integration-test entrypoint, not another daemon.

`bootanim` and `minimal` are dedicated boot-stage crates. The standard overlay
stages binaries in `/usr/bin`, assets/models in `/usr/share/e1`, persistent state
in `/data` and runtime files in `/run`; `e1-core::Paths` provides overrides.
MTP exports `/data/recordings` and `/data/config`. SSH accepts ed25519 public keys
only and synchronizes the board-selected login account's authorized keys.
Minimal recording keeps its red indicator lit when the screen blanks.
