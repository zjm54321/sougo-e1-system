# E1 Slint Interface Contract

Root component exported from `ui/app.slint`: **`E1ShellWindow`** (`320×320`, pure `#000000` OLED).
All UI screens and controls are composed exclusively from our dedicated Wear OS 6/7 M3E component library **`@wear-m3`** (`ui/wear_m3/wear_m3.slint`).

---

## 1. Screen IDs (`active-screen: int`)

| ID | Screen Component | File | Description |
| --- | --- | --- | --- |
| `0` | `WatchFaceScreen` | `screens/watchface.slint` | Squircle perimeter battery ring + expressive Big Time + circular complication |
| `1` | `QuickSettingsScreen` | `screens/quick_settings.slint` | 6 oval→squircle icon tiles + Wear OS 7 6-step slider + bottom 3-icon hardware bar |
| `2` | `AppLauncherScreen` | `screens/app_launcher.slint` | 5 borderless stadium pills (`TransformingLazyColumn` taper) + `WearPositionIndicator` |
| `3` | `RecorderMainScreen` | `screens/recorder_main.slint` | Squircle DOA halo + mode chip + borderless OLED waveform + tonal `WearEdgeButton` |
| `4` | `RecorderMinimalCfgScreen` | `screens/recorder_minimal_cfg.slint` | Minimal-mode default recording parameters (`WearSegmentedPills` + `WearSwitchButton`) |
| `5` | `MinimalPixelScreen` | `screens/minimal_pixel.slint` | Pure physical-key pixel-font minimal recorder (`Ark Pixel 12px`) |
| `6` | `RemoteConfigScreen` | `screens/remote_config.slint` | 5-key mapping pills + trackpad `WearSwitchButton` + primary Squircle `WearEdgeButton` |
| `7` | `RemoteTrackpadScreen` | `screens/remote_trackpad.slint` | Exclusive 5-key BLE HID dot-matrix trackpad + ripple cursor + tonal `WearEdgeButton` |
| `9` | `PowerMenuScreen` | `screens/power_menu.slint` | 2×2 M3E Power Menu (`休眠` / `关机` / `重启` / `高级`) |
| `10` | `SettingsScreen` | `screens/settings_screen.slint` | 8-section Settings Hub + 8 subpages (`settings-subpage: 0..8`), BT 6-digit modal, PIN pad |
| `11` | `LibraryScreen` | `screens/library_screen.slint` | Newest-first borderless recording session cards + playback toggle + delete confirm modal |
| `12` | `PcAudioScreen` | `screens/pc_audio_screen.slint` | Live 24-bit UAC2 / BT HFP streaming + selectable AI denoiser + level meter |
| `13` | `NotificationsScreen` | `screens/tiles_and_notifs.slint` | Notification center list + clear-all `WearEdgeButton` |
| `14` | `StatusTileScreen` | `screens/tiles_and_notifs.slint` | Wear OS Status Tile (battery, 96k FLAC storage hours, active AI denoiser) |
| `15` | `ShortcutsTileScreen` | `screens/tiles_and_notifs.slint` | Wear OS 2×2 quick-launch Shortcuts Tile |

There are 15 screens. ID 8 is reserved/invalid; the surviving screen IDs remain stable.
Advanced power uses `PowerAction::Loader`; normal OTA is pure RAUC A/B.

### `SettingsScreen` Subpage IDs (`settings-subpage: int`)
`0` = Hub · `1` = WLAN · `2` = 蓝牙 (+ DisplayYesNo 6-digit modal) · `3` = USB 连接 (3+1 + ADB) · `4` = 录音与降噪 (Hi-Res 96k/24-bit FLAC + 6 AI denoisers) · `5` = 显示与声音 · `6` = 电池与存储 · `7` = 安全与锁屏 (4–6 digit PIN pad) · `8` = 系统与更新 (live OS/build metadata / OTA).

---

## 2. `E1ShellWindow` Properties

