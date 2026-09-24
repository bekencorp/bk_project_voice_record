#pragma once

#include <common/bk_err.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BOARD_MOTOR_GPIO      36

void board_motor_init(void);
void board_motor_start(void);
void board_motor_stop(void);
void board_motor_vibrate_ms(int ms);

#ifdef __cplusplus
}
#endif
