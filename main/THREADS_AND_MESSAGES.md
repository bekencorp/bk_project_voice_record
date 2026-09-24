# audio_ns_recoder 线程与消息交互图

| 项 | 值 |
|----|-----|
| 文档版本 | v1.3 |
| 适用固件 | BK7258 `audio_ns_recoder` 一期 |
| 关联文档 | [DEVELOPER_GUIDE.md](./DEVELOPER_GUIDE.md)、[APP_BLE_WIFI_PROTOCOL.md](./APP_BLE_WIFI_PROTOCOL.md) |
| 更新日期 | 2026-08-31 |

本文档描述 **CPU0 业务线程**、**CPU1 显示线程**、**消息队列**、**RingBuffer 数据通道** 及典型业务流程时序，便于理解模块边界与并发模型。

---

## 1. 架构总览

工程采用 **「消息队列 + 状态机」** 作为业务中枢：除录音音频流水线外，按键、BLE、存储、电量、WiFi 等事件统一投递到 `device_msg` 队列，由 **`device_ctrl` 单线程** 串行调用 `device_fsm_dispatch()`，避免多线程直接改设备状态。

```mermaid
flowchart TB
    subgraph Producers["消息生产者（CPU0）"]
        KEY[按键回调]
        BLE_CB[BLE 协议栈回调]
        SDW[sd_writer 线程]
        ENC[encoder_task]
        BAT[battery_mgr]
        STG[storage_mgr]
        TMR[1s 定时器]
    end

    Q[(device_msg 队列<br/>深度 24)]
    DC[device_ctrl 线程<br/>prio 7]
    FSM[device_fsm_dispatch]

    subgraph Consumers["状态机下游调用"]
        REC[aud_ns_recoder]
        SD[sd_writer API]
        BLE_SVC[ble_audio_svc]
        FTP[ftp_file_svc]
        UI[lvgl_ui CPU0]
    end

    KEY -->|device_msg_post| Q
    BLE_CB -->|device_msg_post| Q
    SDW -->|device_msg_post| Q
    ENC -->|device_msg_post| Q
    BAT -->|device_msg_post| Q
    STG -->|device_msg_post| Q
    TMR -->|MSG_TICK_1S| Q

    Q --> DC --> FSM
    FSM --> REC
    FSM --> SD
    FSM --> BLE_SVC
    FSM --> FTP
    FSM --> UI
```

**设计要点**：

| 原则 | 说明 |
|------|------|
| 单消费者 | 仅 `device_ctrl` 处理 `device_msg`，状态机逻辑无锁 |
| BLE 写命令 | 协议栈回调中**同步**预检/回 RSP，再 `device_msg_post` 异步执行业务 |
| 音频流水线 | `aec_task` / `encoder_task` **不**走消息队列，用 RingBuffer + 信号量 |
| UI 跨核 | CPU0 `lvgl_ui` 经 `media_ipc` 推送状态，CPU1 `lvgl` 线程渲染 |

---

## 2. 线程一览

### 2.1 CPU0 — 本工程创建

| 线程名 | 优先级 | 栈 | 生命周期 | 源文件 | 职责 |
|--------|--------|-----|----------|--------|------|
| `user_app` | SDK 默认 | SDK | 常驻 | `app_main.c` | 初始化各模块、GPIO/按键、Soft Power-Off 入口 |
| `device_ctrl` | 7 | 3KB | 常驻 | `device_msg.c` | 消费消息队列，驱动状态机 |
| `sd_writer` | 6 | 3KB | 常驻 | `sd_writer.c` | 异步写 TF 卡 `.opus.partial` |
| `ble_init` | 7 | SDK | **短暂**（自删） | `ble_audio_svc.c` | 延迟 500ms 初始化 BLE/GATT |
| `ble_tx` | 6 | 2KB | BLE 初始化后常驻 | `ble_audio_svc.c` | 从 `ble_tx_rb` 取帧发 Notify |
| `aec_task` | default-1 | 2KB | **录音期间** | `aud_ns_recoder.c` | MIC DMA → AEC/混音 → `enc_in_rb` |
| `encoder_task` | default-1 | 24KB | **录音期间** | `aud_ns_recoder.c` | Opus 编码，Tee 写卡/BLE |
| `wifi_start` | 7 | **8KB** | **短暂**（自删） | `ftp_file_svc.c` | cache 建目录 + disk worker → 启 AP → `ftpd_start` |
| `wifi_stop` | 7 | **8KB** | **短暂**（自删） | `ftp_file_svc.c` | shutdown worker → `ftpd_stop` → 关 AP，恢复 BLE |
| `ftp_disk` | 6 | SDK 默认 | **FTP 活跃期间** | `vfs.c` | 串行执行 `f_open`/`f_read`/`f_close`（经 `disk_guard`） |

