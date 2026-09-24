# 智能录音卡 APP 通信协议规范

| 项 | 值 |
|----|-----|
| 文档版本 | v1.3.4 |
| 适用固件 | BK7258 `audio_ns_recoder`（一期） |
| 目标平台 | **iOS**（一期）；Android 二期 |
| 字节序 | 小端（Little-Endian），除非另有说明 |
| 更新日期 | 2026-08-31 |

---

## 1. 概述

设备与 APP 通过两条通道交换数据：

| 通道 | 用途 | 互斥关系 |
|------|------|----------|
| **BLE GATT** | 控制命令、状态同步、实时 Opus 音频流 | 与 WiFi AP **硬互斥** |
| **WiFi SoftAP + FTP** | 批量下载 SD 卡录音文件 | 开启后 BLE 断开，传输结束恢复 BLE |

```mermaid
sequenceDiagram
    participant App as iOS_APP
    participant BLE as 设备_BLE
    participant WiFi as 设备_WiFi_AP
    participant FTP as 设备_FTP

    App->>BLE: 连接 / 授时 / 控制录音
    opt 实时转写
        BLE-->>App: 0xA103 裸 Opus 帧 Notify
    end
    App->>BLE: START_WIFI_AP
    BLE-->>App: 热点与 FTP 凭证
    BLE->>BLE: 断开 BLE
    App->>WiFi: 连接 recoder
    App->>FTP: USER/PASS → CWD RECORD → LIST → RETR
    FTP-->>App: .opus 文件
    Note over WiFi: 空闲 60s 后关热点
    WiFi->>BLE: 恢复 BLE 广播
```

---

## 2. 音频编码参数（APP 解码必读）

设备端统一使用 **Opus**，参数如下：

| 参数 | 值（所有场景相同） |
|------|-------------------|
| 采样率 | 16 kHz |
| 帧长 | 20 ms（320 samples） |
| 声道 | **1（单声道）** |
| 码率 | 32 kbps（CBR） |
| 应用模式 | `OPUS_APPLICATION_VOIP` |

**重要**：所有场景 Opus 编码均为**单声道**。`scene` 仅决定麦克风采集路径（常规：2×AMIC 混音；通话：1×DMIC），不影响解码通道数。BLE 与 FTP 仅传输 Opus 压缩数据，**无应用层包头、无声道字段**。APP 解码时固定 `channels=1`。

---

## 3. BLE 协议

### 3.1 连接与广播

| 项 | 值 |
|----|-----|
| 广播名 | `NSRecorder-XXXX`（`XXXX` = 蓝牙 MAC 显示格式后两字节 hex，SDK 数组为 `mac[1]`、`mac[0]`，如 `0019`） |
| 服务 UUID（16-bit，一期） | `0xA001` |
| 建议 MTU | 协商至 **247~517**；单包有效载荷 ≈ `ATT_MTU - 3` |
| 音频 Notify 最大载荷 | **81 字节**（`1 + 80`，单声道最大 Opus 帧） |
| iOS 后台 | 需启用 `bluetooth-central` 后台模式 |

### 3.2 GATT 特征定义

| 特征 UUID | 属性 | 方向 | 说明 |
|-----------|------|------|------|
| `0xA101` | Read / Notify | 设备 → APP | 命令响应、主动事件、周期状态推送 |
| `0xA102` | Write / Write Without Response | APP → 设备 | 控制命令 |
| `0xA103` | Notify | 设备 → APP | 实时 Opus 音频流（裸帧，见 §4） |
| `0xA104` | — | — | **一期保留未用**（不做音频流控 ACK） |

> 正式量产建议将 16-bit UUID 替换为 128-bit 自定义 UUID，届时仅更新本文档 UUID 表。

### 3.3 控制命令（APP → 设备，写 `0xA102`）

#### 3.3.1 命令帧格式

| 偏移 | 长度 | 字段 | 说明 |
|------|------|------|------|
| 0 | 1 | CMD | 命令码 |
| 1 | 1 | SEQ | APP 单调递增，用于匹配响应 |
| 2 | 2 | LEN | PAYLOAD 长度，小端 |
| 4 | LEN | PAYLOAD | 载荷 |

