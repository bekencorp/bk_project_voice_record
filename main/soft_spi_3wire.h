#pragma once

#include <common/bk_include.h>
#include <driver/gpio_types.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 3-wire software (bit-bang) SPI driver.
 *
 * Only three signals are used: CS, CLK, SDA (MOSI). There is no MISO,
 * so this driver is write-only. Data is shifted out MSB first.
 *
 * The 3-wire mode is the "9-bit" serial interface commonly used by small
 * LCD controllers: each transfer is a single D/C bit followed by 8 data
 * bits. Use soft_spi_3wire_write_cmd()/write_data() for that mode, or
 * soft_spi_3wire_write_byte() for a plain 8-bit transfer.
 */

/* Pin assignment (GPIO ids). Override before including if needed. */
#ifndef SOFT_SPI_3WIRE_CLK_PIN
#define SOFT_SPI_3WIRE_CLK_PIN   GPIO_2
#endif

#ifndef SOFT_SPI_3WIRE_CS_PIN
#define SOFT_SPI_3WIRE_CS_PIN    GPIO_3
#endif

#ifndef SOFT_SPI_3WIRE_SDA_PIN
#define SOFT_SPI_3WIRE_SDA_PIN   GPIO_4
#endif

/* SPI mode: clock polarity/phase. Defaults to CPOL=0, CPHA=0 (mode 0). */
#ifndef SOFT_SPI_3WIRE_CPOL
#define SOFT_SPI_3WIRE_CPOL      0
#endif

#ifndef SOFT_SPI_3WIRE_CPHA
#define SOFT_SPI_3WIRE_CPHA      0
#endif

/*
 * Half clock period, in "busy-loop" units. Larger value => slower clock.
 * Tune this to match the target device's maximum SPI frequency.
 */
#ifndef SOFT_SPI_3WIRE_DELAY
#define SOFT_SPI_3WIRE_DELAY     1
#endif

/**
 * @brief Configure the CS/CLK/SDA GPIOs and put the bus in idle state.
 *
 * @return BK_OK on success, otherwise an error code.
 */
bk_err_t soft_spi_3wire_init(void);

/**
 * @brief Assert (pull low) the chip select line.
 */
void soft_spi_3wire_cs_low(void);

/**
 * @brief De-assert (pull high) the chip select line.
 */
void soft_spi_3wire_cs_high(void);

/**
 * @brief Shift out a single byte, MSB first. CS is not touched.
 *
 * @param data byte to send
 */
void soft_spi_3wire_write_byte(uint8_t data);

/**
 * @brief Send a 9-bit word: one D/C bit followed by 8 data bits.
 *
 * @param dc   0 for command, non-zero for data (sent as the first bit)
 * @param data 8-bit payload
 */
void soft_spi_3wire_write_9bit(uint8_t dc, uint8_t data);

/**
 * @brief Send a command byte in 9-bit mode (D/C = 0), CS handled internally.
 *
 * @param cmd command byte
 */
void soft_spi_3wire_write_cmd(uint8_t cmd);

/**
 * @brief Send a data byte in 9-bit mode (D/C = 1), CS handled internally.
 *
 * @param data data byte
 */
void soft_spi_3wire_write_data(uint8_t data);

/**
 * @brief Send a buffer of data bytes in 9-bit mode (D/C = 1), CS wraps the
 *        whole transfer.
 *
 * @param buf pointer to data
 * @param len number of bytes
 */
void soft_spi_3wire_write_data_buf(const uint8_t *buf, uint32_t len);

/**
 * @brief Run the NV3022B3 LCD panel power-on initialization sequence over the
 *        3-wire software SPI bus.
 *
 * The bus is configured internally (soft_spi_3wire_init() is called first), so
 * this can be invoked directly after power-up. It only drives CS/CLK/SDA; if
 * the panel has a hardware reset (RESX) line, pulse it before calling this.
 */
void soft_spi_3wire_nv3022b3_init(void);

#ifdef __cplusplus
}
#endif
