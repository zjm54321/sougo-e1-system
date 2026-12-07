# 系统架构设计

本文档按系统层次说明 **搜狗 E1（RK3308B）** 开源嵌入式 Linux 系统（`zjm54321/sougo-e1-system`）的设计，涵盖标准路径与板级清单、8 分区 RAUC GPT、引导链与 `dw_wdt` 自动回滚、Alpine 底座与双常驻进程、音频降噪及 PID 1 极简模式。

---

## 1. 标准路径、板级清单与动态发现（`e1-core`）

系统路径、分区表、USB VID/PID、8 麦克风坐标与显示设备集中声明在 [`board/rk3308-e1.toml`](../board/rk3308-e1.toml)，由 [`crates/e1-core`](../crates/e1-core/) 加载并向所有进程提供统一接口：

- **标准 FHS 目录布局**：
  - 可执行文件：`/usr/bin`（`prefix_dir = "/usr"`）
  - 持久数据分区：`/data`（`/data/recordings`、`/data/config`、`/data/rauc`、`/data/recorder_config.json`）
  - 运行态与 IPC：`/run`（系统服务套接字 `/run/system-server.sock`）
  - 系统配置与标识：`/etc`（`/etc/build.prop`、`/etc/os-release`、`/etc/rauc/ca.cert.pem`）
- **运行时硬件发现**（[`crates/e1-core/src/discovery.rs`](../crates/e1-core/src/discovery.rs)）：
  - 显示分辨率经 `/dev/fb0` 的 `FBIOGET_VSCREENINFO` 查询；
  - ALSA 采集/播放声卡按 `/proc/asound/cards` 中的 `pdm` / `acodec` 匹配；
  - Wi-Fi 接口通过 `/sys/class/net/*/wireless` 枚举；
  - 分区优先解析 `/dev/disk/by-partlabel/<label>`，早期环境回退扫描 `/sys/block/*/uevent`；
  - 设备序列号读取 `/etc/machine-id`（或设备树 `serial-number`），派生稳定的本地管理单播 MAC。

---

## 2. 8 分区 RAUC 原生 GPT

eMMC 固定容量为 **`60,620,800` 扇区（约 28.9 GiB）**，分区表由 [`crates/xtask/src/gpt.rs`](../crates/xtask/src/gpt.rs) 按 [`board/rk3308-e1.toml`](../board/rk3308-e1.toml) 生成并执行 CRC32 校验。

### 2.1 受保护原厂区

| LBA 范围 | 大小 | 内容 | 策略 |
| --- | --- | --- | --- |
| `0..33` | 17 KiB | Primary GPT + Protective MBR | 校验后最后提交 |
| **`34..0x1FFF`** | **~3.98 MiB** | **原厂 IDB（DDR V1.29 + Boot1）** | **硬拦截只读保护** |
| **`0x3000..0x3FFF`** | **2 MiB** | **原厂 `trust` 保护区** | 保持原样 |
| `60,620,767..60,620,799` | 16.5 KiB | Backup GPT | 先于 Primary GPT 写入 |

### 2.2 8 分区映射（`PARTLABEL` 寻址）

| 分区名 | 起始 LBA | 扇区数 | 容量 | 用途 / RAUC 槽位 |
| --- | --- | --- | --- | --- |
| `uboot_env` | `0x4800` (18,432) | 2,048 | 1 MiB | 冗余 U-Boot 环境（`0x900000` & `0x908000`，各 32 KiB CRC32） |
| `uboot_a` | `0x5000` (20,480) | 4,096 | 2 MiB | RAUC `uboot.0`（主线 U-Boot `v2026.10` FIT `u-boot.itb`） |
| `uboot_b` | `0x6000` (24,576) | 4,096 | 2 MiB | RAUC `uboot.1` |
| `boot_a` | `0x7000` (28,672) | 65,536 | 32 MiB | RAUC `boot.0`（`ext4`：`/Image` + `/rk3308-e1.dtb` + `/boot.scr`） |
| `boot_b` | `0x17000` (94,208) | 65,536 | 32 MiB | RAUC `boot.1` |
| `rootfs_a` | `0x27000` (159,744) | 1,048,576 | 512 MiB | RAUC `rootfs.0`（PARTUUID `b5a86557-525d-4b47-9535-c704f7e32a6a`） |
| `rootfs_b` | `0x127000` (1,208,320) | 1,048,576 | 512 MiB | RAUC `rootfs.1`（PARTUUID `b5a86557-525d-4b47-9535-c704f7e32a6b`） |
| `data` | `0x227000` (2,256,896) | 58,363,871 | ~27.83 GiB | 持久化 `ext4`（录音、配置、密钥、RAUC 状态，首启在线扩容） |