### 2.2 CPU0 — SDK / 协议栈（非本工程创建，交互相关）

| 组件 | 说明 |
|------|------|
| BLE 协议栈任务 | 触发 `ble_audio_svc_notice_cb`（连接、写特征、断开） |
| WiFi 协议栈 | FTP 数据连接、`EVENT_MOD_WIFI` 事件 |
| `shell` / CLI | 串口 `aud_ns_recoder` 调试命令 |
| FreeRTOS 定时器任务 | 执行 `device_tick_timer_hdl`（1Hz） |

### 2.3 CPU1 — 显示开启时（`lvgl_ui_open()` 后）

| 线程名 | 来源 | 职责 |
|--------|------|------|
| `media_major_mailbox_thread` | `media_service` | 跨核媒体邮箱调度 |
| `lvgl` | LVGL vendor | UI 逻辑与刷新 |
| `lcd_disp` | display_service | ST7789V2 SPI 刷屏 |

### 2.4 典型场景线程数量

| 场景 | CPU0 业务线程 | CPU1 |
|------|---------------|------|
| 空闲（BLE 已开，无录音，无显示） | 4：`user_app`、`device_ctrl`、`sd_writer`、`ble_tx` | 0 |
| 录音中 | +2：`aec_task`、`encoder_task` = **6** | 0 |
| 显示开启 | 同左 | +3 |
| WiFi/FTP 传输 | 同上 + **`ftp_disk`**（`wifi_start` 已退出） | 0 |

---

## 3. 线程关系图（数据通道）

```mermaid
flowchart LR
    subgraph HW["硬件 / DMA"]
        MIC[AMIC / DMIC]
        SDHW[SDIO TF 卡]
        LCDHW[SPI LCD]
    end

    subgraph CPU0_Audio["CPU0 录音流水线"]
        DMA[MIC DMA]
        AEC[aec_task]
        ENC[encoder_task]
        R1[(enc_in_rb)]
        R2[(sd_writer_rb<br/>1MB)]
        R3[(ble_tx_rb<br/>32KB)]
    end

    subgraph CPU0_Ctrl["CPU0 控制面"]
        BLE_CB[BLE 回调]
        DC[device_ctrl]
        FSM[device_fsm]
        SDW[sd_writer]
        BTX[ble_tx]
    end

    subgraph CPU0_UI["CPU0 UI 管理"]
        LV0[lvgl_ui]
        IPC[media_ipc]
    end

    subgraph CPU1_UI["CPU1 显示"]
        MB[media_major_mailbox]
        LV1[lvgl]
        DISP[lcd_disp]
    end

    MIC --> DMA --> AEC
    AEC --> R1 --> ENC
    ENC -->|encoder_tee 批写| R2 --> SDW --> SDHW
    ENC -->|push_frame| R3 --> BTX
    BTX -->|Notify 0xA103| APP_BLE[iOS APP]

    BLE_CB -->|device_msg_post| DC
    DC --> FSM
    FSM -->|start/stop| ENC
    FSM --> LV0 --> IPC --> MB --> LV1 --> DISP --> LCDHW
```

---

## 4. 消息队列（device_msg）

### 4.1 队列参数

| 项 | 值 |
|----|-----|
| 队列名 | `dev_msg` |
| 元素 | `device_msg_t`（id + param + payload[32]） |
| 深度 | `DEVICE_MSG_QUEUE_DEPTH` = 24 |
| 入队 | `device_msg_post()` / `device_msg_post_simple()`，**非阻塞**（满则失败） |
| 出队 | `device_ctrl` 阻塞等待 `BEKEN_WAIT_FOREVER` |

### 4.2 消息 ID 与来源