#### 3.3.2 命令列表

| CMD | 名称 | LEN | PAYLOAD | 一期实现 |
|-----|------|-----|---------|----------|
| `0x01` | `START_RECORD` | 1 | `scene`（见 §3.3.3） | ✓ 同步预检后受理；预检失败直接回对应 STATUS；通过后异步启动，最终以 STATUS_PUSH 确认 |
| `0x02` | `STOP_RECORD` | 0 | — | ✓ |
| `0x03` | `PAUSE_RECORD` | 0 | — | **未实现**，固定回 `INVALID_STATE(0x02)` |
| `0x04` | `RESUME_RECORD` | 0 | — | **未实现**，固定回 `INVALID_STATE(0x02)` |
| `0x05` | `START_BLE_STREAM` | 0~N | 一期可留空；预留 `codec_params` | ✓ |
| `0x06` | `STOP_BLE_STREAM` | 0 | — | ✓ |
| `0x07` | `GET_STATUS` | 0 | — | ✓ |
| `0x08` | `SET_SCENE` | 1 | `scene` | ✓ |
| `0x09` | `SET_TIME` | 4 或 6 | 见 §3.3.4 | ✓（仅使用前 4B `unix_ts`） |
| `0x0A` | `GET_TIME` | 0 | — | ✓ |
| `0x0B` | `START_WIFI_AP` | 0 | — | ✓ 触发 BLE→WiFi 切换 |
| `0x0C` | `STOP_WIFI_AP` | 0 | — | ✓ 仅 FTP 已开启时有效 |

> **一期注意**：`START_RECORD` 会先同步预检（场景/低电/状态/剩余容量），预检失败时 RSP 直接返回 `0x04`/`0x05`/`0x02`/`0x03`。预检通过仅表示「已受理」，实际开录仍以 `STATUS_PUSH` 中 `recording=1` 为准。

#### 3.3.3 场景枚举 `scene`

| 值 | 名称 | 采集 | Opus 编码 | 说明 |
|----|------|------|-----------|------|
| `0x00` | `SCENE_NORMAL` | 2×AMIC | 单声道 32 kbps | 双麦采集、AEC 混音后单声道编码 |
| `0x01` | `SCENE_PHONE_CALL` | 1×DMIC | 单声道 32 kbps | 骨传导通话录音 |

#### 3.3.4 `SET_TIME` 载荷

| 偏移 | 长度 | 字段 | 说明 |
|------|------|------|------|
| 0 | 4 | unix_ts | UTC 秒，uint32 LE |
| 4 | 2 | tz_offset_min | 可选；相对 UTC 分钟偏移，int16 LE；**一期固件忽略此字段** |

**APP 建议行为**：

- 首次 BLE 连接成功后自动发送 `SET_TIME`（取手机系统 UTC 时间，`LEN=4` 即可）
- APP 每次进入前台且已连接时，若与设备时间偏差 > 60 s，重新发送
- 设备未授时时使用默认时钟 `2026-06-30 12:00:00`，仍可录音

### 3.4 响应与事件（设备 → APP，Notify `0xA101`）

#### 3.4.1 通用帧头

| 偏移 | 长度 | 字段 | 说明 |
|------|------|------|------|
| 0 | 1 | TYPE | 见下表 |
| 1 | 1 | CMD / EVT | 命令响应填原 CMD；事件填 EVT 码 |
| 2 | 1 | STATUS | 见 §3.4.2 |
| 3 | 2 | LEN | DATA 长度，小端 |
| 5 | LEN | DATA | 载荷 |

| TYPE | 含义 | 触发条件 |
|------|------|----------|
| `0x01` | 命令响应（`RSP`） | 每条命令处理后 |
| `0x02` | 主动事件（`EVT`） | 存储告警、停录等 |
| `0x03` | 周期状态推送（`STATUS_PUSH`） | BLE 已连接且订阅 `0xA101` 后，约 **1 Hz** |

