# 更新日志 (Changelog)

本文档记录 **搜狗 E1 (RK3308B)** 开源嵌入式 Linux 系统（`zjm54321/sougo-e1-system`）的全部重要版本变更。

构建版本号采用类 Android 格式：`SE1A.YYMMDD.NNN`（`SE1A` = 搜狗 E1 A 系列，`YYMMDD` = 构建日期，`NNN` = 当日递增序号）。

---

## [SE1A.261207.001] - 2026-12-07

### 系统架构与目录规范
- **Alpine 底座与双常驻进程**：系统底座升级为 **Alpine Linux `edge`（`musl` + `s6`）**，集成 `iwd`、`BlueZ` / `bluez-alsa`、`rauc`、`chrony`、FunctionFS `adbd` 与 `umtprd`。用户态整合为前台 **`system-ui`**（Slint `1.19.1` + `@wear-m3`，直驱 `/dev/fb0` + `evdev`）与后台 **`system-server`**（通过 `/run/system-server.sock` 统一托管录音/UAC2、无线/蓝牙配对/BLE 遥控、USB ConfigFS、电源/灯效/震动/`dw_wdt` 喂狗及 GitHub OTA）。
- **标准 FHS 路径与板级清单**：全部路径、分区与硬件拓扑统一定义于 [`board/rk3308-e1.toml`](board/rk3308-e1.toml)（可执行文件 `/usr/bin`、持久数据 `/data`、运行态 `/run`、配置 `/etc`），由 `e1-core` 在运行时动态发现显示、声卡、无线接口、分区与设备 MAC。
- **开箱密钥 SSH**：SSH 限定 `sogou` 用户（`wheel` 组免密 `doas`/`sudo`）并仅允许公钥认证（`PermitRootLogin no`、`PasswordAuthentication no`），首次启动自动生成 `ed25519` 密钥对并导出至 MTP `Config/ssh/`（删除后自动重建）。
- **启动阶段组件**：新增 Rust 编写的 **`bootanim`**（25fps `SBA1` 开机动画）与 **`minimal`**（PID 1 单核 Ark Pixel 中文极简录音模式，直采 8 轨 FLAC/WAV）。

### 音频与降噪（`rec-core`）
- **Hi-Res 96 kHz / 24-bit 分段无损录音**：支持 96 / 48 / 16 kHz 分段无损 FLAC 与原子提交 `session.json`（含 SHA-256 与断电恢复）。
- **ODAS 6+2 与 5 套本地神经降噪引擎**：支持 ODAS 6+2 空间分离（内置 6-PDM GCC-PHAT）及 5 套本地降噪模型（外部 SHA-256 校验权重）：`GTCRN 16k`（RK3308B 实测 `0.304× RTF`）、`UL-UNAS 16k`、`FastEnhancer-T 48k`、`FastEnhancer-B 16k/48k` 与离线 `DFN3-LL`。

### 引导、分区与看门狗回滚
- **主线 U-Boot `v2026.10`（Scheme 2）**：保留原厂 `DDR V1.29` 与 `trust`；不可变 SPL 校验 `uboot_a/b` 内 SHA-256 FIT（双槽损坏回退 Maskrom），支持 ST7796S VOP-MCU 显示、Loader（`Vol-`，`2207:330d`）与裸机离线充电（PWM 渐亮渐灭、AW2015 电量渐变与电流分档呼吸灯）。
- **8 分区 RAUC GPT**：移除独立 Recovery 分区，收敛为 `uboot_env`、`uboot_a/b`、`boot_a/b`、`rootfs_a/b`、`data` 共 8 个分区；RAUC 原子更新非活动槽位的 `uboot` / `boot` / `rootfs`。
- **硬件看门狗（`dw_wdt`）自动回滚**：U-Boot 在 `booti` 前武装 `dw_wdt`（60 秒），Linux 与 `system-server` 接管喂狗并在关机/休眠前写入 `'V'` 魔术关闭，内核启动异常时 60 秒硬件复位并在 3 次失败后自动回滚。
- **内核与构建收敛**：Linux 6.12 改动整合为 7 个子系统补丁（`bsp/kernel/patches/01-..07-*.patch`）；构建链统一为 Rust + LLVM + `just`（以 `flake.lock` 与 `Cargo.lock` 锁定全部依赖），兼容 Nix 与非 Nix 宿主机及 GitHub Actions 自动发布。

