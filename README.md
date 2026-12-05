# SogouOS (`zjm54321/sougo-e1-system`)

**面向搜狗 AI 录音笔 E1（Rockchip RK3308B）的开源嵌入式操作系统** — 基于 Linux 6.12.69 + Debian 13 (Trixie) + RAUC A/B 原子升级 + LVGL 9.2 模块化 Wear OS 6 风格界面。

> **English Summary**
> **SogouOS** is an open-source, reproducible embedded Linux distribution for the **Sogou E1 AI Voice Recorder (RK3308B)**. It pairs a patched Rockchip Linux **6.12.69** kernel and **U-Boot `next-dev`** bootloader with a **Debian 13 (Trixie) arm64** userspace, **RAUC A/B** atomic OTA updates (read-only LZ4HC `EROFS` in Release builds, writable `ext4` in Debug builds), a modular **LVGL 9.2** Wear OS 6-inspired SystemUI with `dlopen` app plugins, an 8-microphone **RNNoise 0.2 + GCC-PHAT** DSP engine, and an ultra-low-power **PID 1 single-core Minimal Mode** (`极简模式`) for marathon raw 8-channel recording.

---

## 核心特性 / Key Features

- **安全无砖 A/B 分区架构**：12 分区 GPT 布局，严格保留原厂 IDB（LBA `34..0x1FFF`）与 `trust`（LBA `0x3000..0x3FFF`）；支持 RAUC `verity` 签名校验、3 次启动失败自动回滚，以及持久化 `/data` 分区。
- **Release / Debug 双构建配置**：
  - **Release (`user`)**：只读 LZ4HC 压缩 `EROFS` 根文件系统、内存 `tmpfs` 日志、默认关闭 SSH，通过设备内开关持久化启停。
  - **Debug (`userdebug`)**：可写 `ext4` 根文件系统、持久化日志、默认开启 SSH，便于开发调试。
- **零黑屏启动链路与离线充电**：U-Boot 原生驱动 ST7796S 8080 MCU 屏与 RK816 离线充电动画/AW2015 呼吸灯；内核关闭 `fbcon` 并保留 DRM Logo 帧缓冲，无缝衔接 50 FPS `sogou-bootanim` 与 SystemUI。
- **模块化 Wear OS 6 风格 SystemUI**：基于 LVGL 9.2 编写的纯黑 OLED 界面与共享库 `libsogou_m3.so`，通过 `dlopen` 动态加载 5 个独立应用插件（`录音机`、`录音库`、`电脑音频`、`翻页笔`、`设置`）。
- **8 麦克风阵列 DSP 引擎**：6 路主板 PDM + 2 路 AC107 桥接顶部麦克风（`hw:1,0` 8 声道采集），集成 Xiph RNNoise 0.2 神经降噪、GCC-PHAT 声源定位（DOA）、自动场景识别（单人语音 / 会议 / 户外防风 / 音乐现场）、AGC 及 96 kHz / 24-bit 高解析录音。
- **极简模式（PID 1 极限续航录音）**：通过 U-Boot 环境变量切换至单核 `maxcpus=1` + `powersave` 调频，直接以 `/opt/sogou/sogou-minimal` 作为 PID 1 启动，卸载 Wi-Fi / 蓝牙 / USB / 触摸屏驱动并关闭 RGB，实现超低功耗 8 声道 48 kHz / 24-bit 原始 WAV 录制与空闲深度休眠（`mem`/`deep`）。
- **多模 USB Gadget 与蓝牙外设**：支持纯充电、MTP 录音文件传输（`uMTP-Responder`）、USB UAC2 48 kHz AI 降噪麦克风及可选 ADB 调试；蓝牙支持 HFP/mSBC & A2DP 麦克风串流与 BLE HOGP 无线翻页笔。
- **100% 可复现构建与 GitHub Releases OTA**：所有上游源码锁定于 [`sources.lock`](sources.lock)，支持本地 Nix 构建与 GitHub Actions `SE1A.*` 标签自动签名发布。

---

## 系统架构概览 / Architecture Overview