#### 3.4.2 命令响应 DATA 格式（TYPE=`0x01`）

所有命令响应的 DATA 均以 **2 字节前缀**开头，用于回显请求 SEQ：

| 偏移 | 长度 | 字段 | 说明 |
|------|------|------|------|
| 0 | 1 | seq | 回显请求帧中的 SEQ |
| 1 | 1 | reserved | 固定 `0x00` |
| 2 | N | payload | 命令相关数据（无附加数据时 N=0） |

**示例**：`GET_STATUS` 成功时 DATA 共 **18 字节** = `[seq][0x00]` + 16 字节状态体（§3.4.4）。

`GET_TIME` 成功时 DATA 共 **6 字节** = `[seq][0x00]` + 4 字节 `unix_ts`。

`START_WIFI_AP` 成功时 DATA = `[seq][0x00]` + TLV 凭证（§3.4.6）。

#### 3.4.3 `STATUS` 错误码

| 值 | 名称 | 说明 | 一期是否返回 |
|----|------|------|-------------|
| `0x00` | `OK` | 成功 | ✓ |
| `0x01` | `BUSY` | 状态不允许（如 WiFi 模式中拒绝 BLE 命令） | ✓ |
| `0x02` | `INVALID_STATE` | 当前 FSM 状态拒绝该操作 | ✓ |
| `0x03` | `INVALID_PARAM` | 参数非法 | ✓ |
| `0x04` | `STORAGE_FULL` | 存储已满（剩余 <5%） | ✓ `START_RECORD` 预检时返回；满卡停录另发 EVT `0x11` |
| `0x05` | `LOW_BATTERY` | 低电（≤3.4 V） | ✓ `START_RECORD` 预检时返回；低电停录发 EVT `0x13` reason=1 |
| `0x06` | `INTERNAL_ERROR` | 设备内部错误 | ✓ |

> 存储满、低电等异常在一期主要通过 **主动事件 EVT**（§3.4.5）或 `STATUS_PUSH` 中的状态字段体现，而非命令响应 STATUS 码。

#### 3.4.4 状态 DATA 布局（16 字节）

用于 `GET_STATUS` 响应（跳过 2B seq 前缀后）及 `STATUS_PUSH`（**无** seq 前缀，直接 16 字节）：

| 偏移 | 长度 | 字段 | 说明 |
|------|------|------|------|
| 0 | 1 | recording | `0`=未录，`1`=录音中，`2`=暂停（一期暂停功能未实现，恒为 0 或 1） |
| 1 | 1 | scene | 见 §3.3.3 |
| 2 | 1 | ble_streaming | `0`/`1` 是否正在 BLE 推流 |
| 3 | 1 | time_synced | `0`=默认/未授时，`1`=APP 已授时 |
| 4 | 1 | free_pct | TF 卡剩余容量百分比 0~100 |
| 5 | 2 | battery_mv | 电池电压 mV，uint16 LE（ADC 未启用时默认 4200；启用后见 `rec_config.h`） |
| 7 | 4 | record_sec | 当前录音时长（秒），uint32 LE |
| 11 | 4 | rtc_unix | 设备 RTC Unix 时间戳，uint32 LE |
| 15 | 1 | dev_state | 见下表 |

**`dev_state` 枚举**：

| 值 | 名称 | 说明 |
|----|------|------|
| `0` | Idle | 空闲 |
| `1` | Recording | 录音中 |
| `2` | Paused | 暂停（一期未实现） |
| `3` | WifiHandoff | WiFi 切换中（已收 `START_WIFI_AP`，AP 尚未就绪） |
| `4` | WifiTransfer | WiFi 传输模式（AP+FTP 已开启） |

#### 3.4.5 主动事件 EVT（TYPE=`0x02`）