| 消息 ID | 典型来源 | param / payload | 状态机主要动作 |
|---------|----------|-----------------|----------------|
| `MSG_KEY_LONG` | KEY1 长按回调 | `DEV_KEY_ID_1` | 切换录音开/关；`lvgl_ui_wake` |
| `MSG_START_RECORD` | BLE `START_RECORD` | payload[0]=scene | 设 scene → 开录 |
| `MSG_STOP_RECORD` | BLE `STOP_RECORD` | — | 停录 |
| `MSG_SET_SCENE` | BLE `SET_SCENE` | scene | 更新 `s_scene` |
| `MSG_BLE_CONNECTED` | BLE 连接事件 | — | UI 唤醒 |
| `MSG_BLE_DISCONNECTED` | BLE 断开事件 | — | UI 唤醒 |
| `MSG_WIFI_AP_START` | BLE `START_WIFI_AP` 后续 | — | `ftp_file_svc_start_async` |
| `MSG_WIFI_AP_STOP` | BLE `STOP_WIFI_AP` | — | `ftp_file_svc_stop_async` |
| `MSG_STORAGE_WARN` | `storage_mgr_check_free` | free_pct | BLE EVT 0x10；UI 告警 |
| `MSG_STORAGE_FULL` | storage / sd_writer | free_pct | 停录；BLE EVT 0x11；UI 告警 |
| `MSG_STORAGE_PURGED` | storage_mgr 删旧文件 | deleted_count | BLE EVT 0x12 |
| `MSG_RECORD_ERROR` | sd_writer / encoder_tee | 错误码 | 停录；UI 告警 |
| `MSG_BATTERY_LOW` | `battery_mgr_on_tick_1s` | battery_mv | 禁止录音；停录；BLE EVT 0x13 reason=1 |
| `MSG_SHUTDOWN` | KEY2 长按 / 空闲超时 / CLI | — | `device_fsm_run_soft_power_off` → PM 深睡 |
| `MSG_TICK_1S` | 1s 定时器 | — | 见 §4.3 |

### 4.3 MSG_TICK_1S 扇出（每秒一次）

```mermaid
flowchart LR
    TMR[rtos 1s 定时器] -->|MSG_TICK_1S| DC[device_ctrl]
    DC --> FSM[device_fsm_dispatch]
    FSM --> BAT[battery_mgr_on_tick_1s]
    FSM --> BLE[ble_audio_svc_on_tick_1s]
    FSM --> FTP[ftp_file_svc_on_tick_1s]
    FSM --> STG_IDLE[device_fsm_storage_idle_tick]
    FSM --> DS_IDLE[device_fsm_auto_idle_tick]

    BAT -->|低电| POST1[device_msg_post<br/>MSG_BATTERY_LOW]
    BLE -->|STATUS_PUSH 1Hz| NOTIFY[0xA101 Notify]
    FTP -->|空闲 60s| STOP[ftp_file_svc_stop_async]
    DS_IDLE -->|累计 APP_DEEPSLEEP_IDLE_SEC| SPOFF[app_soft_power_off_request]
```

| 子模块 | tick 行为 |
|--------|-----------|
| `battery_mgr` | ADC 采样；读取 ETA4322 充电状态；≤低电阈值发 `MSG_BATTERY_LOW` |
| `ble_audio_svc` | 已连接且订阅 0xA101 时推送 16B 状态 |
| `ftp_file_svc` | 活跃且 `FTP_IDLE_TIMEOUT_SEC` 无活动则 `stop_async` |
| `device_fsm_storage_idle_tick` | 空闲期每 30s 后台 `storage_mgr_check_free` |
| `device_fsm_auto_idle_tick` | 空闲累计 `APP_DEEPSLEEP_IDLE_SEC` 后 `app_soft_power_off_request` |

### 4.4 电池与 ETA4322 充电检测

电池管理模块每秒轮询一次电池电压和充电检测 GPIO。GPIO 配置位于
`main/device/rec_config.h`：

| 信号 | GPIO | 配置 | 电平含义 |
|------|------|------|----------|
| `5V_DET` | P34 | 输入 | 高：检测到外部 5V |
| `FULL_DET` | P35 | 输入上拉 | 低：电池充满 |

充电状态判断如下：

| `5V_DET` | `FULL_DET` | 状态 |
|----------|------------|------|
| 低 | — | 放电/未连接充电器 |
| 高 | 高 | 充电中 |
| 高 | 低 | 已充满 |

业务代码可通过 `battery_mgr_get_charge_state()` 获取当前状态，
状态变化会在日志中输出。

---

## 5. 同步原语（非消息队列）

### 5.1 RingBuffer

