# Changelog

All notable changes to **SogouOS** for **Sogou E1 (RK3308B)** are documented in this file.

Build IDs follow an Android-inspired format: `SE1A.YYMMDD.NNN` (`SE1A` = Sogou E1 Series A, `YYMMDD` = build date, `NNN` = incremental release number).

---

## [SE1A.261205.002] - 2026-12-05 (SogouOS 1.0)

### Changed & Optimized
- **Kernel-Native RK816 Battery Protection (`rk816_battery.c`)**: moved `charge_control_end_threshold` (`80/90/98/100%`, `5%` hysteresis), stepped `smooth_charge` (`450..1250 mA`), AC+USB+DC detection, and 3-sample `<= 3%` critical `orderly_poweroff()` directly into the kernel driver; removed resident Python `sogou-battery-guard.service`.
- **Built-in C LED & Haptics (`libm3/hw_hal.c`)**: replaced per-tap Python forks with direct C `EVIOCSFF` rumble (distinct 3-tier ERM durations: `轻 20ms / 中 42ms / 强 80ms`) and sysfs LED control.
- **RK3308 Cortex-A35 Hardware Compilation**: enabled `-march=armv8-a+crc+crypto -mtune=cortex-a35 -O3 -flto` across LVGL SystemUI, app plugins, 8-mic DSP, RNNoise, bootanim, and Minimal Mode.
- **Boot Animation & UX Polish**: calmed idle boot-animation loop to `25 fps + 240 ms` rest (`50 fps` outro), added M3 Expressive transitions across pages, moved `设置` to the bottom of App Launcher, moved Quick Settings Brightness slider to the top with tile long-press jumping to Settings subpages, added Watch Face Wi-Fi/BT icons & functional `电量百分比` toggle, auto-restored Hardware Lab LED test after 2s, and showed exact `Debian 13.8 (Trixie)` + full kernel build info in `关于本机 → 版本`.
- **Recorder & Library Overhaul**: Recorder opens in Standby (never auto-records on launch), supports swipe-left Settings (`场景模式` / `采样规格 16k/48k/96kHz` / `双份保存` raw 8-channel + AI-denoised WAV), fixes live DOA perimeter indicator and prevents recording system beeps; Library formats clean date/time titles and preserves file size alongside marker badges.

### Fixed
- **Hardware RGB/BGR True Color (`ST7796S MADCTL 0x48`)**: flipped hardware BGR bit in `bsp/kernel/dts/rk3308-sogou-e1.dts` and restored all 10 boot/loader/charging BMPs to lossless standard RGB (`0` pixel diff vs source PNGs), fixing Pixel Blue rendering as Red.
- **Zero-Pop Speaker Audio (`rk3308_codec.c`)**: matched factory VCM/`DAC_ANALOG` bias retention across idle transitions (tearing down only on suspend/shutdown after PA mute) + `150ms` PA turn-on delay + removed boot `aplay` warm-up pop.
- **Deterministic Offline Charging Entry**: stamped `BOOT_CHARGING` (`0x5242c30b`) into RK3308 GRF `OS_REG0` during RK816 poweroff prepare; U-Boot enters offline charging reliably on cable plug-in and boots Linux only on long-press Power.
- **Bluetooth `ttyS4` Firmware Download under `CPU_SLEEP`**: added 100 µs PM QoS around `h5_btrtl_setup()` in `hci_uart.ko`.
- **Sleep-Hang (`睡死`) & Minimal Mode Spinner Deadlock**: removed `FBIOBLANK(FB_BLANK_POWERDOWN)` before `PM: suspend (deep)`, switched reboot/poweroff to `--no-block` + `TimeoutStopSec=3s`, and made U-Boot `sogou_mode=minimal` strictly one-shot.

---

## [SE1A.261205.001] - 2026-12-05 (SogouOS 1.0)

### Added
- **Wear OS 6 / Android 16 Material 3 Expressive 8-Section Settings**:
  - `网络与互联网` (Wi-Fi toggle, scan, mini-keyboard password input)
  - `已连接的设备` (Bluetooth toggle, `配对新设备` with `DisplayYesNo` 6-digit passkey confirmation overlay, paired device management, USB 3+1 selector: `仅充电` / `文件传输` / `用作电脑音频` + independent persistent `USB 调试 (ADB)` switch)
  - `提示音和震动` (`响铃 / 震动 / 静音`, volume slider, 3-level haptic strength `轻 / 中 / 强`, per-event sound & haptic toggles)
  - `显示` (brightness slider, auto-lock timeout `15s / 30s / 1m / 2m`, `录音时永不锁屏`, 4–6 digit circular PIN lock screen, 3 OLED dark themes)
  - `存储空间` (segmented usage bar + `录音文件 / 系统 / 其他 / 可用空间` breakdown)
  - `电池` (progress bar, ETA & live electrical telemetry, power-saver toggle, battery percentage toggle, `80% / 90% / 98%` hardware charge cap + smooth stepped charging)
  - `系统` (NTP & manual Date/Time, GitHub Releases RAUC A/B OTA updater, independent `SSH 调试` & `USB 调试 (ADB)` switches, Hardware Lab)
  - `关于本机` (`基本信息`, read-only `版本`, live `设备标识符`)
