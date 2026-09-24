#pragma once

#include <common/bk_include.h>
#include <os/os.h>
#include "rec_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MSG_KEY_SHORT = 0,
    MSG_KEY_LONG,
    MSG_KEY_DOUBLE,
    MSG_BLE_CONNECTED,
    MSG_BLE_DISCONNECTED,
    MSG_BLE_CMD,
    MSG_WIFI_AP_START,
    MSG_WIFI_AP_STOP,
    MSG_STORAGE_WARN,
    MSG_STORAGE_FULL,
    MSG_STORAGE_PURGED,
    MSG_RECORD_ERROR,
    MSG_RECORD_AEC_READY,
    MSG_TICK_1S,
    MSG_BATTERY_LOW,
    MSG_SHUTDOWN,
    MSG_START_RECORD,
    MSG_STOP_RECORD,
    MSG_SET_SCENE,
} device_msg_id_t;

typedef enum {
    DEV_KEY_ID_1 = 1,
    DEV_KEY_ID_2 = 2,
} device_key_id_t;

typedef struct {
    device_msg_id_t id;
    uint32_t param;
    uint8_t  payload[32];
} device_msg_t;

bk_err_t device_msg_init(void);
void device_msg_deinit(void);

bk_err_t device_msg_post(device_msg_id_t id, uint32_t param, const void *payload, uint8_t payload_len);
bk_err_t device_msg_post_simple(device_msg_id_t id, uint32_t param);
void device_msg_on_tick_dispatched(void);

void device_ctrl_task_start(void);

#ifdef __cplusplus
}
#endif