> 初始刷机填充 Slot A（`BOOT_ORDER=A B`、`BOOT_A_LEFT=3`、`BOOT_B_LEFT=0`）。每次 OTA 原子更新非活动槽位的 `uboot` / `boot` / `rootfs`；系统级救援由 **RAUC A/B 自动回滚 + Loader（`Vol-`）+ 不可变 SPL → Maskrom** 完整覆盖。

---

## 3. 引导链、硬件看门狗与离线充电

### 3.1 Scheme 2 引导链（[`bsp/uboot-mainline/`](../bsp/uboot-mainline/)）
1. **原厂 `DDR V1.29`**：负责早期 DRAM 训练；SPL 直接读取已就绪的内存容量。
2. **不可变主线 SPL（`u-boot-spl.bin`，上限 252 KiB）**：只读检查 `BOOT_ORDER`/`BOOT_A_LEFT`/`BOOT_B_LEFT`，从 `uboot_a`/`uboot_b` 加载内联 FIT（`u-boot.itb`，上限 2 MiB）并校验全部 4 个子镜像的 **SHA-256**，再载入原厂 BL31（DRAM `0x00040000` + SRAM `0xfff82000`）、主线 U-Boot `v2026.10`（`0x00600000`）与控制 DTB。双槽均不可用时点亮底部红灯并退回 **BootROM Maskrom（`2207:330e`）**。
3. **ST7796S 显示与 Loader（`Vol-`）**：VOP-Lite 按标准 ST7796S 序列（`320×320`、`S888`、`MADCTL 0x48`）整窗输出开机与充电画面；开机按住 **`Vol-`** 或双槽耗尽时进入 RockUSB Loader（`2207:330d`，静默马达并点亮红灯）。
4. **`boot.scr` 槽位调度**（[`bsp/uboot-mainline/boot.cmd`](../bsp/uboot-mainline/boot.cmd)）：存放于 `boot_a` / `boot_b`，处理一次性极简模式标记与 RAUC 槽位计数递减，按 `root=PARTLABEL=rootfs_<slot>` 引导内核。

### 3.2 硬件看门狗（`dw_wdt`）无人值守自动回滚
- **启动武装**：U-Boot 在 `booti` 跳转内核前武装 RK3308 **`dw_wdt`（60 秒超时）**。若新内核或早期用户态启动卡死，60 秒后硬件强制复位并继续递减 `BOOT_<SLOT>_LEFT`，连续 3 次未验收即自动回滚到上一健康槽位。
- **运行接管与魔术关闭**：Linux `dw_wdt` 与 `system-server` 接管 `/dev/watchdog` 心跳喂狗；系统健康就绪后由 RAUC 标记 `mark-good` 将计数恢复为 3。主动关机或挂起休眠前，`system-server` 向 `/dev/watchdog` 写入魔术字节 **`'V'`** 正常关闭看门狗，保证关机与休眠状态安静稳定。

### 3.3 裸机离线充电
- 满足 RK816 `ON_SOURCE (0xae)` bit 7 置位、`DATA18 (0xf2) == 0x5a`（由 Linux 干净关机写入并立即消费）且外部供电在线时进入裸机充电模式。
- 默认采用 4.20 V CV / 450 mA 输入限流；PWM1 以 288 ms smoothstep 平滑渐亮渐灭（10 秒自动息屏，短按电源键亮屏，长按 1.2 秒开机）；AW2015（ID `0x09`）按电量连续插值 **深红 → 琥珀 → 翠绿**，并按实测充电电流分三档硬件呼吸周期（`≥700 mA` ~1.30 s、`300–699 mA` ~2.34 s、`<300 mA` ~3.90 s）；主循环以 20 ms 定时器 PPI 唤醒 `wfi`，拔线立即熄灯并写 `DEV_OFF` 关机。

### 3.4 平滑启动交接与 `bootanim`

