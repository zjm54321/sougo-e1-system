# 编译、签名、OTA 发布与刷机指南

SogouOS 的所有上游源码与模型均锁定在 [`sources.lock`](../sources.lock)，支持 **本地 Nix 可复现构建** 与 **GitHub Actions 全自动构建签名发布** 两种完全一致的路径。

---

## 1. 上游源码锁定清单（`sources.lock`）

构建前需确保外部上游源码目录严格检出到 [`sources.lock`](../sources.lock) 指定的 40 位提交哈希：

| 组件 | 仓库 / 下载地址 | 锁定提交 / 校验 | 默认工作目录（`$BUILD` 下） |
| --- | --- | --- | --- |
| **U-Boot** | `https://github.com/rockchip-linux/u-boot.git` | `1c535d65b8509f388d09e49fb6961f49fda35a1d` | `$BUILD/u-boot-rk` |
| **Linux 6.12.69** | `https://github.com/rockchip-linux/kernel.git` | `470f9dccbdc42e7b8a824d0a5c5640a10e9457d2` | `$BUILD/kernel-6.12` |
| **LVGL 9.2** | `https://github.com/lvgl/lvgl.git` | `933b2352bfec08b231e289546286aa0ef63d5ef8` | `$BUILD/lvgl` |
| **uMTP-Responder** | `https://github.com/viveris/uMTP-Responder.git` | `8f20c6f8d47d1057c9793aa23bd0a678d54084e3` | `$BUILD/uMTP-Responder` |
| **RNNoise (v0.2)** | `https://github.com/xiph/rnnoise.git` | `904a876dce1f9ab8860c0a5000ed151f9f6eef58`（系统工具链构建另应用修复 `372f7b4b76cde4ca1ec4605353dd17898a99de38`） | `$BUILD/rnnoise` |
| **RNNoise 模型** | `https://media.xiph.org/rnnoise/models/rnnoise_data-0b50c45.tar.gz` | SHA-256 `4ac81c5c0884ec4bd5907026aaae16209b7b76cd9d7f71af582094a2f98f4b43` | 下载至 `$BUILD/rnnoise/` |

默认构建根路径为 `BUILD=/tmp/opencode/sogou-e1-build`，可通过环境变量 `BUILD` 覆盖。

---

## 2. 本地 Nix 完整构建步骤

### 2.1 前置要求
- Linux x86_64 主机（WSL2 / NixOS / 常见 Linux 发行版），已安装 `nix`（启用 flakes 或传统 `nix-shell`）并配置免密 `sudo -n`（`build-rootfs.sh` 与 `pack-ab-images.sh` 需执行 `debootstrap`、`chroot`、文件系统打包与检查）。
- 启用 `binfmt_misc` 支持（`build-rootfs.sh` 会自动注册 `qemu-aarch64`）。

### 2.2 拉取锁定上游源码

```bash
export BUILD=/tmp/opencode/sogou-e1-build
mkdir -p "$BUILD/out"
source sources.lock

fetch_locked() {
    local repo=$1 rev=$2 target=$3
    if [[ ! -d "$target/.git" ]]; then
        git init "$target"
        git -C "$target" remote add origin "$repo"
    fi
    git -C "$target" fetch --depth=1 origin "$rev"
    git -C "$target" checkout --detach FETCH_HEAD
    [[ $(git -C "$target" rev-parse HEAD) == "$rev" ]]
}

fetch_locked "$UBOOT_REPO"  "$UBOOT_REV"  "$BUILD/u-boot-rk"
fetch_locked "$KERNEL_REPO" "$KERNEL_REV" "$BUILD/kernel-6.12"
fetch_locked "$LVGL_REPO"   "$LVGL_REV"   "$BUILD/lvgl"
fetch_locked "$UMTPRD_REPO" "$UMTPRD_REV" "$BUILD/uMTP-Responder"
fetch_locked "$RNNOISE_REPO" "$RNNOISE_REV" "$BUILD/rnnoise"
```

