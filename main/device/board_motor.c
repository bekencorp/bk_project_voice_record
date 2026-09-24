#include "board_motor.h"

#include <driver/gpio.h>
#include "gpio_driver.h"
#include <os/os.h>

void board_motor_init(void)
{
	gpio_config_t config = {0};

	gpio_dev_unmap(BOARD_MOTOR_GPIO);
	config.func_mode = GPIO_SECOND_FUNC_DISABLE;
	config.io_mode = GPIO_OUTPUT_ENABLE;
	config.pull_mode = GPIO_PULL_DISABLE;
	bk_gpio_set_config(BOARD_MOTOR_GPIO, &config);
	bk_gpio_set_output_low(BOARD_MOTOR_GPIO);
}

void board_motor_start(void)
{
	bk_gpio_set_output_high(BOARD_MOTOR_GPIO);
}

void board_motor_stop(void)
{
	bk_gpio_set_output_low(BOARD_MOTOR_GPIO);
}

void board_motor_vibrate_ms(int ms)
{
	board_motor_start();
	rtos_delay_milliseconds(ms);
	board_motor_stop();
}
