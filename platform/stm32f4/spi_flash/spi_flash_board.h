// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What a board gives the STM32F4 data flash (spi_flash.h): the chip's wiring, the parts it accepts and the core's areas
#ifndef STM32_SPI_FLASH_BOARD_H
#define STM32_SPI_FLASH_BOARD_H

#include "platform.h"
#include "spi_flash.h"

typedef struct {
	SPI_TypeDef *spi;
	GPIO_TypeDef *bus_port;		// SCK, MISO and MOSI: one port
	uint16_t bus_pins;
	uint8_t af;
	GPIO_TypeDef *cs_port;
	uint16_t cs_pin;
	bool cpol, cpha;		// SPI mode
	uint8_t br;			// clock PCLK / 2^(br + 1) (stm32_spi_master_init)
	uint16_t device, device_mask;	// the JEDEC memory type and capacity accepted: (id & mask) == device
	// The core's areas, given only on a part that holds them all (hal_flash_map_end). small_map: optional, the areas
	// on a part too small for map (a radio sold with two chip sizes); a part that holds neither stores nothing
	const hal_flash_map_t *map;
	const hal_flash_map_t *small_map;
	// Optional: the board's lock for a bus the chip shares with another device (a display), held around every
	// transaction in place of the driver's own mutex. Both or neither
	void (*bus_take)(void);
	void (*bus_give)(void);
	// Optional: the first byte the firmware may program or erase (0: the whole chip). A radio whose stock firmware keeps
	// data the core must never touch puts its areas above this, and a program or erase starting below it is refused
	// whatever asks for it (reads are not limited)
	uint32_t write_floor;
} stm32_spi_flash_cfg_t;

// Probe the chip (from board_init; cfg stays valid). False: no accepted chip, size 0
bool stm32_spi_flash_init(const stm32_spi_flash_cfg_t *cfg);

#endif