### 2.3 编译底层与用户态二进制

各脚本检测到本地存在 `nix` / `nix-shell` 且未设置 `SOGOU_USE_SYSTEM_TOOLS=1` 时，会自动进入所需 Nix 工具环境并强制清理 Nix RPATH、将动态链接器设为 `/lib/ld-linux-aarch64.so.1`（兼容 Debian 13 glibc）：

```bash
# 1. 编译 U-Boot next-dev 并生成/验证 uboot.img (2x 1 MiB LOADER)
bash scripts/build-uboot.sh

# 2. 编译 Linux 6.12.69-sogou-e1 内核、DTB、模块与 boot.img / resource.img
#    （自动应用 bsp/kernel/drivers/*.patch 与 bsp/kernel/config/sogou-e1.fragment）
bash scripts/build-kernel.sh

# 3. 编译音频 DSP 引擎与 librnnoise.so.0
bash packages/dsp/build.sh cross

# 4. 编译早期启动动画播放器 sogou-bootanim 与极简模式 PID 1 程序 sogou-minimal
bash packages/bootanim/build.sh
bash packages/minimal/build.sh

# 5. 编译 uMTP-Responder（MTP 录音文件传输守护进程）
nix-shell -p pkgsCross.aarch64-multiplatform.stdenv.cc gnumake patchelf --run '
  export NIX_DONT_SET_RPATH=1 NIX_LDFLAGS= NIX_LDFLAGS_FOR_TARGET=
  make -C "$BUILD/uMTP-Responder" -j"$(nproc)" CC=aarch64-unknown-linux-gnu-gcc \
    LDFLAGS="-Wl,--dynamic-linker=/lib/ld-linux-aarch64.so.1"
  patchelf --remove-rpath "$BUILD/uMTP-Responder/umtprd"
  install -m 0755 "$BUILD/uMTP-Responder/umtprd" "$BUILD/out/umtprd"
'

# 6. 编译模块化 LVGL 9.2 SystemUI、libsogou_m3.so 及全部 5 个应用插件
bash packages/ui/build.sh cross
```

> **单应用快速重编与主机测试**：
> - 单独重编某一 UI 插件：`bash packages/ui/build.sh --app recorder`（支持 `recorder`、`library`、`bt-mic`、`settings`、`presenter`）。
> - 主机渲染预览与 ASan/UBSan 压力测试：`bash packages/ui/build.sh host`、`bash packages/ui/build.sh stress`。
> - 音频 DSP 单元测试与多场景仿真验证：`bash packages/dsp/build.sh test-doa`、`bash packages/dsp/build.sh verify`。

### 2.4 构建根文件系统（Debug vs Release）

```bash
# Debug 配置：可写 ext4 (userdebug)，默认开启 SSH，持久化日志
bash scripts/build-rootfs.sh --profile debug

# Release 配置：只读 LZ4HC EROFS (user)，默认关闭 SSH，内存 tmpfs 日志
bash scripts/build-rootfs.sh --profile release
```

- 如需修改版本标识，可传入环境变量 `SOGOU_BUILD_ID=SE1A.261204.001`（必须匹配 `^SE1A\.[A-Za-z0-9._-]+$`；未指定时读取 `system/rootfs/overlay/etc/sogou/build.prop`）。
- 若已完成过一次 Debian bootstrap，仅修改了 overlay、内核模块或应用二进制，可附加 `--repack` 跳过重新下载 Debian 包：
  ```bash
  bash scripts/build-rootfs.sh --repack --profile release
  ```

### 2.5 打包 OTA 升级包 vs 完整 Windows 工厂刷机包

`scripts/pack-ab-images.sh` 接受以下核心参数：

