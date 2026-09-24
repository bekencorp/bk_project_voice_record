# audio_ns_recoder — 智能录音卡一期固件

| 项 | 值 |
|----|-----|
| 文档更新 | 2026-08-31 |

BK7258 量产录音工程（SDK 工程名 `audio_ns_recoder`）：BLE 控制/推流、Opus 写 eMMC、WiFi/FTP 下载、USB MSC U 盘。

## 编译

在 **SDK 根目录** `bk7258_avdk_2.0.2/` 执行：

```bash
make bk7258 PROJECT=audio_ns_recoder
```

产物：`build/audio_ns_recoder/bk7258/all-app.bin`

## 文档

| 文档 | 用途 |
|------|------|
| [APP_BLE_WIFI_PROTOCOL.md](./APP_BLE_WIFI_PROTOCOL.md) | 对外 BLE/FTP 协议（App 联调） |
| [DEVELOPER_GUIDE.md](./DEVELOPER_GUIDE.md) | 架构、数据流、扩展方式 |
| [MODULES_GUIDE.md](./MODULES_GUIDE.md) | 各模块职责与 API |
| [IMPLEMENTATION_STATUS.md](./IMPLEMENTATION_STATUS.md) | 一期实现进度与验收清单 |

## 目录结构

```
audio_ns_recoder/
├── config/                  # bk7258 / cp1 分区与 Kconfig
├── main/
│   ├── app_main.c           # CPU0 入口 + rec 串口 CLI
│   ├── audio/               # AEC + Opus 编码
│   ├── ble/                 # GATT 服务
│   ├── storage/             # FAT、sd_writer、disk_guard
│   ├── state_machine/       # 开停录 FSM
│   ├── device/              # 消息队列、rec_config.h
│   ├── network/
│   │   ├── ftp_file_svc.c   # WiFi AP + FTP 编排
│   │   └── ftp/             # vendored FTPD + vfs（本工程内编译）
│   ├── lvgl/                # SquareLine LVGL + ui_ipc
│   ├── battery/
│   └── vendor/              # Flash 分区表
└── 录音卡资料/              # 硬件说明、PC Opus 解码工具
```

> FTP 源码 vendored 在 `main/network/ftp/`（基底来自 `bk_idk/components/app/ftp/`），因 SDK `app` 组件 **CMake 未编入** ftp 且缺少本工程所需 vfs 增强；**不修改 `bk_idk`**。2026-08 已合入大文件稳传修复与 RETR 吞吐调优（见 [DEVELOPER_GUIDE.md](./DEVELOPER_GUIDE.md) §9）。

## 快速验证

| 操作 | 方式 |
|------|------|
| 开/停录 | KEY1 **长按**切换，或 BLE `START/STOP_RECORD` |
| 看 SD 文件 | 串口 **`rec ls`**（不是 `rec list`） |
| 查单文件 | `rec stat <文件名>` |
| 读 SD 十六进制 | `rec peek <文件> <offset> [len]`（绕过 FTP，对比源文件） |
| FTP 下载 | `rec ftp start` → PC 连热点 → FTP `LIST/RETR` |
| U 盘读文件 | 停录后 KEY1 双击进入 MSC，PC 打开 `RECORD/` |
| Opus 格式 | 自定义帧 `[1B len][payload]…`，每帧 81B（1+80）；见协议 §7 |

### 串口 `rec` 命令

```
rec ls                          # 列出 1:/RECORD 下 .opus（不含 .partial）
rec stat <file>                 # 文件大小 / cluster
rec peek <file> <offset> [len]  # 从 SD 直读 hex，默认 len=24
rec clear                       # 删除 RECORD 下全部 .opus
rec ftp {start|stop|info}       # WiFi AP + FTP（等同 BLE START_WIFI_AP）
rec ble stream {start|stop|info} # BLE 实时推流调试
rec                             # 无参数或未知子命令 → 打印帮助
```

默认 FTP 凭据见 `main/device/rec_config.h`（SSID `recoder`，用户 `recorder`，目录 `1:/RECORD`）。

### 编码器状态行（约 1s 一条）

```
F450  S0  M0  N77  V0  A199
```

| 字段 | 含义 |
|------|------|
| F | 已编码 Opus 帧数 |
| S | sd_writer 写队列积压帧数 |
| V | VAD 相关积压（未开 VAD 时多为 0） |
| A | 编码线程本轮耗时 (ms) |

停录成功标志：`drain complete rb=0` → `saved ... bytes=N` → `record stop done ret=0`。

## 存储与 SD 说明

- 录音目录：`1:/RECORD`，录音中写 `*.opus.partial`，停录 rename 为 `*.opus`。
- 写盘策略：ring buffer 约 90% 或 **64KB** 触发 flush；录音 SDIO 时钟索引 **11（40MHz）**，写前会 restore clock。
- 日志里偶发 `disk_read timeout → do reset` 多为读 SD（如空间检查）与写盘争用；若 `saved` 且 `ret=0` 则文件通常完整。应用 `rec peek` / `rec stat` 进一步确认。

## FTP 说明（2026-08）

- **编排**：`ftp_file_svc.c`（WiFi AP、idle 超时、与 BLE 互斥）。
- **协议/读盘**：vendored `network/ftp/`（`ftpd.c` + `vfs.c`），经 `disk_guard` 与 `sd_writer` 串行访问 FatFS。
- **调参**：`FTPD_RETR_READ_MAX=2048`，数据通道 fifo `4096`（较 IDK 原版 512/2000 更快）。
- **开 FTP 时**：`vfs_cache_build` 预扫目录；偶发开头 **1 次** `CMD18 crc fail` + FatFS reset（约 **0.7～0.8 s**），之后传输稳定。大文件下载不应再因 idle 误杀或 silent retry 损坏。
- **验收**：PC `RETR` 后与 `rec peek <file> <offset>` 同偏移 hex 对比；详见 [IMPLEMENTATION_STATUS.md](./IMPLEMENTATION_STATUS.md) §6。

## Git

本目录在 SDK 汇总仓 `bk_avdk_voice_record` 中可作为独立 submodule 维护。完整编译请 clone SDK 并 `--recurse-submodules`。

## 硬件资料
硬件资料放置在projects/audio_ns_recoder/录音卡资料/硬件资料，Recording_Card_HW_Schematic_PCB_v2.tar.gz里面放置的为V2 demo板的硬件资料。