| EVT | 名称 | DATA | 一期实现 |
|-----|------|------|----------|
| `0x10` | `EVT_STORAGE_WARN` | `free_pct`(1B)，剩余 5%~10% | ✓ |
| `0x11` | `EVT_STORAGE_FULL` | 无 DATA；自动删旧仍失败时停录 | ✓ |
| `0x12` | `EVT_STORAGE_PURGED` | `deleted_count`(2B LE)；剩余 <5% 时自动删最旧文件直至约 50% | ✓ |
| `0x13` | `EVT_RECORD_STOPPED` | `reason`(1B)，见下表 | 部分实现 |

**`EVT_RECORD_STOPPED` 原因码**：

| reason | 含义 | 一期实现 |
|--------|------|----------|
| `0` | 用户主动停录 | **未发送**（`STOP_RECORD` 不触发此事件） |
| `1` | 低电强制停录 | ✓（内部 VBAT SARADC 电压 ≤3.2V） |
| `2` | 存储满停录 | **未发送**（由 `EVT_STORAGE_FULL` 代替） |
| `3` | WiFi 切换停录 | ✓（`START_WIFI_AP` 时若正在录音） |

#### 3.4.6 `START_WIFI_AP` 成功响应 DATA

位于 seq 前缀（2B）之后，变长 TLV 串联（字符串为 UTF-8，无 `\0` 结尾）：

| 顺序 | 格式 |
|------|------|
| 1 | `ssid_len`(1B) + ssid |
| 2 | `wifi_pwd_len`(1B) + wifi_pwd |
| 3 | `ftp_user_len`(1B) + ftp_user |
| 4 | `ftp_pass_len`(1B) + ftp_pass |
| 5 | `ap_ip`(4B) 大端 IPv4 |

**固定默认值（一期）**：

| 字段 | 值 |
|------|-----|
| ssid | `recoder` |
| wifi_pwd | `12345678` |
| ftp_user | `recorder` |
| ftp_pass | `12345678` |
| ap_ip | `192.168.4.1` → 大端 4 字节：`C0 A8 04 01` |

#### 3.4.7 `GET_TIME` 响应 DATA

位于 seq 前缀（2B）之后：

| 偏移 | 长度 | 字段 |
|------|------|------|
| 0 | 4 | unix_ts（uint32 LE） |

---

## 4. BLE 实时音频流（Notify `0xA103`）

### 4.1 设计原则

- **不加应用层包头**（无 MAGIC/SEQ/TS/FLAGS）：实时流不重传
- **不做应用层分包/组包**：超长由 BLE 链路层/L2CAP 透明分段
- **与写卡格式一致**：BLE 与 SD/FTP 文件格式相同

### 4.2 帧格式（与 §7、写卡格式完全一致）

**单次 `0xA103` Notify 的完整载荷**即为一条 Opus 帧：

| 偏移 | 长度 | 字段 | 说明 |
|------|------|------|------|
| 0 | 1 | frame_len | uint8，N = opus_payload 字节数 |
| 1 | N | opus_payload | Opus 编码输出 |

校验：`Notify.length == 1 + frame_len`。

| N（opus_payload） | Notify 总字节数 |
|-------------------|-----------------|
| 20~80 | 21~81 |

- 发送节拍约 **20 ms/帧**（50 帧/秒）
- **无**应用层分包；超长时由 BLE 链路层/L2CAP 处理
- `0xA104` 一期不使用

### 4.3 丢包（设备侧）

| 项 | 行为 |
|----|------|
| 重传 | 无应用层 ACK、不重传 |
| 缓冲满 | `ble_tx_rb` 满时丢弃最旧帧 |
| APP 侧 | ASR 应容忍偶发丢帧 |

### 4.4 APP 解码流程

```
1. 订阅 0xA103 Notify
2. 校验 len == 1 + payload[0]；frame_len = payload[0]；opus = payload[1..frame_len]
3. opus_decode（channels=1）→ PCM 16kHz → 流式 ASR
```

可与 §7 文件解析**共用同一函数**：BLE 单次 Notify 载荷 = 文件中连续拼接的「一帧」原始字节。

---

## 5. BLE ↔ WiFi 切换（APP 必读）

### 5.1 互斥规则

