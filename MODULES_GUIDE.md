# audio_ns_recoder 模块实现说明

| 项 | 值 |
|----|-----|
| 文档版本 | v1.3 |
| 适用固件 | BK7258 `audio_ns_recoder` |
| 更新日期 | 2026-08-31 |
| 关联文档 | [DEVELOPER_GUIDE.md](./DEVELOPER_GUIDE.md)、[APP_BLE_WIFI_PROTOCOL.md](./APP_BLE_WIFI_PROTOCOL.md) |

本文档按**已实现模块**逐项说明：职责、源文件、对外接口、线程模型、与其他模块的交互、实现状态及典型日志。协议字节格式以 `APP_BLE_WIFI_PROTOCOL.md` 为准；架构与扩展方式以 `DEVELOPER_GUIDE.md` 为准。

---

## 1. 系统总览

### 1.1 三核分工

| CPU | 角色 | 本工程主要代码 |
|-----|------|----------------|
| CPU0 | 主业务 | `main/` 下除 LVGL 渲染外全部业务 |
| CPU1 | 显示 | LVGL + NV3022 80×160 SquareLine（`lvgl/lvgl_init.c`） |
| CPU2 | 预留 | 分区保留，业务未使用 |

### 1.2 启动顺序（`app_main.c` → `user_app_main`）

```
bk_init()
  └─ user_app_main() [CPU0]
       ├─ cli_aud_ns_recoder_init() / cli_rec_init()   // 串口命令
       ├─ board_storage_power_on()                     // GPIO38 eMMC LDO
       ├─ storage_mgr_init()                         // FAT 挂载 + RECORD 目录
       ├─ sd_writer_init()                           // 写盘线程 + PSRAM ringbuffer
       ├─ battery_mgr_init()
       ├─ device_msg_init()                          // 消息队列 + 1Hz 定时器
       ├─ device_fsm_init()
       ├─ ftp_file_svc_init()
       ├─ ble_audio_svc_start()                      // 异步 ble_init → 广播
       ├─ cli_ui_init()                                // RECORDER_UI_POLICY 非 OFF 时
       ├─ device_ctrl_task_start()                   // 消费消息队列
       └─ 按键注册 + WiFi 事件回调
```

### 1.3 设计原则

- **消息驱动**：除录音启停工作线程外，业务尽量通过 `device_msg_post()` → `device_fsm_dispatch()` 汇聚。
- **录音双线程**：`rec_start` / `rec_stop` 异步执行，避免 BLE/按键回调阻塞。
- **写盘异步**：编码线程只写 ringbuffer，由 `sd_writer` 线程批量落盘。

### 1.4 模块依赖关系（简图）

```
                    ┌─────────────┐
  按键 / BLE ──────►│ device_msg  │──────► device_fsm
                    └─────────────┘              │
                           ▲                     ├──► storage_mgr / sd_writer
                           │                     ├──► aud_ns_recoder
                    battery / storage            ├──► ble_audio_svc
                    sd_writer 错误               ├──► ftp_file_svc
                                                 └──► lvgl_ui

aud_ns_recoder ──encoder_tee──► sd_writer ringbuffer
              └──streaming───► ble_audio_svc (0xA103)
```

---

## 2. 配置中心 `device/rec_config.h`

所有业务常量集中在此，改参数优先改本文件或 `config/bk7258/config`。

