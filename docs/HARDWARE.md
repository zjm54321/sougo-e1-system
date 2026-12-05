# Sogou E1 (RK3308B) 硬件支持与引脚映射

本文档基于仓库内实际生效的设备树 [`bsp/kernel/dts/rk3308-sogou-e1.dts`](../bsp/kernel/dts/rk3308-sogou-e1.dts)、内核配置 [`bsp/kernel/config/sogou-e1.fragment`](../bsp/kernel/config/sogou-e1.fragment)、内核补丁 [`bsp/kernel/drivers/`](../bsp/kernel/drivers/)、DSP 引擎 [`packages/dsp/sogou_audio_dsp.c`](../packages/dsp/sogou_audio_dsp.c) 以及 U-Boot 补丁 [`bsp/uboot/patches/`](../bsp/uboot/patches/) 整理，所有寄存器地址、GPIO 编号与驱动状态均可直接溯源。

---

## 1. 硬件总览表

| 子系统 | 芯片 / 型号 | 总线 / 接口 | 驱动 / 内核配置 | 状态 |
| --- | --- | --- | --- | --- |
| **SoC** | Rockchip RK3308B（4× Cortex-A35） | — | `rockchip,rk3308`（OPP 最高 1.296 GHz） | 已支持 |
| **内存 (RAM)** | 512 MiB DDR | — | 可用 `0x00200000` + `0x1fe00000`；CMA 8 MiB；ramoops 960 KiB | 已支持 |
| **存储 (eMMC)** | 32 GB 级 eMMC（`60,620,800` 扇区） | `&emmc` 8-bit HS200 1.8V | `dwmmc_rockchip` | 已支持 |
| **显示屏 (LCD)** | 320×320 ST7796S（MCU-8080 8-bit） | `&vop` + `&rgb` + `&pwm1` | `rockchip_drm` / `rockchip_rgb`（无 `fbcon`） | 已支持 |
| **触摸屏** | Sitronix ST1633i | `i2c2` @ `0x55`（100 kHz） | `st1232`（`CONFIG_TOUCHSCREEN_ST1232=y`） | 已支持 |
| **麦克风阵列** | 6× 主板 PDM + 2× 顶部麦（经 AC107 桥接） | `&pdm_8ch` + `i2c1` @ `0x36` | `rockchip-pdm` (`hw:1,0`) + `snd-soc-ac107` / 用户态 I2C 初始化 | 已支持（见 §4） |
| **音频 Codec & 功放** | RK3308B Rev-B 内置 Codec + 外置 PA | `&i2s_8ch_2` + `&acodec` | `rk3308_codec` + `rockchip_multicodecs` (`hw:0,0`) | 已支持 |
| **Wi-Fi** | Realtek RTL8723DS | `&sdio` 4-bit 50 MHz | `rtw88_8723ds`（`CONFIG_RTW88_8723DS=m`） | 已支持 |
| **蓝牙 (BT)** | Realtek RTL8723DS（与 Wi-Fi 共存） | `&uart4`（RTS/CTS, serdev） | `hci_uart` / `realtek,rtl8723ds-bt` + 51B UART 配置 | 已支持 |
| **PMIC & 电量计** | Rockchip RK816 | `i2c1` @ `0x1a`（400 kHz） | `rk808` MFD + `rk816_battery` + `rk805_pwrkey` + RTC | 已支持 |
| **RGB 状态灯** | Awinic AW2015 / AW2013 兼容变体 | `i2c2` @ `0x45` | `leds-aw2013`（放行 Chip ID `0x09`） | 已支持 |
| **录音键红灯** | 单色 LED（PWM 模拟） | `GPIO0_A7` | `pwm-gpio` + `pwm-leds`（`key_led`） | 已支持 |
| **震动马达** | ERM 线性/偏心震动马达 | `GPIO0_C0` | `gpio-vibrator`（evdev `FF_RUMBLE`） | 已支持 |
| **物理按键** | 5× 阶梯电阻按键 + 1× 电源键 | `saradc` ch1 + RK816 | `adc-keys`（含防抖补丁）+ `rk805_pwrkey` | 已支持 |
| **USB 接口** | USB 2.0 OTG（仅外设模式） | `&usb20_otg` (`dwc2`) | ConfigFS Gadget（MTP / UAC2 / ADB / NCM） | 已支持 |
| **环境光传感器 (ALS)** | **无硬件搭载** | — | — | **不存在** |

