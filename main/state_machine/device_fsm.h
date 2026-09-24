#pragma once

#include <common/bk_include.h>
#include <stdbool.h>
#include "device_msg.h"
#include "rec_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DEV_STATE_IDLE = 0,
    DEV_STATE_RECORDING = 1,
    DEV_STATE_PAUSED = 2,
    DEV_STATE_WIFI_HANDOFF = 3,
    DEV_STATE_WIFI_TRANSFER = 4,
} device_state_t;

typedef struct {
    uint8_t       recording;
    rec_scene_t   scene;
    uint8_t       ble_streaming;
    uint8_t       time_synced;
    uint8_t       free_pct;
    uint16_t      battery_mv;
    uint32_t      record_sec;
    uint32_t      rtc_unix;
    device_state_t dev_state;
} device_status_t;

bk_err_t device_fsm_init(void);
void device_fsm_dispatch(const device_msg_t *msg);

device_state_t device_fsm_get_state(void);
rec_scene_t device_fsm_get_scene(void);
void device_fsm_set_scene(rec_scene_t scene);
void device_fsm_get_status(device_status_t *status);

bool device_fsm_is_recording(void);
bool device_fsm_is_recording_active(void);
bool device_fsm_can_start_record(void);
bk_err_t device_fsm_request_start(void);
bk_err_t device_fsm_request_stop(void);
bool device_fsm_is_stop_pending(void);
/* AEC 硬件就绪后立即调用（aec_task 上下文），不可走 device_msg 队列 */
void device_fsm_on_aec_hw_ready(void);
bool device_fsm_is_aud_boot_active(void);
void device_fsm_key_toggle_record(void);
bool device_fsm_is_low_battery(void);
uint8_t device_fsm_precheck_start_record(uint8_t scene);

bk_err_t device_fsm_prepare_wifi_handoff(void);
void device_fsm_enter_wifi_transfer(void);
void device_fsm_exit_wifi_transfer(void);

/* Soft Power-Off：立刻置标志/停录，再投递 MSG_SHUTDOWN；幂等 */
bk_err_t device_fsm_post_soft_power_off(void);
void app_soft_power_off_request(void);
/* 由 MSG_SHUTDOWN 编排末尾调用：注册 Power Key 唤醒并进深睡 */
void app_enter_soft_power_off_sleep(void);
bool device_fsm_is_powering_off(void);

bool app_usb_msc_is_active(void);
bk_err_t app_usb_msc_enter(void);
bk_err_t app_usb_msc_exit(void);
uint32_t app_usb_msc_sdio_clock_hz(void);
bool app_usb_msc_sdio_slow_mode(void);

#ifdef __cplusplus
}
#endif