| 组合 | 是否允许 |
|------|----------|
| BLE 已连接 + WiFi AP 开启 | **禁止** |
| 录音 + WiFi AP | **禁止**（发 `START_WIFI_AP` 时设备**自动停录并写卡**） |
| 录音 + BLE 实时流 | **允许** |

### 5.2 APP 切换 WiFi 标准流程

| 步骤 | 动作 |
|------|------|
| 1 | BLE 已连接，发送 `START_WIFI_AP`（CMD `0x0B`）；若正在录音，设备先停录，可能收到 `EVT_RECORD_STOPPED`（reason=3） |
| 2 | 等待 `0xA101` RSP（TYPE=`0x01`，STATUS=`0x00`），跳过 DATA 前 2B seq 前缀，解析 §3.4.6 TLV 凭证 |
| 3 | **主动断开 BLE**（设备也会断开连接并关闭广播） |
| 4 | 引导用户连接 WiFi：SSID `recoder`，密码 `12345678`（iOS 需跳转系统设置或 `NEHotspotConfiguration`） |
| 5 | 连接成功后按 §6 执行 FTP 下载 |
| 6 | 下载完成 → APP 本地 ASR + LLM；**无设备侧完成回调** |
| 7 | 用户切回蜂窝/WiFi，或等待设备 **FTP 空闲 60 s**（`FTP_IDLE_TIMEOUT_SEC`）后自动关热点并恢复 BLE 广播 |

### 5.3 WiFi 模式下 BLE 行为

| 行为 | 说明 |
|------|------|
| 新连接 | 设备**拒绝** BLE 连接（`WifiTransfer` 期间） |
| 广播 | 关闭，直至 FTP 停止后恢复 |
| APP 处理 | 视为设备处于 `WifiTransfer`，等待超时或发送 `STOP_WIFI_AP`（若 BLE 已恢复） |

---

## 6. WiFi / FTP 文件传输协议

### 6.1 SoftAP 网络参数

| 项 | 值 |
|----|-----|
| 模式 | SoftAP only（设备不做 STA 上网） |
| SSID | `recoder` |
| 密码 | `12345678` |
| 设备 IP | `192.168.4.1` |
| 子网掩码 | `255.255.255.0` |
| 信道 | 6 |
| 加密 | WPA2 Mixed |
| 最大并发 STA | 1（仅手机） |
| DHCP 地址池 | `192.168.4.100` ~ `192.168.4.200`（SDK 默认，项目未单独配置） |
| 空闲超时 | **60 秒**无 FTP/WiFi **活动**后自动关闭 AP 并恢复 BLE（`FTP_IDLE_TIMEOUT_SEC`；`LIST`/`RETR` 数据传输会刷新活动计时，大文件下载不会因传输本身超时） |

### 6.2 FTP 连接参数

| 项 | 值 |
|----|-----|
| 协议 | FTP over TCP |
| 控制端口 | **21** |
| 数据模式 | **PASV（被动模式，必须）** |
| 用户名 | `recorder`（文档约定值） |
| 密码 | `12345678`（文档约定值） |
| 认证 | **一期服务端不校验账号密码**，任意 USER/PASS 均可登录；APP 仍应使用约定凭证 |
| 登录后目录 | FTP 启动后已 `chdir` 至 `1:/RECORD`，可直接 `LIST` |
| 工作目录 | `/RECORD`（对应设备路径 `1:/RECORD`）；兼容起见 APP 仍可 `CWD RECORD` |
| 文件命名 | `YYYYMMDD_HHMMSS.opus`（冲突时 `_*NNN` 后缀，如 `_001`） |
| 文件体格式 | 与 §7 相同；与 BLE `0xA103` 单帧载荷相同 |
| 可见范围 | LIST/RETR **仅完整 `.opus`**；`*.opus.partial` 为写盘中临时文件，设备侧自动过滤 |
| 传输可靠性 | 读盘失败时设备返回 **451** 并中止该次 RETR（不返回截断文件）；APP 应重试下载 |
| 开热点后 | 设备可能短暂（约 1s 内）扫描 SD 建目录缓存，属正常；随后 `LIST`/`RETR` 应可用 |

