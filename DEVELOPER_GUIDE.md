# audio_ns_recoder 开发者指南

| 项 | 值 |
|----|-----|
| 文档版本 | v1.6 |
| 适用固件 | BK7258 `audio_ns_recoder` 一期 |
| 协议文档 | [APP_BLE_WIFI_PROTOCOL.md](./APP_BLE_WIFI_PROTOCOL.md) v1.3.4 |
| 更新日期 | 2026-08-31 |

本文档帮助新开发者快速理解工程架构、模块职责、数据流与扩展方式。对外通信细节以协议文档为准。

---

## 1. 项目概述

智能录音卡固件，运行在 **BK7258 三核 SMP** 方案上：

| 核心 | 角色 | 主要工作 |
|------|------|----------|
| **CPU0** | 主业务核 | 录音、编码、写卡、BLE、WiFi/FTP、状态机、消息调度 |
| **CPU1** | 显示核 | LVGL + NV3022 80×160 SquareLine（`RECORDER_UI_POLICY` 控制是否启动） |
| **CPU2** | 预留 | 分区保留，当前业务未使用 |

对外通道：

- **BLE GATT**：控制、状态、实时 Opus 推流（与 WiFi **硬互斥**）
- **WiFi SoftAP + FTP**：批量下载 SD 卡 `.opus` 文件

---

## 2. 目录结构

```
audio_ns_recoder/
├── APP_BLE_WIFI_PROTOCOL.md   # 对外协议（APP 联调必读）
├── DEVELOPER_GUIDE.md         # 本文档
├── Makefile / CMakeLists.txt
├── config/
│   ├── bk7258/                # CPU0 配置、分区表
│   └── bk7258_cp1/            # CPU1 LVGL 配置
└── main/
    ├── app_main.c             # CPU0 入口 + rec 串口 CLI
    ├── vendor_flash_partition.h
    ├── audio/                 # 录音 + AEC + Opus 编码
    ├── storage/               # storage_mgr + sd_writer + disk_guard
    ├── state_machine/         # 设备状态机
    ├── device/                # 消息队列 + rec_config.h
    ├── battery/
    ├── ble/
    ├── network/
    │   ├── ftp_file_svc.c     # WiFi AP + FTP 编排
    │   └── ftp/               # vendored FTPD + vfs（本工程编译）
    ├── ui/
    └── vendor/
```

> FTP 源码 vendored 在 `main/network/ftp/`（基底 `bk_idk/components/app/ftp/`），由 `main/CMakeLists.txt` 直接编入；**不修改 `bk_idk`**（SDK `app` 组件 CMake 未编入 ftp）。相对 IDK 原版与 `recorder_project_twt`，本工程在 vfs 层增加 cache、disk worker、`disk_guard` 互斥、SDIO 恢复与读失败 reopen；ftpd 层增加传输 activity、会话 abort 与读块/fifo 调优。

各子目录均已加入 `main/CMakeLists.txt` 的 `INCLUDE_DIRS`，模块间统一使用 `#include "xxx.h"`，无需写相对路径。

---

## 3. 启动流程

```
main() [CPU0]
  ├─ rtos_set_user_app_entry(user_app_main)
  ├─ bk_init()
  ├─ media_service_init()          // 跨核媒体邮箱、IPC
  ├─ lv_application_init()         // RECORDER_UI_POLICY 允许时打开 NV3022 SquareLine
  └─ ui_ipc_init()                 // CPU0/CPU1 显示事件通道

user_app_main() [CPU0]
  ├─ storage_mgr_init()
  ├─ sd_writer_init()              // 创建 sd_writer 线程
  ├─ battery_mgr_init()
  ├─ device_msg_init()             // 消息队列 + 1s 定时器
  ├─ device_fsm_init()
  ├─ device_ctrl_task_start()      // 创建 device_ctrl 线程
  ├─ ftp_file_svc_init()
  ├─ ble_audio_svc_start()         // 异步 ble_init → ble_tx
  └─ GPIO / 按键注册 + WiFi 事件回调
```

**设计原则**：除录音链路外，业务逻辑尽量通过 **消息队列** 汇聚到 `device_fsm_dispatch()`，避免多线程直接改状态。

---

## 4. 消息驱动架构

### 4.1 消息队列（`device/device_msg.c`）

| 组件 | 说明 |
|------|------|
| 队列深度 | `DEVICE_MSG_QUEUE_DEPTH`（24） |
| 消费线程 | `device_ctrl`（优先级 7） |
| 定时器 | 1 Hz `MSG_TICK_1S`，驱动周期任务 |

### 4.2 消息类型（`device/device_msg.h`）

