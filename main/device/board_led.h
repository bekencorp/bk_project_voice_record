#pragma once

#include <common/bk_err.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BOARD_LED_RED_GPIO      43
#define BOARD_LED_GREEN_GPIO    42
#define BOARD_LED_BLUE_GPIO     41

void board_led_init(void);
void board_led_set_recording(bool recording);

#ifdef __cplusplus
}
#endif
