#include "ui_send.h"
#include "ui_ipc.h"
#include "rec_config.h"
#include "battery_mgr.h"

static inline bool ui_send_allowed(void)
{
#if (RECORDER_UI_POLICY == RECORDER_UI_POLICY_OFF)
    return false;
#elif (RECORDER_UI_POLICY == RECORDER_UI_POLICY_FORCE)
    return true;
#else
    static int s_cached = -1;

    if (s_cached < 0) {
        s_cached = recorder_ui_should_start() ? 1 : 0;
    }
    return s_cached != 0;
#endif
}

/* 所有 UI 事件都用异步投递，避免阻塞 device_ctrl_task / BLE / WiFi 回调 */
static inline void ui_send_evt(ui_ipc_event_t evt)
{
    if (!ui_send_allowed()) {
        return;
    }
    (void)ui_ipc_send_event(evt, false);
}

static inline void ui_send_evt_p1(ui_ipc_event_t evt, uint32_t p1)
{
    if (!ui_send_allowed()) {
        return;
    }
    (void)ui_ipc_send_event_param(evt, p1, 0, 0, 0, false);
}

void ui_send_ble_connected(void)         { ui_send_evt(UI_IPC_EVT_BLE_CONNECTED); }
void ui_send_ble_disconnected(void)      { ui_send_evt(UI_IPC_EVT_BLE_DISCONNECTED); }
void ui_send_wifi_connected(void)        { ui_send_evt(UI_IPC_EVT_WIFI_CONNECTED); }
void ui_send_wifi_disconnected(void)     { ui_send_evt(UI_IPC_EVT_WIFI_DISCONNECTED); }
void ui_send_file_upload_active(void)    { ui_send_evt(UI_IPC_EVT_FILE_UPLOAD); }
void ui_send_file_upload_done(void)      { ui_send_evt(UI_IPC_EVT_FILE_UPLOAD_DONE); }
void ui_send_record_start(void)          { ui_send_evt(UI_IPC_EVT_START_RECORD); }
void ui_send_record_stop(void)           { ui_send_evt(UI_IPC_EVT_STOP_RECORD); }

void ui_send_battery_level(uint8_t pct)
{
    if (pct > 100U) {
        pct = 100U;
    }
    ui_send_evt_p1(UI_IPC_EVT_BATTERY_LEVEL, (uint32_t)pct);
}

void ui_send_battery_charging(bool charging)
{
    ui_send_evt_p1(UI_IPC_EVT_BATTERY_CHARGING, charging ? 1U : 0U);
}

/* 与 SquareLine 电量条同一映射：>=full = 100%，<=empty = 0%，中间线性 */
static uint8_t ui_battery_mv_to_pct(uint16_t mv)
{
    const uint16_t full_mv = REC_BATTERY_DEFAULT_MV;
    const uint16_t empty_mv = REC_LOW_BATTERY_MV;

    if (mv >= full_mv) {
        return 100U;
    }
    if (mv <= empty_mv) {
        return 0U;
    }
    return (uint8_t)(((uint32_t)(mv - empty_mv) * 100U) / (full_mv - empty_mv));
}

static void ui_push_battery_status(bool sync)
{
    uint8_t pct;
    bool charging;

    if (!ui_send_allowed()) {
        return;
    }

    if (battery_mgr_has_valid_voltage()) {
        pct = ui_battery_mv_to_pct(battery_mgr_get_voltage_mv());
        if (sync) {
            (void)ui_ipc_send_event_param(UI_IPC_EVT_BATTERY_LEVEL, (uint32_t)pct,
                                          0, 0, 0, true);
        } else {
            ui_send_battery_level(pct);
        }
    }

    charging = (battery_mgr_get_charge_state() == BATTERY_CHARGE_CHARGING);
    if (sync) {
        (void)ui_ipc_send_event_param(UI_IPC_EVT_BATTERY_CHARGING,
                                      charging ? 1U : 0U, 0, 0, 0, true);
    } else {
        ui_send_battery_charging(charging);
    }
}

void ui_send_battery_level_from_mv(uint16_t mv)
{
    if (!ui_send_allowed()) {
        return;
    }
    ui_send_battery_level(ui_battery_mv_to_pct(mv));
}

void ui_send_battery_status_now(void)
{
    ui_push_battery_status(false);
}

void ui_send_battery_status_sync(void)
{
    ui_push_battery_status(true);
}