---

## [SE1A.261205.004] - 2026-12-05 (SogouOS 1.0)

### 硬件底层与实机根因修复
- **永久锁定屏幕真色与原版齿轮 Loader 图标**：恢复并锁定 `ST7796S MADCTL 0x1000148` 与全 10 张无损标准 RGB 24-bit BMP（零红蓝互换补偿），并从定稿 `logo_loader_preview.png` 完整还原 Android Fastboot 风格四色麦克风内嵌双齿轮 `LOADER` 画面。
- **蓝牙 32.768 kHz 时钟保活与服务健壮化**：在 `sdio-pwrseq` 挂接 `clocks = <&rk816 1>; clock-names = "ext_clock";` 保活 `rk816-clkout2`，彻底解决移除 `clk_ignore_unused` 后 `ttyS4 Break interrupt` 导致的蓝牙失联；`sogou-bt-presenter` 改为平滑等待 `hci0` 就绪。
- **插电欠压卡死 & 离线充电彻底修复**：
  - `rk816_battery.c` 平滑充电改为步进调节电池充电电流（`CHRG_CUR_SEL`），不再把 `USB_CTRL_REG` 整机 `VBUS→VCC_SYS` 总输入限流卡死至 450 mA，杜绝高电量限充触发整机欠压花屏卡死。
  - 修复 U-Boot 早期内置 EVB FDT 无 RK816 节点导致跳过读取 `DATA18 (0xF2)` 的缓存缺陷，补齐内核 DTB 载入后重试与 MCU 8080 离线充电单帧同步。
- **扬声器功放 `gpio-5` 恢复满音量与 96 kHz 降噪**：为 `rk3308_codec.c` 补齐绑定 `"Playback"` 流的 `DAC` DAPM widget，使 `Speaker` 路由真正拉高 `gpio-5 (spk-con)`；`sogou-audio-dsp` 为 `96 kHz --nr on` 增加 96k↔48k RNNoise 降噪（底噪压制 `-61.6 dB`，`--nr off` 仍保留 30 kHz 超声无损），UI 录放自检加 `audio_mutex` 串行锁避免连续测试冲突。
- **极简模式 3 秒息屏断录修复**：移除 `sogou_minimal.c` 中会卡死 RK3308 VOP 的 `FBIOBLANK(FB_BLANK_POWERDOWN)`，并将 `/data` 挂载改为动态扫描 `PARTNAME=data`（兼容 `mmcblk0`/`mmcblk1`）。
- **灯效与退出震动收尾**：修复硬件自检灯效测试遗漏底部红灯（`key = 255`）；移除重启 / Loader / 极简模式的前置确认与 `80 ms` 预震脉冲，全系统统一仅保留断电/重启前最后一次单脉冲长震。

---

## [SE1A.261205.003] - 2026-12-05 (SogouOS 1.0)