---

## 2. SoC、内存与存储

- **处理器**：Rockchip RK3308B（AArch64 四核 Cortex-A35）。设备树开启了 `opp-1200000000`（1.20 GHz）和 `opp-1296000000`（1.296 GHz）高频档位，由 RK816 `DCDC_REG1`（`vdd_core`，0.7125 V–1.45 V）供电；`&dmc` 保持禁用。
- **内存布局**：
  - 物理内存 512 MiB，内核可用区为 `0x00200000` 起始、长度 `0x1fe00000`（510 MiB，低端 2 MiB 留给固件/ATF）。
  - 保留内存：SoC 默认 `ramoops` 保留区位于 `0x110000`（960 KiB）；CMA 共享 DMA 池配置为 `8 MiB`（`CONFIG_CMA_SIZE_MBYTES=8`）。
  - 运行时启用 `zramswap`（`zstd` 压缩，占用物理内存 50%，见 [`system/rootfs/overlay/etc/default/zramswap`](../system/rootfs/overlay/etc/default/zramswap)）。
- **eMMC 存储**：
  - 挂载于 `&emmc`，8-bit 总线、`mmc-hs200-1_8v`、`non-removable`，I/O 电源由 `vcc_1v8` 提供。
  - 固定物理扇区数：`60,620,800`（512 B/扇区，约 28.9 GiB），用于 GPT 几何与刷机安全校验。
- **温控与看门狗**：
  - `&tsadc` 启用硬件过温关机（`hw-tshut-mode=0`, `hw-tshut-polarity=1`）。
  - `&wdt` 在设备树中明确禁用，且 systemd 配置 `RuntimeWatchdogSec=off` / `RebootWatchdogSec=off`（[`90-watchdog.conf`](../system/rootfs/overlay/etc/systemd/system.conf.d/90-watchdog.conf)），确保电池供电设备在关机后不会被看门狗异常拉起。
- **调试串口**：`fiq_debugger` 启用（`earlycon=uart8250,mmio32,0xff0c0000 console=ttyFIQ0`）。

---

## 3. 显示屏（ST7796S MCU-8080）与触摸屏（ST1633i）

### 3.1 320×320 ST7796S MCU-8080 LCD
- **接口与引脚复用**：通过 `&vop` + `&rgb` 的 8-bit MCU-8080 并行接口驱动，`bus-format = <0x101c>`（8 bpc），物理可视尺寸 `32 × 34 mm`。
- **关键引脚优化**：`e1_lcdc_8bit` 仅申请 `GPIO1_A0..A7` 与 `GPIO1_B0..B3`（8 位数据 + 控制线），将未使用的 LCD `d8..d17` 引脚让出给 `i2s_8ch_1` mode1。
- **时序与复位**：
  - 像素时钟 `7,079,400 Hz`，分辨率 `320×320`，`hback-porch=10 / hfront-porch=5 / hsync-len=10`，`vback-porch=10 / vfront-porch=5 / vsync-len=7`。
  - VOP MCU 时序：`mcu-pix-total=9`、`mcu-cs-pst=1`、`mcu-cs-pend=8`、`mcu-rw-pst=2`、`mcu-rw-pend=5`、`mcu-hold-mode=1`。
  - 复位引脚：`GPIO0_C4`（低有效）；面板无独立 `enable-gpio`，因此通过 [`bsp/kernel/drivers/rockchip-rgb-optional-enable.patch`](../bsp/kernel/drivers/rockchip-rgb-optional-enable.patch) 将 `rockchip_rgb.c` 的 `enable` GPIO 改为可选。
