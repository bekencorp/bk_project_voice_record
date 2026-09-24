# audio_ns_recoder 一期实现进度

| 项 | 值 |
|----|-----|
| 文档版本 | v1.4 |
| 适用工程 | BK7258 `audio_ns_recoder` |
| 协议基线 | [APP_BLE_WIFI_PROTOCOL.md](APP_BLE_WIFI_PROTOCOL.md) v1.3.4 |
| 更新日期 | 2026-08-31 |
| 固件路径 | `build/audio_ns_recoder/bk7258/all-app.bin` |

---

## 1. 总体结论

**一期主路径（BLE 控制 + 实时推流 + eMMC 录音写盘）已实现，并在真机日志中验证通过。**

WiFi/FTP 下载、授时、异常场景（低电/满卡）、通话场景等协议项**代码已完整实现**；FTP 使用本工程 **vendored** `main/network/ftp/`（vfs 适配 + 大文件稳传 + RETR 吞吐调优），**不修改 `bk_idk`**。2026-08 已合入大文件传输稳定化（idle/会话/stop 顺序、SDIO 恢复、读失败 reopen）与性能参数（RETR 2048 / fifo 4096）。部分协议项仍待 App/PC 联调验收。

```mermaid
pie title 一期功能完成度（按协议条目粗估）
    "已实现且已测" : 40
    "已实现待验收" : 28
    "部分实现/开关关" : 12
    "一期不做" : 20
```

---

## 2. 真机验收记录

### 2.1 BLE 录音推流（2026-06-09，已通过）

| 步骤 | 命令/操作 | 关键日志 | 结果 |
|------|-----------|----------|------|
| BLE 连接 | 连接设备 | `ble connected` | ✅ |
| 音频订阅 | 写 `0xA103` CCC | `audio notify ccc=1` | ✅ |
| 开录 | `0x01` scene=0 | `record start scene=0` | ✅ |
| 开流 | `0x05` | `ble stream on` | ✅ |
| 推流 | 说话数秒 | `pushed=N notified=N dropped=0` | ✅ |
| 停流 | `0x06` | `ble stream off` | ✅ |
| 停录 | `0x02` | `saved ... rb_left=0` → `ret=0` | ✅ |

### 2.2 长录写盘（2026-06-30 串口，已通过）

| 场景 | 文件 | 时长 | 关键日志 | 结果 |
|------|------|------|----------|------|
| ~71s | `20260630_120059.opus` | F3550 | 无 `wr_status=0x5`；`bytes=287631` | ✅ |
| ~3m42s | `20260630_120034.opus` | F11050 | 无 `wr_status=0x5`；`bytes=898857` | ✅ |
| ~9s | `20260630_120013.opus` | F450 | `S150` 积压但 `bytes=38394` `ret=0` | ✅ |

**SD 写盘加固（2026-06 已合入）：**

- `CONFIG_SDCARD_DEFAULT_CLOCK_FREQ=11`，`REC_RECORD_SDIO_CLOCK=11`（40MHz）
- `sd_writer_restore_record_clock()` 每次写前 restore
- 64KB flush（`SD_WR_FLUSH_MIN_BYTES`）；**无**录音中写盘节流
- `storage_mgr_check_free` 60s / 256KB 节流
- 停录 4KB 分块 + sync + 2ms

**已知现象（不阻塞 saved）：**

- 偶发 `disk_read timeout → FatFS do reset`（读 SD 与写盘/flush 争用），多数可自愈
- flush 期间 `S/V` 积压（如 S150），停录后 `drain complete rb=0` 即正常
- 启动开录前偶发 SD reset（开 partial 文件时）

**串口 CLI 易错点：** `rec list` 不存在，应使用 **`rec ls`**。

**仍待专项验收：** `SET_TIME`、FTP `LIST/RETR` 与 App MD5 对比、存储告警 EVT、低电 EVT。

### 2.3 FTP 大文件稳传（2026-08-14～17，代码已合入，待 PC 复验）

| 项 | 说明 | 代码 | PC 验收 |
|----|------|------|---------|
| 大文件 RETR 不断连 | RETR/LIST 期间刷新 idle，stop 前先 abort 数据会话 | `8291ca7` | ☐ |
| SD reset 后继续读 | `vfs_f_read_recover` + `storage_restore_record_sdio_clock` | `8291ca7` | ☐ |
| FatFS 互斥 | `disk_guard` 串行 FTP 与 `sd_writer` | `8291ca7` | ☐ |
| 读失败明确中止 | `vfs_read` 返回 -1 → ftpd **451**，不 silent retry | 早期 + `8291ca7` | ☐ |
| 下载吞吐 | `FTPD_RETR_READ_MAX=2048`，fifo `4096` | `00ebeee` | ☐ |
| 开 FTP cache 卡顿 | 偶发 1 次 CMD18 CRC + reset（~0.8s），可接受 | 已知现象 | — |

