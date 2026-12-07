# E1Flasher — 搜狗 E1 Windows 刷机工具

中文原生 WinForms 工具，支持 Windows 7 SP1–Windows 11（需 .NET Framework 4.8、Rockchip `rockusb.sys` 驱动）。默认保护 IDB 引导区，刷入后**逐扇区完整 SHA-256 回读校验**。

本目录仅含源码，属于仓库 AGPL-3.0 代码。DDR、usbplug、驱动、ADB 和固件不随源码分发，各自许可独立；请手动下载，保存到仓库外。不要把专有 `.bin`、镜像或编译产物加入 Git。

## 编译与启动

Windows PowerShell，无 SDK / NuGet：

```powershell
.\build.ps1
& "$env:LOCALAPPDATA\E1Flasher\build\E1Flasher.exe"
& "$env:LOCALAPPDATA\E1Flasher\build\E1Flasher.exe" --self-test | Out-Host
```

`build.ps1` 调用 Windows 自带 Framework64 `v4.0.30319\csc.exe`（也支持 Framework 路径），固定 C# 5、x64、警告视为错误。产物默认在 `%LOCALAPPDATA%\E1Flasher\build`；可用 `-OutputDirectory C:\E1Flasher` 指定外部目录。

可选：Visual Studio 打开 `E1Flasher.sln`，或安装 Windows .NET SDK 和 **.NET Framework 4.8 Developer/Targeting Pack** 后：

```powershell
dotnet build .\E1Flasher.csproj -c Release
```

无需第三方包。SDK 编译产物与中间文件也放在 `%LOCALAPPDATA%\E1Flasher\dotnet`，不污染源码树。`app.manifest` 声明 Windows 7/8/8.1/10/11 兼容与高 DPI 回退。

## ① 初次提取（原厂完整备份）

1. 设备关机。
2. 按住音量键插 USB，进入原厂 **Loader**。
3. 点击「检测设备」，只连接一台 E1。
4. 选择仓库外的**新保存目录**，点击开始提取。

先读取 LBA `0..0x1FFF`（4 MiB，含 MBR/GPT/IDB），从 LBA 64 的 IDB 解密头部、从 sector 4（LBA 68）提取本机原厂 DDR，生成可用于 `0x0471` RAM 初始化的 `ddr_stock_v129.bin`。然后使用这份 DDR 与外部 `0x0472 usbplug`，通过**易失 Maskrom 切换**完成所有原厂分区提取。请先在刷入页选好 usbplug，或把它放在程序同目录。

首次已经处于裸 Maskrom 时，闪存不可直接读取：需先在刷入页选择外部 DDR + usbplug，再提取。若 usbplug 尚未准备好，工具保留已读出的 IDB、GPT 和 DDR，提示下载后换新目录重试。

- 按设备实际 GPT 备份所有分区，例如 `uboot`、`trust`、`misc`、`boot_a/b`、`system_a/b`、`oem`、`backup_gpt`。
- `userdata`（约 1 GiB）与 `sdcard`（约 27 GiB）**默认均不勾选**，勾选后才完整备份。
- 自动生成 `SHA256SUMS.txt` 与 `restore.json`，另存独立主/备 GPT 镜像；恢复方案**不写 IDB**。
- 未选择的 userdata/sdcard 文件不能由此备份恢复。日志中的分区进度与总进度包含实际读取量。
- 不覆盖已有备份；失败时保留已完成文件，未完成文件不写入校验清单。

## ② 固件刷入与救砖

**「防变砖保护」默认开启：任何写入只要覆盖 LBA `34..0x1FFF`，都会在最终 USB 写入边界被硬阻止。** JSON 无法关闭保护。取消勾选须确认红色警告，才对该次会话明确解锁；写错 IDB 可丢失原厂 DDR/Boot1、导致无法启动。

输入有两种：

