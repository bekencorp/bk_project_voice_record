#include "board_led.h"

#include <driver/gpio.h>
#include "gpio_driver.h"

static void board_led_set_rgb(bool red_on, bool green_on, bool blue_on)
{
	if (red_on) {
		bk_gpio_set_output_low(BOARD_LED_RED_GPIO);
	} else {
		bk_gpio_set_output_high(BOARD_LED_RED_GPIO);
	}
	if (green_on) {
		bk_gpio_set_output_low(BOARD_LED_GREEN_GPIO);
	} else {
		bk_gpio_set_output_high(BOARD_LED_GREEN_GPIO);
	}
	if (blue_on) {
		bk_gpio_set_output_low(BOARD_LED_BLUE_GPIO);
	} else {
		bk_gpio_set_output_high(BOARD_LED_BLUE_GPIO);
	}
}

void board_led_init(void)
{
	gpio_config_t config = {0};

	gpio_dev_unmap(BOARD_LED_BLUE_GPIO);
	config.func_mode = GPIO_SECOND_FUNC_DISABLE;
	config.io_mode = GPIO_OUTPUT_ENABLE;
	config.pull_mode = GPIO_PULL_DISABLE;
	bk_gpio_set_config(BOARD_LED_BLUE_GPIO, &config);
	bk_gpio_set_output_high(BOARD_LED_BLUE_GPIO);

	gpio_dev_unmap(BOARD_LED_GREEN_GPIO);
	bk_gpio_set_config(BOARD_LED_GREEN_GPIO, &config);
	bk_gpio_set_output_high(BOARD_LED_GREEN_GPIO);

	gpio_dev_unmap(BOARD_LED_RED_GPIO);
	bk_gpio_set_config(BOARD_LED_RED_GPIO, &config);
	bk_gpio_set_output_high(BOARD_LED_RED_GPIO);

	board_led_set_recording(false);
}

void board_led_set_recording(bool recording)
{
	if (recording) {
		board_led_set_rgb(true, false, false);
	} else {
		board_led_set_rgb(false, true, false);
	}
}