### 6.3 FTP 交互序列表

| 步骤 | APP 发送 | 期望响应 | 说明 |
|------|----------|----------|------|
| 1 | TCP connect `:21` | `220` | 建立控制连接 |
| 2 | `USER recorder` | `331` | 等待密码 |
| 3 | `PASS 12345678` | `230` | 登录成功 |
| 4 | `PASV` | `227` + 数据 IP/端口 | 获取被动数据端口 |
| 5 | TCP connect 数据端口 | — | 建立数据连接 |
| 6 | `CWD RECORD` | `250` | 可选（固件已默认在 RECORD）；建议保留以兼容 |
| 7 | `TYPE I` | `200` | 二进制模式 |
| 8 | `LIST` 或 `NLST` | `150` → 列表 → `226` | 获取文件列表 |
| 9 | `RETR YYYYMMDD_HHMMSS.opus` | `150` → 二进制流 → `226` | 下载文件 |
| 10 | `QUIT` | `221` | 断开 |

```
APP                          设备 FTP Server
 |  TCP connect :21              |
 |  USER recorder                |
 |  PASS 12345678                |
 |  PASV                         |
 |<------------- 227 Entering Passive Mode (h1,h2,h3,h4,p1,p2)
 |  TCP connect data port        |
 |  CWD RECORD                   |
 |  TYPE I  (binary)             |
 |  LIST 或 NLST                 |
 |<------------- 文件名列表
 |  RETR 20260630_120000.opus    |
 |<------------- 文件二进制流
 |  QUIT                         |
```

### 6.4 LIST 响应解析

设备返回 UNIX 风格列表（一期实际格式）：

```
-rw-rw-rw-   1 user     ftp       245760 Jun 30 12:00 20260630_120000.opus
-rw-rw-rw-   1 user     ftp       512000 Jun 30 11:45 20260630_114530.opus
```

| 字段 | 提取方式 |
|------|----------|
| 文件名 | 行尾 `*.opus`（排除 `.partial`） |
| 文件大小 | 第 5 列数字（字节） |
| 创建时间 | 优先从文件名 `YYYYMMDD_HHMMSS` 解析；LIST 日期仅作辅助 |

**时长估算**（无精确 duration 字段时）：

```
duration_ms ≈ size_bytes / 4    // 32 kbps 单声道
```

### 6.5 下载后处理

1. 保存 `.opus` 到 APP 沙盒
2. 按 §7 格式解析帧并解码
3. 送离线/批量 ASR → LLM 全文总结
4. **无需**也不存在 `session/close` HTTP 接口；关热点由设备超时或用户操作完成

### 6.6 iOS FTP 实现提示

- iOS **无系统 FTP 文件管理 API**
- 可选方案：
  - 轻量第三方库（如 NMSSH 等，需评估许可证）
  - 基于 `Network.framework` / Socket 实现最小 FTP 客户端（`USER/PASS/PASV/CWD/LIST/RETR`）
- 下载大文件（如 1 小时单声道 ≈ 14 MB）建议流式写入，避免内存峰值

---

## 7. Opus 帧格式（BLE 实时流 / FTP 文件通用）

设备写卡、BLE Notify、FTP 下载文件**共用同一帧格式**，多帧首尾相接：

```
// 文件中按时间顺序重复；BLE 每次 Notify 只含其中一帧
[1B frame_len][frame_len 字节的 opus_payload]
```

| 字段 | 长度 | 说明 |
|------|------|------|
| frame_len | 1B | uint8，单帧 Opus 载荷字节数 N |
| opus_payload | N B | Opus 编码数据 |

| 载体 | 内容 |
|------|------|
| BLE `0xA103` 一次 Notify | **恰好 1 帧**（`1 + frame_len` 字节） |
| FTP `.opus` 文件 | 数千帧连续拼接，无文件头/尾 |