**验收建议：** `rec ftp start` → PC PASV `LIST/RETR` 大文件 → 与 `rec peek` 首尾偏移对比；整文件 MD5 与 PC 一致。

---

## 3. BLE 命令实现对照（写 `0xA102`）

| CMD | 名称 | 代码 | 真机验收 |
|-----|------|------|----------|
| `0x01` | START_RECORD | ✅ 预检 + 异步 FSM 开录 | ✅ scene=0 |
| `0x02` | STOP_RECORD | ✅ | ✅ |
| `0x03` | PAUSE_RECORD | ❌ 固定 `INVALID_STATE` | — 一期不做 |
| `0x04` | RESUME_RECORD | ❌ 固定 `INVALID_STATE` | — 一期不做 |
| `0x05` | START_BLE_STREAM | ✅ | ✅ |
| `0x06` | STOP_BLE_STREAM | ✅ | ✅ |
| `0x07` | GET_STATUS | ✅ 16B 状态体 | ☐ 未专项测 |
| `0x08` | SET_SCENE | ✅ | ☐ |
| `0x09` | SET_TIME | ✅（忽略 tz 2B） | ☐ |
| `0x0A` | GET_TIME | ✅ | ☐ |
| `0x0B` | START_WIFI_AP | ✅ handoff + 异步 AP/FTP | ☐ |
| `0x0C` | STOP_WIFI_AP | ✅ | ☐ |

**开录语义（与协议一致）：**

- 同步预检失败 → RSP 直接返回 `0x02`/`0x03`/`0x04`/`0x05`。
- 预检通过 → RSP `OK` 仅表示「已受理」；实际开录以 `STATUS_PUSH` 中 `recording=1` 或日志 `record start` 为准。
- 异步开录失败（aec/encoder）→ **当前无专用 BLE EVT**，App 需看 `STATUS_PUSH` 或轮询 `GET_STATUS`。

---

## 4. GATT 与音频流

| UUID | 用途 | 代码 | 真机验收 |
|------|------|------|----------|
| `0xA001` | 服务 | ✅ | ✅ |
| `0xA101` | RSP / EVT / 1Hz STATUS_PUSH | ✅ | ☐ PUSH 未专项核对 |
| `0xA102` | 控制命令 | ✅ | ✅ |
| `0xA103` | Opus 实时流 `[1B len][opus]` | ✅ | ✅ |
| `0xA104` | 流控 ACK | ❌ 一期保留 | — |

**编码参数（与协议 §2 一致）：** 16 kHz / 20 ms / 单声道 / 32 kbps CBR / VOIP；Notify 最大 81 字节。

---

## 5. 主动事件 EVT（Notify `0xA101`）

| EVT | 名称 | 代码触发条件 | 真机验收 |
|-----|------|--------------|----------|
| `0x10` | STORAGE_WARN | 剩余 5%~10% | ☐ |
| `0x11` | STORAGE_FULL | 删旧后仍不足 | ☐ |
| `0x12` | STORAGE_PURGED | 自动删最旧文件 | ☐ |
| `0x13` | RECORD_STOPPED | 见下表 | 部分 |

**`EVT_RECORD_STOPPED` reason：**

| reason | 含义 | 实现 |
|--------|------|------|
| 0 | 用户 STOP_RECORD | ❌ **故意不发**（协议约定） |
| 1 | 低电停录 | ✅ 内部 VBAT SARADC 采样，电压 ≤3.2V |
| 2 | 存储满停录 | ❌ 用 `0x11` 代替 |
| 3 | WiFi 切换停录 | ✅ `START_WIFI_AP` 时若正在录音 |

---

## 6. WiFi / FTP（§5、§6）

