#include "battery_mgr.h"
#include "bat_monitor.h"
#include "device_msg.h"
#include "rec_config.h"

#define TAG "battery"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)

/* Reject obvious garbage reads before updating cached voltage / low-battery logic. */

static uint16_t s_battery_mv = REC_BATTERY_DEFAULT_MV;
static uint8_t s_low_reported = 0;
static uint8_t s_have_valid_read = 0;
static battery_charge_state_t s_charge_state = BATTERY_CHARGE_UNKNOWN;

static bool battery_mgr_mv_is_plausible(uint16_t mv)
{
    return (mv >= REC_BATTERY_MV_SANITY_MIN) &&
           (mv <= (uint16_t)REC_BATTERY_MV_CLAMP_MAX);
}

static bk_err_t battery_mgr_read_monitor_mv(uint16_t *out_mv)
{
    uint16_t mv = 0;
    int32_t ret;

    if (out_mv == NULL) {
        return BK_ERR_PARAM;
    }

    ret = battery_get_voltage(&mv);
    if ((ret != IOT_BATTERY_SUCCESS) || !battery_mgr_mv_is_plausible(mv)) {
        return BK_FAIL;
    }

    *out_mv = mv;
    return BK_OK;
}

#if REC_BATTERY_SDMADC_ENABLE
#include <driver/sdmadc.h>

static bk_err_t battery_mgr_read_adc_mv(uint16_t *out_mv)
{
    int16_t raw = 0;
    float volt_v;
    bk_err_t ret;

    if (out_mv == NULL) {
        return BK_ERR_PARAM;
    }

    ret = bk_sdmadc_single_read(&raw, REC_BATTERY_SDMADC_CHAN);
    if (ret != BK_OK) {
        return ret;
    }

    volt_v = bk_sdmadc_calculate_voltage(raw);
    if (volt_v < 0.0f) {
        return BK_FAIL;
    }

    *out_mv = (uint16_t)(volt_v * 1000.0f * REC_BATTERY_SDMADC_SCALE);
    return BK_OK;
}
#endif

bk_err_t battery_mgr_init(void)
{
    s_battery_mv = REC_BATTERY_DEFAULT_MV;
    s_low_reported = 0;
    s_have_valid_read = 0;

    battery_monitor_init();
    s_charge_state = battery_monitor_get_charge_state();
    if (battery_mgr_read_monitor_mv(&s_battery_mv) == BK_OK) {
        s_have_valid_read = 1;
    } else {
        LOGW("battery monitor read fail, use default mv\n");
    }

#if REC_BATTERY_SDMADC_ENABLE
    if (bk_sdmadc_driver_init() != BK_OK) {
        LOGW("sdmadc driver init fail, use default mv\n");
        return BK_OK;
    }
    if (bk_sdmadc_init() != BK_OK) {
        LOGW("sdmadc init fail, use default mv\n");
    }
#endif

    LOGI("battery mgr ready mv=%u saradc=1 sdmadc=%d valid=%u\n",
         (unsigned)s_battery_mv, REC_BATTERY_SDMADC_ENABLE, (unsigned)s_have_valid_read);
    return BK_OK;
}

bool battery_mgr_has_valid_voltage(void)
{
    return (s_have_valid_read != 0);
}

uint16_t battery_mgr_get_voltage_mv(void)
{
    return s_battery_mv;
}

battery_charge_state_t battery_mgr_get_charge_state(void)
{
    return s_charge_state;
}

void battery_mgr_on_tick_1s(void)
{
    uint16_t mv;
    battery_charge_state_t charge_state;

    charge_state = battery_monitor_get_charge_state();
    if (charge_state != s_charge_state) {
        s_charge_state = charge_state;
        LOGI("charge state changed=%d (5V_DET=%s, FULL_DET=%s)\n",
             (int)s_charge_state,
             charge_state == BATTERY_CHARGE_DISCHARGING ? "low" : "high",
             charge_state == BATTERY_CHARGE_FULL ? "low" : "high");
    }

    if (battery_mgr_read_monitor_mv(&mv) == BK_OK) {
        s_battery_mv = mv;
        s_have_valid_read = 1;
    }

#if REC_BATTERY_SDMADC_ENABLE
    if (battery_mgr_read_adc_mv(&mv) == BK_OK && battery_mgr_mv_is_plausible(mv)) {
        s_battery_mv = mv;
        s_have_valid_read = 1;
    }
#endif

    if (!s_have_valid_read) {
        return;
    }

    if (s_battery_mv > REC_LOW_BATTERY_MV) {
        s_low_reported = 0;
        return;
    }

    if (!s_low_reported) {
        s_low_reported = 1;
        LOGW("low battery %u mV\n", (unsigned)s_battery_mv);
        device_msg_post_simple(MSG_BATTERY_LOW, s_battery_mv);
    }
}
