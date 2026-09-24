#pragma once

/*
 * ui_send: 应用层 → CPU1 LVGL UI 的事件发送封装。
 *
 * 底层走 ui_ipc(media_ipc)；此层的意义是给应用代码提供一组语义清楚、
 * 无参或强类型参数的函数，避免每个调用点都写 ui_ipc_send_event_param。
 *
 * 所有函数都是异步（sync=false），不阻塞调用者。若 IPC 尚未 ready 或
 * 对端未注册 handler，只会打条 warn，不影响业务流。
 *
 * 线程/上下文：可从 device_ctrl_task、BLE 服务任务、WiFi 事件回调、
 * 按键回调等任意上下文调用；内部由 ui_ipc 通过 os_malloc 拷一份消息
 * 后再交给 media_ipc，不会用到调用者栈上的地址。
 */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 顶部状态图标：WiFi / BLE 只改各自图标，不碰上传图标 */
void ui_send_ble_connected(void);
void ui_send_ble_disconnected(void);
void ui_send_wifi_connected(void);
void ui_send_wifi_disconnected(void);

/* 上传图标：RETR/STOR 亮；usr_wifi_event_cb AP 断开后灭 */
void ui_send_file_upload_active(void);
void ui_send_file_upload_done(void);

/* 电量：pct 0..100（越界会被 CPU1 侧 clip） */
void ui_send_battery_level(uint8_t pct);
/* 便利函数：传入 mv，内部按 REC_BATTERY_DEFAULT_MV / REC_LOW_BATTERY_MV 换算 */
void ui_send_battery_level_from_mv(uint16_t mv);
/* 充电中显示电池内闪电图标；充满或放电时隐藏 */
void ui_send_battery_charging(bool charging);
/* 推送当前电量百分比与充电图标（开机 READY 与周期刷新共用，异步） */
void ui_send_battery_status_now(void);
/* READY 握手专用：同步推到 CPU1，确保背光亮起前电量条已更新 */
void ui_send_battery_status_sync(void);

/* 录音开始/结束：CPU1 侧切换到录音界面并驱动计时 */
void ui_send_record_start(void);
void ui_send_record_stop(void);

#ifdef __cplusplus
}
#endif