| 能力 | 代码 | 配置 | 真机验收 |
|------|------|------|----------|
| SoftAP `recoder` / `12345678` | ✅ | WiFi 组件 | ☐ |
| FTP `:21` user `recorder` | ✅ | vendored `network/ftp/` | ☐ |
| 默认目录 `1:/RECORD` | ✅ | `vfs_chdir` + `getcwd` 回退 | ☐ |
| LIST 过滤 `*.partial` | ✅ | — | ☐ |
| RETR 读失败 451 中止 | ✅ | `FTPD_RETR_READ_MAX=2048`，fifo `4096` | ☐ |
| RETR 期间刷新 idle | ✅ | `ftp_file_svc_touch_activity` | ☐ |
| stop 前 abort 数据连接 | ✅ | `ftpd_abort_active_sessions` | ☐ |
| SD reset 后 reopen 续读 | ✅ | `vfs_f_read_recover` | ☐ |
| FTP 不校验密码 | ✅ | 一期简化 | — |
| BLE 与 WiFi 硬互斥 | ✅ `suspend_for_wifi` | — | ☐ |
| 空闲 60s 关 AP 恢复 BLE | ✅ `ftp_file_svc_on_tick_1s` | — | ☐ |
| 录音中 START_WIFI_AP 自动停录 | ✅ | — | ☐ |

**FTP 损坏排查：** 设备端 `rec peek <file> <offset>` 与 PC 下载文件同偏移 hex 对比。历史问题为 RETR 期间 SDIO 读超时 silent retry 导致文件截断/损坏；已改为失败 **451** 中止，并增加 disk worker、会话 abort、SDIO 恢复与 reopen（2026-08）。

**开 FTP 日志：** 若见 `CMD18 crc fail` → `do reset`，多为 cache 建目录时首次多块读；通常仅 **1 次**、约 **0.7～0.8 s**，之后 LIST/RETR 应稳定。

**标准验收流程：** 见 [APP_BLE_WIFI_PROTOCOL.md](APP_BLE_WIFI_PROTOCOL.md) §8.2。

---

## 7. 录音场景与写盘

| 场景 | scene | 采集路径 | 代码 | 真机验收 |
|------|-------|----------|------|----------|
| 常规 | `0x00` | 2×AMIC → AEC → 单声道 Opus | ✅ | ✅ |
| 通话 | `0x01` | 1×DMIC → 单声道 Opus | ✅ | ☐ |

| 写盘能力 | 实现 | 说明 |
|----------|------|------|
| partial → final 重命名 | ✅ | `sd_writer_stop_recording` |
| 异步 `sd_writer` 线程 | ✅ | 唯一持 `FIL` 写盘 |
| 停录顺序优化 | ✅ | wait_children → flush → drain → aud_ns 释放 |
| `disk_guard` SDIO 互斥 | ✅ | FatFS 访问串行化 |
| 写前 restore SDIO clock 11 | ✅ | 消除大量 `wr_status=0x5` |
| 64KB 最小 flush | ✅ | `SD_WR_FLUSH_MIN_BYTES` |
| 空间 <5% 自动删最旧 | ✅ | `storage_mgr_purge_oldest` |
| 写失败 `MSG_RECORD_ERROR` | ✅ | 停录 + UI；**无 BLE EVT** |

---

## 8. 本地交互（非 BLE 协议，代码具备）

| 能力 | 实现 | 默认状态 | 说明 |
|------|------|----------|------|
| KEY1 长按开/停录 | ✅ | 开 | 与 BLE 共用 FSM |
| KEY1 双击 U 盘 | ✅ | `CONFIG_USBD_MSC` | 与录音互斥 |
| 串口 `rec ls/stat/peek/clear` | ✅ | — | 列文件、查 SD 源数据 |
| 串口 `rec ftp` / `rec ble stream` | ✅ | — | 无 App 联调 WiFi/BLE |
| LVGL UI | ✅ | `RECORDER_UI_POLICY_FORCE` | 默认亮 NV3022 SquareLine；改 OFF 则不启 LVGL |
| 深睡 | ✅ | `APP_DEEPSLEEP_ENABLE=1`；KEY2 长按 + 空闲 `APP_DEEPSLEEP_IDLE_SEC`（默认 60s）自动触发，共用 `app_soft_power_off_request()` | ☐ |
| 低电 ADC | ✅ | 内部 VBAT SARADC 通道 0 | 默认采样，低于 3200mV 触发低电保护 |
| ETA4322 充电检测 | ✅ | P34/P35 | 5V_DET 高、FULL_DET 高=充电中；FULL_DET 低=充满 |
| 底层 `aud_ns_recoder` CLI | ✅ | — | 调试编码链路 |

---

## 9. 一期明确不做（无需排期）