| 分类 | 宏 | 默认值 | 说明 |
|------|-----|--------|------|
| 存储目录 | `STORAGE_RECORD_DIR` | `1:/RECORD` | FAT 录音目录 |
| 空间策略 | `STORAGE_PURGE_TRIGGER_PCT` | 5 | 低于此百分比自动删最旧文件 |
| | `STORAGE_WARN_PCT` | 10 | 发存储告警 |
| | `STORAGE_TARGET_FREE_PCT` | 50 | 自动清理目标剩余空间 |
| 写盘缓冲 | `SD_OUT_RB_SIZE_DEFAULT` | 384KB | PSRAM ringbuffer |
| | `SD_WR_FLUSH_THRESHOLD_PCT` | 90 | 水位达 90% 触发写盘 |
| | `SD_WR_FLUSH_MIN_BYTES` | 64KB | 约 16s 音频也触发 flush |
| 空间检查节流 | `STORAGE_CHECK_FREE_MIN_INTERVAL_MS` | 60000 | 避免每次写后扫 eMMC |
| | `STORAGE_CHECK_FREE_MIN_BYTES` | 256KB | 写字节累计阈值 |
| 编码 | `OPUS_ENCODER_CHANNELS` | 1 | 固定单声道 |
| | `OPUS_ENCODER_BITRATE` | 32000 | CBR 32kbps |
| | `ENCODER_TEE_BATCH_N_DEFAULT` | 1 | 每 1 帧写入（写盘延迟最低） |
| 线程栈 | `DEVICE_CTRL_TASK_STACK` | 8KB | device_ctrl |
| | `RECORD_START_TASK_STACK` / `RECORD_STOP_TASK_STACK` | 8KB / 16KB | rec_start / rec_stop 异步线程 |
| | `SD_WRITER_TASK_STACK` | 4KB | sd_writer |
| 默认 RTC | `REC_DEFAULT_*` | 2026-06-30 12:00 | 未授时时文件名时间 |
| 电量 | `REC_BATTERY_SARADC_CHAN` | 0 | 内部 VBAT SARADC 通道 |
| | `REC_LOW_BATTERY_MV` | 3200 | 低电阈值 |
| | `REC_CHARGE_DET_GPIO` / `REC_FULL_DET_GPIO` | 34 / 35 | ETA4322 的 5V_DET / FULL_DET |
| WiFi/FTP | `WIFI_AP_SSID` 等 | recoder / 12345678 | SoftAP |
| | `FTP_IDLE_TIMEOUT_SEC` | 60 | FTP 无活动自动关热点 |
| UI | `RECORDER_UI_POLICY` | **FORCE** | OFF/FORCE/AUTO |
| 深睡 | `APP_DEEPSLEEP_ENABLE` | **1（开）** | Soft Power-Off 总开关 |
| | `APP_DEEPSLEEP_AUTO_IDLE_ENABLE` | 1 | 空闲自动进深睡 |
| | `APP_DEEPSLEEP_IDLE_SEC` | 60 | 空闲累计秒数（`MSG_TICK_1S` 计数） |
| | `APP_SOFT_POWER_OFF_TIMEOUT_MS` | 8000 | 关外设流水线最大等待，超时仍睡 |
| SDIO | `REC_RECORD_SDIO_CLOCK` | **11 (40MHz)** | 录音模式；写前 restore |
| | `APP_USB_MSC_SDIO_CLOCK` | 7 (100KHz) | U 盘模式最稳时钟 |

**Kconfig**（`config/bk7258/config`）：`CONFIG_SDCARD`、`CONFIG_SDIO_4LINES_EN`、`CONFIG_SDCARD_DEFAULT_CLOCK_FREQ=11`、`CONFIG_USBD_MSC`、`CONFIG_BLE`、`CONFIG_FTPD_UPGRADE` 等。

---

## 3. 应用入口 `main/app_main.c`

### 3.1 职责

- CPU0 用户入口 `user_app_main()`
- eMMC 电源（GPIO38）
- Soft Power-Off 入口 `app_soft_power_off_request()` / `app_enter_soft_power_off_sleep()`
- USB MSC 模式进入/退出（`CONFIG_USB && CONFIG_USBD_MSC`）
- 按键回调注册
- 串口 CLI 注册

### 3.2 按键映射（`CONFIG_BUTTON`）

| 按键 | 事件 | 行为 |
|------|------|------|
| KEY1 (GPIO1) | 短按 | （无业务） |
| KEY1 | 双击 | U 盘模式 `app_usb_msc_enter/exit` |
| KEY1 | 长按 | `device_fsm_key_toggle_record()` 开/停录 |
| KEY2 (GPIO39) | 短/双击 | 日志 |
| KEY2 | 长按 | `app_soft_power_off_request()` → Soft Power-Off 深睡 |

### 3.3 Soft Power-Off / 深睡

统一入口 `app_soft_power_off_request()` → `device_fsm_post_soft_power_off()` → `MSG_SHUTDOWN` → `device_fsm_run_soft_power_off()` → `app_enter_soft_power_off_sleep()`。