| 消息 | 典型来源 | 状态机行为摘要 |
|------|----------|----------------|
| `MSG_KEY_LONG` | 按键 KEY1 | 切换录音开/关 |
| `MSG_START_RECORD` | BLE | 设置 scene 并开录 |
| `MSG_STOP_RECORD` | BLE / 业务 | 停录并 flush |
| `MSG_SET_SCENE` | BLE | 更新录音场景 |
| `MSG_STORAGE_WARN` | `storage_mgr` | BLE 告警 + UI 唤醒 |
| `MSG_STORAGE_FULL` | `storage_mgr` | 停录 + EVT + UI |
| `MSG_STORAGE_PURGED` | `storage_mgr` | BLE 通知删文件数 |
| `MSG_RECORD_ERROR` | `sd_writer` | 停录 + UI 告警 |
| `MSG_BATTERY_LOW` | `battery_mgr` | 禁止录音 + EVT reason=1 |
| `MSG_WIFI_AP_START/STOP` | BLE | 启停热点 |
| `MSG_BLE_CONNECTED/DISCONNECTED` | `ble_audio_svc` | UI 唤醒 |
| `MSG_TICK_1S` | 定时器 | 电量/BLE 推送/FTP 超时/后台扫盘/空闲自动深睡计时 |
| `MSG_SHUTDOWN` | KEY2 长按 / 空闲超时 / CLI | Soft Power-Off：停录 → 关 WiFi/FTP/U 盘/BLE/屏 → 卸载存储 → PM 深睡 |

---

## 5. 状态机（`state_machine/device_fsm.c`）

### 5.1 设备状态

| 状态 | 枚举 | 含义 |
|------|------|------|
| 空闲 | `DEV_STATE_IDLE` | 默认 |
| 录音中 | `DEV_STATE_RECORDING` | 正在采集/编码/写盘 |
| 暂停 | `DEV_STATE_PAUSED` | 协议保留，**一期未实现** |
| WiFi 切换中 | `DEV_STATE_WIFI_HANDOFF` | 已收 START_WIFI_AP，AP 未就绪 |
| WiFi 传输 | `DEV_STATE_WIFI_TRANSFER` | AP+FTP 运行中 |

### 5.2 录音场景（`device/rec_scene.h`）

| scene | 宏 | 麦克风采集 | Opus 编码 |
|-------|-----|------------|-----------|
| 0 | `REC_SCENE_NORMAL` | 2×AMIC（AEC 混音） | 单声道 32kbps |
| 1 | `REC_SCENE_PHONE_CALL` | 1×DMIC | 单声道 32kbps |

### 5.3 开录流程

```
device_fsm_do_start_record()
  ├─ 检查低电 / WiFi 模式 / 是否已在录
  ├─ storage_mgr_gen_filename()     → YYYYMMDD_HHMMSS.opus[/_NNN]
  ├─ sd_writer_start_recording()    → 打开 .opus.partial
  └─ aud_ns_recoder_start_scene()   → 启动 aec_task + encoder_task
```

### 5.4 停录流程

```
device_fsm_do_stop_record()
  ├─ aud_ns_recoder_encoder_flush_batch()
  ├─ aud_ns_recoder_stop()
  ├─ sd_writer_flush(SD_FLUSH_ALL)
  └─ sd_writer_stop_recording()    → partial 重命名为 .opus
```

### 5.5 WiFi 切换

```
BLE: START_WIFI_AP
  ├─ device_fsm_prepare_wifi_handoff()  // 若在录则停录，发 EVT reason=3
  ├─ 回 TLV 凭证 → ble_audio_svc_suspend_for_wifi()
  ├─ MSG_WIFI_AP_START → ftp_file_svc_start_async()
  └─ device_fsm_enter_wifi_transfer()

FTP 空闲 60s / STOP_WIFI_AP
  └─ ftp_file_svc_stop_async() → 恢复 BLE 广播
```

---

## 6. 音频流水线（`audio/aud_ns_recoder.c`）

### 6.1 线程模型（录音时）

```
MIC DMA → aec_task → enc_in_rb → encoder_task → Opus 帧
                                                    ├─ encoder_tee → sd_writer 线程
                                                    └─ ble_audio_svc_push_frame()（推流时）
```

| 线程 | 栈 | 职责 |
|------|-----|------|
| `aec_task` | 8KB | AEC/降噪，喂编码输入 ringbuffer |
| `encoder_task` | 32KB（Opus，PSRAM 栈） | Opus 编码，20ms/帧 |
| `sd_writer` | 4KB（常驻） | 从 ringbuffer 批量写 FATFS |

**录音堆缓冲**（`prepare`）：AEC/Opus 等 ~44KB 在 SRAM；`enc_in_rb`（~40KB）与 `enc_out_rb`（80KB）在 PSRAM。详见 `device/rec_config.h`「资源预算」。

### 6.2 Opus 帧格式（写卡 / BLE / FTP 通用）

```
[1B frame_len][frame_len 字节的 opus_payload]
```