### 核心修复与硬件底层
- **修复蓝牙 `ttyS4` 固件下载帧错误 (`Frame error / 0xfc20`)**：在设备树 `&uart4` 显式将 `SCLK_UART4` 时钟源锁定至 `xin24m`（24 MHz，`base_baud = 1500000` 零误差），彻底消除开机探测 `81.25 MHz` 与运行时 `24 MHz` 错配导致的蓝牙失联；同步修复 `sogou-bt-agent.service` 启动失败问题。
- **修复 `/etc/fw_env.config` 盘符漂移导致 `rauc status` 异常**：将 U-Boot 环境变量路径从硬编码 `/dev/mmcblk0` 改为稳定的分区标签 `/dev/disk/by-partlabel/uboot_env`，彻底免疫 `mmcblk0`/`mmcblk1` 枚举顺序变化。
- **修复插电卡死与离线充电判定**：
  - 在 `rk816_battery.c` 中将 `power_supply_changed()` 移出 `charge_lock` 锁外，仅在充电使能或限流档位实际变化时写寄存器，并在 UI HAL 线程中将 I2C 灯效写入移出主互斥锁，彻底杜绝插拔充电线界面卡死。
  - 改用 RK816 电池供电保持的 RTC 暂存寄存器标记干净关机，解决断电后 SoC `GRF_OS_REG0` 掉电清零及 `POR` 复位位导致的关机插电误开机问题，确保关机插电稳定进入离线充电模式。
- **修复屏幕偏色与还原原版 Loader 图标**：Linux 设备树恢复 `ST7796S MADCTL 0x1000140`（标准 RGB），Linux 界面恢复纯正 Pixel 蓝；U-Boot 24-bit BMP（含开机 Logo、充电动画及用户定稿的 Android Fastboot 风格四色麦克风 `LOADER` 图标）按 VOP Lite 通道补偿打包，实现 U-Boot 与 Linux 双端色彩完全准确。
- **消除剩余扬声器爆音与恢复硬件呼吸灯**：优化 RK3308B Rev-B 模拟偏置与功放使能时序；恢复 `key_led` 200 Hz PWM 录音呼吸灯 / 索尼式暂停双闪及 AW2015 硬件充电琥珀呼吸灯效。
- **关机震动精简**：移除 `sogou-shutdown-haptic.service` 及点击「关机」时的前置震动，仅保留断电前最后时刻 `sogou-final-haptic` 单次干脆长震（220 ms）。
- **WLAN 开机自动连接优化**：配置 `wifi.scan-rand-mac-address=no` 避免开机扫描阶段重置 MAC 影响自动回连。

### 界面交互、音频与极简模式
- **消除开机动画与主界面交替闪烁**：将 `BOOTANIM_WAIT_MAX_MS` 调整至 `8000 ms`，确保 `sogou-m3-ui` 严格等待 `sogou-bootanim` 退场完毕后再接管 `/dev/fb0`。
- **重做 Material Design 3 动效与跟手体验**：移除返回上一页时错误的二次回弹/重缩放动画；实现表盘↔状态卡、录音主界面↔录音设置、以及全系统左缘右滑返回的 1:1 实时跟手水平滑动动效，统一应用打开与返回曲线。
- **官方 Android 16 / Wear OS 6 风格 WLAN 设置页与经典键盘**：更名为「WLAN / 启用 WLAN」，新增「当前已连接」详情页（信号强度 dBm、频率、安全性、网络类型、IP、网关、DNS，以及「设备固定 MAC / 随机 MAC」切换与断开/忘记网络）；「可用网络」自动过滤已连接热点；恢复规整好用的经典迷你 QWERTY 密码键盘。
- **录音机规格与单人定向增益校准**：默认采样规格升级为 **96 kHz**（排序 `96k | 48k | 16k`），清晰标注「同时保存原始8麦（额外存一份 8 通道无损原声）」；在 DSP 中对顶部 AC107 双麦施加 `-18 dB` 增益对齐，消除单人定向电平顶格失真。
- **省电模式最低亮度**：省电模式开启时屏幕自动调至 **1%** 可见最低亮度。
- **极简模式 (`sogou-minimal`) 升级**：内置 16×16 点阵像素中文字库（全中文像素风界面）；录音期间 3 秒息屏省电后保持底部红色录音灯常亮（暂停双闪），随时直观确认录音状态。

---

## [SE1A.261205.002] - 2026-12-05 (SogouOS 1.0)