- **PID 1 Minimal Mode (`极简模式`)**: Single-process libc-only `/opt/sogou/sogou-minimal` booting on single-core 408 MHz (`maxcpus=1`), unbinding unused Wi-Fi/BT/USB drivers & shutting down AW2015 RGB, raw 8ch 48kHz/24-bit WAV recording, 3s auto screen-off (`FBIOBLANK`) + 5s auto-suspend, one-shot retry-safe `sogou_mode=minimal` U-Boot transition.
- **Dedicated Bluetooth BLE Presenter App (`翻页笔`)** & **BlueALSA Bluetooth Audio** (`bluealsa.service` A2DP/HFP + async non-blocking `sogou-bt-presenter`).
- **Dual Build Profiles & CI/CD**: `--profile debug` (`ext4`, SSH/ADB default ON, persistent journald) and `--profile release` (read-only LZ4HC `EROFS`, SSH/ADB default OFF via `sogou-ssh-policy`, Tag-triggered GitHub Actions `.github/workflows/release-ota.yml`).
- **Deep Power-Saving Optimizations**:
  - Enabled `CONFIG_ARM_PSCI_CPUIDLE=y`, `CONFIG_CPU_IDLE_GOV_TEO=y`, `CONFIG_CPU_FREQ_DEFAULT_GOV_SCHEDUTIL=y`
  - Removed legacy `clk_ignore_unused` from U-Boot/DTB `bootargs`
  - Added `FBIOBLANK` (`FB_BLANK_POWERDOWN` / `UNBLANK`) + 15s battery-only automatic `Suspend-to-RAM (deep)` + 250ms screen-off loop throttle
  - Enabled NetworkManager `wifi.powersave = 3` (RTL8723DS LPS/Deep-LPS)
  - Removed obsolete 10 Hz `sogou-status-led` polling loop; added `StartLimitBurst` + `MemoryMax` anti-runaway hardening across all daemons.

### Fixed
- **Charging LED (`AW2015`) stayed dark when plugged in while asleep**: added `"sleep"` to `BATTERY_STATES` in `sogou-led-haptic` so charging amber breathing & full green always show when plugged in, while returning to `< 1 µA` hardware sleep (`GCR = 0x00`) when unplugged.
- **Boot animation loop seam & black gap**: disabled `CONFIG_FRAMEBUFFER_CONSOLE`, added `rockchip-drm-fbdev-preserve-logo.patch`, fixed `sogou_bootanim.c` `OUTRO=38` (0-pixel diff vs `f000`), and aligned install path to `/opt/sogou/sogou-bootanim`.
- **Cold-boot speaker hiss**: unified RK3308B Rev-B muted idle path + 20ms silent warm-up in `sogou-audio-init`.
- **Sleep/wake flash**: switched suspend to synchronous `/sys/power/state = mem` with 700ms post-resume key flush.
- **RAUC `mark-good` on EROFS Release**: updated `sogou-rauc-mark-good` to accept read-only `erofs` rootfs and not require `ssh.service` to be active.
- **True OS Z-order overlay & navigation stack**: finger-tracking left-edge swipe-back (removed all top-left `←` buttons), pull-down Quick Settings & pull-up Notifications drawers, Watch Face L/R strictly Tiles, idle `STOP` strictly App Launcher.

---

## [SE1A.261204.002] - 2026-12-04 (v4.2)

### Fixed
- **Bluetooth RF Coexistence (`RTL8723DS`)**: patched `rtw8723x.c` to set unprogrammed `rf_board_option = 0x20` (fixing `[Coex is STOPPED]` and restoring BT RSSI from `-90 dBm` to `-2 dBm`, `+88 dB`) + deterministic Wi-Fi MAC `02:53:04:06:33:08`.
- **Wireless RAUC A/B OTA readiness**: installed `rauc-service` + D-Bus activation and initialized `BOOT_B_LEFT=0` on initial factory flash.
- **Shutdown audio whine**: added `rockchip-multicodecs-shutdown-mute.patch` (`spk/hp=0` + `40ms` mute delay) and DTS PA mute delays.
- **Offline charging entry**: patched U-Boot `0004-sogou-e1-offline-charging.patch` for RK816 `ON_SOURCE` & reset status detection and `rk816_battery.c` `CHRG_EN` unplug restore.
- **UX & Polish**: Double-Tap-to-Wake (`380ms / <=64px`, zero wake vibration, 200ms backlight fade + Watch Face bloom), Sony double-blink paused record LED (`120/120/120/650ms`), calibrated 8-mic bar DOA geometry (`< 0.03°`, zero silence jitter), Wear OS 6 watch-scale typography (`>= 14px` body), removed default USB NCM Ethernet in favor of `MTP + ADB` / `UAC2 + HID + ADB`, fixed `sogou-grow-data` executable bit.

---

## [SE1A.261204.001] - 2026-12-04 (v4.0 / v4.1)

