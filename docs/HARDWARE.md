# 搜狗 E1（RK3308B）硬件支持与引脚映射

本文档基于板级清单 [`board/rk3308-e1.toml`](../board/rk3308-e1.toml)、设备树 [`bsp/kernel/dts/rk3308-e1.dts`](../bsp/kernel/dts/rk3308-e1.dts)、内核配置 [`bsp/kernel/config/e1.fragment`](../bsp/kernel/config/e1.fragment)、7 组内核补丁 [`bsp/kernel/patches/`](../bsp/kernel/patches/)、音频核心 [`crates/rec-core/`](../crates/rec-core/) 及主线 U-Boot 补丁 [`bsp/uboot-mainline/patches/`](../bsp/uboot-mainline/patches/) 整理。

---

## 1. 硬件总览

| 子系统 | 芯片 / 型号 | 总线 / 接口 | 驱动 / 配置 | 状态 |
| --- | --- | --- | --- | --- |
| **SoC** | Rockchip RK3308B（4× Cortex-A35） | — | `rockchip,rk3308`（OPP 最高 1.296 GHz） | 已支持 |
| **内存 (RAM)** | 512 MiB DDR | — | 可用 `0x00200000` + `0x1fe00000`；CMA 8 MiB；ramoops 960 KiB | 已支持 |
| **存储 (eMMC)** | 32 GB 级 eMMC（`60,620,800` 扇区） | `&emmc` 8-bit HS200 1.8V | `dwmmc_rockchip` | 已支持 |
| **硬件看门狗** | RK3308 DesignWare WDT | `&wdt`（`dw_wdt`） | U-Boot `booti` 前武装 60s；Linux + `system-server` 喂狗与 `'V'` 关门 | 已支持 |
| **显示屏 (LCD)** | 320×320 ST7796S（MCU-8080 8-bit） | `&vop` + `&rgb` + `&pwm1` | `rockchip_drm` / `rockchip_rgb`（DRM Logo 直通 `/dev/fb0`） | 已支持 |
| **触摸屏** | Sitronix ST1633i | `i2c2` @ `0x55`（100 kHz） | `st1232`（`vcc_touch` 电源管理） | 已支持 |
| **麦克风阵列** | 6× 主板 PDM + 2× 顶部麦（经 AC107 桥接） | `&pdm_8ch` + `i2c1` @ `0x36` | `rockchip-pdm` + 用户态 I2C1 初始化（候选 `snd-soc-ac107`） | 已支持（见 §5） |
| **音频 Codec & 功放** | RK3308B Rev-B 内置 Codec + 外置 PA | `&i2s_8ch_2` + `&acodec` | `rk3308_codec` + `rockchip_multicodecs` | 已支持 |
| **Wi-Fi** | Realtek RTL8723DS | `&sdio` 4-bit 50 MHz | `rtw88_8723ds`（`m`） | 已支持 |
| **蓝牙 (BT)** | Realtek RTL8723DS（与 Wi-Fi 共存） | `&uart4`（RTS/CTS, serdev） | `hci_uart` / `realtek,rtl8723ds-bt` + 51B 配置 | 已支持 |
| **PMIC & 电量计** | Rockchip RK816 | `i2c1` @ `0x1a`（400 kHz） | `rk808` MFD + `rk816_battery` + `rk805_pwrkey` + RTC | 已支持 |
| **RGB 状态灯** | Awinic AW2015 / AW2013 兼容变体 | `i2c2` @ `0x45` | `leds-aw2013`（支持 Chip ID `0x09`） | 已支持 |
| **录音键红灯** | 单色 LED（PWM 模拟） | `GPIO0_A7` | `pwm-gpio` + `pwm-leds`（`key_led`） | 已支持 |
| **震动马达** | ERM 偏心震动马达 | `GPIO0_C0` | `gpio-vibrator` | 已支持 |
| **物理按键** | 5× 阶梯电阻按键 + 1× 电源键 | `saradc` ch1 + RK816 | `adc-keys`（双采样防抖）+ `rk805_pwrkey` | 已支持 |
| **USB 接口** | USB 2.0 OTG（外设模式） | `&usb20_otg` (`dwc2`) | ConfigFS Gadget（Charge / MTP / UAC2 + ADB） | 已支持 |