| 触发方式 | 说明 |
|----------|------|
| KEY2 长按 | 随时可触发；若在录会先停录，若在传 FTP 会先关 WiFi/FTP |
| 空闲自动 | `APP_DEEPSLEEP_AUTO_IDLE_ENABLE=1` 时，`MSG_TICK_1S` 内 `device_fsm_auto_idle_tick()` 每秒计数 |
| CLI | `aud_ns_recoder enter_deepsleep` |

**不计入空闲（计数清零，不会自动深睡）**：

| 条件 | 检测 |
|------|------|
| 正在录音或开录/停录进行中 | `device_fsm_is_recording_active()` |
| BLE 已连接 | `ble_audio_svc_is_connected()` |
| WiFi/FTP 活跃 | `ftp_file_svc_is_active()` 或 `DEV_STATE_WIFI_*` |
| U 盘模式 | `app_usb_msc_is_active()` |
| 已在关机流程 | `s_powering_off` |

空闲累计达 `APP_DEEPSLEEP_IDLE_SEC`（默认 60s）后调用 `app_soft_power_off_request()`，与按键路径相同。

**唤醒**：深睡前注册 KEY2（GPIO39）下降沿 GPIO 唤醒。

**编排超时**：`APP_SOFT_POWER_OFF_TIMEOUT_MS` 内等待停录、关 FTP 等；超时打 `budget exceeded` 仍进睡。

### 3.4 串口 CLI

#### `rec` 命令（量产辅助，`cli_rec_init()`）

| 命令 | 说明 |
|------|------|
| `rec ls` | 列出 `1:/RECORD` 下 `.opus`（不含 `.partial`） |
| `rec stat <file>` | 文件 size / cluster / data_size 探测 |
| `rec peek <file> <offset> [len]` | SD 直读 hex（默认 24，max 64），用于对比 FTP 下载 |
| `rec clear` | 删除 RECORD 下全部 `.opus` |
| `rec ftp start` | 等同 BLE `START_WIFI_AP` |
| `rec ftp stop` | 关闭 AP+FTP，恢复 BLE |
| `rec ftp info` | 热点/FTP 凭据与 active 状态 |
| `rec ble stream {start\|stop\|info}` | BLE 推流调试 |
| `rec list` 等未知子命令 | **仅打印 help，不列文件** |

实现：`app_main.c` → `storage_mgr_cli_*()` / `ftp_file_svc_*()`。

#### `aud_ns_recoder` 命令（底层调试）

| 命令 | 说明 |
|------|------|
| `aud_ns_recoder start <file> [opus\|aac\|...] ...` | **调试路径**，直调 `aud_ns_recoder_start()`，非 FSM |
| `aud_ns_recoder stop` | 停止 CLI 录音 |
| `aud_ns_recoder enter_deepsleep` | 进入深睡 |

### 3.5 USB MSC（U 盘）

- 编译：`CONFIG_USBD_MSC=y` 已默认开启。
- 进入前须停录；会 `storage_mgr_unmount()` 把卡交给 USB 栈。
- 退出后重新 `storage_mgr_mount()`。
- 含 SDIO 预检（读 LBA0 引导扇区）与降速时钟。

**实现状态**：代码完整；需 PC 允许 USB 大容量存储挂载才能验证文件。

---

## 4. 消息队列 `device/device_msg.c`

### 4.1 职责

- 深度 24 的消息队列 `dev_msg`
- `device_ctrl` 线程（优先级 7，栈 8KB）唯一消费端
- 1Hz 软定时器投递 `MSG_TICK_1S`

### 4.2 消息类型