### Fixed
- **True Power-Off**: fixed inverted `drivers/mfd/rk808.c` guard (`bsp/kernel/drivers/rk816-power-off-prepare.patch`) and disabled `dw_wdt` / `90-watchdog.conf` to eliminate the 30-second ghost reboot after shutdown.
- **U-Boot & DRM Logo Pipeline**: pre-compensated 24-bit BMP R↔B channel swap for RK3308 VOP Lite MCU-8080 (`logo.bmp`, `logo_kernel.bmp`, `logo_loader.bmp`, `battery_0..5.bmp`, `battery_fail.bmp`), generated pixel-exact Frame-0 `logo.bmp`, added `drm-logo@0` + `route_rgb`, and added U-Boot offline-charging AW2015 amber/green LED control.
- **Touch & Gesture Arbitrator**: implemented OS-level `lv_indev` drag lock (`> 12px`, 50/50 anti-mistouch swipes with 0 false taps), fixed `KEY_MODE` vs `KEY_MICMUTE` mapping, re-budgeted DWC2 OTG TX FIFOs, and integrated 42 official Google `MaterialSymbolsRounded` glyphs.
- **Standalone Boot Animation & SystemUI Stability**: built standalone 50 FPS `sogou-bootanim` (`boot_anim.sba`), fixed LVGL deferred view deletion & `m3_attach_ripple` UAF under ASan+UBSan, added U-Boot 180ms first-screen haptic & final shutdown haptic.

---

## [SE1A.261203.003] - 2026-12-03 (v3.0)

### Added
- **RAUC A/B Dual-Slot Partitioning**: 12-partition GPT (`uboot`, untouched `trust`, `misc`, `uboot_env`, `resource`, `boot_a/b`, `oem`, `log`, `rootfs_a/b`, `data`) with redundant CRC32 U-Boot environment and string-safe `rauc_boot` fallback script.
- **Modular Wear OS 6 SystemUI + `dlopen` App Plugins**: shared `libsogou_m3.so` (LVGL 9.2 + official Wear OS 6 `MotionScheme.expressive()` springs) + dynamic plugins (`recorder`, `library`, `bt-mic`, `settings`), Google Mic 50 FPS boot animation, Android Fastboot-style `LOADER` screen, and 7 Material 3 Expressive offline-charging screens.
- **8-Mic Real-Time DSP Engine (`sogou-audio-dsp`)**: GCC-PHAT DOA + delay-and-sum beamforming + RNNoise v0.2 (`+9..10 dB` real Chinese speech SI-SDR) + noise-gated AGC + auto-scene detection + atomic `.marks.json` markers.
- **RK3308B Rev-B Audio & RK816 Battery Protection**: ported full 21-step Rockchip Rev-B DAC power-up/VCM precharge sequence (`rk3308-codec-allow-ver-b.patch`), ADC key 2-sample debounce (`adc-keys-debounce.patch`), RTL8723DS unprogrammed efuse RF fix (`rtw88-8723x-unprogrammed-efuse.patch`), native serdev Bluetooth (`realtek,rtl8723ds-bt`), and RK816 `CHRG_EN` charge cap + stepped input current (`rk816-battery-charge-protect.patch`).

---

## [SE1A.261203.002] - 2026-12-03 (v2.0)

### Added
- Full hardware bring-up on Linux 6.12.69: Windows 11 inbox USB CDC-NCM (`192.168.7.2`), `aw2015` Chip ID `0x09` support in `leds-aw2013.c`, all 3 ALSA cards (`rk3308-acodec` speaker, 6-mic PDM array, 2-mic AC107 PDM bridge on `PDM_SDI3` `ch6-ch7`), calibrated 5-button SARADC thresholds (`Vol+`, `Vol-`, `REC`, `MARK`, `STOP`), RTL8723DS SDIO Wi-Fi scanning, `gpio-vibrator`, `KD_GRAPHICS` VT lock, and `logind` power-key handling.

---

## [SE1A.261203.001] - 2026-12-03 (v1.0)

### Added
- Initial Debian 13 (Trixie) + Linux 6.12.69 BSP LTS + U-Boot `next-dev` bring-up on Sogou E1 (RK3308B), preserving stock eMMC IDB (`DDR V1.29 + Boot1`) and `trust` untouched.
- Fixed stock Loader UX in U-Boot (silenced `GPIO0_C0` vibrator, lit `GPIO0_A7` record red LED in Loader mode, removed 32 MiB `LBA_READ_10` cap).
- Brought up 320×320 ST7796S MCU-8080 display, PWM backlight, Sitronix ST1633i touchscreen, RK816 PMIC, and Windows native `rockusb.sys` safe flasher with hard LBA `34..0x1FFF` IDB write guard.

---

## [v0.0.0] - 2026-12-03 (Stock Factory Recovery)

### Added
- Verified, privacy-sanitized stock RK3308B firmware recovery package (`sogou-e1-stock-factory-v0.0.0.tar.zst`) for 1-click restoration back to factory firmware without touching IDB.
