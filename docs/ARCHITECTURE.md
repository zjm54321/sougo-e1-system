# SogouOS 系统架构设计

本文档描述 SogouOS（`zjm54321/sougo-e1-system`）在搜狗 E1（RK3308B）上的完整软件架构，涵盖 12 分区 RAUC A/B 存储布局、Debug / Release 双文件系统模型、U-Boot 引导与离线充电、零黑屏 DRM 启动动画交接、模块化 LVGL 9.2 SystemUI、PID 1 极简模式以及 GitHub Releases OTA 闭环。

---

## 1. 12 分区 RAUC A/B GPT 布局

eMMC 总容量固定为 **`60,620,800` 扇区（512 B/扇区，约 28.9 GiB）**。分区表由 [`tools/flasher/gen_gpt_ab.py`](../tools/flasher/gen_gpt_ab.py) 确定性生成，并通过 SHA-256 锁定至刷机计划 [`tools/flasher/plans/debian13_ab.json`](../tools/flasher/plans/debian13_ab.json)。

### 1.1 受保护原厂区（永不覆盖）

| LBA 范围 | 扇区数 / 大小 | 内容 | 安全策略 |
| --- | --- | --- | --- |
| `0..33` | 34（17 KiB） | Primary GPT（含保护性 MBR） | 经 CRC32 与双表校验后最后提交 |
| **`34..0x1FFF`** | **8,158（~3.98 MiB）** | **原厂 IDB（DDR v1.29 + Boot1）** | **永久禁止写入**（`rk_safe_flasher.cs` 硬拦截） |
| `0x3000..0x3FFF` | 4,096（2 MiB） | 原厂 `trust`（ATF / OP-TEE） | SogouOS 刷机计划排除该分区，保持原样 |
| `60620767..60620799` | 33（16.5 KiB） | Backup GPT | 位于 eMMC 末尾，先于 Primary GPT 写入 |

### 1.2 12 分区详细映射

| 编号 | 分区名 | 起始 LBA | 扇区数 | 容量 | PARTUUID | 用途说明 |
| --- | --- | --- | --- | --- | --- | --- |
| p1 | `uboot` | `0x2000` | `0x1000` | 2 MiB | `6c6f6700-0000-4b53-8000-1d2800000002` | U-Boot `next-dev`（2× 1 MiB 冗余 `LOADER` 槽） |
| p2 | `trust` | `0x3000` | `0x1000` | 2 MiB | `6c6f6700-0000-4b53-8000-1d2800000003` | 原厂安全固件（保持不写） |
| p3 | `misc` | `0x4000` | `0x800` | 1 MiB | `6c6f6700-0000-4b53-8000-1d2800000004` | Rockchip BCB / 启动模式标记区 |
| p4 | `uboot_env` | `0x4800` | `0x800` | 1 MiB | `6c6f6700-0000-4b53-8000-1d2800000007` | 冗余 U-Boot 环境（`0x900000` & `0x908000`，各 32 KiB） |
| p5 | `resource` | `0x5000` | `0x2000` | 4 MiB | `6c6f6700-0000-4b53-8000-1d2800000008` | RSCE 资源包（U-Boot 阶段 DTB、开机/充电/Loader BMP） |
| p6 | `boot_a` | `0x7000` | `0x10000` | 32 MiB | `6c6f6700-0000-4b53-8000-1d2800000009` | Slot A `ext4`（`/Image` + `/rk3308-sogou-e1.dtb`） |
| p7 | `boot_b` | `0x17000` | `0x10000` | 32 MiB | `6c6f6700-0000-4b53-8000-1d280000000a` | Slot B `ext4`（RAUC `boot.1` 子槽位） |
| p8 | `oem` | `0x27000` | `0x20000` | 64 MiB | `6c6f6700-0000-4b53-8000-1d2800000006` | 原厂只读 OEM 镜像留存 |
| p9 | `log` | `0x47000` | `0x2000` | 4 MiB | `6c6f6700-0000-4b53-8000-1d2800000001` | `pstore_blk` 崩溃日志持久化分区 |
| p10 | `rootfs_a` | `0x49000` | `0x400000` | 2 GiB | `b5a86557-525d-4b47-9535-c704f7e32a6a` | Slot A 根文件系统（RAUC `rootfs.0`） |
| p11 | `rootfs_b` | `0x449000` | `0x400000` | 2 GiB | `b5a86557-525d-4b47-9535-c704f7e32a6b` | Slot B 根文件系统（RAUC `rootfs.1`，工厂刷机留空） |
| p12 | `data` | `0x849000` | `51,933,151` | ~24.76 GiB | `d47a0000-0000-4b53-8000-1d2800000001` | 持久化 `ext4`（`SOGOU_DATA`，首次启动自动扩容） |