| 消息 ID | 典型来源 | 处理方 |
|---------|----------|--------|
| `MSG_KEY_LONG` | 按键（当前 KEY 长按走 FSM 直连，保留兼容） | FSM |
| `MSG_START_RECORD` / `MSG_STOP_RECORD` | BLE（部分路径已改直连 FSM） | FSM |
| `MSG_SET_SCENE` | BLE | FSM 更新 scene |
| `MSG_STORAGE_WARN/FULL/PURGED` | storage_mgr | FSM → BLE 事件 + UI |
| `MSG_RECORD_ERROR` | sd_writer | FSM 停录 + UI 告警 |
| `MSG_BATTERY_LOW` | battery_mgr | FSM 禁止录音 + BLE EVT |
| `MSG_BLE_CONNECTED/DISCONNECTED` | ble_audio_svc | UI 状态 |
| `MSG_WIFI_AP_START/STOP` | BLE / `rec ftp` CLI | ftp_file_svc |
| `MSG_TICK_1S` | 定时器 | 电量/BLE 状态推送/FTP 超时/后台扫盘/空闲深睡计时 |
| `MSG_SHUTDOWN` | KEY2 / 空闲超时 / CLI | Soft Power-Off 全链路后进 PM 深睡 |

### 4.3 API

```c
bk_err_t device_msg_init(void);
bk_err_t device_msg_post_simple(device_msg_id_t id, uint32_t param);
bk_err_t device_msg_post(device_msg_id_t id, uint32_t param,
                         const void *payload, uint8_t payload_len);
void device_ctrl_task_start(void);
```

---

## 5. 状态机 `state_machine/device_fsm.c`

### 5.1 设备状态

| 状态 | 值 | 含义 |
|------|-----|------|
| `DEV_STATE_IDLE` | 0 | 空闲 |
| `DEV_STATE_RECORDING` | 1 | 录音中（aud_ns 成功启动后设置） |
| `DEV_STATE_PAUSED` | 2 | **协议保留，未实现** |
| `DEV_STATE_WIFI_HANDOFF` | 3 | 已请求 WiFi，AP 未就绪 |
| `DEV_STATE_WIFI_TRANSFER` | 4 | AP+FTP 运行中 |

### 5.2 录音场景 `device/rec_scene.h`

| scene | 宏 | 采集 | 编码 |
|-------|-----|------|------|
| 0 | `REC_SCENE_NORMAL` | 2×AMIC，AEC 混音 | 单声道 Opus 32kbps |
| 1 | `REC_SCENE_PHONE_CALL` | 1×DMIC | 单声道 Opus 32kbps |

### 5.3 启停录音（量产路径）

**异步接口**（BLE / 可扩展）：

```c
bk_err_t device_fsm_request_start(void);  // 创建 rec_start 线程
bk_err_t device_fsm_request_stop(void);   // 创建 rec_stop 线程
```

**按键直连**：

```c
void device_fsm_key_toggle_record(void);  // 绕过消息队列，直接 request_start/stop
```

**`rec_start` 线程**：`device_fsm_do_start_record()`  
**`rec_stop` 线程**：等待 start 结束 → `device_fsm_do_stop_record()`

#### 开录流程 `device_fsm_do_start_record()`

1. 检查低电、`can_start_record()`
2. `storage_mgr_gen_filename()` → `YYYYMMDD_HHMMSS.opus[/_NNN]`
3. `sd_writer_start_recording(partial, final)`
4. `aud_ns_recoder_start_scene(scene, partial)`
5. 成功则 `s_state = DEV_STATE_RECORDING`

#### 停录流程 `device_fsm_do_stop_record()`

1. `aud_ns_recoder_request_stop()` + `encoder_flush_batch()`
2. `aud_ns_recoder_stop()`
3. `sd_writer_flush(ALL)` + `sd_writer_stop_recording()`（rename partial → final）

### 5.4 并发与防死锁（已实现）

| 机制 | 说明 |
|------|------|
| `s_record_start_pending` / `s_record_stop_pending` | 防止并发启停重入 |
| `s_rec_start_th` + `rtos_thread_join` | stop 等待 start 线程退出 |
| `rec_start` 退出时清空 `s_rec_start_th` | 避免 TCB 复用导致自 join |
| `rtos_is_current_thread` 检测 | join 前跳过自等待 |
| aud_ns `fail` 路径完整释放 | 避免 `is_busy()` 卡死 |

### 5.5 WiFi 切换

```c
device_fsm_prepare_wifi_handoff();  // 若在录则停录，reason=3
ble_audio_svc_suspend_for_wifi();
device_msg_post_simple(MSG_WIFI_AP_START, 0);
// → ftp_file_svc_start_async() → enter_wifi_transfer()
```