- 编码参数见 `audio/aud_encoder.h`：`ADC_FS=16000`，`OPUS_FRAME_SAMPLES=320`
- 声道：固定 **单声道**（`OPUS_ENCODER_CHANNELS=1`）；常规场景 2×AMIC 在 AEC 阶段混音后再编码
- 码率：`OPUS_ENCODER_BITRATE=32000` CBR，模式 `OPUS_APPLICATION_VOIP`
- 防护：`aud_ns_recoder_start()` 在 `ENCODER_OPUS` 时强制 `out_ch=1`，CLI 调试路径同样约束
- 批写：`ENCODER_TEE_BATCH_N_DEFAULT=1` 帧一写（降低写盘延迟）；`OPUS_FRAME_MAX_BYTES=80`，BLE Notify 最大 81 字节

### 6.3 数据分叉（Tee）

`encoder_task` 每产出一帧后：

1. `encoder_tee_append_frame()` → `sd_writer` ringbuffer（始终写卡）
2. 若 `ble_audio_svc_is_streaming()` → `ble_audio_svc_push_frame()`（BLE 推流）

---

## 7. 存储子系统（`storage/`）

### 7.1 `storage_mgr.c`

| 功能 | 说明 |
|------|------|
| 挂载 | FATFS `1:/` |
| 目录 | `1:/RECORD`（`STORAGE_RECORD_DIR`） |
| 文件名 | `YYYYMMDD_HHMMSS.opus`，冲突加 `_NNN` |
| 临时文件 | 写盘中为 `.opus.partial`，完成后 rename |
| 空间策略 | <5% 自动删最旧至约 50%；5%~10% 发 `MSG_STORAGE_WARN` |
| 授时 | `storage_mgr_set_time_unix()`；未授时默认 2026-06-30 12:00:00 |

### 7.2 `sd_writer.c`

- 384KB ringbuffer（`SD_OUT_RB_SIZE_DEFAULT`），水位 **90%** 或累计 **64KB**（`SD_WR_FLUSH_MIN_BYTES`）触发写盘
- 每次 `f_write` 前 **`sd_writer_restore_record_clock()`**（索引 11 = 40MHz），避免 FatFS reset 后时钟落在 7 导致 `wr_status=0x5`
- **`disk_guard`** 串行化 FatFS/SDIO 访问（`DISK_IO_BEGIN/END` 宏）
- 写失败发 `MSG_RECORD_ERROR`；FTP/USB MSC 活跃时跳过写盘
- 停录排空：单次最多 **4KB** + `rw_sync` + 2ms 间隔，降低 SDIO 长时间占线
- `storage_mgr_check_free()` 经 **`note_bytes_written` 节流**（60s 或 256KB 写量），避免大容量 eMMC 频繁扫空间

### 7.3 `disk_guard.c`

全局互斥锁，供 `storage_mgr` / `sd_writer` / CLI `rec ls/peek` 等于 FatFS 交互的路径使用，避免录音写盘与目录枚举/空间检查并发踩 SDIO。

---

## 8. BLE 服务（`ble/ble_audio_svc.c`）

实现与 [APP_BLE_WIFI_PROTOCOL.md](./APP_BLE_WIFI_PROTOCOL.md) 一致，代码侧要点：

| 项 | 实现 |
|----|------|
| 服务 UUID | `0xA001` |
| 特征 | `0xA101` 状态/响应，`0xA102` 命令，`0xA103` 音频 |
| 广播名 | `NSRecorder-XXXX`（蓝牙 MAC 显示格式后两字节 hex，SDK 数组 `mac[1]`、`mac[0]`） |
| 命令处理 | `ble_audio_svc_handle_cmd_write()` → `device_msg_post()` |
| START_RECORD | 先 `device_fsm_precheck_start_record()` 同步预检 |
| 状态推送 | `ble_audio_svc_on_tick_1s()`，约 1Hz |
| 音频 TX | `ble_tx` 线程 + 32KB ringbuffer，满则丢最旧帧 |
| WiFi 互斥 | `ble_audio_svc_suspend_for_wifi()` 断连并停广播 |

**响应 DATA 前缀**：命令响应 DATA 前 2 字节为 `[seq][0x00]`，APP 解析时需跳过（协议 §3.4.2）。

---

## 9. WiFi / FTP（`network/ftp_file_svc.c` + vendored `network/ftp/`）

### 9.1 分层

```
ftp_file_svc.c   WiFi AP、启停顺序、idle 超时、BLE 互斥
      ↓
ftpd.c           PASV、RETR/LIST、451 中止、touch_activity
      ↓
vfs.c            FatFS 适配、目录 cache、disk worker、SDIO 恢复
      ↓
disk_guard + storage_mgr + sd_writer   与录音写盘串行
```

### 9.2 连接与行为