### 架构升级与优化
- **内核级 RK816 电池保护 (`rk816_battery.c`)**：将 `charge_control_end_threshold`（`80/90/98/100%`、`5%` 迟滞）、分段 `smooth_charge`（`450..1250 mA`）、AC+USB+DC 识别及连续 3 次 `<= 3%` 触发 `orderly_poweroff()` 全部内置到内核驱动，移除常驻 Python 守护 `sogou-battery-guard.service`。
- **C 原生灯效与线性/马达震动 (`libm3/hw_hal.c`)**：以 C 直接调用 `EVIOCSFF` 与 sysfs LED 替代每次按键 fork Python 脚本，提供 3 档区分明显的 ERM 震感（`轻 20ms / 中 42ms / 强 80ms`）。
- **RK3308 Cortex-A35 专属编译优化**：全量启用 `-march=armv8-a+crc+crypto -mtune=cortex-a35 -O3 -flto` 编译 LVGL SystemUI、各 App 插件、8 麦 DSP、RNNoise、开机动画与极简模式。
- **界面与功能打磨**：开机动画循环放缓至 `25 fps + 240 ms` 节奏停顿；控制中心亮度条置顶并支持长按磁贴直达设置二级页；应用列表「设置」置底；表盘集成 WLAN/蓝牙图标与电量百分比开关；录音机改为待机进入并支持左滑打开录音设置（场景、采样率、8 轨原声同录）；关于本机准确展示 `Debian 13.8 (Trixie)` 与完整内核信息。

### 问题修复
- **息屏睡死与极简模式卡死修复**：移除深休眠前的 `FBIOBLANK(FB_BLANK_POWERDOWN)` 防止与 VOP 死锁；重启/关机切为 `--no-block` + `TimeoutStopSec=3s`；U-Boot `sogou_mode=minimal` 严格一次性生效。
- **蓝牙与音频底层改进**：在 `hci_uart` `h5_btrtl_setup()` 增加 100 µs PM QoS；RK3308B Rev-B 模拟偏置空闲保活并移除开机测试音。

---

## [SE1A.261205.001] - 2026-12-05 (SogouOS 1.0)

### 新增功能
- **Wear OS 6 / Android 16 Material 3 Expressive 八大模块设置**：涵盖网络与互联网、已连接的设备（含蓝牙 6 位确认码配对弹窗及 USB 3+1 模式）、提示音和震动、显示（含 4–6 位圆形 PIN 锁屏与录音时永不锁屏）、存储空间分类统计、电池保护与预计续航、系统（NTP/手动时间、GitHub Releases 在线 OTA、独立 SSH/ADB 调试开关、硬件实验室）、关于本机。
- **单进程 PID 1 极简模式 (`极简模式`)**：单核 408 MHz 运行零依赖纯 C 程序 `/opt/sogou/sogou-minimal`，解绑闲置无线与 USB 驱动并硬件断电 AW2015 RGB，直录 8 通道 48 kHz/24-bit WAV，支持 3 秒息屏与 5 秒深休眠。
- **独立蓝牙 BLE 翻页笔应用 (`翻页笔`) 与 BlueALSA 蓝牙音频**：启用 `bluealsa.service`（A2DP/HFP），修复 `sogou-bt-presenter` 异步 D-Bus 注册。
- **双编译配置与 GitHub CI/CD**：`--profile debug`（可写 `ext4`，默认开 SSH/ADB）与 `--profile release`（只读 LZ4HC `EROFS`，默认关 SSH/ADB），支持 `SE1A.*` 标签自动构建发布。
- **深度低功耗优化**：开启 `ARM_PSCI_CPUIDLE`、`TEO` 调度、`schedutil` 调频，移除 `clk_ignore_unused`，开启 Wi-Fi 深度省电与 15 秒电池态自动深休眠。

### 问题修复
- 修复休眠插电时 AW2015 充电灯不亮、开机动画循环接缝与黑屏间隙、冷启动底噪嘶嘶声、休眠唤醒闪屏及 EROFS 下 RAUC `mark-good` 判定。

---

## [SE1A.261204.002] - 2026-12-04 (v4.2)

