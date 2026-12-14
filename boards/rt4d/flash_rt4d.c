// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D data flash: the 16 MB SPI NOR on SPI2 pins, bit-banged (SCK PB13, MISO PB14, MOSI PB15, CS PB12). The
// command sequences are drivers/flash/spi_nor's; this file is the bus and the core's hal_flash_t.
#include <stdint.h>
#include "board.h"
#include "pins.h"
#include "platform.h"
#include "flash/spi_nor/spi_nor.h"
#include "hal_watchdog.h"

extern const hal_flash_map_t rt4d_flash_map;

#define SCK	AT32_PIN(13)
#define MISO	AT32_PIN(14)
#define MOSI	AT32_PIN(15)
#define CS	AT32_PIN(12)

hal_flash_t rt4d_flash;	// defined with its callbacks below; init fills .size

static void cs(bool active)
{
	at32_pin_write(GPIOB, CS, !active);
}

// Mode 0: data out while the clock is low, sampled on the rising edge. A few cycles of settle keep the bit-banged
// clock well inside what the part allows
static bool xfer(const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	for (uint32_t i = 0; i < len; i++) {
		// Start-up scans the codeplug through this bit-banged bus before the idle task runs; feed the
		// watchdog here or a long read resets the chip and the radio never boots.
		if ((i & 0xFFFu) == 0u) {
#if CONFIG_WATCHDOG
			hal_watchdog_feed();
#endif
		}
		uint8_t out = tx ? tx[i] : 0xFFu;
		uint8_t in = 0;
		for (uint8_t b = 0; b < 8; b++) {
			at32_pin_write(GPIOB, SCK, false);
			at32_pin_write(GPIOB, MOSI, (out & 0x80u) != 0);
			out <<= 1;
			for (volatile uint32_t d = 0; d < 6; d++) {
			}
			at32_pin_write(GPIOB, SCK, true);
			in = (uint8_t)((in << 1) | (at32_pin_read(GPIOB, MISO) ? 1u : 0u));
			for (volatile uint32_t d = 0; d < 6; d++) {
			}
		}
		if (rx) {
			rx[i] = in;
		}
	}
	return true;
}

static const spi_bus_t bus = { .select = cs, .xfer = xfer };

// spi_nor dereferences nor.bus on every command, so it has to point at the bus above before probe runs
static spi_nor_t nor = { .bus = &bus };

static bool flash_init(void)
{
	at32_pin_out(GPIOB, SCK | MOSI | CS, false, false);
	at32_pin_write(GPIOB, CS, true);
	at32_pin_in(GPIOB, MISO, AT32_PULL_UP);
	if (!spi_nor_probe(&nor)) {
		return false;
	}
	rt4d_flash.size = nor.size;
	return true;
}

static bool flash_read(uint32_t addr, void *buf, uint32_t len)
{
	return spi_nor_read(&nor, addr, buf, len);
}

static bool flash_write(uint32_t addr, const void *buf, uint32_t len)
{
	return spi_nor_program(&nor, addr, buf, len);
}

static bool flash_erase(uint32_t addr)
{
	return spi_nor_erase_sector(&nor, addr);
}

static uint32_t flash_jedec(void)
{
	return ((uint32_t)nor.manufacturer << 16) | nor.device;
}

hal_flash_t rt4d_flash = {
	.init = flash_init,
	.size = 0,			// filled by init from the JEDEC capacity code
	.erase_size = SPI_NOR_SECTOR_SIZE,
	.read = flash_read,
	.write = flash_write,
	.erase = flash_erase,
	.map = &rt4d_flash_map,
	.jedec = flash_jedec,
};
