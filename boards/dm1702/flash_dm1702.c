// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DM-1702 data flash: W25Q128JV on PB3 (SCK), PB4 (MISO), PB5 (MOSI), chip select PD7, mode 0 (hardware-dm1702.md 3,
// 15.2; JEDEC ID EF 40 18 read on the radio). The stock firmware bit-bangs these pins; they are SPI1's own (AF5), so
// the shared driver runs them on SPI1 (platform/stm32f4/spi_flash), at APB2 84 MHz / 16 = 5.25 MHz.
//
// The map (hardware-dm1702.md 11.1): every stock area is left alone. On V02 the codeplug, the unexplained 0x0C9000 -
// 0x0FAFFF data, the font, the logo and the prompts end at 0x185FFF, and the recordings store runs from 0x186000 to the
// end of the chip; on L02 the CSV contacts run from 0x246000 to the end. The recordings store allocates from its own
// bitmaps (11.7), and on the owner's radio everything from 0x18B000 up is erased (measured on its full backup). Our
// areas take 0xD00000 - 0xF5FFFF at the top: a stock firmware that later fills the recordings that far overwrites
// them, never the reverse, and the core's foreign region guard (settings-store.md 5) refuses to write over bytes that
// aren't ours. The write floor makes the driver refuse any program or erase below 0xD00000 whatever asks for it.
#include "dm1702.h"
#include "pins.h"
#include "spi_flash/spi_flash_board.h"

#define AREA_BASE	0xD00000u

static const hal_flash_map_t map = {
	.openfw_eeprom = AREA_BASE,			// 64 KB
	.settings_addr = AREA_BASE + 0x011000u,
	.settings_size = 0x008000u,			// 8 sectors
	.journal_addr = AREA_BASE + 0x019000u,		// 2 sectors
	.openfw_flash = AREA_BASE + 0x020000u,		// the 1 MB image
	.openfw_end = AREA_BASE + 0x120000u,
	.calibration_addr = 0,				// the stock calibration stays in the stock codeplug (8.1)
	.calibration_size = 0,
	.native_addr = AREA_BASE + 0x120000u,
	.native_size = 0x100000u,
	.staging_addr = AREA_BASE + 0x220000u,		// docs/spec/tftp.md 4
	.staging_size = 0x040000u,
	.voice_addr = AREA_BASE + 0x260000u,		// docs/spec/voice-prompts.md: to the end of the 16 MB chip
	.voice_size = 0x0A0000u,
	// docs/spec/satellite.md: three sectors in the gap between the journal and the open-firmware flash image
	.satellite_addr = CONFIG_SATELLITE_TLE ? 0xD1C000u : 0u,	// AREA_BASE + 0x01C000
	.satellite_size = CONFIG_SATELLITE_TLE ? 0x003000u : 0u,
	// qdmr's open-firmware driver addresses the image from 0, where the stock codeplug is: its addresses below the
	// image's span are taken at AREA_BASE (open-firmware-cps.md 7.1); ours, with AREA_BASE added, stay as they are
	.openfw_wire_image = true,
};

static const stm32_spi_flash_cfg_t cfg = {
	.spi = SPI1,
	.bus_port = PIN_PORT(PIN_FLASH_SCK),	// SCK, MISO and MOSI are on one port (pins.h)
	.bus_pins = PIN_MASK(PIN_FLASH_SCK) | PIN_MASK(PIN_FLASH_MISO) | PIN_MASK(PIN_FLASH_MOSI),
	.af = GPIO_AF5_SPI1,
	.cs_port = PIN_PORT(PIN_FLASH_CS),
	.cs_pin = PIN_MASK(PIN_FLASH_CS),
	.cpol = false, .cpha = false,		// mode 0
	.br = 3,				// APB2 / 16
	.device = 0x4018u, .device_mask = 0xFFFFu,	// W25Q128: memory type 0x40, capacity 0x18
	.map = &map,
	.write_floor = AREA_BASE,
};

bool dm1702_flash_init(void)
{
	return stm32_spi_flash_init(&cfg);
}
