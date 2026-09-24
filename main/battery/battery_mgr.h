#pragma once

#include <common/bk_include.h>
#include <stdbool.h>
#include <stdint.h>
#include "bat_monitor.h"

#ifdef __cplusplus
extern "C" {
#endif

bk_err_t battery_mgr_init(void);
bool battery_mgr_has_valid_voltage(void);
uint16_t battery_mgr_get_voltage_mv(void);
battery_charge_state_t battery_mgr_get_charge_state(void);
void battery_mgr_on_tick_1s(void);

#ifdef __cplusplus
}
#endif