- **背光控制**：`pwm-backlight` 挂接 `&pwm1`（周期 `25,000 ns` = 40 kHz），17 级亮度表 `0..255`，默认最高档（索引 16）。
- **零黑屏交接**：内核关闭 `CONFIG_FRAMEBUFFER_CONSOLE`，配合 [`bsp/kernel/drivers/rockchip-drm-fbdev-preserve-logo.patch`](../bsp/kernel/drivers/rockchip-drm-fbdev-preserve-logo.patch) 在提交 `/dev/fb0` 前将 U-Boot 渲染的 DRM Logo 平面直接拷贝到 fbdev 缓冲区，消除启动黑屏闪烁。

### 3.2 ST1633i 电容触摸屏
- 挂接 `i2c2`（100 kHz）地址 `0x55`，兼容串 `sitronix,st1633i`，由内核 `st1232` 驱动接管，分辨率 `320×320`，支持 `wakeup-source`。
- **供电与控制引脚**：
  - 电源使能：`GPIO0_B5`（`ctp-pwr-en` GPIO hog，常高）。
  - 中断引脚：`GPIO2_A4`（`IRQ_TYPE_EDGE_FALLING`，上拉）。
  - 复位引脚：`GPIO2_A5`（低有效）。由于 Linux 6.12 `st1232.c` 实际读取无名 `gpios` 属性而非 `reset-gpios`，设备树同时提供了 `gpios` 与 `reset-gpios`。

---

## 4. 音频子系统：8 麦克风阵列与内置 Codec

### 4.1 6×PDM + 2×AC107 PDM 桥接 8 麦阵列
- **物理拓扑与 ALSA 声道顺序**（参见 [`packages/dsp/sogou_audio_dsp.c`](../packages/dsp/sogou_audio_dsp.c) 与 [`system/rootfs/overlay/etc/sogou/mic_geometry.json.example`](../system/rootfs/overlay/etc/sogou/mic_geometry.json.example)）：
  - **通道 0–5（主板 6 颗 PDM 硅麦）**：直连 `&pdm_8ch`（`pdm_m2_clk` + `sdi0..sdi3`），以三对左右对称布局（上/中/下，±17 mm × {+28, 0, −28} mm）排列。
  - **通道 6–7（机身顶部 2 颗主麦）**：经由 `i2c1` 地址 `0x36` 的 **Allwinner AC107** 立体声 ADC 芯片，以 PDM 桥接模式汇入 `&pdm_8ch` 的第 4 条数据线，统一在 ALSA 声卡 **`rockchip,pdm-mic-array`（`hw:1,0`）** 上作为 8 声道 `S32_LE`（或 `S24_3LE`）同步采集。
  - 麦克风偏置电源由 GPIO hog `GPIO2_B0`（`mic-bias`，常高）控制；I2C 上电使能由 `GPIO0_B0`（`i2c-pdn`，常高）控制。
- **AC107 两种访问路径说明**：
  1. **实际生产采集路径（已验证）**：`packages/dsp/sogou_audio_dsp.c` 与 `packages/minimal/sogou_minimal.c` 直接通过 `/dev/i2c-1` (`I2C_SLAVE_FORCE`, `0x36`) 写入 9 组寄存器配置（`0x13 = 0xa0` 对应 48 kHz 或 `0x50` 对应 96 kHz，以及 `0x60/0x20/0x30/0x36/0x59/0x61/0xa4/0xa9`），使 AC107 输出同步 PDM 流并由 `hw:1,0` 一次性采集全部 8 通道。
  2. **内核驱动与 I2S1 候选节点**：仓库移植了 Linux 6.12 `snd-soc-ac107` 模块（[`bsp/kernel/drivers/ac107/`](../bsp/kernel/drivers/ac107/)）并在设备树中定义了 `ac107-sound`（挂接 `&i2s_8ch_1` mode1：`GPIO1_B4/B5/B7/C5`）。如 [`bsp/kernel/dts/README.md`](../bsp/kernel/dts/README.md) 明确记录，该 I2S1 串行引脚映射尚未经过硬件飞线/连通性验证，生产录音链路以 `hw:1,0` 的 8 通道 PDM 桥接为准。