### 5.6 预检 `device_fsm_precheck_start_record(scene)`

供 BLE `START_RECORD` 同步返回 status：低电、WiFi 模式、已在录、`aud_ns_is_busy()` 等。

### 5.7 典型日志

```
device_f: key toggle: start/stop
device_f: record start scene=0 file=...
device_f: rec_stop thread begin/end
device_f: record stop done
device_f: aud_ns start aborted -1   // 快速停录时预期，非卡死
device_f: auto idle: 60 s
device_f: soft power-off: begin ...
app: soft power-off: enter deep sleep wake=GPIO39
```

### 5.8 Soft Power-Off API

```c
bk_err_t device_fsm_post_soft_power_off(void);   // 置标志 + 投递 MSG_SHUTDOWN
void app_soft_power_off_request(void);           // app_main，按键/CLI/空闲自动均调此入口
void app_enter_soft_power_off_sleep(void);       // 编排末尾：注册唤醒 + PM_MODE_DEEP_SLEEP
bool device_fsm_is_powering_off(void);
```

---

## 6. 音频 `audio/`

### 6.1 `aud_ns_recoder.c`（主录音引擎）

**职责**：MIC DMA → AEC/降噪 → Opus 编码 → Tee 分叉写盘/BLE。

**线程**（录音时临时创建）：

| 线程 | 栈 | 职责 |
|------|-----|------|
| `aec_task` | 8KB | AEC，喂 `enc_in_rb` |
| `encoder_task` | 32KB（Opus，PSRAM 栈） | Opus 编码，20ms/帧 |

**录音堆缓冲**（`aud_ns_recoder_prepare`，详见 `rec_config.h`）：

| 缓冲 | 大小 | 内存 |
|------|------|------|
| AEC ctx + Opus state 等 | ~44KB | SRAM |
| `enc_in_rb` / `enc_out_rb` | ~40KB / 80KB | PSRAM（`psram_malloc`） |

**量产入口**：

```c
bk_err_t aud_ns_recoder_start_scene(rec_scene_t scene, const char *file_name);
bk_err_t aud_ns_recoder_stop(void);
void aud_ns_recoder_request_stop(void);      // 异步中止
void aud_ns_recoder_encoder_flush_batch(void);
bool aud_ns_recoder_is_busy(void);           // aud_ns_rcd_info != NULL
bool aud_ns_recoder_is_running(void);
```

**Opus 帧格式**（写卡 / BLE 相同）：

```
[1B frame_len][frame_len 字节 opus_payload]
```

**Tee 逻辑**：`encoder_task` 每帧 → `sd_writer` ringbuffer；若 `ble_audio_svc_is_streaming()` → `ble_audio_svc_push_frame()`。

**失败清理**：`fail` 标签释放 AEC/encoder/ringbuffer/信号量；`malloc` 失败统一 `goto fail`。

**调试入口**：`aud_ns_recoder_start()` 支持 aac/lc3/wav 等（CLI 用，量产固定 Opus）。

### 6.2 `aud_encoder.c`

Opus 编码器封装，参数见 `aud_encoder.h`（16kHz / 320 samples / 32kbps / VOIP）。

---

## 7. 存储 `storage/`

### 7.1 `storage_mgr.c`

| 功能 | API / 行为 |
|------|------------|
| 挂载 | `storage_mgr_mount()` → `f_mount("1:", 1)` |
| 目录 | `storage_mgr_ensure_record_dir()` → `1:/RECORD` |
| 文件名 | `storage_mgr_gen_filename()` 基于 RTC，冲突加 `_001` |
| 临时文件 | 录音中 `.opus.partial`，完成后 rename |
| 授时 | `storage_mgr_set_time_unix()` / `set_default_rtc()` |
| 清理 | `storage_mgr_cleanup_partial_files()` 上电删残留 partial |
| 空间 | `storage_mgr_check_free()`：节流后 `<5%` 删最旧；`5~10%` 发 WARN |
| CLI | `storage_mgr_cli_list_files/stat/peek_file/clear_files` |
| SDIO | 挂载后 `bk_sd_card_set_clock(REC_RECORD_SDIO_CLOCK)` |