| 模式 | 命令示例 | 说明与前置条件 |
| --- | --- | --- |
| **仅生成签名 OTA 包（纯仓库模式）** | `bash scripts/pack-ab-images.sh --ota-only --profile release` | 无需原厂闭源 `oem.img`；生成 `sogou-e1-<BUILD_ID>.raucb`、`.sha256`、`boot_a.img`、`rootfs_a.img`、`resource.img`、`uboot.img`。 |
| **生成完整 Windows USB 工厂包** | `SOGOU_STOCK_OEM=/path/to/oem.img bash scripts/pack-ab-images.sh --profile release` | 除上述 OTA 产物外，生成 `boot_slot_b.img`、`data.img`、12 分区 GPT、`tools/flasher/plans/debian13_ab.json` 与 `sogou-e1-debian13-v3-windows.zip`。要求传入原厂 `oem.img` 且校验 SHA-256 为 `54d1027a41a22d0fd11cdc5f87d25fe8dc3371a180570720c34f99b48c8f7e37`。 |
| **一步构建 rootfs 并打包** | `bash scripts/pack-ab-images.sh --build-rootfs --ota-only --profile release` | 内部先调用 `scripts/build-rootfs.sh --profile <profile>` 再执行打包。 |

---

## 3. RAUC 签名 PKI 与 `RAUC_SIGNING_KEY_PEM` 配置

### 3.1 公私钥分离原则
- **公开信任锚与发布证书**（可提交至仓库，安装于固件 `/etc/rauc/keyring.pem`）：
  - `system/keys/rauc-ca.cert.pem`（Root CA，RSA 4096）
  - `system/keys/rauc-release.cert.pem`（Release Signer，`CA:FALSE`，`extendedKeyUsage=critical,codeSigning`）
- **私钥**（**绝不提交至 Git、绝不打入固件或 Windows ZIP**）：
  - `system/keys/rauc-ca.key.pem`（离线冷备份，仅在轮换发布证书时使用）
  - `system/keys/rauc-release.key.pem`（仅本地离线保管，或作为 GitHub Secret 注入 CI）

### 3.2 本地生成自定义 PKI（适用于 Fork 自建固件）
若你正在维护自己的 Fork，可在清空或移走 `system/keys/rauc-*.pem` 后运行：
```bash
bash scripts/prepare-rauc-keys.sh
```
脚本会自动生成 4096-bit RSA 根 CA 与带 `Code Signing` 扩展用途的发布证书并校验公私钥匹配。

### 3.3 主机端校验签名包
未加载设备 `system.conf` 的主机版 RAUC 默认以 S/MIME 校验证书，会拒绝 Code Signing 证书。验证时必须显式指定用途：
```bash
rauc info --confopt=keyring:check-purpose=codesign \
  --keyring=system/keys/rauc-ca.cert.pem \
  /tmp/opencode/sogou-e1-build/out/sogou-e1-<BUILD_ID>.raucb
```

---

## 4. GitHub Actions 自动构建与发布（`.github/workflows/release-ota.yml`）

仓库内置 [`release-ota.yml`](../.github/workflows/release-ota.yml)，在 `ubuntu-24.04` runner 上设置 `SOGOU_USE_SYSTEM_TOOLS=1` 执行完整无人工干预的 AArch64 交叉编译、签名与发布。

### 4.1 一次性配置 Secret
1. 确保仓库的 `system/keys/rauc-ca.cert.pem` 与 `system/keys/rauc-release.cert.pem` 已提交。
2. 在 GitHub 仓库进入 **Settings → Secrets and variables → Actions → New repository secret**：
   - Name: `RAUC_SIGNING_KEY_PEM`
   - Value: 对应的 `rauc-release.key.pem` 完整 PEM 内容（工作流在签名期间以 `umask 077` 写入临时文件，无论成功与否均在退出与 `if: always()` 步骤使用 `shred --remove=unlink` 彻底销毁）。

### 4.2 触发方式与发布产物
- **自动发布（推荐）**：推送符合 `SE1A.*` 命名规则的 Git 标签，默认构建 **`release`（只读 EROFS）** 配置：
  ```bash
  git tag SE1A.261204.001
  git push origin SE1A.261204.001
  ```
