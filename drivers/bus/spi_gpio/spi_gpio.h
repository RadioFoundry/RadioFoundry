// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Two bit-banged SPI masters on GPIO pins, MSB first, for chips on pins no SPI peripheral has. The chip select stays with
// the caller, so a transaction is as long as the caller keeps it selected.
//   spi_gpio_t       any of the four modes, the pins as functions: a call per edge, for slow or occasional traffic
//   SPI_GPIO_XFER    mode 0, the pin writes inlined into the loop, for bulk data (a flash chip)
#ifndef SPI_GPIO_H
#define SPI_GPIO_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// CPHA 0: the data line is set before the leading clock edge and the input is sampled on it; CPHA 1: set on the leading
// edge, sampled on the trailing one
typedef struct {
	void (*sck)(bool high);
	void (*mosi)(bool high);
	bool (*miso)(void);		// NULL: write only (reads return 0)
	void (*delay)(void);		// half a clock period; NULL: as fast as the pins go
	bool cpol;			// the clock's idle level
	bool cpha;
} spi_gpio_t;

// Put the clock at its idle level (before the first chip select)
void spi_gpio_idle(const spi_gpio_t *b);
uint8_t spi_gpio_byte(const spi_gpio_t *b, uint8_t out);
// len bytes; tx NULL sends 0xFF, rx NULL discards
void spi_gpio_xfer(const spi_gpio_t *b, const uint8_t *tx, uint8_t *rx, uint32_t len);

// SPI mode 0 master on three GPIO pins (bit-banged), MSB first, for chips on pins no SPI peripheral has (a board's
// SPI NAND, for one). Data changes while the clock is low and is sampled on the rising edge. Header only: the board's
// pin writes are inlined into the loop, so a byte costs a few dozen cycles, not a call per edge. The board gives the
// three pin operations as macros (or inline functions) and a name:
//
//   #define NAND_CLK(v)	mcu_pin_write(PIN_NAND_CLK, v)
//   #define NAND_MOSI(v)	mcu_pin_write(PIN_NAND_MOSI, v)
//   #define NAND_MISO()	mcu_pin_read(PIN_NAND_MISO)
//   SPI_GPIO_XFER(nand_xfer, NAND_CLK, NAND_MOSI, NAND_MISO)
//
// which defines static bool nand_xfer(const uint8_t *tx, uint8_t *rx, uint32_t len), an spi_bus_t's xfer (tx NULL
// sends 0xFF, rx NULL discards). Chip select and locking stay with the board. The pins' own speed sets the clock:
// keep each half period above the chip's minimum (one store is several ns at 100 MHz and up)
//
// The loop is the CPU's whole load while a page is read: hot, so it runs from the zero-wait flash where the platform
// has one (platform/cortexm/text_hot.ld)
#define SPI_GPIO_HOT	__attribute__((hot))

#define SPI_GPIO_XFER(name, clk, mosi, miso)						\
	SPI_GPIO_HOT static uint8_t name##_byte(uint8_t out)						\
	{										\
		uint8_t in = 0;								\
		for (uint8_t m = 0x80u; m != 0; m >>= 1) {				\
			mosi((out & m) != 0);						\
			clk(true);							\
			if (miso()) {							\
				in |= m;						\
			}								\
			clk(false);							\
		}									\
		return in;								\
	}										\
	/* Reading (tx NULL): MOSI is set high once and left, which saves a pin write per bit */				\
	SPI_GPIO_HOT static uint8_t name##_rx(void)						\
	{										\
		uint8_t in = 0;								\
		for (uint8_t m = 0x80u; m != 0; m >>= 1) {				\
			clk(true);							\
			if (miso()) {							\
				in |= m;						\
			}								\
			clk(false);							\
		}									\
		return in;								\
	}										\
	SPI_GPIO_HOT static bool name(const uint8_t *tx, uint8_t *rx, uint32_t len)			\
	{										\
		if (tx == NULL) {							\
			mosi(true);							\
			for (uint32_t i = 0; i < len; i++) {				\
				uint8_t v = name##_rx();					\
				if (rx != NULL) {						\
					rx[i] = v;						\
				}							\
			}								\
			return true;							\
		}									\
		for (uint32_t i = 0; i < len; i++) {					\
			uint8_t v = name##_byte(tx[i]);					\
			if (rx != NULL) {						\
				rx[i] = v;						\
			}								\
		}									\
		return true;								\
	}

#endif