### 7.2 `disk_guard.c`

全局 mutex，`DISK_IO_BEGIN/END` 包裹 FatFS 访问，避免 `sd_writer` 写盘与 `rec ls`/空间检查/FTP 读并发。

### 7.3 `sd_writer.c`

| 项 | 值 |
|----|-----|
| 缓冲 | PSRAM 384KB（失败则尝试 256K/128K） |
| 刷盘阈值 | 90% 水位 **或** 64KB（`SD_WR_FLUSH_MIN_BYTES`） |
| 写前 | `sd_writer_restore_record_clock()` → clock 11 |
| 线程 | `sd_writer`，优先级 6，栈 4KB |
| 停录 | 4KB 分块排空 + sync + 2ms；`f_sync` + rename |
| 互斥 | 经 `disk_guard`；FTP/MSC 活跃时跳过写 |

**错误**：`f_write` 失败 → `MSG_RECORD_ERROR`。

**状态行**：`F/S/V/A` 由编码线程打印；`S` 为写队列积压，flush 期间可升高（如 S150），非必然写失败。

---

## 8. BLE `ble/ble_audio_svc.c`

### 8.1 GATT

| UUID | 属性 | 方向 | 用途 |
|------|------|------|------|
| `0xA001` | Service | — | 主服务 |
| `0xA101` | Read/Notify | 设备→APP | 响应、事件、1Hz 状态 |
| `0xA102` | Write | APP→设备 | 控制命令 |
| `0xA103` | Notify | 设备→APP | Opus 推流裸帧 |
| `0xA104` | — | **未用** | 流控 ACK 保留 |

广播名：`NSRecorder-XXXX`（蓝牙 MAC 显示格式后两字节 hex；SDK 取 `mac[1]`、`mac[0]`）。

### 8.2 命令实现状态

| CMD | 码 | 状态 |
|-----|-----|------|
| START_RECORD | 0x01 | ✅ 预检 + `device_fsm_request_start` |
| STOP_RECORD | 0x02 | ✅ |
| PAUSE_RECORD | 0x03 | ❌ 固定 `INVALID_STATE` |
| RESUME_RECORD | 0x04 | ❌ 固定 `INVALID_STATE` |
| START_BLE_STREAM | 0x05 | ✅ 置 streaming 标志 |
| STOP_BLE_STREAM | 0x06 | ✅ 清 RB |
| GET_STATUS | 0x07 | ✅ 16B 状态体 |
| SET_SCENE | 0x08 | ✅ |
| SET_TIME | 0x09 | ✅ → `storage_mgr_set_time_unix` |
| GET_TIME | 0x0A | ✅ |
| START_WIFI_AP | 0x0B | ✅ handoff + FTP |
| STOP_WIFI_AP | 0x0C | ✅ |

### 8.3 事件（Notify）

| EVT | 码 | 触发 |
|-----|-----|------|
| STORAGE_WARN | 0x10 | 空间 5~10% |
| STORAGE_FULL | 0x11 | 空间不足停录 |
| STORAGE_PURGED | 0x12 | 自动删文件 |
| RECORD_STOPPED | 0x13 | 停录 reason（低电/用户/WiFi 等） |

### 8.4 音频 TX

- 线程 `ble_tx`，ringbuffer 32KB，满则丢最旧帧。
- `ble_audio_svc_on_tick_1s()`：连接时约 1Hz 推 STATUS。

### 8.5 WiFi 互斥

`ble_audio_svc_suspend_for_wifi()`：断连、停广播。  
`ble_audio_svc_resume_after_wifi()`：FTP 结束后恢复。

---

## 9. 网络 `network/`

### 9.1 `ftp_file_svc.c`

| 项 | 值 |
|----|-----|
| SoftAP | SSID `recoder`，密码 `12345678`，IP `192.168.4.1` |
| FTP | 用户 `recorder`，密码 `12345678`，端口 21 |
| 工作目录 | 启动时 `vfs_chdir("1:/RECORD")` |
| 空闲超时 | 60 秒自动 `stop_async`（`FTP_IDLE_TIMEOUT_SEC`） |
| 过滤 | LIST 排除 `*.partial` |
| 认证 | **一期不校验**账号密码 |