### 问题修复
- **蓝牙射频共存 (`RTL8723DS`)**：修补 `rtw8723x.c` 对未烧录 efuse 设定 `rf_board_option = 0x20`（蓝牙 RSSI 由 `-90 dBm` 恢复至 `-2 dBm`，提升 88 dB）并固定 Wi-Fi MAC `02:53:04:06:33:08`。
- **无线 RAUC A/B OTA 就绪**：补齐 `rauc-service` 与 D-Bus 激活，初始化 `BOOT_B_LEFT=0`。
- **关机异响与交互细节**：新增功放关机静音补丁、双击亮屏（无唤醒震动 + 200 ms 背光渐亮）、索尼式暂停红灯双闪、8 麦物理几何 DOA 校准及手表级大字号排版；默认 USB 改为 `MTP + ADB`（移除默认 NCM 网卡）。

---

## [SE1A.261204.001] - 2026-12-04 (v4.0 / v4.1)

### 问题修复
- **彻底真关机**：修复 `drivers/mfd/rk808.c` 关机条件反转并禁用 `dw_wdt`，消除关机 30 秒后幽灵重启。
- **防误触手势仲裁与 Material Symbols 图标**：实现 `lv_indev` OS 级滑动锁（>12px 锁定防误触），修正 `KEY_MODE`/`KEY_MICMUTE` 按键映射，集成 42 个官方 Google `MaterialSymbolsRounded` 矢量图标与独立 50 FPS `sogou-bootanim` 播放器，并在 ASan+UBSan 压测下清零 UI 崩溃。

---

## [SE1A.261203.003] - 2026-12-03 (v3.0)

### 新增功能
- **RAUC A/B 双槽分区架构**：12 分区 GPT + 冗余 CRC32 U-Boot 环境变量 + 零丢失回滚启动脚本。
- **模块化 Wear OS 6 SystemUI 与 `dlopen` 应用插件**：`libsogou_m3.so`（LVGL 9.2）+ 独立动态插件、Google 风格四色麦克风开机动画、Android Fastboot 风格 `LOADER` 界面及 7 套 Material 3 离线充电画面。
- **8 麦实时音频 DSP 引擎 (`sogou-audio-dsp`)**：GCC-PHAT 声源定位 + 延迟求和波束成形 + RNNoise v0.2（真实中文语音 SI-SDR +9~10 dB）+ 噪声门控 AGC + 自动场景识别。

---

## [SE1A.261203.002] - 2026-12-03 (v2.0)

### 新增功能
- Linux 6.12.69 全硬件点亮：USB CDC-NCM 免驱调试、AW2015（ID `0x09`）RGB 驱动、全 3 张声卡（RK3308B 扬声器 + 6 麦 PDM + 顶部 2 麦 AC107 PDM 桥接）、5 颗 SARADC 实体按键校准、RTL8723DS Wi-Fi 扫描、`gpio-vibrator` 及电源键策略。

---

## [SE1A.261203.001] - 2026-12-03 (v1.0)

### 新增功能
- 完成搜狗 E1 (RK3308B) Debian 13 (Trixie) + Linux 6.12.69 BSP LTS + U-Boot `next-dev` 首次启动，全程保留原厂 eMMC IDB（`DDR V1.29 + Boot1`）与 `trust` 不动。
- 修复原厂 Loader 持续震动痛点（静默 `GPIO0_C0` 马达、点亮 `GPIO0_A7` 录音红灯、解除 32 MiB 读取限制），实现 Windows 原生 `rockusb.sys` 安全刷机工具（硬拦截 IDB 写入）。

---

## [v0.0.0] - 2026-12-03 (原厂出厂恢复包)

### 新增功能
- 提供经隐私脱敏并全量 SHA256 校验的原厂 RK3308B 固件恢复包（`sogou-e1-stock-factory-v0.0.0.tar.zst`），支持一键安全回滚至原厂系统且不触碰 IDB。
