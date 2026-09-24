// 3-wire (CS/CLK/SDA) software bit-bang SPI driver.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
//
//     http://www.apache.org/licenses/LICENSE-2.0

#include <common/bk_include.h>
#include <common/bk_err.h>
#include <components/log.h>
#include <os/os.h>
#include <driver/gpio.h>
#include "gpio_driver.h"
#include "soft_spi_3wire.h"

#define TAG "soft_spi"


#define FUNCALL_CTRL_GPIO	0	
#define REG_GPIO_CFG_BASE_ADDR   0x44000400

#define GPIO_OUTPUT_LOW(id) \
do	\
{	\
	*((volatile UINT32 *)(REG_GPIO_CFG_BASE_ADDR + id * 4)) = 0x0; \
}while(0)

#define GPIO_OUTPUT_HIGH(id) \
do	\
{	\
	*((volatile UINT32 *)(REG_GPIO_CFG_BASE_ADDR + id * 4)) = 0x2; \
}while(0)


/* Busy-loop delay used to shape the clock period. Kept simple and free of
 * any timer dependency so timing stays consistent inside critical sections. */
static void spi_delay(volatile uint32_t loops)
{
	while (loops--) {
		__asm volatile("nop");
	}
}

static inline void spi_clk_set(uint32_t level)
{
#if FUNCALL_CTRL_GPIO
	if (level) {
		bk_gpio_set_output_high(SOFT_SPI_3WIRE_CLK_PIN);
	} else {
		bk_gpio_set_output_low(SOFT_SPI_3WIRE_CLK_PIN);
	}
#else
	if (level) {
		GPIO_OUTPUT_HIGH(SOFT_SPI_3WIRE_CLK_PIN);
	} else {
		GPIO_OUTPUT_LOW(SOFT_SPI_3WIRE_CLK_PIN);
	}
#endif
}

static inline void spi_sda_set(uint32_t level)
{
#if FUNCALL_CTRL_GPIO
	if (level) {
		bk_gpio_set_output_high(SOFT_SPI_3WIRE_SDA_PIN);
	} else {
		bk_gpio_set_output_low(SOFT_SPI_3WIRE_SDA_PIN);
	}
#else
	if (level) {
		GPIO_OUTPUT_HIGH(SOFT_SPI_3WIRE_SDA_PIN);
	} else {
		GPIO_OUTPUT_LOW(SOFT_SPI_3WIRE_SDA_PIN);
	}
#endif
}

/* Configure a single GPIO as push-pull output, second function disabled. */
static bk_err_t spi_gpio_out_init(gpio_id_t pin)
{
	gpio_config_t config = {0};

	gpio_dev_unmap(pin);
	config.io_mode = GPIO_OUTPUT_ENABLE;
	config.pull_mode = GPIO_PULL_DISABLE;
	config.func_mode = GPIO_SECOND_FUNC_DISABLE;

	return bk_gpio_set_config(pin, &config);
}

bk_err_t soft_spi_3wire_init(void)
{
	bk_err_t ret;

	ret = spi_gpio_out_init(SOFT_SPI_3WIRE_CS_PIN);
	if (ret != BK_OK) {
		return ret;
	}

	ret = spi_gpio_out_init(SOFT_SPI_3WIRE_CLK_PIN);
	if (ret != BK_OK) {
		return ret;
	}

	ret = spi_gpio_out_init(SOFT_SPI_3WIRE_SDA_PIN);
	if (ret != BK_OK) {
		return ret;
	}

	/* Idle state: CS de-asserted, clock at its idle level (CPOL). */
	bk_gpio_set_output_high(SOFT_SPI_3WIRE_CS_PIN);
	spi_clk_set(SOFT_SPI_3WIRE_CPOL);
	spi_sda_set(0);

	BK_LOGI(TAG, "soft spi 3wire init: cs=%d clk=%d sda=%d\r\n",
			SOFT_SPI_3WIRE_CS_PIN, SOFT_SPI_3WIRE_CLK_PIN, SOFT_SPI_3WIRE_SDA_PIN);

	return BK_OK;
}

void soft_spi_3wire_cs_low(void)
{
#if FUNCALL_CTRL_GPIO
	bk_gpio_set_output_low(SOFT_SPI_3WIRE_CS_PIN);
#else
	GPIO_OUTPUT_LOW(SOFT_SPI_3WIRE_CS_PIN);
#endif
	spi_delay(SOFT_SPI_3WIRE_DELAY);
}

void soft_spi_3wire_cs_high(void)
{
	spi_delay(SOFT_SPI_3WIRE_DELAY);
#if FUNCALL_CTRL_GPIO
	bk_gpio_set_output_high(SOFT_SPI_3WIRE_CS_PIN);
#else
	GPIO_OUTPUT_HIGH(SOFT_SPI_3WIRE_CS_PIN);
#endif
}

/* Shift out a single bit honoring the configured CPOL/CPHA.
 *
 * For CPHA=0 the data is placed on SDA while CLK is at its idle level, and it
 * is sampled by the slave on the leading (idle -> active) edge.
 * For CPHA=1 the data is placed on the leading edge and sampled on the
 * trailing (active -> idle) edge.
 */