```text
U-Boot (ST7796S logo.bmp · 武装 dw_wdt 60s)
  → Linux 6.12 DRM/KMS (将活动 Logo 平面拷贝至 /dev/fb0)
  → bootanim (crates/bootanim · SBA1 118 帧 @ 25fps，循环 0..37 帧等待 ui-ready 后播完收尾)
  → system-ui (完成首帧离屏渲染后接管 /dev/fb0)
```

---

## 4. 用户态架构：Alpine 底座、双常驻进程与 SSH

### 4.1 Alpine Linux `edge` 底座与双配置
根文件系统由 `crates/xtask` 以 rootless 方式从签名 Alpine `edge` AArch64 仓库组装，包含 `alpine-baselayout`、`busybox`、`musl`、`s6`、`eudev`、`iwd`、`bluez`、`bluez-alsa`、`rauc`、`u-boot-tools`、`openssh-server`、`alsa-utils`、`chrony`、`flac`、`ca-certificates`，以及交叉编译的 `adbd`、`umtprd`、`odas` 与各 Rust 二进制。

- **Release（`user`）**：只读 LZ4HC `EROFS`（≤ 512 MiB），默认关闭 SSH / ADB，运行日志位于 `tmpfs`。
- **Debug（`userdebug`）**：可写 `ext4`（≤ 512 MiB），默认开启 SSH / ADB。
- **两阶段启动**：`/sbin/init` 挂载基础文件系统与 `/data` 后优先拉起 `udevd`、`bootanim` 与 `system-ui`；待 `/run/ui-ready` 就绪，Stage 2 并行将 `system-server` 与网络、蓝牙、时钟、RAUC、USB 等后台服务交由 `s6-svscan` 监管，并在首启时在线扩容 `/data`。
- **SSH 安全模型**：仅开放 `sogou` 用户公钥登录（所属 `wheel` 组，配置免密 `doas`/`sudo`），强制 `PermitRootLogin no` 与 `PasswordAuthentication no`。系统首次启动自动生成 `ed25519` 密钥对并同步至 USB MTP `Config/ssh/`（含 `id_ed25519` 与 `authorized_keys`，移除后会自动重新生成）。

### 4.2 双常驻核心进程

用户态业务由 **前台 `system-ui`** 与 **后台 `system-server`** 两个常驻进程协同完成，通过 `/run/system-server.sock` 上的换行 JSON 协议（[`crates/e1-core/src/ipc.rs`](../crates/e1-core/src/ipc.rs)）通信。

- **前台 `system-ui`**：基于 Slint `1.19.1` 与 `@wear-m3` 暗黑 OLED 组件库，提供表盘、快捷控制中心、应用列表、实时 DOA 录音机、录音与极简设置、无线遥控触控板、电源菜单、八大模块设置、录音库与电脑音频界面。设备端直驱 `/dev/fb0` + `evdev`，宿主机支持桌面 `winit` 预览；所有硬件请求均在后台工作线程异步执行，保持 60fps 流畅渲染。
- **后台 `system-server`**（[`crates/system-server/`](../crates/system-server/)）：托管全部系统服务，并支持 `system-server ctl status|<JSON>` 命令行访问：
  - **`AudioRecorderService`**：内嵌 `rec-core` 录音线程与 24-bit UAC2 馈流器（跟随主机 48/96 kHz 采样率）。
  - **`ConnectivityManager`**：封装 `iwd` Wi-Fi、BlueZ 蓝牙、6 位确认码配对代理及按需激活的 BLE HOGP 触控板 + 5 键遥控。
  - **`UsbManager`**：经 Linux ConfigFS 管理 `charge` / `mtp`（`umtprd`）/ `audio`（UAC2）主模式及可叠加的 `ffs.adb`（经 `s6-svc` 控制 `adbd`），带 UDC 热插拔恢复与 MTP `Config` 双向同步。
  - **`PowerManager`**：通过 netlink `uevent` 监听 RK816 电量事件，维护 `dw_wdt` 心跳与 `'V'` 安全关闭，管理 PWM 背光、AW2015 / `key_led` 硬件灯效、ERM 震动及启动模式切换。
  - **`UpdateEngine`**：经 `rustls` HTTPS 查询 GitHub Releases，校验版本与 SHA-256 后调用 `rauc install`。

---

## 5. 音频与本地降噪（`rec-core`）