### 4.2 RK3308B Rev-B 内置 Codec 与外置扬声器功放
- **接口与声卡**：`&acodec` 挂接 `&i2s_8ch_2`，经 `rockchip,multicodecs-card` 注册为 **`rockchip,rk3308-acodec`（`hw:0,0`）**，支持扬声器与耳机路由（`rockchip,hp-jack-reversed`）。
- **功放控制引脚**：
  - 扬声器 PA 使能：`GPIO0_A5`（高有效，`spk-con-gpios`）。
  - 耳机通道控制：`GPIO0_A1`（高有效，`hp-con-gpios`）。
  - 上下电防爆音时序：`pre-power-on-delay-ms = 80`，`post-power-down-delay-ms = 50`。
- **关键内核补丁**：
  - [`bsp/kernel/drivers/rk3308-codec-allow-ver-b.patch`](../bsp/kernel/drivers/rk3308-codec-allow-ver-b.patch)：解除上游驱动对芯片 ID `0x3308`（Rev-B）的拒绝；实现 Rev-B VCM 电容冷启动单次预充并保持、HPMIX 50 µs 复位脉冲、`DAC_ANALOG` 统一 DAPM 上下电时序、HPOUT 增益斜坡渐变与数字 CIC 增益淡入淡出，消除播放启停爆音。
  - [`bsp/kernel/drivers/rockchip-multicodecs-shutdown-mute.patch`](../bsp/kernel/drivers/rockchip-multicodecs-shutdown-mute.patch)：在系统关机时先拉低 `spk_ctl_gpio` 和 `hp_ctl_gpio` 并延时 40 ms，避免 PMIC 断电瞬间功放产生破音。

---

## 5. 无线连接：RTL8723DS Wi-Fi / 蓝牙共存

### 5.1 Wi-Fi（SDIO + `rtw88_8723ds`）
- 挂接 `&sdio`（4-bit 总线、最高 50 MHz、`cap-sdio-irq`、`keep-power-in-suspend`）。
- **控制引脚**：
  - 复位 / 上电：`GPIO0_A2`（低有效，`sdio-pwrseq`，上电后延时 200 ms）。
  - 唤醒主机中断：`GPIO0_A0`（高有效，`WIFI,host_wake_irq`）。
- **空白 eFuse 修复与 BT 共存**（[`bsp/kernel/drivers/rtw88-8723x-unprogrammed-efuse.patch`](../bsp/kernel/drivers/rtw88-8723x-unprogrammed-efuse.patch)）：
  - E1 机身 RTL8723DS 的部分 eFuse 字节为未编程状态（`0xff`）。补丁将未编程的 `rf_board_option` 与 `crystal_cap` 回退为 `0x20`，将 `bt_setting` 回退为 `0x01`（启用单天线 Wi-Fi/BT 共存配置），并在读取到无效 MAC 时赋予固定本地管理 MAC `02:53:04:06:33:08`。
  - 固件取自 `linux-firmware` 的 `rtw88/rtw8723d_fw.bin`。

### 5.2 蓝牙（UART4 Serdev + 51 字节板级 UART 配置）
- **驱动模型**：设备树禁用旧式 `wireless-bluetooth` (`rfkill-bt`) 节点，改为在 `&uart4`（启用硬件流控 `uart-has-rtscts`）下挂接内核原生 serdev 子节点 **`realtek,rtl8723ds-bt`**（`CONFIG_BT_HCIUART_SERDEV=y`、`CONFIG_BT_HCIUART_RTL=y`）。
- **控制引脚**：
  - 蓝牙使能：`GPIO4_B3`（高有效）。
  - 唤醒主机：`GPIO4_B4`（高有效）。
- **51 字节板级 UART 配置**：通用 `linux-firmware` 自带的 10 字节 `rtl8723d_config.bin` 与 E1 UART 流控/波特率不匹配。仓库在 [`system/rootfs/overlay/usr/lib/firmware/rtlbt/rtl8723d_config`](../system/rootfs/overlay/usr/lib/firmware/rtlbt/rtl8723d_config) 固定存放经验证的 **51 字节**板级配置，并在构建 rootfs 时校验字节长度后软链为 `rtl_bt/rtl8723ds_config.bin`。
- **蓝牙音频与外设能力**：`bluealsa` 注册 `a2dp-source` / `a2dp-sink` / `hfp-hf` / `hfp-ag` / `hsp-hs`（支持 mSBC 16 kHz 麦克风），`sogou-bt-presenter` 提供纯 BLE HOGP 键盘与媒体控制服务（蓝牙设备类 `Class = 0x20041C`）。