static void spi_shift_bit(uint32_t bit)
{
#if (SOFT_SPI_3WIRE_CPHA == 0)
	spi_sda_set(bit);
	spi_delay(SOFT_SPI_3WIRE_DELAY);

	spi_clk_set(!SOFT_SPI_3WIRE_CPOL);  /* leading edge: slave samples here */
	spi_delay(SOFT_SPI_3WIRE_DELAY);

	spi_clk_set(SOFT_SPI_3WIRE_CPOL);   /* trailing edge: back to idle */
#else
	spi_clk_set(!SOFT_SPI_3WIRE_CPOL);  /* leading edge: change data */
	spi_sda_set(bit);
	spi_delay(SOFT_SPI_3WIRE_DELAY);

	spi_clk_set(SOFT_SPI_3WIRE_CPOL);   /* trailing edge: slave samples here */
	spi_delay(SOFT_SPI_3WIRE_DELAY);
#endif
}

void soft_spi_3wire_write_byte(uint8_t data)
{
	for (int i = 0; i < 8; i++) {
		spi_shift_bit((data & 0x80) ? 1 : 0);
		data <<= 1;
	}
}

void soft_spi_3wire_write_9bit(uint8_t dc, uint8_t data)
{
	spi_shift_bit(dc ? 1 : 0);
	soft_spi_3wire_write_byte(data);
}

void soft_spi_3wire_write_cmd(uint8_t cmd)
{
	soft_spi_3wire_cs_low();
	soft_spi_3wire_write_9bit(0, cmd);
	soft_spi_3wire_cs_high();
}

void soft_spi_3wire_write_data(uint8_t data)
{
	soft_spi_3wire_cs_low();
	soft_spi_3wire_write_9bit(1, data);
	soft_spi_3wire_cs_high();
}

void soft_spi_3wire_write_data_buf(const uint8_t *buf, uint32_t len)
{
	if (buf == NULL || len == 0) {
		return;
	}

	soft_spi_3wire_cs_low();
	for (uint32_t i = 0; i < len; i++) {
		soft_spi_3wire_write_9bit(1, buf[i]);
	}
	soft_spi_3wire_cs_high();
}

/* NV3022B3 power-on init sequence.
 *
 * Convention (same as the SDK QSPI table in lcd_spi_nv3022b3.c):
 *   data_len == SPI_LCD_DELAY_TAG (0xff) => delay(data[0]) ms, cmd dropped;
 *   data_len == 0                        => command only, no data;
 *   otherwise                            => cmd followed by data_len data bytes.
 */
#define SPI_LCD_DELAY_TAG   0xff

typedef struct {
	uint8_t cmd;
	uint8_t data[64];
	uint8_t data_len;
} soft_spi_lcd_init_cmd_t;

static const soft_spi_lcd_init_cmd_t nv3022b3_init_cmds[] =
{
	{0xff, {0xa5}, 1},
	{0xe9, {0x47}, 1},

	{0x3a, {0x65}, 1},
	{0x51, {0x14}, 1},
	{0x53, {0x11}, 1},
	{0x62, {0x10}, 1},
	{0x86, {0x01}, 1},

	{0x87, {0x1e}, 1},
	{0x88, {0x10}, 1},
	{0x89, {0x26}, 1},
	{0x61, {0x10}, 1},
	{0x93, {0x12}, 1},

	{0x94, {0x10}, 1},
	{0x95, {0x10}, 1},
	{0x96, {0x0e}, 1},
	{0xb2, {0x0F}, 1},
	{0xb4, {0x60}, 1},

	{0x91, {0x10}, 1},
	{0xC1, {0xF1}, 1},
	{0xC5, {0xF8}, 1},
	{0xb5, {0x00}, 1},
	{0xc3, {0x11}, 1},
	{0x83, {0x13}, 1},

	{0x2a, {0x00, 0x84, 0x00, 0x84}, 4},
	{0x2b, {0x00, 0x00, 0x00, 0x1f}, 4},
	{0x2c, {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x0a,0x00,0x06,0x00,0x0f,0x00,0x05,0x00,0x09,0x00,0x09,0x00,0x04,0x00,0x14,0x00,0x16,0x00,0x14,0x00,0x1e,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x15,0x00,0x0E,0x00,0x18,0x00,0x01,0x00,0x06,0x00,0x0D,0x00,0x08,0x00,0x1a,0x00,0x10,0x00,0x11,0x00,0x1a}, 64},

	{0xff, {0x00}, 1},
	{0x21, {0x00}, 0},
	{0x11, {0x00}, 0},
	{0x00, {200}, SPI_LCD_DELAY_TAG},  /* sleep out, wait 200ms */

	{0x3a, {0x55}, 1},
	{0x36, {0x00}, 1},
	{0x29, {0x00}, 0},
	{0x00, {10}, SPI_LCD_DELAY_TAG},   /* display on, wait 10ms */
};

void soft_spi_3wire_nv3022b3_init(void)
{
	uint32_t count = sizeof(nv3022b3_init_cmds) / sizeof(nv3022b3_init_cmds[0]);

	soft_spi_3wire_init();

	for (uint32_t i = 0; i < count; i++) {
		const soft_spi_lcd_init_cmd_t *cmd = &nv3022b3_init_cmds[i];

		if (cmd->data_len == SPI_LCD_DELAY_TAG) {
			rtos_delay_milliseconds(cmd->data[0]);
			continue;
		}

		soft_spi_3wire_cs_low();
		soft_spi_3wire_write_9bit(0, cmd->cmd);            /* command: D/C = 0 */
		for (uint8_t j = 0; j < cmd->data_len; j++) {
			soft_spi_3wire_write_9bit(1, cmd->data[j]);   /* data: D/C = 1 */
		}
		soft_spi_3wire_cs_high();
	}

	BK_LOGI(TAG, "nv3022b3 init sequence done (%u entries)\r\n", count);
}