- **手动触发**：在 GitHub Actions 页面选择 **Build and release signed Sogou E1 OTA → Run workflow**，可自由选择 `profile`（`release` 或 `debug`），工作流将按 `SE1A.<YYMMDD>.<RUN_NUMBER>` 生成版本号。
- **发布产出**：
  - **GitHub Release 附件**（供设备端 `sogou-ota` 直接拉取）：`sogou-e1-<BUILD_ID>.raucb` 与 `sogou-e1-<BUILD_ID>.raucb.sha256`。
  - **Workflow Artifact**（保留纯仓库 A/B 分区镜像）：`boot_a.img`、`rootfs_a.img`、`resource.img`、`uboot.img`。

---

## 5. Windows 安全刷机流程（首次从原厂迁入 SogouOS）

首次将搜狗 E1 从原厂固件切换至 12 分区 RAUC A/B 架构需要通过 Windows USB 刷入工厂包（此后所有系统升级均可直接通过 OTA 完成）：

1. 在 Windows 安装 Rockchip `rockusb.sys` 驱动，解压 `sogou-e1-debian13-v3-windows.zip`。
2. **必须先执行离线预检（不打开 USB、不写设备）**：
   ```powershell
   .\rk_safe_flasher.exe --plan .\plans\debian13_ab.json --dry-run
   # 或使用 PowerShell 封装脚本
   .\flash_debian13.ps1 -DryRun
   ```
   确认输出 `Preflight PASSED. IDB LBA 34..0x1FFF hard guard active.` 且所有 12 项 SHA-256 与 GPT CRC32 校验通过。
3. 将设备进入 RockUSB Loader 模式（进入后录音键 `GPIO0_A7` 红灯常亮、屏幕显示 Loader 图标），通过 USB 连接电脑，双击 `点我刷入_Debian13新固件.bat` 或运行：
   ```powershell
   .\flash_debian13.ps1 -Reboot
   ```
   `rk_safe_flasher.exe` 会先校验 eMMC 总容量严格等于 `60,620,800` 扇区，再按序写入各分区（**硬拦截 IDB LBA `34..0x1FFF` 且跳过 `trust` 与 `rootfs_b`**），最后写入 Backup GPT 与 Primary GPT。

---

## 6. 恢复原厂固件（`v0.0.0` 脱敏原厂备份）

如需将设备完整回滚至原厂分区布局与固件：

1. 准备好你自己的原厂分区备份目录（或从仓库 `v0.0.0` 脱敏原厂备份 Release 获取的 `raw/` 分区镜像与 `stock_primary_gpt.bin` / `stock_backup_gpt.bin`），统一放置在本地目录 `<BACKUP_DIR>` 下。
2. 检查刷机计划（如 `tools/flasher/plans/restore_stock.json`）中的镜像路径指向 `<BACKUP_DIR>` 中对应的 `part_00_uboot`..`part_08_userdata` 与原厂 GPT 文件，并先执行离线预检：
   ```powershell
   .\restore_stock.ps1 -BackupDirectory "<BACKUP_DIR>" -DryRun
   ```
3. 确认预检通过且设备已处于 Loader 模式后执行回滚：
   ```powershell
   .\restore_stock.ps1 -BackupDirectory "<BACKUP_DIR>" -Reboot
   ```

> **回滚注意事项**：
> - 原厂恢复计划会恢复 `uboot`、`trust`（计划显式声明 `allow_trust: true`）、`misc`、`boot_a/b`、`system_a/b`、`oem`、`userdata` 以及原厂主备 GPT，**依然严格保持原厂 IDB（LBA `34..0x1FFF`）不触碰**。
> - 脱敏原厂固件备份**不包含**原厂 27 GiB `sdcard` 用户数据分区，回滚后原厂用户文件不会自动复原，请提前自行备份重要录音。
