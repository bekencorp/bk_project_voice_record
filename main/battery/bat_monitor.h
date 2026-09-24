#pragma once

#include <stdint.h>
#include "rec_config.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IOT_BATTERY_SUCCESS                   (0)
#define IOT_BATTERY_INVALID_VALUE             (1)
#define IOT_BATTERY_READ_FAILED               (3)

typedef enum {
    BATTERY_CHARGE_DISCHARGING = 0,
    BATTERY_CHARGE_CHARGING,
    BATTERY_CHARGE_FULL,
    BATTERY_CHARGE_UNKNOWN,
} battery_charge_state_t;

void battery_monitor_init(void);
int32_t battery_get_voltage(uint16_t *pVoltage);
battery_charge_state_t battery_monitor_get_charge_state(void);

#ifdef __cplusplus
}
#endif