---

## 2. Linux 6.12 内核 7 组子系统补丁

内核板级适配按子系统整理为 [`bsp/kernel/patches/`](../bsp/kernel/patches/) 下的 7 个补丁：

| 补丁文件 | 核心改动 |
| --- | --- |
| [`01-input-adc-keys-debounce.patch`](../bsp/kernel/patches/01-input-adc-keys-debounce.patch) | `adc-keys.c`：连续两次相同采样确认，确保按键键码稳定 |
| [`02-led-aw2015-id.patch`](../bsp/kernel/patches/02-led-aw2015-id.patch) | `leds-aw2013.c`：放行 E1 实装 AW2015/AW2013 变体芯片 ID `0x09` |
| [`03-audio-rk3308b-speaker.patch`](../bsp/kernel/patches/03-audio-rk3308b-speaker.patch) | `rk3308_codec.c` & `rockchip_multicodecs.c`：支持 Rev-B（`0x3308`）、DAPM 编排与关机功放静音 |
| [`04-power-rk816-pmic-and-battery.patch`](../bsp/kernel/patches/04-power-rk816-pmic-and-battery.patch) | `rk808.c` & `rk816_battery.c`：真关机（写 `DATA18=0x5a`）、充电上限、阶梯限流与过放安全关机 |
| [`05-power-suspend-touch-sdio.patch`](../bsp/kernel/patches/05-power-suspend-touch-sdio.patch) | `st1232.c` & `sdio.c`：触摸屏 `vcc_touch` 休眠断电与复位校准、SDIO 休眠卸载与唤醒重枚举 |
| [`06-display-mcu-panel-and-logo.patch`](../bsp/kernel/patches/06-display-mcu-panel-and-logo.patch) | `rockchip_rgb.c` & `rockchip_drm_fbdev.c`：支持可选 `enable-gpio` 面板、保留启动 DRM Logo 至 `/dev/fb0` |
| [`07-wireless-rtl8723ds-efuse-and-uart4.patch`](../bsp/kernel/patches/07-wireless-rtl8723ds-efuse-and-uart4.patch) | `clk-rk3308.c` & `rtw8723x.c`：导出 `SCLK_UART4_SRC`/`SCLK_UART4_MUX` 锁定 24 MHz；补齐未编程 eFuse 与 BT 共存参数 |

---

## 3. SoC、内存、存储与看门狗（`dw_wdt`）

- **处理器**：RK3308B 四核 Cortex-A35，启用 `1.20 GHz` 与 `1.296 GHz` 高频档位（`vdd_core` 0.7125–1.45 V），默认 `schedutil` + `ARM_PSCI_CPUIDLE`（`TEO`）。
- **内存**：物理 512 MiB，内核可用 `0x00200000` + `0x1fe00000`（510 MiB）；`ramoops` 960 KiB（`0x110000`），CMA 8 MiB；运行时启用 `zram` 压缩交换。
- **eMMC**：`&emmc` 8-bit HS200 1.8V，固定 `60,620,800` 扇区（约 28.9 GiB）。
- **温控与看门狗**：`&tsadc` 启用硬件过温关机；**`&wdt`（`dw_wdt`）**在 U-Boot `booti` 前武装 60 秒超时，由 Linux 与 `system-server` 接管心跳喂狗并在主动关机/休眠前写入 `'V'` 魔术关闭，兼顾内核挂死自动回滚与电池设备关机静默。
- **调试串口**：`fiq_debugger`（`ttyFIQ0`，`0xff0c0000`）用于内核早期诊断输出。

---