---

## 6. 电源管理：RK816 PMIC 与电池保护

### 6.1 电源树与电池参数
- **PMIC 芯片**：Rockchip RK816，挂接 `i2c1`（400 kHz）地址 `0x1a`，中断引脚 `GPIO0_A6`（低有效，上拉），配置为 `rockchip,system-power-controller` 与 `wakeup-source`，关联 `&u2phy` 作为 USB 插入检测 `extcon`。
- **稳压输出（Regulators）**：
  - `DCDC_REG1` (`vdd_core`)：0.7125–1.45 V（CPU 核心，休眠关闭）
  - `DCDC_REG2` (`vdd_logic`)：0.7125–1.45 V（逻辑供电，休眠保持 1.0 V）
  - `DCDC_REG3` (`vcc_ddr`)：DDR 供电（常开）
  - `DCDC_REG4` (`vcc_io`)：3.3 V（休眠降至 3.0 V）
  - `LDO_REG1` (`vcc_1v8_codec`) / `LDO_REG2` (`vcc_1v8`)：1.8 V（休眠保持）
  - `LDO_REG3` (`vdd_10`)：1.0–1.8 V；`LDO_REG5` (`vccio_3v3`)：1.8–3.3 V（休眠关闭）
  - 另含 `vccio_sd`（`GPIO0_B7` 切换 1.8 V / 3.3 V）。
- **电芯与电量计参数**：设计容量 `2100 mAh`（`design_qmax = 2310`）、内阻 `110 mΩ`、采样电阻 `10 mΩ`、最大充电电压 `4350 mV`、最大输入电流 `2000 mA`、最大充电电流 `1800 mA`、关机阈值 `3500 mV`、21 点 OCV 曲线（`3547 mV..4305 mV`）。

### 6.2 充电保护与安全关机补丁
- **内核原生电荷上限与阶梯平滑充电**（[`bsp/kernel/drivers/rk816-battery-charge-protect.patch`](../bsp/kernel/drivers/rk816-battery-charge-protect.patch)，应用于 Linux `drivers/power/supply/rk816_battery.c`）：
  - `battery/charge_control_end_threshold` 接受 **50..100%**，默认 **90%**；达到上限时清除 `CHRG_EN`，仅停止电芯充电，保持外部输入向 `VCC_SYS` 供电。电量降至上限减 **5%** 时恢复充电；设置 **100%** 时取消人为上限。UI 通过原生 sysfs 写入策略，无用户态常驻电池守护进程。
  - 外部供电状态同时检测 `usb_in`、`ac_in` 与 `dc_in`；当 USB/AC/DC 均断开时恢复 `CHRG_EN`，避免下次接线无法充电。达到上限后电池状态报告为 `Not charging`。
  - `battery/smooth_charge` 接受 `0` / `1`，默认开启；内核监测工作队列按电量与温度设置输入限流：**<10%**、**≥85%** 或 **≥42°C** 时 **450 mA**，**75..84%** 时 **850 mA**，其余情况 **1250 mA**。关闭平滑充电后，AC/DC 使用配置的输入电流，USB 使用 **450 mA**。
  - 过放保护同样位于内核：仅在 USB/AC/DC 均不在线时，连续 **3 次**监测满足电量 **≤3%** 且平均电压 **<3450 mV**，调用 `orderly_poweroff(true)` 安全关机；条件不再满足时清零计数。
- **彻底关机修复**（[`bsp/kernel/drivers/rk816-power-off-prepare.patch`](../bsp/kernel/drivers/rk816-power-off-prepare.patch)）：
  - 将 RK816 关机迁移至可睡眠的 `SYS_OFF_MODE_POWER_OFF_PREPARE` 回调，在 `syscore_shutdown` 前通过 I2C 正确屏蔽/清除 RK808 兼容 RTC 中断寄存器并写入 `RK816_DEV_CTRL_REG` `DEV_OFF`，同时保留电源键和 USB 插拔唤醒。

---

## 7. 指示灯、震动马达与物理按键