| 项 | 值 / 行为 |
|----|-----------|
| SSID / 密码 | `recoder` / `12345678` |
| FTP | `recorder` / `12345678`，端口 21，**PASV** |
| 工作目录 | 启动时 `vfs_chdir("1:/RECORD")`；`vfs_getcwd()` 无 `f_getcwd` 时回退 `STORAGE_RECORD_DIR` |
| 启动顺序 | `wifi_start` 线程：先 `vfs_cache_build` + `vfs_disk_worker_start`，再开 AP，最后 `ftpd_start`（减轻 tcpip 栈压力） |
| 空闲超时 | `FTP_IDLE_TIMEOUT_SEC` = 60 秒；**RETR/LIST 数据收发**会 `touch_activity` 刷新计时 |
| 过滤 | FTP/LIST 自动排除 `*.partial` |
| 认证 | 一期 FTP 服务端**不校验**账号密码 |
| RETR 读块 | `FTPD_RETR_READ_MAX = 2048`（2026-08 由 512 调高） |
| 数据 fifo | `FTPD_DATA_FIFO_SIZE = 4096`（原 IDK 2000） |
| 读失败 | `vfs_read`/`f_read` 失败返回 **-1**，RETR 回 **451** 中止（不 silent retry） |
| SD reset 续传 | `vfs_f_read_recover` 按 offset 重开文件；读前 `storage_restore_record_sdio_clock()` |
| stop 顺序 | `vfs_disk_begin_shutdown` → `ftpd_stop`（abort 活跃数据连接）→ 关 cache/worker → `ap_stop` |
| 文件大小 | **不**在 RETR 路径 `f_read` 扫簇链，避免 LIST size 偏大 |

### 9.3 与 IDK 原版差异（为何工程侧 vendored）

| 能力 | IDK `app/ftp` | 本工程 |
|------|---------------|--------|
| 编入构建 | CMake **未**加入 `srcs` | `main/CMakeLists.txt` 编入 |
| `vfs_getcwd` | 依赖 `f_getcwd` | 回退 `STORAGE_RECORD_DIR` |
| LIST/RETR | 每次直读 SD | 启动时 **cache**（最多 64 项） |
| RETR 读盘线程 | tcpip 线程同步读 | **disk worker** + `disk_guard` |
| 大文件 idle | 无 activity 刷新 | `ftp_file_svc_touch_activity` |
| 读失败 | 返回 0，易假死/损坏 | **-1 → 451** |
| 性能 | fifo 2000，栈上 2KB buf | fifo **4096**，静态 xfer buf，读块 **2048** |

### 9.4 已知现象

- 开 FTP 时 `vfs_cache_build` 可能偶发 **1 次** `CMD18 crc fail` → FatFS `do reset`（约 **0.7～0.8 s**），之后应稳定；一般无需优化。
- 日志 `data_len:512` 多为单扇区读；`2048` 读块对应 CMD18 多块读，属正常。

串口调试：`rec ftp start|stop|info`（等同 BLE `START_WIFI_AP` / `STOP_WIFI_AP`）。

---

## 10. 显示（`lvgl/lvgl_init.c`）

### 10.1 双核协作

| 核 | 职责 |
|----|------|
| CPU0 | `RECORDER_UI_POLICY` 允许时 `lv_application_init()` → `media_app_lvgl_open`；`ui_send_*` 推事件 |
| CPU1 | `lvgl_event_handle()` 初始化 LVGL + NV3022，渲染 SquareLine |

打开后常亮。关 LVGL 把 `RECORDER_UI_POLICY` 设为 `OFF`。

---

## 11. 电量管理（`battery/battery_mgr.c`）

| 配置项 | 默认值 | 说明 |
|--------|--------|------|
| `REC_BATTERY_SARADC_CHAN` | 0 | 内部 VBAT SARADC 通道 |
| `REC_LOW_BATTERY_MV` | 3200 | 低于此值发 `MSG_BATTERY_LOW` |
| `REC_CHARGE_DET_GPIO` | 34 | `5V_DET`，高电平表示检测到外部 5V |
| `REC_FULL_DET_GPIO` | 35 | `FULL_DET`，配置为输入上拉，低电平表示充满 |

充电状态：P34/P35 为高/高表示充电中，高/低表示充满，P34 为低表示放电或未连接充电器。
可通过 `battery_mgr_get_charge_state()` 获取状态。低电后：`s_low_battery_block=1`，拒绝开录，若在录则停录并 BLE `EVT_RECORD_STOPPED` reason=1。

---

## 12. 线程一览

### 12.1 本工程创建（CPU0）

| 线程 | 生命周期 | 模块 |
|------|----------|------|
| `user_app` | 常驻 | `app_main.c` |
| `device_ctrl` | 常驻 | `device_msg.c` |
| `sd_writer` | 常驻 | `sd_writer.c` |
| `ble_tx` | BLE 初始化后 | `ble_audio_svc.c` |
| `ble_init` | 短暂（自删） | `ble_audio_svc.c` |
| `aec_task` | 录音期间 | `aud_ns_recoder.c` |
| `encoder_task` | 录音期间 | `aud_ns_recoder.c` |
| `wifi_start/stop` | 短暂（自删） | `ftp_file_svc.c` |
| `ftp_disk`（disk worker） | FTP 活跃期间 | `vfs.c` |

### 12.2 CPU1（显示开启时）