| 缓冲区 | 生产者 | 消费者 | 内存 | 说明 |
|--------|--------|--------|------|------|
| `amic_rb` / `dmic_rb` | MIC DMA | `aec_task` | SRAM | 原始 PCM |
| `enc_in_rb` | `aec_task` | `encoder_task` | **PSRAM** | AEC 输出 PCM，~40KB |
| `enc_out_rb` | `encoder_task` | （CLI 直写路径） | **PSRAM** | 非 sd_writer 模式用，80KB |
| `sd_writer_rb` | `encoder_tee` | `sd_writer` | PSRAM | 384KB，90% 水位写盘 |
| `ble_tx_rb` | `encoder_task` | `ble_tx` | PSRAM | 32KB，满则丢最旧帧 |

### 5.2 信号量

| 信号量 | 作用 |
|--------|------|
| `sem_aec` | `aec_task` 写满 `enc_in_rb` 后唤醒 `encoder_task` |
| `sem_encoder` | 编码线程与 AEC 停止流程同步 |
| `sd_writer.sem` | `encoder_tee` 写 RB 后 `sd_writer_signal()` 唤醒写盘 |
| `ble_tx.sem` | `push_frame` 后唤醒 `ble_tx` 发 Notify |

---

## 6. 业务流程时序

### 6.1 按键长按 — 开始/停止录音

```mermaid
sequenceDiagram
    participant KEY as KEY1 回调
    participant Q as device_msg
    participant DC as device_ctrl
    participant FSM as device_fsm
    participant SD as sd_writer
    participant AUD as aud_ns_recoder
    participant UI as lvgl_ui

    KEY->>Q: MSG_KEY_LONG
    Q->>DC: pop
    DC->>FSM: dispatch

    alt 未在录音
        FSM->>FSM: storage_mgr_gen_filename
        FSM->>SD: sd_writer_start_recording(.partial)
        FSM->>AUD: aud_ns_recoder_start_scene
        Note over AUD: 创建 aec_task + encoder_task
        FSM->>FSM: state = RECORDING
    else 正在录音
        FSM->>AUD: flush_batch + stop
        FSM->>SD: flush + stop_recording → .opus
        FSM->>FSM: state = IDLE
    end

    FSM->>UI: lvgl_ui_wake
```

### 6.2 BLE 开始录音

```mermaid
sequenceDiagram
    participant APP as iOS APP
    participant BLE as BLE 栈回调
    participant SVC as ble_audio_svc
    participant FSM as device_fsm
    participant Q as device_msg
    participant DC as device_ctrl

    APP->>BLE: Write 0xA102 START_RECORD
    BLE->>SVC: handle_cmd_write
    SVC->>FSM: precheck_start_record (同步)
    alt 预检失败
        SVC->>APP: RSP STATUS 0x04/0x05/0x02
    else 预检通过
        SVC->>APP: RSP OK (仅受理)
        SVC->>Q: MSG_START_RECORD(scene)
        Q->>DC: device_ctrl
        DC->>FSM: do_start_record
        Note over FSM: 实际开录
        SVC->>APP: STATUS_PUSH recording=1 (1Hz)
    end
```

> `START_BLE_STREAM` **不**经过消息队列：在 BLE 回调内直接置 `s_streaming=true`，`encoder_task` 查询该标志后 `push_frame`。

### 6.3 录音期间音频数据流

```mermaid
sequenceDiagram
    participant DMA as MIC DMA
    participant AEC as aec_task
    participant ENC as encoder_task
    participant SD as sd_writer
    participant BLE as ble_tx
    participant APP as iOS APP

    loop 每 20ms
        DMA->>AEC: amic_rb / dmic_rb PCM
        AEC->>AEC: AEC + 混音 → 单声道 PCM
        AEC->>ENC: enc_in_rb + sem_aec
        ENC->>ENC: opus_encode → [1B len][opus]
        ENC->>SD: encoder_tee → sd_rb (批 5 帧)
        SD->>SD: f_write .partial
        opt s_streaming
            ENC->>BLE: ble_tx_rb
            BLE->>APP: Notify 0xA103
        end
    end
```

### 6.4 BLE → WiFi 切换

```mermaid
sequenceDiagram
    participant APP as iOS APP
    participant SVC as ble_audio_svc
    participant FSM as device_fsm
    participant Q as device_msg
    participant DC as device_ctrl
    participant WIFI as wifi_start 线程
    participant FTP as FTP Server

    APP->>SVC: START_WIFI_AP
    SVC->>FSM: prepare_wifi_handoff (同步)
    alt 正在录音
        FSM->>FSM: stop_record
        SVC->>APP: EVT_RECORD_STOPPED reason=3
    end
    SVC->>APP: RSP OK + TLV 凭证
    SVC->>SVC: suspend_for_wifi (断 BLE/停广播)
    SVC->>Q: MSG_WIFI_AP_START
    Q->>DC: dispatch
    DC->>WIFI: ftp_file_svc_start_async
    WIFI->>WIFI: vfs_cache_build + disk worker
    WIFI->>WIFI: bk_wifi_ap_start + ftpd_start
    WIFI->>FSM: enter_wifi_transfer

    Note over APP,FTP: APP 连 WiFi → FTP LIST/RETR（传输刷新 idle）

    Note over FTP: 60s 无活动或 STOP_WIFI_AP
    FTP->>Q: MSG_WIFI_AP_STOP (经 tick 或 BLE)
    Q->>DC: ftp_file_svc_stop_async
    DC->>SVC: resume_after_wifi (恢复广播)
```

