#pragma once

#include <common/bk_include.h>
#include <os/os.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BLE_TX_RB_SIZE              (32 * 1024)

bk_err_t ble_audio_svc_start(void);
void ble_audio_svc_stop(void);

bool ble_audio_svc_is_connected(void);
bool ble_audio_svc_is_streaming(void);
bool ble_audio_svc_is_adv_enabled(void);

void ble_audio_svc_push_frame(const uint8_t *frame, uint32_t len);
/* 立即推送一帧 STATUS_PUSH（与 1Hz 周期推送格式相同） */
void ble_audio_svc_push_status_now(void);
void ble_audio_svc_on_tick_1s(void);

/* 与 BLE 命令 START/STOP_BLE_STREAM 等效，供 CLI 调试 */
bk_err_t ble_audio_svc_start_stream(void);
bk_err_t ble_audio_svc_stop_stream(void);
void ble_audio_svc_get_stream_stats(uint32_t *pushed, uint32_t *notified, uint32_t *dropped);

void ble_audio_svc_send_evt(uint8_t evt, const uint8_t *data, uint16_t len);
void ble_audio_svc_notify_storage_warn(uint8_t free_pct);
void ble_audio_svc_notify_storage_purged(uint16_t count);
void ble_audio_svc_notify_record_stopped(uint8_t reason);

void ble_audio_svc_suspend_for_wifi(void);
void ble_audio_svc_resume_after_wifi(void);

#ifdef __cplusplus
}
#endif