| 线程 | 来源 |
|------|------|
| `media_major_mailbox_thread` | SDK media_service |
| `lvgl` | lv_vendor |
| `lcd_disp` | display_service |

### 12.3 典型场景合计

| 场景 | 业务线程数（约） |
|------|------------------|
| 空闲（BLE 开，无显示） | CPU0: **4** |
| 录音中 | CPU0: **6** |
| 显示 + 录音 | CPU0: **6** + CPU1: **3** |

---

## 13. 编译与烧录

### 13.1 环境

- SDK：`bk7258_avdk_2.0.2`
- 工具链：`gcc-arm-none-eabi`（SDK 自带路径）

### 13.2 编译

```bash
cd <sdk_root>
make bk7258 PROJECT=audio_ns_recoder -j8
```

产物位于 `build/audio_ns_recoder/bk7258/all-app.bin`，包含 CPU0/CPU1/CPU2 三分区打包固件。

### 13.3 分区（`config/bk7258/partitions.csv`）

| 分区 | 大小 | 内容 |
|------|------|------|
| primary_cpu0_app | 2788K | 主业务 |
| primary_cpu1_app | 544K | LVGL UI |
| primary_cpu2_app | 272K | 预留 |

修改分区后需清理对应 build 目录强制重链，例如：

```bash
rm -rf build/audio_ns_recoder/bk7258_cp1
make bk7258 -j8
```

### 13.4 关键 Kconfig

| 配置 | 文件 | 说明 |
|------|------|------|
| `CONFIG_BLE` | `config/bk7258/config` | 启用 BLE |
| `CONFIG_FTPD_UPGRADE` | 同上 | Kconfig 开关（FTP 源码在本工程 `network/ftp/`） |
| `CONFIG_SDCARD_DEFAULT_CLOCK_FREQ` | 同上 | **11**（40MHz，与 `REC_RECORD_SDIO_CLOCK` 一致） |
| `CONFIG_LVGL` | `config/bk7258_cp1/config` | CPU1 LVGL |
| `CONFIG_LCD_SPI_NV3022B3` | 同上 | SPI 屏驱动 |

---

## 14. 全局配置（`device/rec_config.h`）

集中定义业务常量：存储阈值、Opus 编码参数、WiFi/FTP 凭证、UI 空闲超时、电量参数等。**修改行为优先改此文件**，避免魔法数散落。

| 常量 | 值 | 说明 |
|------|-----|------|
| `OPUS_ENCODER_CHANNELS` | 1 | Opus 固定单声道，无立体声输出 |
| `OPUS_ENCODER_BITRATE` | 32000 | CBR 码率（bps） |
| `OPUS_FRAME_MAX_BYTES` | 80 | 单帧 Opus 载荷上限；BLE Notify 最大 81B |
| `SD_WR_FLUSH_MIN_BYTES` | 65536 | 约 16s 音频触发一次 flush |
| `REC_RECORD_SDIO_CLOCK` | 11 | 录音 SDIO 时钟索引（40MHz） |
| `APP_USB_MSC_SDIO_CLOCK` | 7 | U 盘模式 100KHz |
| `STORAGE_CHECK_FREE_MIN_INTERVAL_MS` | 60000 | 空间检查时间节流 |
| `STORAGE_CHECK_FREE_MIN_BYTES` | 262144 | 空间检查写字节节流 |

---

## 15. 代码与协议对应关系

| 协议能力 | 代码入口 |
|----------|----------|
| BLE 命令 0x01~0x0C | `ble/ble_audio_svc.c` → `device_msg` → `state_machine/device_fsm.c` |
| BLE 状态 16B | `ble_audio_svc_build_status_payload()` ← `device_fsm_get_status()` |
| BLE 实时流 0xA103 | `aud_ns_recoder.c` → `ble_audio_svc_push_frame()` |
| START_WIFI_AP TLV | `ftp_file_svc_build_handoff_tlv()` |
| FTP 文件列表 | `ftpd.c` + `vfs.c`，过滤 `.partial` |
| Opus 文件格式 | `encoder_tee` 写盘格式 = BLE 单帧 Notify 载荷 |
| APP 授时 | `SET_TIME` → `storage_mgr_set_time_unix()` |

完整字节级协议见 [APP_BLE_WIFI_PROTOCOL.md](./APP_BLE_WIFI_PROTOCOL.md)。

---

## 16. 扩展开发指引

### 16.1 新增 BLE 命令

1. 在 `ble_audio_svc.c` 增加 CMD 常量与 `switch` 分支
2. 通过 `device_msg_post()` 通知状态机，**避免在 BLE 回调里直接操作录音**
3. 更新 `APP_BLE_WIFI_PROTOCOL.md`

### 16.2 新增按键功能

1. 在 `app_main.c` 按键回调中 `device_msg_post_simple()`
2. 在 `device_fsm_dispatch()` 增加 `case`

### 16.3 配置电量与充电检测