```text
+-----------------------------------------------------------------------------+
|  Stock Immutable Boot Chain (NEVER OVERWRITTEN)                             |
|  BootROM -> Stock IDB DDR v1.29 + Boot1 (LBA 34..0x1FFF) -> trust (0x3000)  |
+--------------------------------------+--------------------------------------+
                                       v
+-----------------------------------------------------------------------------+
|  U-Boot next-dev (uboot, 2x 1 MiB @ 0x00600000) + Redundant Env (uboot_env) |
|  - Offline USB Charging Animation (battery_0..5.bmp + AW2015 LED)           |
|  - RockUSB Loader Mode (logo_loader.bmp + GPIO0_A7 red LED)                 |
|  - RAUC A/B Slot Selection (BOOT_ORDER / BOOT_{A,B}_LEFT) + sogou_mode      |
+------------------------+------------------------------------+---------------+
                         | sogou_mode=normal (default)        | sogou_mode=minimal
                         v                                    v
+--------------------------------------------+  +-----------------------------+
|  Linux 6.12.69-sogou-e1 (boot_a / boot_b)  |  |  Linux 6.12.69 (maxcpus=1)  |
|  Zero-Gap DRM Logo -> /dev/fb0 (no fbcon)  |  |  PID 1: sogou-minimal       |
|  sogou-bootanim (50fps SBA1) -> ui-ready   |  |  - Unbind WiFi/BT/USB/Touch |
+----------------------+---------------------+  |  - CPU powersave governor   |
                       v                        |  - Direct ALSA 8ch 48k/24b  |
+--------------------------------------------+  |  - Auto suspend-to-RAM deep |
|  Debian 13 (Trixie) arm64 (rootfs_a / _b)  |  +--------------+--------------+
|  - SystemUI (sogou-m3-ui + libsogou_m3.so) |                 |
|    dlopen -> recorder / library / bt-mic / |                 |
|              presenter / settings          |                 |
|  - Daemons: sogou-audio-dsp, sogou-ota,    |                 |
|    sogou-usb-gadget, sogou-battery-guard,  |                 |
|    sogou-bt-mic, sogou-bt-presenter        |                 |
+----------------------+---------------------+                 |
                       v                                       v
+-----------------------------------------------------------------------------+
|  Persistent /data (mmcblk0p12, ext4 SOGOU_DATA, auto-expanded on 1st boot)  |
|  Recordings, Wi-Fi/BT/SSH state, RAUC status, UI prefs, /home/sogou         |
+-----------------------------------------------------------------------------+
```

---

## 文档导航 / Documentation

| 文档 / Document | 内容说明 / Description |
| --- | --- |
| [**硬件支持与引脚映射** (`docs/HARDWARE.md`)](docs/HARDWARE.md) | 经源码验证的 RK3308B 全硬件映射：CPU/内存/eMMC、ST7796S 8080 屏、ST1633i 触摸、6×PDM + 2×AC107 麦阵、Rev-B Codec 与功放、RTL8723DS Wi-Fi/BT 共存与 51 字节 UART 配置、RK816 PMIC 与充电保护、LED/马达/按键，以及无光感说明。 |
| [**系统架构设计** (`docs/ARCHITECTURE.md`)](docs/ARCHITECTURE.md) | 12 分区 RAUC A/B GPT 布局、Release 只读 EROFS vs Debug 可写 ext4、`/data` 绑定挂载、U-Boot 启动与离线充电、零黑屏 DRM 交接、模块化 LVGL 9.2 插件架构、PID 1 极简模式与 GitHub Releases OTA 机制。 |
| [**编译、签名与刷机指南** (`docs/BUILDING.md`)](docs/BUILDING.md) | 基于 `sources.lock` 的本地 Nix 构建与 GitHub Actions 自动发布、`RAUC_SIGNING_KEY_PEM` 密钥配置、`debug`/`release` 与 `--ota-only` 构建参数、Windows 安全刷机流程，以及恢复 `v0.0.0` 脱敏原厂固件备份。 |

---

## 安全警告：严禁破坏原厂 IDB / Safety Warning

> **CRITICAL — DO NOT OVERWRITE STOCK IDB OR `trust`**
>
> 搜狗 E1 的 eMMC 总容量严格为 **`60,620,800` 扇区（512 B/扇区，约 28.9 GiB）**。
> - **原厂 IDB 区域（LBA `34..0x1FFF`）** 包含经签名的原厂 DDR 初始化固件（v1.29）与 Boot1，**任何刷机操作都绝对禁止写入或擦除该区域**。
> - **`trust` 分区（LBA `0x3000..0x3FFF`）** 包含原厂 ATF/OP-TEE 固件，刷入 SogouOS 时必须保持原样不写。
> - 严禁对本设备使用 `EraseFlash`、整盘擦除或升级原厂 Loader 命令；请务必使用本仓库的 [`flasher/rk_safe_flasher.cs`](flasher/rk_safe_flasher.cs)（内置不可绕过的 IDB 写入硬拦截、容量校验与操作码白名单）并先执行 `--dry-run` 预检。
> - 首次通过 USB 刷入 Debian 13 A/B 工厂包会重新分区并清空用户数据，仅写入 `rootfs_a`（`BOOT_B_LEFT=0`）；**请勿在首次完成签名 OTA 更新前手动切换到 Slot B**。

---

## 默认凭据与访问方式 / Default Credentials & Access

系统构建时创建的默认账户与密码如下（**部署或接入不可信网络前请务必修改密码**）：

| 账户 / Account | 默认密码 / Password | 权限 / Groups |
| --- | --- | --- |
| `sogou` | `sogou` | `sudo`, `audio`, `video`, `input`, `netdev`, `bluetooth` |
| `root` | `sogou` | 超级用户（`/etc/ssh/sshd_config.d/99-sogou.conf` 允许密码与公钥登录） |