> 工厂初刷时仅填充 `rootfs_a`（并在 `uboot_env.img` 中置 `BOOT_ORDER=A B`、`BOOT_A_LEFT=3`、`BOOT_B_LEFT=0`）。`rootfs_b` 将在首次安装已签名的 RAUC OTA 包后填充并启用。

---

## 2. Release（只读 EROFS）vs Debug（可写 ext4）与 `/data` 持久化

[`system/alpine/build_rootfs.py`](../system/alpine/build_rootfs.py) 由原生 Meson 子树调用，支持 `--profile debug` 与 `--profile release` 两种镜像配置，两者共用同一套 `/data` 绑定挂载框架（[`system/alpine/overlay/etc/fstab`](../system/alpine/overlay/etc/fstab)）与 RAUC `type=raw` 槽位写入方式。

| 特性 | Debug Profile (`--profile debug`) | Release Profile (`--profile release`) |
| --- | --- | --- |
| `ro.sogou.build.type` | `userdebug` | `user` |
| 根文件系统 `/` | 可写 `ext4`（`ROOTFS_A`，留 ≥200 MiB 余量） | 只读 **`EROFS`**（`mkfs.erofs -zlz4hc,9 -E fragments,ztailpacking`） |
| `/var/log` | 绑定挂载 `/data/var/log` | 内存 `tmpfs`（32 MiB） |
| `/var/cache` | 位于根文件系统 | 内存 `tmpfs`（32 MiB） |
| `systemd-journald` | `Storage=persistent`（上限 64 MiB） | `Storage=volatile`（上限 16 MiB） |
| 默认 SSH 状态 | 默认开启（`sogou-ssh-policy` 生效） | 默认关闭（可在设置或 `sogou-ssh-ctl enable` 开启） |
| 根文件系统体积上限 | ≤ 1.2 GiB（raw 镜像校验） | ≤ 1.2 GiB（LZ4HC 压缩后显著缩小，OTA 更快） |

### `/data` 持久化与首启迁移机制

1. **首次启动文件系统扩容**：`sogou-grow-data.service`（`/usr/local/sbin/sogou-grow-data`）校验 `/dev/disk/by-partlabel/data` 确为 `/dev/mmcblk0p12` 且起始扇区为 `8687616` 后，仅对该分区执行 `resize2fs`，绝不修改 GPT 或扩容 `rootfs_a/b`。
2. **挂载前状态目录初始化**：`sogou-data-state.service` 在 `data.mount` 之后、`local-fs.target` 之前运行，确保 `/data` 下各目录存在；若首次启动或从旧版升级时 `/data/etc/ssh` 或 `/data/home/sogou` 不存在，则从根文件系统种子拷贝，绝不覆盖已有用户数据。
3. **跨 OTA 持久化绑定挂载**（`/etc/fstab`）：
   - `/data` → `/var/lib/sogou`（UI 偏好、电池策略、SSH 策略、USB 模式等状态）
   - `/data/var/lib/bluetooth` → `/var/lib/bluetooth`（蓝牙配对密钥）
   - `/data/rauc` → `/var/lib/rauc`（RAUC 槽位状态）
   - `/data/var/lib/NetworkManager` & `/data/etc/NetworkManager/system-connections`（Wi-Fi 配置）
   - `/data/var/lib/alsa` → `/var/lib/alsa`（混音器状态）
   - `/data/var/lib/systemd` → `/var/lib/systemd`
   - `/data/etc/ssh` → `/etc/ssh`（SSH 主机密钥与配置）
   - `/data/home` → `/home`（含 `/home/sogou`）
   - `/tmp`（128 MiB）与 `/var/tmp`（32 MiB）使用 `tmpfs`；`/etc/resolv.conf` 指向 `/run/NetworkManager/resolv.conf` 以兼容只读 EROFS。

---

## 3. U-Boot、离线充电、零黑屏交接与启动动画