```c
// device/rec_config.h
#define REC_BATTERY_SARADC_CHAN  0
#define REC_LOW_BATTERY_MV       3200
#define REC_CHARGE_DET_GPIO      34  // 5V_DET
#define REC_FULL_DET_GPIO        35  // FULL_DET，输入上拉
```

`5V_DET/FULL_DET` 为高/高表示充电中，高/低表示充满，`5V_DET` 为低表示放电或未连接充电器。

### 16.4 关闭 / 打开 LVGL

`device/rec_config.h` 中 `RECORDER_UI_POLICY`：`FORCE` 开机亮屏，`OFF` 不启动 LVGL。打开后常亮。

---

## 17. 已知限制（一期）

| 项 | 说明 |
|----|------|
| 暂停/恢复录音 | 协议有定义，代码固定返回 `INVALID_STATE` |
| FTP 认证 | 不校验用户名密码 |
| 电量 ADC | 默认关闭，需硬件配置后启用 |
| PAUSE 状态 | FSM 有 `DEV_STATE_PAUSED` 但未打通 |
| CP2 | 分区保留，无业务代码 |
| 用户 STOP 录音 | 不发 `EVT_RECORD_STOPPED`（仅 WiFi/低电场景发送） |

---

## 18. 调试建议

| 现象 | 排查方向 |
|------|----------|
| 无法开录 | `device_fsm_precheck_start_record` 返回值；SD 是否挂载；空间是否 <5% |
| BLE 连不上 | 是否处于 `WifiTransfer`；`ble_audio_svc_is_adv_enabled()` |
| 无实时音频 | 是否发了 `START_BLE_STREAM`；是否订阅 `0xA103` |
| SD 上看不到文件 | 串口用 **`rec ls`**（不是 `rec list`）；未知子命令只会打印 help |
| FTP 列表空 | 是否在 `RECORD` 目录；是否只有 `.partial` 文件 |
| FTP 下载 Opus 损坏 | 用 `rec peek <file> <off> [len]` 对比 SD 源与 PC 文件；查 RETR 期间 SDIO timeout |
| `S150` 积压 | 64KB flush 或 SDIO 忙时写队列满；若最终 `saved ret=0` 通常无丢帧 |
| `disk_read timeout` | 读 SD（空间检查/FTP）与写盘争用；偶发可自愈 reset |
| `wr_status=0x5` | 多为 SDIO 时钟未 restore；当前固件写前 restore clock 11，长录日志应接近 0 |
| 显示不亮 | `RECORDER_UI_POLICY` 是否 FORCE；日志是否有 `!!!BK7258 LVGL!!!` |
| 编译 CP1 溢出 | 增大 `primary_cpu1_app` 分区并清 build 重编 |

日志 TAG 参考：`device_fsm`、`ble_svc`、`ftp_svc`、`sd_writer`、`storage_mgr`、`UI_IPC`、`battery`。

---

## 19. 相关文档

| 文档 / 章节 | 用途 |
|-------------|------|
| [APP_BLE_WIFI_PROTOCOL.md](./APP_BLE_WIFI_PROTOCOL.md) | iOS APP 联调、字节级协议 |
| 本文 §21 | GPIO、按键、SDIO、LCD 硬件引脚 |
| 本文 §22 | 上板验收 Checklist |
| `config/bk7258/partitions.csv` | Flash 分区规划 |
| `main/device/rec_config.h` | 业务常量一览 |
| `main/app_main.c` | GPIO 宏定义、按键回调、`app_soft_power_off_request()` / `app_enter_soft_power_off_sleep()` |

---

## 20. 架构总览图

```
                    ┌─────────────┐
                    │  iOS APP    │
                    └──────┬──────┘
              BLE GATT     │      WiFi/FTP
         ┌─────────────────┼─────────────────┐
         ▼                 ▼                 ▼
  ┌─────────────┐   ┌─────────────┐   ┌─────────────┐
  │ ble_audio   │   │ device_msg  │   │ ftp_file    │
  │ _svc        │──►│ 队列        │◄──│ _svc        │
  └──────┬──────┘   └──────┬──────┘   └─────────────┘
         │                 │
         │          ┌──────▼──────┐
         │          │ device_fsm  │
         │          └──────┬──────┘
         │     ┌────────────┼────────────┐
         │     ▼            ▼            ▼
         │ ┌────────┐ ┌──────────┐ ┌─────────┐
         │ │aud_ns  │ │sd_writer │ │ui_send  │─── ui_ipc ───► CPU1 SquareLine
         │ │recoder │ │          │ │         │
         │ └───┬────┘ └────┬─────┘ └─────────┘
         │     │           │
         │     │     ┌─────▼─────┐
         └─────┴────►│ SD CARD   │
               BLE   │ .opus     │
               推流  └───────────┘
```

---

## 21. 硬件与外设

> 引脚定义位于 `main/app_main.c`，修改硬件时请同步更新该文件与下表。

### 21.1 GPIO 分配

