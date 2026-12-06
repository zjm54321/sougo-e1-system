# SogouOS

面向 **搜狗 AI 录音笔 E1（Rockchip RK3308B）** 的开源嵌入式 Linux 发行版，提供安全无砖的 RAUC A/B 原子升级、Wear OS 6 风格模块化界面、8 麦克风阵列 AI 降噪 DSP 与单核极简录音模式。

[![SoC](https://img.shields.io/badge/SoC-RK3308B-2563EB?style=flat-square)](docs/HARDWARE.md)
[![OS](https://img.shields.io/badge/OS-Debian%2013%20%2B%20Linux%206.12%20LTS-0F766E?style=flat-square)](docs/ARCHITECTURE.md)
[![UI](https://img.shields.io/badge/UI-Wear%20OS%206%20M3%20%2F%20LVGL%209.2-7C3AED?style=flat-square)](docs/ARCHITECTURE.md)
[![OTA](https://img.shields.io/badge/OTA-RAUC%20A%2FB-D97706?style=flat-square)](docs/BUILDING.md)
[![License](https://img.shields.io/badge/License-AGPL--3.0%20%2F%20GPL--2.0-16A34A?style=flat-square)](LICENSE)

## 核心特性

- **安全 A/B 原子升级**：12 分区 GPT + RAUC `verity` 签名校验与 3 次失败自动回滚，支持 Release 只读 LZ4HC `EROFS` / Debug 可写 `ext4` 双配置，永不写入原厂 IDB 与 `trust`。
- **Wear OS 6 模块化界面**：基于 LVGL 9.2 与共享库 `libsogou_m3.so`，支持 `dlopen` 动态加载 5 个应用插件（录音机、录音库、电脑音频、翻页笔、设置）及内置 C 语言 LED/震动控制。
- **8 麦克风阵列 AI DSP**：6 路主板 PDM + 2 路 AC107 顶部麦（`hw:1,0`），集成 RNNoise 0.2 神经降噪、GCC-PHAT 声源定位、自动场景识别与 96 kHz / 24-bit 高解析录音。
- **PID 1 单核极简模式**：通过 `maxcpus=1` + 408 MHz `powersave` 直接以 `/opt/sogou/sogou-minimal` 启动，卸载无线/USB/触摸驱动，实现超长续航 8 声道 48 kHz / 24-bit 原始 WAV 录制与深度休眠。
- **零黑屏启动与离线充电**：U-Boot 原生驱动 ST7796S 屏幕与离线充电动画，Linux DRM Logo 无缝衔接 50 FPS `sogou-bootanim` 与 SystemUI。
- **完整无线/USB 生态与可复现构建**：支持 USB MTP / UAC2 AI 降噪麦 / ADB、RTL8723DS Wi-Fi/BT 共存（HFP/A2DP + BLE 翻页笔），全部上游源码锁定于 [`sources.lock`](sources.lock)。

## 系统架构

```mermaid
flowchart TB
    UB["U-Boot next-dev + RAUC A/B<br/>离线充电 · Loader · 冗余环境 &amp; 槽位切换"]

    subgraph K["Linux 6.12.69 LTS Kernel"]
        direction LR
        K1["ST7796S Hardware RGB<br/>320×320 MCU-8080 · Zero-Gap DRM Logo"]
        K2["Kernel-Native RK816 Battery Guard<br/>充电上限 · 阶梯限流 · 安全关机"]
        K3["RK3308B Rev-B + AC107 8-Mic<br/>内置 Codec · 6×PDM + 2×AC107"]
        K4["RTL8723DS Wi-Fi/BT Coex<br/>SDIO + UART4 Serdev"]
    end

    subgraph N["Normal OS (Debian 13 arm64 · EROFS / ext4)"]
        direction LR
        U1["Modular LVGL 9.2 Wear OS 6 UI<br/>libsogou_m3.so + 5 dlopen Plugins"]
        U2["Built-in C LED / Haptics<br/>AW2015 RGB · Key LED · ERM"]
        U3["8-Mic AI DSP &amp; Peripherals<br/>RNNoise 0.2 · GCC-PHAT · USB/BT"]
    end

    M["PID 1 Minimal Mode (sogou_mode=minimal · maxcpus=1)<br/>/opt/sogou/sogou-minimal · Direct ALSA 8ch WAV · Deep Sleep"]

    UB -->|"boot_a / boot_b"| K
    K -->|"sogou_mode=normal"| N
    K -->|"sogou_mode=minimal"| M
```

## RAUC A/B 双槽位与安全分区布局

```mermaid
flowchart LR
    subgraph RO["受保护原厂区 · 只读硬拦截"]
        IDB["Stock IDB<br/>LBA 34..0x1FFF"]
        TR["Stock trust<br/>LBA 0x3000..0x3FFF"]
    end

    subgraph BOOT["引导与控制"]
        UBP["uboot + resource<br/>uboot_env (CRC32 冗余)"]
    end

    subgraph AB["RAUC A/B 原子切换"]
        SA["Slot A<br/>boot_a + rootfs_a"]
        SB["Slot B<br/>boot_b + rootfs_b"]
        SA <-->|"Signed .raucb (verity)<br/>3 次失败自动回滚"| SB
    end

    DATA["Persistent /data<br/>mmcblk0p12 (ext4 · ~24.8 GiB)<br/>录音 · 配置 · 密钥 · RAUC 状态"]

    RO -.->|"永不覆盖"| BOOT
    BOOT --> AB
    AB --> DATA
```

> **安全提示**：搜狗 E1 eMMC 容量固定为 `60,620,800` 扇区。严禁使用整盘擦除命令或写入 IDB（`LBA 34..0x1FFF`）与 `trust`；请始终使用内置硬拦截的 [`tools/flasher/rk_safe_flasher.cs`](tools/flasher/rk_safe_flasher.cs)。

## 快速开始

### 1. Windows 一键安全刷机（首次迁入 A/B）

解压 Windows 工厂刷机包并安装 Rockchip `rockusb.sys` 驱动后，先执行离线预检，再将设备进入 Loader 模式刷入：

```powershell
.\rk_safe_flasher.exe --plan .\plans\debian13_ab.json --dry-run
# 预检通过后双击 点我刷入_Debian13新固件.bat，或执行：
.\flash_debian13.ps1 -Reboot
```

### 2. 无线 GitHub OTA 升级

首次刷入后，后续升级直接从 [`zjm54321/sougo-e1-system`](https://github.com/zjm54321/sougo-e1-system/releases) 拉取已签名的 `.raucb` 升级包：

- **图形界面**：打开设备 **设置 → 系统 → 系统更新** 检查并安装更新。
- **命令行**：
  ```sh
  sudo sogou-ota check && sudo sogou-ota install && sudo reboot
  ```

### 3. 恢复原厂固件（`v0.0.0`）

从 Releases 下载脱敏原厂恢复包（`v0.0.0`）或使用个人备份目录，预检通过后双击 `点我恢复_原厂固件备份.bat` 即可无损还原：

```powershell
.\restore_stock.ps1 -BackupDirectory "<BACKUP_DIR>" -DryRun
```

## 文档导航

仓库按嵌入式操作系统职责分为六个源码目录；构建产物保存在仓库外的 `$BUILD/out`：

```text
.
├── LICENSE
├── README.md
├── CHANGELOG.md
├── sources.lock
├── .gitignore
├── .github/workflows/release-ota.yml
├── bsp/
│   ├── uboot/
│   ├── kernel/
│   │   ├── config/
│   │   ├── dts/
│   │   └── drivers/
│   └── assets/
├── packages/
│   ├── ui/
│   ├── dsp/
│   ├── bootanim/
│   └── minimal/
├── system/
│   ├── alpine/
│   └── keys/          # 公开证书；私钥保持 gitignored
├── tools/
│   ├── build/
│   └── flasher/
└── docs/
```

| 文档 | 说明 |
| --- | --- |
| [`docs/HARDWARE.md`](docs/HARDWARE.md) | RK3308B 硬件支持矩阵、引脚映射、音频/无线/电源补丁详情 |
| [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) | 12 分区 GPT 布局、EROFS/ext4 模型、启动链路、UI 插件与极简模式 |
| [`docs/BUILDING.md`](docs/BUILDING.md) | 基于 `sources.lock` 的本地 Nix 构建、RAUC 签名与 GitHub Actions 发布 |
| [`CHANGELOG.md`](CHANGELOG.md) | 各版本更新日志与构建编号说明 |

## 许可证

原创用户态组件、UI、DSP 胶水代码与构建脚本基于 [GNU AGPL-3.0 License](LICENSE) 开源；Linux 内核补丁（`bsp/kernel/drivers/`、`bsp/kernel/dts/`）与 U-Boot 补丁（`bsp/uboot/patches/`）遵循对应上游的 `GPL-2.0-only` / `GPL-2.0-or-later` 许可证。