### 3.1 U-Boot `next-dev` 引导与冗余环境
- 基于 Rockchip `u-boot` `next-dev` 分支（`rk3308_defconfig` + `rk3308-display.config` + [`bsp/uboot/sogou-rauc.config`](../bsp/uboot/sogou-rauc.config)），以 `loaderimage --size 1024 2` 打包为 2× 1 MiB 冗余 `LOADER` 镜像（加载地址 `0x00600000`），复用原厂 Boot1 与 `trust`。
- 启用 MMC 冗余环境变量（主副本 `0x900000`，备副本 `0x908000`，各 32 KiB，对应 Linux `/etc/fw_env.config`），默认 `bootcmd=run rauc_boot`：
  - 按 `BOOT_ORDER`（默认 `A B`）遍历槽位，检查 `BOOT_<SLOT>_LEFT`（1..3）；
  - 非极简模式下自动将剩余启动次数减 1 并 `saveenv`，然后从对应 `mmc 0:6`（`boot_a`）或 `mmc 0:7`（`boot_b`）加载 `/Image`（`0x00800000`）与 `/rk3308-sogou-e1.dtb`（`0x01f00000`）；
  - 通过内核命令行传入 `root=PARTUUID=<slot_guid>`、`rauc.slot=<A|B>`、`pstore_blk.blkdev=PARTUUID=6c6f6700-0000-4b53-8000-1d2800000001` 及 `snd_aloop.index=7`；若加载失败则自动复位尝试下一槽位。
- **RockUSB Loader 增强**（`0001` & `0003` 补丁）：移除原厂 32 MiB `0xCC` 读限制；进入 RockUSB 时熄灭马达、点亮 `GPIO0_A7` 红灯并尽力显示 `logo_loader.bmp`；普通开机于 `rk_board_late_init` 执行 180 ms 震动反馈。

### 3.2 离线充电（`0004-sogou-e1-offline-charging.patch`）
- 关机状态下插入 USB 充电时，U-Boot 通过读取 RK816 `ON_SOURCE`（`PLUG_IN` 位）、`VB_MON` 与 CRU `GLB_RST_ST`（区分冷插线开机与 Linux 软重启）识别 `BOOT_MODE_CHARGING`。
- 直接由 U-Boot 驱动 ST7796S 屏幕显示 `resource.img` 内的 `battery_0.bmp..battery_5.bmp` / `battery_fail.bmp` 动画（10 秒无操作自动息屏，按电源键点亮，长按电源键退出充电并正常开机），同时驱动 I2C2 `0x45` 的 AW2015/AW2013 芯片显示琥珀色呼吸灯（充电中）或翡翠绿常亮（≥90%）。
- 电量达到 100% 时仍保持在离线充电状态而不自动开机；检测线缆在线直接读取 RK816 `VB_MON_REG` 的 `PLUG_IN_STS`，避免 Linux 电池保护上限关闭 `CHRG_EN` 后误判拔线。

### 3.3 零黑屏 DRM Logo 交接与 `sogou-bootanim`

```text
U-Boot (resource.img logo.bmp)
   │ 硬件 VOP 保持 ST7796S 持续扫描
   ▼
Linux 6.12.69 DRM/KMS (CONFIG_FRAMEBUFFER_CONSOLE=n)
   │ rockchip-drm-fbdev-preserve-logo.patch:
   │ 在提交 /dev/fb0 前把活动 DRM Logo 平面拷贝到 XRGB8888 fbdev 缓冲
   ▼
sogou-bootanim (/opt/sogou/boot_anim.sba, SBA1 320×320 @ 50 FPS, 118 帧)
   │ 设置 /dev/tty0 KD_GRAPHICS，循环播放前 38 帧心跳段，
   │ 轮询 /run/sogou/ui-ready（最长 12 秒兜底）后播完收尾帧并创建 /run/sogou/bootanim.done
   ▼
sogou-m3-ui (SystemUI)
   │ 后台预渲染表盘并置位 /run/sogou/ui-ready；
   │ 阻塞 fb flush 直到 /run/sogou/bootanim.done 出现（最多 2500 ms 兜底），然后瞬间接管 /dev/fb0
```

---

## 4. 模块化 LVGL 9.2 Wear OS 6 SystemUI 与用户态服务

### 4.1 Shell + 共享库 + `dlopen` 应用插件架构
UI 采用三层解耦编译（[`packages/ui/Makefile`](../packages/ui/Makefile) 与 [`packages/ui/include/sogou_app_sdk.h`](../packages/ui/include/sogou_app_sdk.h)）：