## 4. 显示屏（ST7796S）与触摸屏（ST1633i）

- **ST7796S MCU-8080 LCD（320×320）**：挂接 `&vop` + `&rgb` 8-bit 并口（`bus-format = <0x101c>`，标准真色 `MADCTL = 0x48`，可视尺寸 `32 × 34 mm`）；`e1_lcdc_8bit` 仅占 `GPIO1_A0..A7` 与 `GPIO1_B0..B3`，将 `d8..d17` 引脚留给 `i2s_8ch_1`。复位 `GPIO0_C4`（低有效），像素时钟 `7,079,400 Hz`，背光 `&pwm1`（40 kHz，17 级）；通过 `06-display-mcu-panel-and-logo.patch` 将启动 DRM Logo 直接拷贝至 `/dev/fb0` 供 `bootanim` 与 `system-ui` 平滑接管。
- **ST1633i 电容触摸屏**：`i2c2@0x55`（100 kHz），`st1232` 驱动；供电由 `vcc_touch`（`GPIO0_B5`，高有效）管理，中断 `GPIO2_A4`（下降沿），复位 `GPIO2_A5`（低有效）；休眠时清除触点与 PM QoS 并断电，唤醒后重新校准。

---

## 5. 音频：8 麦克风阵列与内置 Codec

### 5.1 6×PDM + 2×AC107 8 麦阵列
物理坐标定义于 [`board/rk3308-e1.toml`](../board/rk3308-e1.toml)（PDM 包络 `92.1 × 32.0 mm`），采集声卡按 `pdm` 动态发现：

| 通道 | 类型 | 板级坐标 `(x, y, z)` mm | 标定状态 | 通路 |
| --- | --- | --- | --- | --- |
| `0..5` | PDM | `(92.1,32)`, `(46.9,32)`, `(0,32)`, `(0,0)`, `(46.9,0)`, `(92.1,0)` | 已实测 | `&pdm_8ch`（`pdm_m2_clk` + `sdi0..sdi3`） |
| `6..7` | AC107 | `(35.0, 44.0, 0.0)` / `(57.0, 44.0, 0.0)` | 占位近似值 | 顶部主麦 → `i2c1@0x36` AC107 PDM 桥接至 `&pdm_8ch` |

- 偏置与 I2C 使能：`GPIO2_B0`（`mic-bias`，常高）、`GPIO0_B0`（`i2c-pdn`，常高）。
- **生产路径**：用户态经 `/dev/i2c-1`（`0x36`）初始化 AC107 后从 PDM 声卡同步采集 8 通道 24-bit PCM，由 `rec-core` 对 ch6–7 施加 `+18.06 dB` 校准补偿。[`bsp/kernel/drivers/ac107/`](../bsp/kernel/drivers/ac107/) 与设备树 `ac107-sound`（`i2s_8ch_1` mode1）作为候选直连驱动保留（详见 [`bsp/kernel/dts/README.md`](../bsp/kernel/dts/README.md)）。

### 5.2 RK3308B Rev-B 内置 Codec 与扬声器功放
- `&acodec` + `&i2s_8ch_2`（`rockchip,rk3308-acodec`，支持 `rockchip,hp-jack-reversed`）。
- 扬声器 PA `GPIO0_A5`（高有效），耳机切换 `GPIO0_A1`（高有效）；`pa-ctl-delay-ms = 150`、`post-power-down-delay-ms = 50`；`03-audio-rk3308b-speaker.patch` 提供 Rev-B 兼容、防爆音时序与关机静音。

---

## 6. 无线：RTL8723DS Wi-Fi / 蓝牙共存