[`crates/rec-core/`](../crates/rec-core/) 为普通模式与极简模式共享的录音核心：

- **分段无损归档**：支持 **96 kHz（JAS Hi-Res）**、48 kHz 与 16 kHz 的 24-bit 无损 FLAC 分段写入（先写 `.flac.partial` 并 `fsync` 再原子重命名为 `raw_NNNN.flac` / `denoised_NNNN.flac`）；统一 `session.json` 记录精确帧计数时长、各段 SHA-256、带 DOA 角度的 `MARK` 与起止电量，断电后可由 `Session::recover()` 校验并恢复已提交段。
- **空间前端**：对接 **ODAS 6+2**（[`crates/rec-core/config/e1_odas.cfg`](../crates/rec-core/config/e1_odas.cfg)，TCP 环回 9002/9000/9001，核心层先对顶部 AC107 双麦补偿 `+18.06 dB`），内置 6-PDM 15 对 GCC-PHAT + 延迟求和波束成形作为轻量化空间前端。
- **5 套本地神经降噪引擎**（外部权重与 SHA-256 见 [`crates/rec-core/models.json`](../crates/rec-core/models.json)，热路径预分配固定缓冲并在 AArch64 上启用 NEON 加速）：

| 引擎 | 采样率 | STFT / Hop | 适用场景 |
| --- | --- | --- | --- |
| **`GTCRN 16k`** | 16 kHz | 512 / 256 | 实时低算力主力（**RK3308B 实测 `0.304× RTF`**，48.2k 参数） |
| **`UL-UNAS 16k`** | 16 kHz | 512 / 256 | 16 kHz 轻量流式 DNS3 降噪 |
| **`FastEnhancer-T 48k`** | 48 kHz | 1024 / 512 | 48 kHz 轻量流式频谱增强 |
| **`FastEnhancer-B 16k`** | 16 kHz | 512 / 256 | 16 kHz 标准流式频谱增强 |
| **`FastEnhancer-B 48k`** | 48 kHz | 1024 / 512 | 48 kHz 标准流式频谱增强 |
| **`DFN3-LL`** | 48 kHz | 960 / 480 | DeepFilterNet3 全频带（适合离线/高算力后处理） |

---

## 6. PID 1 单核极简模式（`crates/minimal`）

触发一次性极简模式后，U-Boot 追加 `maxcpus=1` 直接以 `/usr/bin/minimal` 作为 **PID 1** 启动：

- 解绑 SDIO Wi-Fi（`ff4a0000.mmc`）、蓝牙 UART4（`ff0e0000.serial`）、USB OTG（`ff400000.usb`）与触摸屏（`2-0055`），关闭 AW2015，锁定 CPU0 `powersave`（408 MHz）与 `mem_sleep = deep`。
- 内嵌 Ark Pixel 12px 中文字体直绘 `/dev/fb0`，3 秒自动关闭背光（保持显示管线在线与底部红灯状态指示）。
- 直接初始化 AC107 并经 ALSA PCM UAPI 在单 `poll()` 循环内采集 8 轨 24-bit FLAC（可选 WAV）与 `session.json`；物理键控制录音/暂停、打标、保存、切回完整系统（`VOL+`）、空闲休眠与关机。

---

## 7. RAUC A/B 升级与自动回滚闭环

```text
GitHub Actions (SE1A.* 标签)
  │ 构建 release 镜像并打包 verity 签名包（uboot + boot + rootfs）
  ▼
设备端 system-server UpdateEngine
  │ HTTPS (rustls) 查询最新版本 → 下载至 /data/ota/ → 校验长度与 SHA-256 → rauc install
  ▼
RAUC 守护进程
  │ 验签后原子写入非活动槽位组：uboot_{a|b}、boot_{a|b}、rootfs_{a|b}
  │ 更新冗余 U-Boot 环境 BOOT_ORDER 与新槽 BOOT_<SLOT>_LEFT=3
  ▼
重启、dw_wdt 守护与回滚
  │ SPL 校验新槽 FIT → boot.scr 递减计数 → booti 前武装 dw_wdt (60s)
  │ 新系统就绪后 system-server 接管喂狗并验收执行 rauc status mark-good
  │ 连续 3 次超时或启动失败自动回滚至上一健康槽位；手动刷机可通过 Vol- Loader 或 Maskrom 完成
```