- **JSON 分区方案 / RAUC A/B 分区包**：选择发布包的 `.json`；支持任意数量的 raw 分区镜像（包括八分区 A/B 包），相对路径以 JSON 所在目录为准。GPT 如需修改，必须提供有效主/备镜像对；写分区、完整回读通过后才提交备 GPT，再提交主 GPT。
- **单个镜像 / idbloader / kloader**：选择文件，并明确指定目标 LBA（分区地址以当前设备 GPT 为准）。识别 `ROCK`、`RK33`、加密 IDB、`LOADER  `、FIT 与普通 raw 镜像，文件内容按原样写入指定位置；**不会把容器自动转换为设备专用 IDB，也不会猜测地址或调用 upgrade-loader/erase**。整包 loader 只有明确适用于目标地址时才可按原样写入。写 IDB 必须手动解锁；Android sparse 镜像需先转 raw。

「仅在 SPL 版本不一致时更新 IDB」开启时，先读取对应设备 IDB 范围，解析目标与设备的 SPL 原始扇区 SHA-256；**SPL 相同即跳过整个 IDB 更新并明确记录日志**，保留设备现有 DDR/头部。未识别 SPL 结构的 raw 镜像仅在整个目标范围完全相同时跳过。若确实要更新 DDR/头部，请关闭此跳过选项并明确解除保护。保护开启时，不匹配的 IDB 在任何计划项写入前即报错；匹配时无需关闭保护即可安全跳过。

双 DDR 选择：

1. **本机原厂提取 DDR（V1.29，默认推荐）**：自动寻找输入包同目录、最近备份目录或程序同目录的 `ddr_stock_v129.bin`，也可手动浏览。优先用于正常刷入、原厂恢复和救砖。
2. **外部/网上下载 DDR（如 V2.07 / 自定义 0x0471）**：原厂 DDR 初始化失败、手头无原厂提取件或兼容性排查时，明确切换到此选项。外部模式缺文件会报错，不会暗中退回另一版本。

另选 `usbplug`（`0x0472`）。路径旁显示 SHA-256，日志记录实际上传文件哈希。RAM 上传不写 IDB；Loader → Maskrom 只发送 `0xFF subcode=3`。这两种 DDR 不可仅凭版本号互换为磁盘 IDB：正常刷入保持保护开启，先尝试不同的 **RAM DDR**。

刷入前校验文件长度、哈希、GPT CRC32、范围和镜像重叠；设备容量必须为 `60620800` 个 512 字节扇区。每个镜像末尾按扇区补零，完整回读并比较 SHA-256；不自动重试、不自动重启。成功后拔线并手动开机；失败不要启动半写入固件，保留 Loader/Maskrom 恢复入口。

### JSON 与无设备预检

```powershell
& "$env:LOCALAPPDATA\E1Flasher\build\E1Flasher.exe" --dry-run --plan C:\firmware\flash.json | Out-Host
```

根字段：`version: 1`、`total_sectors: 60620800`、`entries: [...]`，可带 `description`、`ddr`、`usbplug`、`warnings`。`build_gpt` 只接受省略或 `false`；GPT 必须来自当前固件包，不再内置旧系统布局。

每项：`name`、`kind`（`partition` / `idb` / `gpt_primary` / `gpt_backup`）、`image`、`start_lba`；可带 `sectors`、`max_sectors`、`sha256`、`allow_trust`。数字接受整数或 `"0x..."` 字符串。`sectors` 如提供，必须等于文件长度向上取整到 512 字节的扇区数；`sha256` 为原文件的摘要，未提供时计算本地摘要并仍执行完整回读。覆盖 trust 必须明确 `allow_trust: true`。

预检不枚举 USB、不打开设备、不上传 RAM、不复位、不写盘；无需专有 DDR/usbplug 即可验证源分区包。CLI 默认同样保护 IDB。使用 `--skip-idb-if-current` 的离线预检仅校验候选源文件，**匹配判断延后到连接设备时**；不会把离线通过误报为 IDB 已匹配。

### 完整命令行

无参数启动 GUI；有参数使用同步 CLI，失败退出码为 `2`，ADB 返回其自身退出码。PowerShell 可接 `| Out-Host` 等待 WinExe 完成。