| Slint Property | Rust Getter / Setter | Type | Default | Purpose |
| --- | --- | --- | --- | --- |
| `active-screen` | `get_active_screen` / `set_active_screen` | `i32` | `0` | Current foreground screen ID (`0..15`) |
| `settings-subpage` | `get_settings_subpage` / `set_settings_subpage` | `i32` | `0` | Active subpage when `active-screen == 10` (`0..8`) |
| `battery-pct` | `get_battery_pct` / `set_battery_pct` | `i32` | `0` | Battery percentage (`0..100`) |
| `charging` | `get_charging` / `set_charging` | `bool` | `false` | External USB/AC charging indicator |
| `doa-angle-deg` | `get_doa_angle_deg` / `set_doa_angle_deg` | `f32` | `0.0` | Smoothly animated DOA angle in degrees (`0°` = 12 o'clock) |
| `volume-pct` | `get_volume_pct` / `set_volume_pct` | `i32` | `0` | Media volume (`0..100`) |
| `show-volume-hud` | `get_show_volume_hud` / `set_show_volume_hud` | `bool` | `false` | Shows full-screen `WearVolumeHud` overlay |
| `minimal-rec-state` | `get_minimal_rec_state` / `set_minimal_rec_state` | `i32` | `0` | `0 = IDLE`, `1 = RECORDING`, `2 = PAUSED` |
| `swipe-back-offset-x` | `get_swipe_back_offset_x` / `set_swipe_back_offset_x` | `f32` (`length` px) | `0.0` | 1:1 horizontal finger-tracking swipe-back shift (`0..320`) |
| `swipe-back-scrim` | `get_swipe_back_scrim` / `set_swipe_back_scrim` | `f32` | `0.0` | Underlying dim scrim opacity during swipe-back (`0.0..0.85`) |
| `qs-drawer-offset-y` | `get_qs_drawer_offset_y` / `set_qs_drawer_offset_y` | `f32` (`length` px) | `-320.0` | Live 1:1 pull-down Quick Settings drawer Y offset (`-320..0`) |
| `notif-drawer-offset-y` | `get_notif_drawer_offset_y` / `set_notif_drawer_offset_y` | `f32` (`length` px) | `320.0` | Live 1:1 pull-up Notifications drawer Y offset (`320..0`) |
| `tile-drag-offset-x` | `get_tile_drag_offset_x` / `set_tile_drag_offset_x` | `f32` (`length` px) | `0.0` | Live 1:1 horizontal Watch Face ↔ Tiles drag offset |
| `sleeping` | `get_sleeping` / `set_sleeping` | `bool` | `false` | True when OLED is blanked/sleeping |
| `wake-bloom` | `get_wake_bloom` / `set_wake_bloom` | `f32` | `1.0` | Smooth OLED wake reveal alpha (`0.0..1.0`) |
| `watch-ring-img` | `set_watch_ring_img` | `slint::Image` | empty | Pre-rendered 320×320 SDF squircle battery ring |
| `doa-ring-img` | `set_doa_ring_img` | `slint::Image` | empty | Pre-rendered 320×320 SDF squircle DOA halo |
| `remote-ring-img` | `set_remote_ring_img` | `slint::Image` | empty | Pre-rendered 320×320 SDF squircle 5-key lock rim |

### Live device data (`in-out`)

These properties are exposed on `E1ShellWindow`; each has `get_*` and `set_*` Rust accessors. Runtime defaults are empty/neutral. Only `--preview` and `--render-dir` populate `src/preview.rs` fixtures. Normal desktop and fbdev use typed `e1_core::ipc::IpcRequest` messages and a separate `Subscribe` connection streaming `IpcResponse::Event`. All lines are newline-delimited JSON; actions and reconnect/lag refreshes run on background workers. State, socket and metadata paths come exclusively from `e1_core::runtime::Paths::load()` (board config and environment overrides).

| Slint property | Rust type | Runtime default | Live source / meaning |
| --- | --- | --- | --- |
| `live-hardware` | `bool` | `true` outside preview | Enables device-only data presentation and disables the preview pairing trigger |
| `library-sessions` | `ModelRc<SessionRow>` | empty | Newest-first `session.json` inventory under `Paths::recordings()`; empty libraries stay empty |
| `playing-session-id` | `SharedString` | `""` | Active playback row; cleared on stop, completion, error, or leaving Library |
| `wifi-ssid`, `wifi-ip` | `SharedString` | `""`, `""` | `IpcRequest::Wifi` status/details; empty when disconnected or unavailable |
| `wifi-enabled`, `wifi-mac-fixed` | `bool` | `false`, `true` | Wi-Fi power and active profile MAC policy |
| `bt-enabled`, `bt-discoverable` | `bool` | `false`, `false` | `IpcRequest::Bluetooth` status |
| `bt-connected-name` | `SharedString` | `""` | First connected paired device's alias (MAC if unnamed) |
| `bt-pair-visible` | `bool` | `false` | Shows the Bluetooth subpage's confirmation modal for a pending request |
| `bt-pair-name`, `bt-pair-mac`, `bt-pair-passkey` | `SharedString` | empty | `SystemEvent::Passkey`; six digits formatted as `000 000` |
| `usb-mode`, `usb-adb-enabled` | `SharedString`, `bool` | `"charge"`, `false` | `IpcRequest::Usb`; modes charge/mtp/audio, independent of ADB |
| `selected-denoiser` | `SharedString` | `"off"` | Recorder denoiser selection |
| `rec-sample-rate`, `rec-save-tracks`, `minimal-auto-blank` | `i32`, `SharedString`, `bool` | `96000`, `"both"`, `true` | `Paths::recorder_config()`; rate in Hz, tracks raw/processed/both and minimal-mode auto-blank preference |
| `ota-status-text`, `ota-progress`, `ota-version-text` | `SharedString`, `f32`, `SharedString` | unchecked, `0.0`, empty | `IpcRequest::Ota`, `SystemEvent::OtaProgress` and `Paths::build_prop()` |
| `ota-checking` | `bool` | `false` | True while a check requested by Settings is pending |
| `storage-summary` | `SharedString` | `"--"` | Available/total GB on `Paths::state_dir` |
| `battery-health-text` | `SharedString` | unknown | Kernel power-supply health/design capacity when available |

---

## 3. `E1ShellWindow` Callbacks

| Slint Callback | Rust Signature | Emitted Commands / Notes |
| --- | --- | --- |
| `palette-changed(int)` | `on_palette_changed(impl Fn(i32))` | `0 = Pixel Blue`, `1 = Sage Green`, `2 = Lavender` |
| `screen-changed(int)` | `on_screen_changed(impl Fn(i32))` | Emitted when user navigates to screen `0..15` |
| `action(string, string)` | `on_action(impl Fn(SharedString, SharedString))` | Generic `(command, argument)` dispatcher: |

### `action(command, argument)` Command Vocabulary
- **Wi-Fi / BT**: `wifi.toggle`, `wifi.scan`, `wifi.connect`, `wifi.details`, `wifi.mac_mode`, `bt.toggle`, `bt.scan`, `bt.pair`, `bt.connect`, `bt.discoverable`, `bt.pair_confirm`, `bt.pair_reject`. Pairing uses `IpcRequest::PairingReply` for the live displayed MAC.
- **USB**: `("usb.mode", "charge"|"mtp"|"audio")` (`"uac2"` is also accepted by Rust), `("usb.adb", "on"|"off")`
- **Audio & Denoisers**: `("audio.denoiser", "off"|"gtcrn_16k"|"ul_unas_16k"|"fastenhancer_t_48k"|"fastenhancer_b_16k"|"fastenhancer_b_48k"|"dfn3_ll_offline")`
- **PC Audio**: `("pcaudio.transport", "uac2"|"bt_hfp")`, `("pcaudio.denoiser", name)`, `("pcaudio.toggle", "on"|"off")`
- **Library**: `("library.play", id)`, `("library.pause", id)`, `("library.delete", id)`. Play uses the session's committed processed audio segments; delete requires a finalized session.
- **Display / Battery / Security / OTA**: `("display.brightness", step)`, `("battery.limit90", "on"|"off")`, `("security.auto_lock", "on"|"off")`, `("security.never_lock_rec", "on"|"off")`, `("security.pin_submit", pin)`, `("ota.check", build_id)`
- **Notifications / Power**: `("notif.clear_all", "")`, `("power.sleep"|"power.wake"|"power.poweroff"|"power.reboot", "")`, `("mode.normal"|"mode.minimal"|"mode.loader", "")`

---

## 4. Exported Globals & Structs
- `WearPalette` (`in-out property <int> palette-index: 0;`)
- `WearTypography` (`font-sans`, `font-display`, `font-pixel`)
- `WearMotion` (internal `@wear-m3` Slint global; not exported to Rust FFI because Slint easing properties are Slint-side): `fast-spatial: 180ms`, `default-spatial: 280ms`, `toggle-morph: 220ms`, `fast-effects: 140ms`, `default-effects: 220ms`, `standard`, `emphasized-decelerate`, `expressive-spring`, `expressive-morph`
- `SessionRow { id: string, title: string, duration: string, badge: string, marks: int }`. `id` is the session folder basename (minimal-mode recordings can share the same metadata ID); title is derived from the UTC start time and marks are counted from the metadata.
- `RecordingSessionItem { id, title, duration, format-badge, marks }` (legacy export)
- `NotificationItem { id, title, body, time }`
