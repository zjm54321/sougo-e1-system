# 编译、签名、OTA 发布与刷机指南

本仓库采用 **Rust (`cargo`) + LLVM (`clang`/`lld`) + `just`** 工具链。全部固件编译、rootless 根文件系统组装与签名打包由 [`crates/xtask`](../crates/xtask/) 统一编排，在 **Nix** 与 **常规 Linux 宿主机** 下共用同一套锁文件与命令。

---

## 1. 锁文件管理（`flake.lock` + `Cargo.lock`）

仓库维护两份自动生成锁文件以保证构建可复现：

| 锁文件 | 锁定范围 | 说明 |
| --- | --- | --- |
| [`flake.lock`](../flake.lock) | `nixpkgs` 工具链与 [`flake.nix`](../flake.nix) 声明的上游源码分支（`linux-rockchip`、`u-boot`、`umtprd`、`adbd`、`odas`） | 唯一上游版本真源；Nix 直接使用，常规宿主机由 `just fetch` 读取该 JSON 拉取同一提交 |
| [`Cargo.lock`](../Cargo.lock) | 根工作区（`crates/*`）的 Rust 依赖 | 由 `cargo --locked` 严格校验 |

工作目录与产物目录默认为 `.work/` 与 `out/`，可通过 `E1_WORK_DIR` 与 `E1_OUT_DIR` 覆盖。

---

## 2. 本地构建

### 2.1 使用 Nix（推荐）

在启用 flakes 的 `x86_64-linux` / `aarch64-linux` 主机上，[`flake.nix`](../flake.nix) 自动提供全部交叉编译与 rootless 打包环境：

```bash
# 运行工作区检查与单元测试
nix flake check
nix develop --command just test

# 交叉编译 AArch64 musl 应用与原生 C 组件（adbd / umtprd / odas）
nix build

# 在开发环境中执行完整构建
nix develop --command just all
```

### 2.2 常规 Linux 宿主机

在宿主机安装以下工具后即可直接运行 `just`：
- **核心工具链**：`cargo` / `rustc`（含 `aarch64-unknown-linux-musl` target）、`clang`、`ld.lld`、`llvm-ar`、`llvm-objcopy`、`llvm-ranlib`、`just`。
- **构建与打包工具**：`apk`（`apk-tools`）、`fakeroot`、`rauc`、`mke2fs`、`mkfs.erofs`、`dtc`、`swig`、`openssl`、`cmake`、`ninja`、`make`、`bison`、`flex`、`bc`、`lz4`、`kmod`、`curl`、`git`、`patch`。

```bash
just fetch        # 按 flake.lock 拉取上游源码
just check        # 工作区编译检查
just test         # 工作区单元测试
just preview      # 桌面 Slint 实时预览
just all          # 端到端构建并签名打包 OTA
```

### 2.3 `just` 构建目标一览（[`justfile`](../justfile)）

以下命令在 Nix（`nix develop --command just <target>`）与常规宿主机下行为一致：

| 命令 | 说明 |
| --- | --- |
| `just fetch` | 解析 `flake.lock` 拉取内核、U-Boot、`umtprd`、`adbd`、`odas` 源码 |
| `just check` | 执行 `cargo check --workspace` |
| `just test` | 运行工作区全部主机测试 |
| `just preview` | 启动桌面 `system-ui` 预览（支持 `--render-dir <DIR>` 导出 320×320 PNG） |
| `just packages [release\|debug]` | 交叉编译全部 Rust 应用及 `adbd`、`umtprd`、`odas` |
| `just kernel` | 应用 `bsp/kernel/patches/01-..07-*.patch` + `ac107`，以 `-mtune=cortex-a35` 编译 Linux 6.12 内核、模块与 DTB |
| `just uboot` | 编译主线 U-Boot `v2026.10` SPL、带原厂 BL31 的 SHA-256 FIT（`u-boot.itb`）与 `boot.scr` |
| `just rootfs [release\|debug]` | Rootless 组装签名 Alpine `edge` 根文件系统（`release` 为只读 LZ4HC `EROFS`，`debug` 为可写 `ext4`） |
| `just ota [release\|debug]` | 生成冗余 `uboot_env.img`、`boot_slot.img` 与签名 RAUC `verity` 升级包（含 `uboot` + `boot` + `rootfs`） |
| `just all` | 串行执行 `fetch` → `packages` → `kernel` → `uboot` → `rootfs` → `ota` |
| `just clean` | 清理构建缓存与临时目录 |