### 6.5 UI 跨核交互（CPU0 ↔ CPU1）

```mermaid
sequenceDiagram
    participant FSM as device_fsm / 按键
    participant LV0 as lvgl_ui CPU0
    participant IPC as media_ipc
    participant MB as media_major_mailbox CPU1
    participant LV1 as lvgl CPU1
    participant LCD as lcd_disp

    FSM->>LV0: lvgl_ui_wake / notify_activity
    LV0->>LV0: media_app_lvgl_open (启动 CP1)
    LV0->>IPC: media_ipc_send(lvgl_ui_status_t)
    IPC->>MB: 跨核 mailbox
    MB->>LV1: lvgl_ui_ipc_rx → 刷新控件
    LV1->>LCD: 刷屏

    Note over LV0: 空闲 30s 且无录音/BLE/WiFi/告警
    LV0->>LV0: media_app_lvgl_close (关闭 CP1)
```

---

## 7. 模块调用关系（无队列的直接调用）

以下路径**不经过** `device_msg`，开发时注意线程上下文：

| 调用方 | 被调用方 | 场景 |
|--------|----------|------|
| BLE 回调 | `device_fsm_precheck_*` / `get_status` | 命令预检、GET_STATUS 同步读状态 |
| BLE 回调 | `storage_mgr_set_time_unix` | SET_TIME |
| BLE 回调 | `device_fsm_prepare_wifi_handoff` | START_WIFI_AP |
| `encoder_task` | `ble_audio_svc_push_frame` | BLE 推流 |
| `encoder_task` | `sd_writer_get_rb` + `signal` | 写卡 |
| `sd_writer` | `storage_mgr_check_free` | 写盘后检查空间 → 可能 post 存储消息 |
| `lvgl_ui` | `device_fsm_get_status` | 收集 UI 状态（在 device_ctrl 或 tick 上下文调用） |

---

## 8. 并发与注意事项

|  topic | 说明 |
|--------|------|
| 状态机线程安全 | 仅 `device_ctrl` 修改 FSM 状态；其他线程通过 `device_msg_post` |
| BLE 回调 | 在协议栈上下文执行，**禁止**长时间阻塞或开录；重活 post 到队列 |
| 录音线程 | `aec_task`/`encoder_task` 与 `device_ctrl` 并行；停录时 FSM 先 flush 再 stop |
| 队列满 | `device_msg_post` 失败仅打日志，关键路径需评估是否可重试 |
| CP1 功耗 | UI 关闭后 CPU1 下线，仅 CPU0 消息可 `lvgl_ui_open` 再次唤醒 |

---

## 9. 相关源码索引

| 主题 | 文件 |
|------|------|
| 消息定义/入队 | `main/device/device_msg.h`、`device_msg.c` |
| 状态机 | `main/state_machine/device_fsm.c` |
| 录音流水线 | `main/audio/aud_ns_recoder.c` |
| 写卡 | `main/storage/sd_writer.c` |
| BLE | `main/ble/ble_audio_svc.c` |
| WiFi/FTP | `main/network/ftp_file_svc.c` |
| UI / IPC | `main/lvgl/lvgl_init.c`、`ui_ipc.c`、`ui_send.c` |
| 入口/按键 | `main/app_main.c` |

---

*线程或消息变更时，请同步更新本文档与 DEVELOPER_GUIDE.md §4、§12。*

**版本记录：** v1.1（2026-08-17）— 对齐 `audio_ns_recoder` 命名；补充 `ftp_disk` 线程与 FTP 启停顺序。v1.2（2026-08-31）— `MSG_TICK_1S` 扇出增加空闲自动深睡；`MSG_SHUTDOWN` Soft Power-Off 编排。v1.3（2026-08-31）— 补充 ETA4322 充电检测及 P34/P35 引脚说明。