### 7.1 RGB 指示灯（AW2015 / AW2013）与录音键红灯
- **机身 RGB 状态灯**：挂接 `i2c2` 地址 `0x45`，包含 `red` / `green` / `blue` 三个通道（单通道上限 `15 mA`）。
  - 内核通过 [`bsp/kernel/drivers/leds-aw2013-allow-aw2015-id.patch`](../bsp/kernel/drivers/leds-aw2013-allow-aw2015-id.patch) 放行芯片 ID `0x09`（兼容 E1 实装 AW2013 变体），U-Boot 离线充电驱动同时兼容 ID `0x31`（AW2015）、`0x09` 与 `0x33`，呈现琥珀色呼吸（充电中）与翡翠绿常亮（≥90% 满电）。
- **录音键单色红灯 (`key_led`)**：连接 `GPIO0_A7`（高有效），内核通过 `pwm-gpio` + `pwm-leds` 暴露为 `/sys/class/leds/key_led`（周期 5 ms，最大亮度 255，默认关闭）。
  - 在 U-Boot `rk_board_init` 中默认拉低关闭，进入 RockUSB Loader 模式时主动点亮以提示刷机状态。

### 7.2 震动马达（ERM）
- 连接 `GPIO0_C0`（高有效），内核通过 `gpio-vibrator` 暴露为标准 evdev 力反馈设备（`EV_FF` / `FF_RUMBLE`）。
- U-Boot 在早期初始化即拉低 `GPIO0_C0` 防止乱震；常规开机时于 `rk_board_late_init` 触发 180 ms 开机震动提示，离线充电入口则自动跳过震动。

### 7.3 物理按键映射
- **电源键 (`KEY_POWER`)**：由 RK816 PMIC `pwrkey` 提供，支持唤醒、息屏/亮屏、长按电源菜单。
- **5 枚 SARADC 阶梯按键**（`&saradc` 通道 1，`1.8 V` 参考电压，20 ms 轮询，`keyup-threshold = 1.8 V`）：
  - [`bsp/kernel/drivers/adc-keys-debounce.patch`](../bsp/kernel/drivers/adc-keys-debounce.patch) 增加连续两次相同采样确认机制，消除按下/松开电压爬坡瞬间的误触键码。

  | 按键标签 | Linux 键码 | 触发电压阈值 | 常见用途（完整系统 / 极简模式 / 翻页笔） |
  | --- | --- | --- | --- |
  | `mode` | `KEY_MODE` (`373`) | `1,130,000 µV` | 模式切换 / 极简模式打标 / 翻页笔黑屏 (`B`) |
  | `play` | `KEY_PLAY` (`207`) | `901,000 µV` | 录音启停与暂停 / 翻页笔放映 (`F5`) |
  | `micmute` | `KEY_MICMUTE` (`248`) | `624,000 µV` | 降噪切换 / 极简模式停止落盘 / 翻页笔退出 (`Esc`) |
  | `vol-down` | `KEY_VOLUMEDOWN` (`114`) | `300,000 µV` | 音量减 / 极简菜单关机 / 翻页笔下一页 (`PageDown`) |
  | `vol-up` | `KEY_VOLUMEUP` (`115`) | `18,000 µV` | 音量加 / 极简菜单回完整系统 / 翻页笔上一页 (`PageUp`) |
- 另有按键板电源/使能 GPIO hog `GPIO2_A7`（`key-pdn`，常高）。

---

## 8. 明确不存在的硬件

- **无环境光传感器（ALS）**：搜狗 E1 硬件及 `i2c1` / `i2c2` 总线上均未配备任何光线传感器芯片，因此系统不提供自动环境光调光功能；屏幕亮度由用户手动调节，并受低电量守护（25% 上限）与自动息屏超时控制。
- **无 SD 卡槽与 HDMI/显示扩展接口**：存储完全依赖板载 8-bit eMMC，显示输出仅限板载 320×320 MCU-8080 屏幕。
- **USB 仅支持外设模式 (`dr_mode = "peripheral"`)**：`&usb20_otg` 仅用于 USB Device Gadget 与 RockUSB 刷机，不支持 USB Host 外接设备。