**解码**：参数见 §2；固定单声道（`channels=1`）。文件不嵌入 `scene`，`scene` 仅表示录音时使用的麦克风路径。未授时设备默认首文件示例：`20260630_120000.opus`。

---

## 8. 典型业务时序

### 8.1 连接 + 授时 + 实时转写

```
APP                                    设备
 |--- BLE Connect -------------------->|
 |--- SET_TIME (0x09) ---------------->|
 |<-- RSP OK (DATA=[seq][0x00]) -------|
 |<-- STATUS_PUSH (16B 状态, 1Hz) -----|
 |--- START_RECORD (scene=0) -------->|
 |<-- RSP OK --------------------------|  // 仅表示已受理
 |<-- STATUS_PUSH recording=1 ---------|  // 确认实际已开始
 |--- START_BLE_STREAM (0x05) ------->|
 |<-- 0xA103 [1B len][opus] (循环) ----|
 |--- STOP_BLE_STREAM (0x06) --------->|
 |--- STOP_RECORD (0x02) -------------->|
```

### 8.2 WiFi 批量下载 + 总结

```
APP                                    设备(BLE)          设备(WiFi/FTP)
 |--- START_WIFI_AP ------------------>|                    |
 |<-- [seq][0x00]+TLV 凭证 ------------|                    |
 |<-- EVT_RECORD_STOPPED reason=3 -----|  (若之前在录音)    |
 |--- BLE Disconnect ----------------->|                    |
 |                                      |--- 开 AP+FTP ---->|
 |--- WiFi Join recoder ----------------------------------->|
 |--- FTP: CWD RECORD / LIST / RETR ---------------------->|
 |<-- .opus 文件 -------------------------------------------|
 |--- 本地 ASR + LLM ------------------|                    |
 |                                      |<-- 60s 空闲 -------|
 |                                      |--- 关 AP，恢复 BLE |
 |--- BLE Reconnect ------------------->|                    |
```

---

## 9. 约束与边界（APP 需处理）

| 项 | 说明 |
|----|------|
| 音频声道 | **所有场景均为单声道 Opus**（32 kbps）；`scene` 不改变解码参数 |
| 命令响应 SEQ | RSP 的 DATA 前 2 字节为 `[seq][0x00]`，解析业务数据时需跳过 |
| 异步命令 | `START_RECORD` 预检通过后回 OK，实际开录以 `STATUS_PUSH` 为准 |
| 暂停/恢复 | `PAUSE_RECORD` / `RESUME_RECORD` 一期未实现，返回 `INVALID_STATE` |
| BLE 实时流 | 无应用层包头/分包；不重传；偶发丢帧由 ASR 容忍 |
| WiFi 切换 | iOS 需用户手动/半自动连热点 |
| 固定凭证 | 一期 SSID/FTP 密码固定，仅适用于设备 SoftAP 内网 |
| FTP 目录 | 固件已默认在 RECORD；旧版或兼容客户端仍建议 `CWD RECORD` |
| FTP 认证 | 服务端不校验凭证，属一期简化实现 |
| 设备无云 | ASR/LLM 全部由 APP 调用云端 API |
| 低电 | 使用内部 VBAT SARADC 采样，电压 ≤ `REC_LOW_BATTERY_MV`（默认 3200mV）时启用低电停录 |
| 充电状态 | P34 `5V_DET` / P35 `FULL_DET`：高/高为充电中，高/低为充满，P34 低为放电或未连接充电器 |
| 存储清理 | 剩余 <5% 时设备自动删最旧文件至约 50%；5%~10% 发 `EVT_STORAGE_WARN`；仍满则 `EVT_STORAGE_FULL` |
| 停录事件 | WiFi 切换 reason=3、低电 reason=1 会发 `EVT_RECORD_STOPPED`；用户 `STOP_RECORD` 不发 |
| 未授时文件 | 默认时钟录音，文件名如 `20260630_120000.opus`，APP 可提示用户 |

---

## 10. 版本记录

