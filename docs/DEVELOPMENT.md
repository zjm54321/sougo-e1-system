# 开发指南

本文档面向参与系统与功能开发的开发者，说明如何连接设备、调整系统配置、在桌面预览与调试代码，以及通过 RAUC A/B 安全热部署到备用槽位。

---

## 1. 连接设备

### 1.1 通过 USB MTP 取出密钥并 SSH 登录

设备支持仅公钥登录的 OpenSSH 服务（`PermitRootLogin no`、`PasswordAuthentication no`），登录用户为 `sogou`（属于 `wheel` 组，已配置免密 `doas` / `sudo`）。

1. 在设备 **设置 → 已连接的设备 → USB** 将模式切换为 **文件传输（MTP）**，通过 USB 连接电脑。
2. 打开设备磁盘下的 **`Config/ssh/`**，系统首次启动已自动生成 `ed25519` 密钥对（`id_ed25519` 私钥与 `authorized_keys` 公钥；若移除会在下次启动或同步时自动重建）。
3. 将 `id_ed25519` 复制到本地并设置权限后登录（设备 IP 可在 **设置 → 网络与互联网 → 当前已连接** 查看）：
   ```bash
   chmod 600 id_ed25519
   ssh -i id_ed25519 sogou@<DEVICE_IP>

   # 登录后可直接使用免密提权
   doas rauc status
   ```
4. **替换为个人公钥**：将你本机的 `~/.ssh/id_ed25519.pub` 写入 MTP 磁盘的 `Config/ssh/authorized_keys`（并可按需删除自动导出的私钥副本），设备会在 1 秒内自动同步生效。

### 1.2 通过 USB MTP 预置 Wi-Fi

在 MTP 磁盘的 **`Config/wifi/`** 下新建 `<SSID>.psk`（包含非 ASCII 字符的 SSID 使用 `=<HEX_SSID>.psk`，开放网络使用 `<SSID>.open`），写入标准 `iwd` 配置即可自动同步到设备并触发连接：

```ini
[Security]
Passphrase=<YOUR_WIFI_PASSWORD>
```

### 1.3 使用 USB ADB

在设备 **设置 → 系统 → 开发者选项** 中开启 **USB ADB**（或通过 SSH 执行 `doas system-server ctl '{"type":"usb","adb":true}'`），即可在任意 USB 主模式下叠加原生 FunctionFS ADB（Windows 自动识别 WINUSB）：

```bash
adb devices
adb shell
adb push local_file /data/tmp/
```

---

## 2. 系统配置

### 2.1 板级清单（`board/rk3308-e1.toml`）

[`board/rk3308-e1.toml`](../board/rk3308-e1.toml) 集中定义设备标识、FHS 路径、8 分区 GPT 几何、USB VID/PID、8 麦克风坐标与显示参数：

```toml
[paths]
state_dir = "/data"       # 持久数据（/data/recordings、/data/config、/data/rauc）
runtime_dir = "/run"      # 运行态与 IPC（/run/system-server.sock）
config_dir = "/etc"       # 系统配置（/etc/build.prop、/etc/rauc/ca.cert.pem）
prefix_dir = "/usr"       # 可执行文件前缀（/usr/bin）
```

修改清单后重新编译，所有 crate（`e1-core`、`system-server`、`system-ui`、`xtask`）自动读取最新定义。

### 2.2 环境变量覆盖

本地调试或沙箱测试可通过环境变量覆盖默认目录与模型位置：

| 环境变量 | 默认值 | 说明 |
| --- | --- | --- |
| `E1_BOARD_CONFIG` | 编译期内置 `board/rk3308-e1.toml` | 指定外部板级清单路径 |
| `E1_STATE_DIR` | `/data` | 覆盖持久数据根目录 |
| `E1_RUNTIME_DIR` | `/run` | 覆盖运行态与 IPC 套接字目录 |
| `E1_CONFIG_DIR` | `/etc` | 覆盖系统配置目录 |
| `E1_PREFIX_DIR` | `/usr` | 覆盖可执行文件前缀 |
| `E1_MODEL_DIR` | `/usr/share/e1/models`（或本地缓存） | 指定神经降噪模型权重目录 |

### 2.3 录音与降噪参数（`/data/recorder_config.json`）

普通模式与极简模式共享录音配置，修改后会在下一次录音生效：

```json
{
  "sample_rate": 96000,
  "save_tracks": "both",
  "denoiser": "off",
  "minimal_auto_blank": true
}
```

- `sample_rate`：`96000`（JAS Hi-Res）、`48000`、`16000`。
- `save_tracks`：`both`（同时保留 8 轨原声与处理轨）、`raw`、`processed`。
- `denoiser`：`off`、`gtcrn`、`ulunas`、`fastenhancer_t`、`fastenhancer_b16`、`fastenhancer_b48`、`dfn3_ll`。
- `minimal_auto_blank`：极简模式下是否 3 秒自动关闭背光（`true` / `false`）。

---

## 3. 开发、调试与热部署

### 3.1 桌面实时预览 UI

开发界面时直接在宿主机启动 `winit` 交互预览，支持完整手势、按键模拟与 320×320 离屏截图：

```bash
# 交互式桌面预览（可指定起始页面 0..15）
just preview
just preview --screen 3

# 无头批量导出全套 320×320 PNG 与预览图库
just preview --render-dir ./preview-out
```

### 3.2 扩展系统功能与界面

系统采用强类型 JSON-IPC 解耦前后端，新增一项设备能力通常遵循三步：

1. **定义 IPC 契约（`crates/e1-core/src/ipc.rs`）**：在 `IpcRequest` / `SystemEvent` 中添加请求或事件变体，确保前后端共享同一序列化协议。
2. **实现后台服务（`crates/system-server/src/`）**：在对应模块（`audio_recorder.rs`、`connectivity/`、`usb.rs`、`power.rs`、`updater.rs`）编写逻辑并在 `ipc_server.rs` 路由；调试时可直接命令行调用验证：
   ```sh
   system-server ctl status
   system-server ctl '{"type":"led","name":"green","pattern":"32 500 0 500"}'
   ```
3. **接入 Slint 界面（`crates/*-ui/`）**：在 `ui/screens/*.slint` 更新界面组件，在 `src/runtime.rs` 与 `src/hw_hal.rs` 的后台工作线程中发起 IPC 调用并消费推送事件。

### 3.3 本地单元测试

提交前运行全工作区主机测试（覆盖板级清单、IPC 协议、FLAC 编解码与断电恢复、降噪数值精度、GPT 与 RAUC 环境校验等）：

```bash
just check
just test
```

### 3.4 通过 RAUC A/B 安全热部署到备用槽位

日常实机验证直接构建签名 `.raucb` 并写入非活动槽位，现有正在运行的槽位保持完整，启动异常时由 `dw_wdt`（60 秒）自动复位并在 3 次失败后回滚：

```bash
# 1. 在宿主机构建并签名最新镜像（debug 配置默认开启 SSH/ADB）
just packages debug
just rootfs debug
just ota debug

# 2. 推送升级包到设备并安装至备用槽位
scp -i id_ed25519 out/e1-*.raucb sogou@<DEVICE_IP>:/data/ota/update.raucb
ssh -i id_ed25519 sogou@<DEVICE_IP> 'doas rauc install /data/ota/update.raucb && doas reboot'

# 3. 重启后确认新槽位已激活并验收通过
ssh -i id_ed25519 sogou@<DEVICE_IP> 'doas rauc status'
```
