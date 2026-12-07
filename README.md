# E1 System

面向 **搜狗 AI 录音笔 E1** 的开源系统，充分释放 8 麦克风阵列与整机硬件潜力。

[![设备](https://img.shields.io/badge/设备-搜狗%20E1-2563EB?style=flat-square)](docs/HARDWARE.md)
[![音频](https://img.shields.io/badge/音频-Hi--Res%2096kHz%20%2F%2024--bit-0F766E?style=flat-square)](docs/ARCHITECTURE.md)
[![降噪](https://img.shields.io/badge/降噪-五种神经网络降噪-7C3AED?style=flat-square)](docs/ARCHITECTURE.md)
[![更新](https://img.shields.io/badge/更新-双系统无线%20OTA-D97706?style=flat-square)](CHANGELOG.md)
[![许可](https://img.shields.io/badge/License-AGPL--3.0%20%2F%20GPL--2.0-16A34A?style=flat-square)](LICENSE)

## 特色亮点

- **Hi-Res 无损录音与五种新一代神经网络降噪**：原生兼容 Hi-Res 96 kHz / 24-bit 无损 FLAC 分段录制（意外断电不丢档），内置五种新一代本地神经网络降噪算法，配合 8 麦克风阵列实现实时声源方向追踪，支持降噪轨与 8 轨原声同步保存。
- **手表级 60 帧流畅交互**：全新 320×320 触控表盘与控制中心，60 帧跟手手势与动效，同时完整保留实体按键盲操、震动与呼吸灯反馈。
- **24-bit 电脑降噪麦 & 无线触控翻页笔**：插上电脑即可变身 24-bit 高清降噪 USB 麦克风；演讲或演示时可切换为无线翻页笔与便携触控板。
- **超低功耗极简模式**：一键切换纯按键像素录音界面，自动息屏省电并由底部红灯持续提示状态，适合长时间会议与随身盲录。
- **双系统防变砖更新 & 图形化刷机工具 `E1Flasher`**：支持在线检查并自动升级，升级异常时自动回滚至上一个正常系统；配套 Windows 图形化工具 **`E1Flasher`**（[`tools/flasher/`](tools/flasher/)），刷机前先完整备份原厂系统，随时一键还原。

## 快速开始

### 普通用户

1. **备份与刷入**：下载发布包并运行 Windows 图形化工具 **`E1Flasher`**（[`tools/flasher/`](tools/flasher/)），按指引备份原厂系统后一键刷入新固件；日后随时可无损恢复原厂。
2. **在线更新**：首次刷入后，直接在设备 **设置 → 系统 → 系统更新** 即可从 [GitHub Releases](https://github.com/zjm54321/sougo-e1-system/releases) 自动升级。

### 开发者

```bash
just preview    # 在电脑上实时预览 320×320 交互界面
just test       # 运行测试
just all        # 一键构建完整固件与升级包
```

设备调试、配置说明与二次开发详见 [`docs/DEVELOPMENT.md`](docs/DEVELOPMENT.md)。

## 进阶文档

| 文档 | 内容 |
| --- | --- |
| [`docs/DEVELOPMENT.md`](docs/DEVELOPMENT.md) | 开发者指南：连接设备、调整配置、界面预览与热部署 |
| [`docs/BUILDING.md`](docs/BUILDING.md) | 源码编译、签名发布、自动化工作流与安全刷机说明 |
| [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) | 系统分层架构、分区布局、双系统回滚与音频降噪设计 |
| [`docs/HARDWARE.md`](docs/HARDWARE.md) | 硬件规格、引脚映射、麦克风阵列与内核补丁说明 |
| [`CHANGELOG.md`](CHANGELOG.md) | 版本更新日志 |

## 开源协议

本项目原创代码基于 [GNU AGPL-3.0](LICENSE) 开源（各子模块具体协议见其清单文件），内核与引导程序补丁遵循对应上游的 `GPL-2.0` 协议。