| GPIO | 宏名 | 方向 | 功能 |
|------|------|------|------|
| 1 | `KEY1_GPIO_CTRL` | 输入（低有效） | 按键 1：双击 U 盘，**长按**开/停录 |
| 39 | `KEY2_GPIO_CTRL` / `APP_POWER_KEY_GPIO_CTRL` | 输入（低有效） | 按键 2（电源键）：**长按** Soft Power-Off 进深睡；亦为深睡唤醒源 |
| 38 | `SDCARD_LDO_GPIO_CTRL` | 输出 | TF 卡 LDO 使能（上电拉高） |
| 41 | `LED1_GPIO_CTRL` | 输出 | 蓝灯 |
| 42 | `LED2_GPIO_CTRL` | 输出 | 绿灯 |
| 43 | `LED3_GPIO_CTRL` | 输出 | 红灯 |

**按键逻辑（`CONFIG_BUTTON=y`）**：

| 按键 | 短按 | 双击 | 长按 |
|------|------|------|------|
| KEY1 (GPIO1) | （无业务） | U 盘模式 `app_usb_msc_enter/exit` | `device_fsm_key_toggle_record()` 开/停录 |
| KEY2 (GPIO39) | 日志 | 日志 | `app_soft_power_off_request()` → 深睡 |

**深睡（Soft Power-Off）**：

| 触发 | 入口 | 说明 |
|------|------|------|
| KEY2 长按 | `app_soft_power_off_request()` | 与空闲自动路径共用 `MSG_SHUTDOWN` 编排 |
| 空闲 `APP_DEEPSLEEP_IDLE_SEC`（默认 60s） | `device_fsm_auto_idle_tick()` → 同上 | 每秒在 `MSG_TICK_1S` 累计；非录音、无 BLE 连接、WiFi/FTP 关闭、非 U 盘、非 WiFi 传输态时计数 |
| CLI `aud_ns_recoder enter_deepsleep` | 同上 | 调试 |

关外设流水线受 `APP_SOFT_POWER_OFF_TIMEOUT_MS`（默认 8s）约束，超时仍 `bk_pm_sleep_mode_set(PM_MODE_DEEP_SLEEP)`。

**深睡唤醒**：KEY2（GPIO39）下降沿 GPIO 唤醒（`bk_gpio_register_wakeup_source` + `PM_WAKEUP_SOURCE_INT_GPIO`）。

### 21.2 存储（TF 卡）

| 项 | 配置 |
|----|------|
| 接口 | SDIO 4-line |
| 引脚组 | `CONFIG_PIN_SDIO_GROUP_1=y` → **P14~P19** |
| 文件系统 | FATFS，挂载点 `1:/` |
| 录音目录 | `1:/RECORD` |

### 21.3 音频

| 项 | 配置 |
|----|------|
| 常规场景 | 2×AMIC 采集混音 → 单声道 Opus，见 `aud_ns_recoder_start_scene()` |
| 通话场景 | 1×DMIC → 单声道 Opus |
| DMIC | `CONFIG_AUDIO_DMIC=y` |
| 采样率 | 16 kHz（`ADC_FS`） |

### 21.4 显示屏（CPU1）

| 项 | 值 |
|----|-----|
| 驱动 | NV3022 SPI（`CONFIG_LCD_SPI_NV3022B3`） |
| 分辨率 | 80×160（`PPI_80X160`） |
| 设备名 | `"nv3022b3"`（`lvgl/lvgl_init.c`） |
| SPI 引脚 | 由 SDK `bk_peripheral` / `GPIO_DEFAULT_SET` 配置，见 `components/bk_peripheral` |

### 21.5 电量与充电检测

电量默认使用内部 VBAT SARADC 通道 0 采样，低于 `REC_LOW_BATTERY_MV`
（默认 3200mV）触发低电保护。ETA4322 的 `5V_DET` 接 P34、
`FULL_DET` 接 P35，P35 配置为输入上拉；充电状态由
`battery_mgr_get_charge_state()` 提供。

---

## 22. 上板测试 Checklist

### 22.1 基础启动

| # | 步骤 | 预期结果 | 通过 |
|---|------|----------|------|
| 1 | 烧录三分区固件并上电 | 串口正常启动，无 panic | ☐ |
| 2 | 检查 TF 卡 LDO（GPIO38） | 高电平，卡可挂载 | ☐ |
| 3 | BLE 扫描 | 可见 `NSRecorder-XXXX` 广播 | ☐ |
| 4 | 上电显示 | 短暂亮屏后约 30s 可自动熄灭 | ☐ |

### 22.2 按键与录音

| # | 步骤 | 预期结果 | 通过 |
|---|------|----------|------|
| 5 | KEY1 长按（未录音） | 开始录音，LED 指示变化，UI 显示录音状态 | ☐ |
| 6 | KEY1 长按（录音中） | 停止录音，生成 `RECORD/YYYYMMDD_HHMMSS.opus` | ☐ |
| 7 | 短按 KEY1/KEY2 | 当前无 UI 唤醒业务（KEY2 短按仅日志） | ☐ |
| 8 | 拔卡重插 | 重新挂载后可正常录音 | ☐ |