> 可通过 `E1_TAG_OVERRIDE=SE1A.261207.001` 固定构建号，通过 `JOBS=8` 指定并行度。

---

## 3. RAUC 签名 PKI 与校验

### 3.1 公私钥分离
- **公开证书**（提交于仓库，装入固件 `/etc/rauc/ca.cert.pem`）：`system/keys/rauc-ca.cert.pem`（Root CA）与 `system/keys/rauc-release.cert.pem`（发布签名证书）。
- **私钥**（保持离线与 gitignored）：`system/keys/rauc-ca.key.pem` 与 `system/keys/rauc-release.key.pem`（仅本地离线保管或通过 GitHub Secret `RAUC_SIGNING_KEY_PEM` 注入 CI）。

### 3.2 主机端验签

```bash
rauc info --confopt=keyring:check-purpose=any \
  --keyring=system/keys/rauc-ca.cert.pem \
  out/e1-<BUILD_ID>.raucb
```

`just ota` 打包完成后会自动执行验签并生成 `out/ota.json`（记录各镜像 SHA-256 与冗余环境双副本 CRC32）。

---

## 4. GitHub Actions 自动发布

[`.github/workflows/release-ota.yml`](../.github/workflows/release-ota.yml) 基于 Nix Flakes 自动完成构建、签名与发布：

1. 在仓库 **Settings → Secrets and variables → Actions** 配置 `RAUC_SIGNING_KEY_PEM`（对应的 `rauc-release.key.pem` 内容；签名时以 `umask 077` 写入临时文件并在退出时清理）。
2. 推送 `SE1A.YYMMDD.NNN` 格式标签即可触发 **`release`（只读 `EROFS`）** 构建并发布 `.raucb` 与 `SHA256SUMS` 至 GitHub Releases：
   ```bash
   git tag SE1A.261207.001
   git push origin SE1A.261207.001
   ```

---

## 5. Windows 安全刷机与首次迁入 8 分区 A/B

首次从原厂固件迁入 8 分区 A/B 布局通过 Windows USB 刷入；此后升级直接经由无线 OTA 完成：

1. 安装 Rockchip `rockusb.sys` 驱动，准备刷机包及刷机计划 JSON（8 分区 GPT 由 `cargo xtask gpt --layout clean` 生成并校验 CRC32）。
2. **先执行离线预检**：
   ```powershell
   .\rk_safe_flasher.exe --plan <FLASH_PLAN_JSON> --dry-run
   ```
   确认输出 `Preflight PASSED. IDB LBA 34..0x1FFF hard guard active.` 且全部 SHA-256 与 GPT CRC32 校验通过。
3. 开机按住 **`Vol-`** 连接电脑进入 RockUSB Loader（红灯常亮、USB 枚举为 `2207:330d`；双槽均损坏时 SPL 自动进入 Maskrom `2207:330e`）。
4. 执行刷机：`rk_safe_flasher.exe` 校验 eMMC 容量等于 `60,620,800` 扇区，强制保护 IDB（`LBA 34..0x1FFF`）与 `trust`（`LBA 0x3000..0x3FFF`），按序写入分区后提交主备 GPT。

---

## 6. 恢复原厂固件（`v0.0.0`）

1. 将个人原厂备份或 Releases `v0.0.0` 脱敏原厂恢复包放入本地 `<BACKUP_DIR>`。
2. 先预检再于 Loader 模式下执行恢复：
   ```powershell
   .\restore_stock.ps1 -BackupDirectory "<BACKUP_DIR>" -DryRun
   .\restore_stock.ps1 -BackupDirectory "<BACKUP_DIR>" -Reboot
   ```

> 原厂恢复同样保护 IDB（`LBA 34..0x1FFF`）；脱敏恢复包仅含系统分区，回滚前请通过 USB MTP 或 SSH 备份 `/data/recordings`。