- `PAUSE_RECORD` / `RESUME_RECORD` / `DEV_STATE_PAUSED`
- GATT `0xA104` 应用层流控 ACK
- FTP 服务端账号密码校验
- `SET_TIME` 时区字段 `tz_offset_min`
- 用户停录时 `EVT_RECORD_STOPPED reason=0`
- 存储满停录时 `EVT_RECORD_STOPPED reason=2`（用 `0x11` 代替）
- 128-bit 自定义 UUID（文档建议量产替换）
- Android App（二期）
- NTP STA、四路 MIC 同时开等

---

## 9.5 需求待澄清（暂不排期）

| 项 | 需求文档是否明确 | 当前实现 | 说明 |
|----|------------------|----------|------|
| **FAT 文件修改时间** | **否** | `get_fattime()` 固定占位 | App 创建时间优先从文件名解析 |
| **SET_TIME / RTC** | **是** | `storage_mgr_set_time_unix()` | 影响文件名，不影响 FAT mtime |

---

## 10. 已知问题与技术债

| 项 | 严重度 | 说明 |
|----|--------|------|
| 开录异步失败无 BLE EVT | 中（App 体验） | 预检 OK 后 aec/encoder 失败，App 需靠 STATUS 判断 |
| 写盘错误无 BLE EVT | 中 | 仅 `MSG_RECORD_ERROR` + 本地 UI |
| 录音中 `disk_read timeout` | 低 | 读 SD 与写 flush 争用；多数 reset 后恢复 |
| flush 时 `S150` 积压 | 低 | 编码仍跑，停录 drain 可排空 |
| FTP 下载历史损坏 | 中（待复测） | 2026-08 已修 RETR/vfs/会话；需 App 侧 MD5 复验 |
| FTP 开热点 cache CRC | 低 | 偶发 1 次 CMD18 reset ~0.8s，不影响稳定传输 |
| `START_BLE_STREAM` 未强制要求已开录 | 低 | 未开录时 `pushed=0` |

---

## 11. 建议验收清单（收口用）

### 11.1 已通过

- [x] BLE 连接 + `0xA103` 订阅
- [x] `0x01` 开录（scene=0）
- [x] `0x05` / `0x06` 推流，`dropped=0`
- [x] `0x02` 停录，`saved bytes>0`
- [x] 长录 ~71s / ~3m42s，无 `wr_status=0x5`
- [x] 串口 `rec ls` / `rec stat` / `rec peek`

### 11.2 待完成（协议 P0）

- [ ] `0x09` SET_TIME → `time_synced=1`
- [ ] `0x0A` GET_TIME 与手机时间一致
- [ ] `0x07` GET_STATUS / 1Hz STATUS_PUSH 字段核对
- [ ] `0x0B` START_WIFI_AP → BLE 断开 → 手机连 `recoder`
- [ ] FTP LIST 无 `.partial`，RETR `.opus` MD5 与 `rec peek` 一致
- [ ] 60s 空闲或 `0x0C` 后 BLE 广播恢复
- [ ] 录音中 `0x0B` → 自动停录 + `EVT_RECORD_STOPPED reason=3`

### 11.3 可选（P1）

- [ ] scene=1 通话录音
- [ ] 模拟存储 <10% → `EVT_STORAGE_WARN` / `0x11`
- [ ] 真机验证低电 EVT 与 ETA4322 充电状态
- [ ] USB MSC 拷文件（KEY1 双击）

---

## 12. 相关文档

| 文档 | 用途 |
|------|------|
| [APP_BLE_WIFI_PROTOCOL.md](APP_BLE_WIFI_PROTOCOL.md) | App 通信协议规范 |
| [DEVELOPER_GUIDE.md](DEVELOPER_GUIDE.md) | 开发指南与 §22 测试表 |
| [MODULES_GUIDE.md](MODULES_GUIDE.md) | 模块说明与 API |
| [README.md](README.md) | 编译、rec CLI 速查 |

---

## 13. 版本记录

| 版本 | 日期 | 说明 |
|------|------|------|
| v1.0 | 2026-06-09 | 首版：BLE 录音推流真机验收 |
| v1.1 | 2026-07-27 | WiFi/FTP 代码实现状态更新 |
| v1.2 | 2026-06-30 | 对齐 `audio_ns_recoder` 命名；SD clock/写盘/FTP vendored；长录与 rec CLI 验收 |
| v1.3 | 2026-08-17 | FTP 大文件稳传（8291ca7）、RETR 2048/fifo 4096（00ebeee）；补充 FTP 验收与已知 CRC 现象 |
| v1.4 | 2026-08-31 | 深睡：`APP_DEEPSLEEP_ENABLE=1`、空闲 60s 自动进睡；KEY2 Soft Power-Off |