1. **共享运行时库 `/opt/sogou/lib/libsogou_m3.so`**：内置 LVGL 9.2、Wear OS 6 Material 3 Expressive 暗黑 OLED 主题（Pixel 蓝 / Wear 紫 / 鼠尾草绿）、阻尼弹簧动效曲线、Noto CJK + Material Symbols Rounded 图标字体以及统一硬件抽象层（`hw_hal`）。
2. **宿主进程 `/opt/sogou/sogou-m3-ui`**（`sogou-m3-ui.service`，`Nice=-5`）：负责表盘（Watchface）、状态磁贴（Status Tile）、快捷设置（Quick Settings）、通知中心（Notifications）、应用启动器（Launcher）、电源菜单、音量浮层、PIN 锁屏、蓝牙配对弹窗及全局手势/按键仲裁。
3. **5 个可独立编译与动态加载的应用插件**（`/opt/sogou/apps/<id>/app.so` + `manifest.json`）：
   - 宿主启动时扫描 `manifest.json`，按 `order` 排序，首次打开应用时通过 `dlopen(..., RTLD_NOW | RTLD_LOCAL)` 加载并查找 `sogou_app_entry` 符号（`SOGOU_APP_API_VERSION = 1`），通过 `SogouAppHost` 与 `SogouAppDescriptor`（`on_create` / `on_destroy` / `on_key` / `on_tick`）交互。

| 插件 ID | 标题 | 顺序 | 核心功能 |
| --- | --- | --- | --- |
| `recorder` | 录音机 | 1 | 控制 `sogou-audio-dsp`（自动/定向/会议/高解析模式）、实时波形与 DOA 声源雷达、实时打标（`SIGHUP`）与降噪切换 |
| `library` | 录音库 | 2 | 浏览 `/data/recordings` 录音文件与标记点，经 `plughw:0,0` 本地回放或删除 |
| `bt-mic` | 电脑音频 | 3 | 协同 `sogou-bt-mic`（蓝牙 HFP/mSBC & A2DP 麦克风）与 USB UAC2 电脑 AI 降噪麦 |
| `settings` | 设置 | 4 | Wi-Fi、蓝牙、USB 模式、电池充电上限、主题/亮度/音效/震动、PIN 锁、SSH 开关、OTA 更新、极简模式切换、存储与系统信息 |
| `presenter` | 翻页笔 | 45 | 激活 `sogou-bt-presenter`（BLE HOGP 键盘），独占物理按键实现 PPT 上下翻页/放映/黑屏/退出 |

### 4.2 核心后台服务
- **音频 DSP 引擎（`/opt/sogou/bin/sogou-audio-dsp`）**：C11 实现，链接 `/opt/sogou/lib/librnnoise.so.0`（Xiph RNNoise 0.2）。通过 `hw:1,0` 采集 8 通道音频，每 100 ms 运行 1024 点 FFT / GCC-PHAT 进行声源定向与四场景分类（`single_voice` / `conference` / `outdoor_wind` / `music_live`），输出 24-bit 无损 WAV（48 kHz 单/双声道或 96 kHz 高解析立体声），并支持同时保存 8 通道原始流或向蓝牙/UAC2 实时推送 16/48 kHz 单声道 PCM。
- **USB Gadget 管理器（`sogou-usb-gadget.service`）**：基于 Linux ConfigFS 管理 DWC2 外设，支持三种互斥主功能（`charge` 纯充电、`mtp` 通过 `umtprd` 暴露 `/data/recordings`、`audio` 通过 UAC2 + `sogou-uac2-feeder` 模拟 48 kHz 24/16-bit AI 麦克风）以及独立可叠加的 `ffs.adb` 开关。
- **内核电池保护与内置 C 声光反馈**：充电上限、阶梯限流、AC/USB 双检与过放安全关机已全部下沉至内核 `rk816_battery.c`（无用户态常驻电池守护）；AW2015 RGB、录音键 PWM 红灯与三档 ERM 震动均内置于 `libsogou_m3.so` 原生 C 代码及独立纯 C 工具 `sogou-led-haptic`；`sogou-shutdown-haptic.service` 负责关机终段震动与熄灯。

---

## 5. PID 1 单核极简模式（`极简模式`）

当用户通过 UI 或 `sudo sogou-mode-switch minimal` 切换至极简模式时，脚本先校验并迁移 `rauc_boot`（保留现有 `BOOT_ORDER` 与剩余重试次数），写入 `sogou_mode=minimal` 后重启。

### 启动与极致节能链路（[`packages/minimal/sogou_minimal.c`](../packages/minimal/sogou_minimal.c)）
1. **内核启动参数**：U-Boot 检测到 `sogou_mode=minimal` 时，跳过 RAUC 尝试计数递减，在 `bootargs` 末尾追加：
   ```text
   init=/opt/sogou/sogou-minimal maxcpus=1
   ```
   内核仅启用单核（CPU0）并直接把静态依赖极简（仅链接 `libc.so.6`）的 `/opt/sogou/sogou-minimal` 作为 **PID 1** 启动，完全不拉起 systemd、NetworkManager、BlueZ、LVGL 或任何常规守护进程。