**启动**：`ftp_file_svc_start_async()` → 线程 `wifi_start` → 延时 `WIFI_HANDOFF_DELAY_MS` → **`vfs_cache_build` + `vfs_disk_worker_start`** → `bk_wifi_ap_start()` → `ftpd_start()`。

**停止**：`ftp_file_svc_stop_internal()` → `vfs_disk_begin_shutdown` → `ftpd_stop`（abort 数据会话）→ 关 cache/worker → `ap_stop` → 恢复 BLE。

### 9.2 vendored `network/ftp/`（`ftpd.c` + `vfs.c` + `vfs.h`）

由 `main/CMakeLists.txt` 编入本工程，基底来自 `bk_idk/components/app/ftp/`，**不修改 `bk_idk`**。

| 增强点 | 说明 |
|--------|------|
| 源码归属 | IDK 有 ftp 源但 `app/CMakeLists.txt` 未编入；本工程 vendored 并扩展 |
| `vfs_getcwd` | 无 `f_getcwd` 时回退 `STORAGE_RECORD_DIR` |
| `vfs_cache_*` | 启动预扫 `RECORD`（最多 64 项）；LIST/STAT 走内存 |
| `vfs_disk_worker_*` | RETR 异步读盘，减轻 tcpip 线程栈与阻塞 |
| `disk_guard` | 与 `sd_writer`/`storage_mgr` 串行 FatFS 访问 |
| `storage_restore_record_sdio_clock` | 每次 FTP 读前恢复 40MHz |
| `vfs_f_read_recover` | SD reset 后按 `fptr` 重开文件续读 |
| 文件 size | 不在 RETR 扫簇链；LIST 用 cache/probe |
| `vfs_read` | `f_read` 失败返回 **-1** |
| RETR / fifo | `FTPD_RETR_READ_MAX=2048`，`FTPD_DATA_FIFO_SIZE=4096` |
| ftpd | `ftp_file_svc_touch_activity`；`ftpd_abort_active_sessions`；静态 xfer buf |
| 读失败 | **451** 中止，不 silent retry |

相对 `recorder_project_twt`：`ftp_file_svc.c` 编排一致；差异集中在 vendored vfs/ftpd（2026-08 大文件稳传 + 吞吐调优）。

**源文件对照（行数约）：**

| 文件 | IDK | 本工程 |
|------|-----|--------|
| `vfs.c` | ~145 | ~871 |
| `ftpd.c` | ~1375 | ~1587 |
| `ftpd.h` | 一致 | 一致 |

---

## 10. 电量 `battery/battery_mgr.c`

| 项 | 说明 |
|----|------|
| 电压采样 | 使用 `REC_BATTERY_SARADC_CHAN` 读取内部 VBAT，默认通道 0 |
| 低电 | `< REC_LOW_BATTERY_MV` 发 `MSG_BATTERY_LOW`，FSM 禁止录音 |
| 周期 | `battery_mgr_on_tick_1s()` 由 `MSG_TICK_1S` 调用 |
| 充电检测 | P34 `5V_DET` 高且 P35 `FULL_DET` 高为充电中；P34 高且 P35 低为充满 |
| 状态接口 | `battery_mgr_get_charge_state()` |

---

## 11. LVGL SquareLine（`lvgl/lvgl_init.c`）

| 项 | 说明 |
|----|------|
| 开关 | `RECORDER_UI_POLICY`：OFF / FORCE / AUTO，默认 **FORCE**（焊死 nv3022，开机亮屏） |
| OFF | 不调用 `lv_application_init()` / `ui_ipc_init()` |
| AUTO | 读 `RECORDER_UI_DETECT_GPIO`；脚为 INVALID 时不亮屏 |
| 跨核 | CPU0 `media_app_lvgl_open` + `ui_ipc`；CPU1 SquareLine 渲染 NV3022 |
| 亮屏 | 打开后常亮，无空闲关屏 |

`main()` 里 `lv_application_init()` 受 `recorder_ui_should_start()` 控制。

---

## 12. LED `device/board_led.c`