- **SSH 策略**：由 `sogou-ssh-policy.service`（`/usr/local/sbin/sogou-ssh-ctl`）统一管理。
  - **Debug 构建（`userdebug`）**：默认开启 SSH。
  - **Release 构建（`user`）**：默认关闭 SSH，可在设备 **设置** 界面或通过 `sudo sogou-ssh-ctl enable` 开启（状态持久化保存在 `/var/lib/sogou/ssh_enabled`）。
- **主机名**：`sogou-e1`；USB 网络（启用 NCM 时）固定地址 `192.168.7.2/24`（内置 DHCP 服务）。
- **串口控制台**：`ttyFIQ0`（UART `0xff0c0000`，默认启用 `serial-getty@ttyFIQ0.service`）。

---

## OTA 升级与极简模式使用 / OTA & Minimal Mode Usage

### 1. 在线 / 离线 OTA 升级（RAUC A/B）

设备默认从 GitHub Releases 仓库 `zjm54321/sougo-e1-system`（配置于 `/etc/sogou/build.prop`）拉取已签名的 `.raucb` 升级包与 `.sha256` 校验文件：

- **图形界面**：打开 **设置 → 系统更新** 检查、下载并安装更新，完成后重启生效。
- **命令行（在线）**：
  ```sh
  sudo sogou-ota status      # 查看当前版本与活动槽位
  sudo sogou-ota check       # 检查 GitHub 最新 Release
  sudo sogou-ota install     # 下载、校验 SHA-256 并通过 RAUC 写入非活动槽位
  sudo reboot
  ```
- **命令行（本地离线包）**：
  ```sh
  sudo rauc install /data/sogou-e1-<VERSION>.raucb
  sudo reboot
  sudo rauc status           # 重启后确认新槽位已切换并标记为 good
  ```

### 2. 极简模式（`极简模式` / Minimal Mode）

用于超长续航的纯原始 8 声道录音场景（单核运行、关闭无线/USB/触摸屏与全部 systemd 服务）：

- **进入极简模式**：在设备界面选择进入极简模式，或执行：
  ```sh
  sudo sogou-mode-switch minimal
  ```
  设备会通过 `fw_setenv sogou_mode minimal` 写入冗余 U-Boot 环境并重启进入 PID 1 录音程序 `/opt/sogou/sogou-minimal`。
- **极简模式物理按键操作**（源码定义于 [`minimal/sogou_minimal.c`](minimal/sogou_minimal.c)）：

  | 按键 / Key | 状态 / Context | 功能 / Action |
  | --- | --- | --- |
  | **PLAY** | 空闲 / 录音 / 暂停 | 开始新录音 / 暂停 / 继续录音（保存至 `/data/recordings/MIN_YYYYMMDD_HHMMSS.wav`） |
  | **MODE** | 录音或暂停中 | 打标（写入 `.marks.json` 并触发 24 ms 触觉震动） |
  | **MICMUTE** | 录音或暂停中 | 停止并安全落盘（`fsync`）结束当前录音 |
  | **POWER（短按）** | 常规状态 | 点亮/熄灭屏幕（亮屏 3 秒自动息屏） |
  | **POWER（双击）** | 非录音状态 | 立即进入深度休眠（空闲 5 秒也会自动休眠） |
  | **POWER（长按 ≥1.5s）** | 任意状态 | 弹出系统菜单：**`VOL+` 返回完整系统（Normal OS）** / **`VOL-` 关机** / **`POWER` 取消** |

---

## 许可与致谢 / License & Credits

本仓库整合了自研用户态组件及上游开源项目，各组件遵循其各自许可证：

- **自研核心组件**（`minimal/sogou_minimal.c`、`dsp/sogou_audio_dsp.c` 等）：**MIT License**（见各源文件 SPDX 标识）。
- **设备树与内核驱动补丁**（`dts/rk3308-sogou-e1.dts`、`drivers/`、`uboot/patches/`）：**GPL-2.0+ / MIT**，其中 AC107 驱动移植自 `niguang1/Tina-linux-T113`（GPLv2，原始文件保留于 `drivers/ac107/vendor/`）。
- **上游依赖**（全部版本锁定于 [`sources.lock`](sources.lock)）：
  - [rockchip-linux/kernel](https://github.com/rockchip-linux/kernel)（Linux 6.12.69 Rockchip BSP）
  - [rockchip-linux/u-boot](https://github.com/rockchip-linux/u-boot)（`next-dev` 分支）
  - [Debian 13 (Trixie)](https://www.debian.org/) 与 [RAUC](https://rauc.io/)
  - [LVGL 9.2](https://lvgl.io/) 与 Google Material Symbols Rounded / Noto CJK 字体
  - [Xiph RNNoise](https://github.com/xiph/rnnoise)（v0.2 语音降噪模型）
  - [viveris/uMTP-Responder](https://github.com/viveris/uMTP-Responder)