2. **最小挂载与外设硬件解绑**：
   - 挂载 `/proc`、`/sys`、`/dev`、`/run`（含 `/run/lock` 供 `fw_setenv` 使用）及 `/data`（`/dev/disk/by-partlabel/data` 或 `/dev/mmcblk0p12`）。
   - 调用 `peripherals_off()` 解除非必要外设驱动绑定并强制省电：
     - 解绑 SDIO Wi-Fi 控制器：`ff4a0000.mmc`（`dwmmc_rockchip`）
     - 解绑蓝牙 UART4：`ff0e0000.serial`（`dw-apb-uart`）
     - 解绑 USB OTG 控制器：`ff400000.usb`（`dwc2`）
     - 解绑 ST1633i 触摸屏：`2-0055`（`st1232_ts`）
     - 关闭 RGB LED 并向 I2C2 `0x45` 写入 `{0x01, 0x00}` 关闭 AW2015 芯片
     - CPU 调频策略设为 `powersave`（锁定 RK3308 最低频率档位 408 MHz）
     - 休眠深度设为 `/sys/power/mem_sleep = deep`
3. **直驱采集与低功耗显示**：
   - 直接通过 `/dev/i2c-1` 配置 AC107，并通过 Linux ALSA ioctl（`/dev/snd/pcmC1D0c`，无需 `libasound`）采集 8 声道 48 kHz 24-bit 原始 PCM，写入 `/data/recordings/MIN_YYYYMMDD_HHMMSS.wav` 与原子更新的 `.marks.json`。
   - 内置 5×7 点阵像素字体直接渲染 `/dev/fb0`（显示电量、剩余空间、状态、计时、实时峰值条与打标数）；亮屏 3 秒自动关屏（`FB_BLANK_POWERDOWN` + 背光归零）；非录音状态下空闲 5 秒（或双击电源键）自动写入 `/sys/power/state = mem` 进入深度挂起，任意电源键唤醒。
   - 长按电源键 ≥1.5 秒呼出菜单：按 `VOL+` 调用 `/usr/bin/fw_setenv sogou_mode normal`、卸载 `/data` 并重启回完整系统；按 `VOL-` 安全保存并关机。

---

## 6. GitHub Releases OTA 原子升级流程

```text
GitHub Actions (SE1A.* tag)
  │ 构建完整系统 -> mkfs.erofs / mke2fs -> rauc bundle (verity + Code Signing)
  │ 发布 sogou-e1-<BUILD_ID>.raucb 与 .sha256 到 GitHub Releases
  ▼
设备端 sogou-ota (UI 或 CLI 触发)
  │ 1. GET https://api.github.com/repos/zjm54321/sougo-e1-system/releases/latest
  │ 2. 对比 tag_name 与 /etc/sogou/build.prop 中的 ro.sogou.build.id
  │ 3. 经 HTTPS 流式下载至 /data/ota/update.raucb.part（实时更新 /run/sogou/ota_status.json）
  │ 4. 校验文件长度与 .sha256 摘要，随后调用 `rauc install /data/ota/update.raucb`
  ▼
RAUC 守护进程 (/etc/rauc/system.conf)
  │ 1. 使用 /etc/rauc/keyring.pem (Root CA) + check-purpose=codesign 校验 verity 签名
  │ 2. 仅将新 rootfs.img 写入非活动槽位 (rootfs.0/1, raw) 且将 boot.ext4 写入其子槽位 (boot.0/1)
  │    （永不覆盖 uboot、uboot_env 结构、resource、oem、log 或 data）
  │ 3. 更新 U-Boot 冗余环境变量 BOOT_ORDER 与新槽位 BOOT_<SLOT>_LEFT=3
  ▼
重启与健康验收
  │ U-Boot 从新槽位启动并递减 BOOT_<SLOT>_LEFT；
  │ 系统进入 multi-user.target 后由 rauc-mark-good.service 执行 `sogou-rauc-mark-good`，
  │ 校验核心服务就绪后调用 `rauc status mark-good` 将 BOOT_<SLOT>_LEFT 恢复为 3；
  │ 若连续 3 次启动均未通过验收，U-Boot 自动回滚至上一健康槽位。
```