| 状态 | RGB |
|------|-----|
| 录音中 | 红亮 |
| 空闲 | 绿亮 |

GPIO：红/绿/蓝由 `board_led.h` 定义。

---

## 13. Flash 分区 `vendor/vendor_flash.c`

`CONFIG_OVERRIDE_FLASH_PARTITION=y` 时使用工程自定义分区表 `config/bk7258/bk7258_partitions.csv`。

---

## 14. 已实现 vs 未实现汇总

### 14.1 已实现（代码可用）

- [x] 按键长按开/停录（量产 FSM 路径）
- [x] BLE 开/停录、场景、授时、状态查询、推流开关
- [x] BLE 1Hz 状态推送、存储/停录事件
- [x] WiFi SoftAP + FTP 服务（BLE 或 `rec ftp` 触发）
- [x] eMMC FAT 挂载、命名、partial→final、空间清理策略
- [x] 异步写盘、停录 flush/sync
- [x] KEY2 长按 Soft Power-Off 深睡 + 空闲自动深睡（`APP_DEEPSLEEP_AUTO_IDLE_ENABLE`）
- [x] USB MSC U 盘模式（KEY1 双击）
- [x] 串口 CLI（`rec ls/stat/peek/clear/ftp/ble` + `aud_ns_recoder` 调试）
- [x] LVGL UI 框架（无屏时自动跳过）
- [x] 低电逻辑框架（ADC 默认关）

### 14.2 未实现 / 一期不做

- [ ] `PAUSE_RECORD` / `RESUME_RECORD` / `DEV_STATE_PAUSED`
- [ ] GATT `0xA104` 流控
- [ ] FTP 账号密码校验
- [ ] NTP 需 STA 获 IP（无 WiFi 客户端配置时仅静默等待）
- [ ] `note.txt`：4 路 MIC 同时开、编码后降频等增强

---

## 15. 测试能力对照（当前工位约束）

假设：**仅串口 + 按键**，无 App、无 PC WiFi、无 U 盘权限。

| 可完整验证 | 仅能看日志 | 暂无法验证 |
|------------|------------|------------|
| 上电挂载、录音启停、F/S 帧统计 | `rec ftp start` 是否 `wifi/ftp ready` | App 全协议 UI |
| `rec ls` / `rec stat` / `rec peek` | BLE 推流（无接收端） | FTP MD5 与 peek 对比（需 PC WiFi） |
| 深睡唤醒（KEY2）、空闲自动深睡、BLE 广播/连接日志 | SET_TIME/GET_STATUS 响应码 | U 盘拷文件 |
| 多次启停、长录 ~3min+ | 存储告警（需填满卡） | 低电（ADC 关） |
| `aud_ns_recoder` CLI 音频链路 | flush 时 S150 积压 | |

---

## 16. 编译与烧录

```bash
cd bk7258_avdk_2.0.2
make bk7258 PROJECT=audio_ns_recoder -j8
# 烧录
build/audio_ns_recoder/bk7258/all-app.bin
```

串口日志中 `app ready ... (soft power-off on, auto idle 60 s)` 可确认深睡与空闲超时配置。

---

## 17. 文档索引

| 文档 | 用途 |
|------|------|
| **本文 MODULES_GUIDE.md** | 各模块实现细节、API、状态、测试对照 |
| **DEVELOPER_GUIDE.md** | 架构、数据流、扩展方式、上板 checklist |
| **APP_BLE_WIFI_PROTOCOL.md** | 对外 BLE/FTP 字节协议（App 联调） |
| **IMPLEMENTATION_STATUS.md** | 验收进度、真机日志结论 |
| **README.md** | 编译与 rec CLI 速查 |

---

*文档随固件演进更新；模块行为变更请同步修改本文对应章节。*

**版本记录**

| 版本 | 日期 | 说明 |
|------|------|------|
| v1.1 | 2026-06-30 | 首版模块说明与测试对照 |
| v1.2 | 2026-08-17 | FTP vendored 增强表、启停顺序、与 IDK 行数对照 |
| v1.3 | 2026-08-31 | Soft Power-Off / 空闲自动深睡；`rec_config.h` 深睡宏；KEY2 映射 |