- **Wi-Fi（`&sdio`，`rtw88_8723ds`）**：4-bit 50 MHz；复位 `GPIO0_A2`（低有效，200 ms 延时）并挂接 `rk816-clkout2` 32.768 kHz 时钟保活，唤醒中断 `GPIO0_A0`（高有效）。`07` 补丁补齐空白 eFuse 与单天线共存参数，`05` 补丁在深度休眠前卸载 SDIO 并在唤醒后重枚举；用户态由 `iwd` 管理。
- **蓝牙（`&uart4`，`realtek,rtl8723ds-bt` serdev）**：硬件流控 RTS/CTS，使能 `GPIO4_B3`、唤醒 `GPIO4_B4`；`07` 补丁将 `SCLK_UART4_SRC`/`MUX` 锁定为 `xin24m`（24 MHz，1.5 Mbps 零误差）；配套 51 字节板级配置 [`system/alpine/overlay/lib/firmware/rtlbt/rtl8723d_config`](../system/alpine/overlay/lib/firmware/rtlbt/rtl8723d_config)。

---

## 7. 电源管理：RK816 PMIC 与电池保护

- **PMIC**：RK816（`i2c1@0x1a`，中断 `GPIO0_A6`，关联 `&u2phy` `extcon`），稳压输出覆盖 `vdd_core` / `vdd_logic` / `vcc_ddr` / `vcc_io` / `vcc_1v8_codec` / `vcc_1v8` / `vdd_10` / `vccio_3v3`，外加 `vccio_sd`（`GPIO0_B7`）与 `vcc_touch`（`GPIO0_B5`）。
- **电芯参数**：`2100 mAh`（`design_qmax = 2310`）、内阻 `110 mΩ`、采样电阻 `10 mΩ`、最大充电电压 `4350 mV`、关机阈值 `3500 mV`、21 点 OCV 曲线。
- **内核保护与真关机（`04-power-rk816-pmic-and-battery.patch`）**：
  - `charge_control_end_threshold`（`50..100%`，默认 `90%`，5% 迟滞）达上限后清除 `CHRG_EN` 停充电池并维持外部供电给系统；
  - `smooth_charge` 按电量与温度分档步进调节电池充电电流（`CHRG_CUR_SEL`）；
  - 离电连续 3 次 `≤3%` 且 `<3450 mV` 时由内核触发 `orderly_poweroff()` 安全关机；
  - 关机经 `SYS_OFF_MODE_POWER_OFF_PREPARE` 清除 RTC 中断、向 `DATA18` 写入 `0x5a` 干净关机标记（重启时清零），随后写入 `DEV_OFF`。

---

## 8. 指示灯、震动马达与物理按键

- **AW2015 RGB（`i2c2@0x45`，ID `0x09`）**：三通道各上限 `15 mA`，由内核 `pattern` trigger 驱动；主线 U-Boot 离线充电驱动 SOC 连续渐变与电流分档呼吸灯。
- **录音键红灯（`key_led`，`GPIO0_A7`）**：PWM 模拟（周期 5 ms）；Loader 或 Maskrom 模式常亮指示。
- **震动马达（ERM，`GPIO0_C0`）**：`gpio-vibrator` 驱动，U-Boot 早期即拉低静默。
- **物理按键**：电源键由 RK816 `pwrkey` 提供；5 枚 SARADC 按键挂接 `&saradc` ch1（`1.8 V` 参考，20 ms 轮询，双采样防抖，按键板使能 `GPIO2_A7`）：

| 标签 | Linux 键码 | 触发电压 | 常见用途 |
| --- | --- | --- | --- |
| `mode` | `KEY_MODE` (`373`) | `1,130,000 µV` | 打标（MARK）/ 遥控自定义键 |
| `play` | `KEY_PLAY` (`207`) | `901,000 µV` | 录音启停与暂停 / 遥控自定义键 |
| `micmute` | `KEY_MICMUTE` (`248`) | `624,000 µV` | 停止保存 / 遥控自定义键 |
| `vol-down` | `KEY_VOLUMEDOWN` (`114`) | `300,000 µV` | 音量减 / **开机按住进入 RockUSB Loader（`2207:330d`）** |
| `vol-up` | `KEY_VOLUMEUP` (`115`) | `18,000 µV` | 音量加 / 极简模式保存并重启回完整系统 |