```powershell
E1Flasher.exe detect
E1Flasher.exe spl-check --expected-sha256 <64位十六进制>
E1Flasher.exe backup --out C:\E1-backup --include-userdata --usbplug C:\components\usbplug.bin
E1Flasher.exe flash --plan C:\firmware\flash.json --dry-run
E1Flasher.exe flash --plan C:\firmware\flash.json --ddr C:\components\ddr.bin --usbplug C:\components\usbplug.bin
E1Flasher.exe flash-file --file C:\firmware\idbloader.img --lba 0x40 --allow-idb-update --skip-idb-if-current
E1Flasher.exe adb devices -l
E1Flasher.exe self-test
```

- `backup` 支持 `--include-userdata`、`--include-sdcard`；默认均关闭。
- `flash` / `flash-file` 支持 `--dry-run`、`--allow-idb-update`、`--skip-idb-if-current`。**CLI 不弹确认框**；`--allow-idb-update` 是操作者明确承担 IDB 更新风险的授权。
- 设备命令均可指定 `--ddr <文件>`、`--usbplug <文件>`；显式 `--ddr` 使用外部选择逻辑，省略时寻找本机提取件/方案指定件。
- `detect` / `spl-check` 在可读 Loader 中直接读取 IDB/SPL 原始扇区摘要；裸 Maskrom 若有指定/已发现 DDR+usbplug，先仅上传 RAM 后读取，否则明确报告无法读取（不伪造摘要）。SPL 摘要不等同于整份 `idbloader.img` 文件摘要。
- 兼容旧式 `--dry-run --plan <json>`；`--unlock-idb` 是 `--allow-idb-update` 的兼容别名。

## ③ 简易 ADB 调试

自动查找程序旁 `adb.exe` / `adb\adb.exe`、`C:\platform-tools\adb.exe` 或 PATH，也可浏览定位。

- 刷新设备：`adb devices`。
- 重启进 Loader：`adb reboot loader`。
- 拉取系统日志：实时显示输出，并保存日志到用户文档目录的 `E1Flasher\adb-logs`。
- 打开交互 Shell：独立命令窗口运行 `adb shell`。
- 命令输入：仅输入 shell 命令内容，工具执行 `adb shell <命令>`，同时显示 stdout/stderr。

设备必须开启 ADB 调试并授权本机；多台 ADB 设备时请断开其他设备，或在命令中使用明确的 `-s` 参数。

## ④ 驱动与闭源组件下载

下载卡片仅打开默认浏览器，不自动下载或执行第三方程序：

- **DriverAssistant**：安装 Rockchip USB 驱动（设备管理器应使用 `rockusb.sys`，不是 WinUSB/libusb）。
- **[Rockchip 官方 rkbin](https://github.com/rockchip-linux/rkbin)**：查找 RK3308 DDR 与 usbplug，保存到程序旁或独立组件目录。公开 V2.07 是外部兼容/救砖备选；本机 V1.29 首选从本机备份提取，不保证公开仓库保留该版本。
- **[Google 官方 platform-tools](https://developer.android.com/tools/releases/platform-tools)**：解压至 `C:\platform-tools` 或程序旁 `adb` 目录，保证其中有 `adb.exe` 与配套 DLL。
- **[本仓 Releases](https://github.com/zjm54321/sougo-e1-system/releases)**：原厂恢复包 `v0.0.0` 与最新系统固件，解压到仓库外后选其中的 JSON/镜像。

## 源码职责

`RockUsb.cs`：原生驱动传输、RAM Loader、IDB/GPT、写入保护与校验。  
`FlasherEngine.cs`：后台备份/刷入、进度、ADB 和浏览器打开。  
`MainForm.cs`：四页中文 GUI、显式确认、路径与日志。  
`Program.cs`：默认 GUI、纯离线预检与自检。

`--self-test` 检查 IDB 保护/显式解锁、SPL/整区匹配跳过、GPT CRC32/解析、IDB DDR 提取、连续 RK RC4、双 DDR 选择和 CLI 解析，不连接硬件。