| 版本 | 日期 | 说明 |
|------|------|------|
| v1.0 | 2026-06-11 | 首版：BLE GATT + FTP WiFi；固定凭证；iOS 一期 |
| v1.1 | 2026-06-11 | BLE 音频流改为裸 Opus 帧，去掉应用层包头与分包 |
| v1.2 | 2026-06-11 | 统一 BLE/文件帧格式表述；修正存储策略、文件名与 ap_ip 等 |
| v1.3 | 2026-06-11 | 对齐固件实现：RSP seq 前缀、命令实现状态、FTP 认证/目录、LIST 格式、一期未实现项标注；补充完整协议表格 |
| v1.3.1 | 2026-06-11 | 固件补强：START_RECORD 预检返回 0x04/0x05；FTP 默认 RECORD 目录；battery_mgr 框架与低电 EVT |
| v1.3.2 | 2026-06-11 | 修正音频参数：所有场景 Opus 均为单声道 32kbps；常规场景 2×AMIC 混音后编码；Notify 最大载荷 81B |
| v1.3.3 | 2026-08-17 | 适用工程改为 `audio_ns_recoder`；明确 RETR 刷新 idle、451 失败语义与开热点 cache 等待 |
| v1.3.4 | 2026-08-31 | FTP 空闲超时对齐固件 `FTP_IDLE_TIMEOUT_SEC`=60s（原文档误写 10 min） |

---

## 附录 A：BLE 协议速查表

### A.1 GATT 总览

| UUID | 方向 | 用途 |
|------|------|------|
| `0xA001` | — | 服务 |
| `0xA101` | 设备→APP | 响应 / 事件 / 状态推送 |
| `0xA102` | APP→设备 | 控制命令 |
| `0xA103` | 设备→APP | Opus 实时流 |
| `0xA104` | — | 一期保留 |

### A.2 命令速查（写 `0xA102`）

| CMD | 名称 | PAYLOAD |
|-----|------|---------|
| `0x01` | START_RECORD | scene(1B) |
| `0x02` | STOP_RECORD | — |
| `0x03` | PAUSE_RECORD | —（未实现） |
| `0x04` | RESUME_RECORD | —（未实现） |
| `0x05` | START_BLE_STREAM | 可空 |
| `0x06` | STOP_BLE_STREAM | — |
| `0x07` | GET_STATUS | — |
| `0x08` | SET_SCENE | scene(1B) |
| `0x09` | SET_TIME | unix_ts(4B) [+ tz(2B，忽略)] |
| `0x0A` | GET_TIME | — |
| `0x0B` | START_WIFI_AP | — |
| `0x0C` | STOP_WIFI_AP | — |

### A.3 通知帧速查（Notify `0xA101`）

| TYPE | 含义 | DATA 格式 |
|------|------|-----------|
| `0x01` RSP | 命令响应 | `[seq(1B)][0(1B)][payload]` |
| `0x02` EVT | 主动事件 | 见 §3.4.5 |
| `0x03` PUSH | 周期状态 | 16B 状态体（§3.4.4），无 seq 前缀 |

### A.4 音频流速查（Notify `0xA103`）

```
[1B frame_len][opus_payload]    // 与 .opus 文件内每帧相同
Opus: 16kHz, 20ms, VOIP, CBR 32kbps, 1ch（所有 scene 相同）
  scene=0 → 2×AMIC 混音    scene=1 → 1×DMIC
```

---

## 附录 B：WiFi / FTP 协议速查表

| 项 | 值 |
|----|-----|
| WiFi SSID | `recoder` |
| WiFi 密码 | `12345678` |
| 设备 IP | `192.168.4.1` |
| FTP 地址 | `192.168.4.1:21` |
| FTP 用户 | `recorder` |
| FTP 密码 | `12345678` |
| 数据模式 | PASV |
| 工作目录 | 默认 `RECORD`（可省略 CWD） |
| 文件格式 | `YYYYMMDD_HHMMSS.opus` |
| 帧格式 | `[1B len][opus]` 连续拼接 |
| 空闲超时 | 60 s 关 AP（`FTP_IDLE_TIMEOUT_SEC`） |