---

## 9. 硬件规格边界

- **亮度调节**：屏幕亮度通过手动滑块控制（机身无环境光传感器）。
- **存储与显示**：存储为板载 8-bit eMMC，显示输出为板载 320×320 MCU-8080 屏幕。
- **USB 角色**：`&usb20_otg` 工作于外设模式（`dr_mode = "peripheral"`），提供 Charge / MTP / UAC2 / ADB 及 RockUSB 刷机接口。

---

## 10. 硬件与移植踩坑备忘

### 1. DDR 版本不匹配
- 公开的 RK3308 `DDR V2.07` 在部分或本机主板上初始化后会导致后续 `0x0472` 加载阶段卡死。
- 本机实测必须使用从原厂 IDB（`LBA 68`）提取的 **`DDR V1.29`**（以连续 RC4 流封装为 `0x0471`）；不同批次主板如遇初始化不兼容，可通过 `E1Flasher` 切换双 DDR 版本进行救砖。

### 2. SPL 刷写变砖风险与先测后刷
- 改写 eMMC IDB（`LBA 64..0x1FFF`）存在直接变砖风险。任何新版 SPL 都必须先通过易失 Maskrom（`0xFF subcode=3`）配合 `0x0471` / `0x0472` 进行纯内存加载验证，确认既能正常拉起 U-Boot、又能在异常时可靠退回 Maskrom 后，方可考虑写盘。
- 日常使用建议保留原厂 IDB，或借助 `E1Flasher` 自动比对 SPL 版本，做到非必要不更新。

### 3. 电源、充电与看门狗
- **真关机与防误重启**：RK816 关机必须在可睡眠上下文执行 `power_off_prepare`（清除 RTC 中断并写入电池保持寄存器 `DATA18 (0xF2)` 标记）后再置 `DEV_OFF`，否则易出现关机后自动拉起或离线充电误判。
- **限流寄存器选择**：平滑充电限流必须调节电池充电电流 `CHRG_CUR_SEL` 与硬件 CV 上限，切勿拉低 `USB_CTRL_REG (0xA1)` 的整机输入轨限流，否则高负载或插电瞬间会引发系统掉压死机。
- **看门狗作用范围**：60 秒 `dw_wdt` 仅在常规系统启动链路中启用；极简模式、Loader 与离线充电阶段保持关闭，常规系统在主动关机或深度休眠前必须向 `/dev/watchdog` 写入 `'V'` 正常关闭。

### 4. 麦克风位置与异构阵列
- 主板 6 颗 PDM 全向硅麦实际呈 **`32.0 mm × 92.1 mm` U 型外圈排列**，并非等距圆形阵列。
- 机身顶部 2 颗 AC107 指向麦以 PDM 桥接模式接入 `PDM_SDI3`（对应 `ch6–ch7`），实测灵敏度比主板 PDM 麦高约 **`18 dB`**，需在波束成形前做增益校准；同时这两颗顶部麦的精确声学相位中心目前为几何近似值，尚未经过消声室标定。

### 5. ST7796S 8080 MCU 屏幕
- **色序与 GRAM 对齐**：屏幕色序依赖 `MADCTL (0x36 = 0x1000148)` 配合标准 RGB BMP；跨阶段（U-Boot → Linux）交接或休眠唤醒若中途打断 MCU-8080 帧传输，会导致 GRAM 字节错位（整屏偏绿/偏洋红或画面约 5% 卷绕），需在暂停 VOP 后重发 `0x2A / 0x2B / 0x2C` 重新对齐窗口。
- **息屏与休眠安全**：深度挂起或息屏前严禁调用 `FBIOBLANK(FB_BLANK_POWERDOWN)`（会引发 RK3308 VOP 休眠死锁），仅平滑关闭 PWM 背光即可。