### 22.3 BLE 联调（参考协议文档）

| # | 步骤 | 预期结果 | 通过 |
|---|------|----------|------|
| 9 | 连接 + `SET_TIME` | `time_synced=1`，时钟显示正确 | ☐ |
| 10 | `GET_STATUS` | 16B 状态体正确；RSP DATA 跳过前 2B seq | ☐ |
| 11 | `START_RECORD` + `START_BLE_STREAM` | `0xA103` 收到 `[1B len][opus]` 裸帧 | ☐ |
| 12 | `STOP_BLE_STREAM` + `STOP_RECORD` | 推流停止，录音停止 | ☐ |
| 13 | 周期 `STATUS_PUSH` | 约 1Hz 收到状态通知 | ☐ |

### 22.4 WiFi / FTP 下载

| # | 步骤 | 预期结果 | 通过 |
|---|------|----------|------|
| 14 | `START_WIFI_AP` | 收到 TLV 凭证；BLE 断开 | ☐ |
| 15 | 手机连接 `recoder` / `12345678` | 获取 IP `192.168.4.x` | ☐ |
| 16 | FTP `LIST` | 列出 `.opus` 文件，无 `.partial` | ☐ |
| 17 | FTP `RETR` | 下载文件以 `channels=1` 解码成功 | ☐ |
| 18 | 等待 60s 无 FTP 活动或 `STOP_WIFI_AP` | 热点关闭，BLE 广播恢复 | ☐ |

### 22.5 异常与边界

| # | 步骤 | 预期结果 | 通过 |
|---|------|----------|------|
| 19 | 录音中发 `START_WIFI_AP` | 自动停录，`EVT_RECORD_STOPPED` reason=3 | ☐ |
| 20 | 模拟存储不足（<5%） | `EVT_STORAGE_WARN` 或 `EVT_STORAGE_FULL` | ☐ |
| 21 | `START_RECORD` 预检失败 | 返回 `0x04`/`0x05`/`0x02` 对应 STATUS | ☐ |
| 22 | 空闲自动深睡 | 无录音、无 BLE 连接、WiFi/FTP 关闭、非 U 盘，持续 `APP_DEEPSLEEP_IDLE_SEC`（默认 60s）后进深睡；FTP 传输中不会自动触发 | ☐ |
| 23 | KEY2 长按深睡 | 任意时刻可触发（传输中会先停 WiFi/FTP）；KEY2 下降沿可唤醒 | ☐ |

### 22.6 功耗（可选）

| # | 步骤 | 预期结果 | 通过 |
|---|------|----------|------|
| 23 | 空闲熄屏后测电流 | 较亮屏明显下降（CP1 关闭） | ☐ |
| 24 | 仅 BLE 连接空闲 | 电流低于录音+显示场景 | ☐ |
| 25 | 深睡后电流 | 较空闲运行态显著下降 | ☐ |

---

## 23. CLI 调试命令

### 23.1 量产路径辅助：`rec`（`cli_rec_init()`）

| 命令 | 说明 |
|------|------|
| `rec ls` | 列出 `1:/RECORD` 下 `.opus`（**不含** `.partial`） |
| `rec stat <file>` | 文件 meta/data size、cluster |
| `rec peek <file> <offset> [len]` | 从 SD 直读 hex（默认 24B，max 64），绕过 FTP 对比源文件 |
| `rec clear` | 删除 RECORD 下全部 `.opus` |
| `rec ftp {start\|stop\|info}` | WiFi AP + FTP |
| `rec ble stream {start\|stop\|info}` | BLE 推流调试 |
| `rec` / 未知子命令（如 **`rec list`**） | 打印帮助，**不会**列文件 |

### 23.2 编码器状态行（约 1Hz）

```
F450  S0  M0  N77  V0  A199
```

| 字段 | 含义 |
|------|------|
| F | 已编码帧数 |
| S | sd_writer 写队列积压帧数 |
| V | VAD 积压（量产 Opus 多为 0） |
| A | 编码线程本轮耗时 (ms) |

### 23.3 底层音频 CLI（调试）

```
aud_ns_recoder start <file> opus enc Adual ...   # 直调 aud_ns，非 FSM
aud_ns_recoder stop
```

日常业务测试优先 **KEY1 长按 / BLE**，与量产路径一致。

---

*文档随固件演进更新；协议变更请同步修改 APP_BLE_WIFI_PROTOCOL.md 与本指南第 15、17、22 节。*

**版本记录**

| 版本 | 日期 | 说明 |
|------|------|------|
| v1.4 | 2026-06-30 | SD 写盘加固、rec CLI、模块目录对齐 |
| v1.5 | 2026-08-17 | FTP 分层说明、与 IDK 差异表、大文件稳传与 2048/4096 调参 |
| v1.6 | 2026-08-31 | Soft Power-Off（KEY2 + 空闲自动深睡）；更新 GPIO/验收 checklist |
