// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Which data flash parts a board accepts (stm32_spi_flash_cfg_t), without the platform headers, so host tests check a
// board's own values
#ifndef STM32_SPI_FLASH_PART_H
#define STM32_SPI_FLASH_PART_H

#include <stdbool.h>
#include <stdint.h>

// id: the JEDEC memory type and capacity. alt 0: no second part
static inline bool spi_flash_part_ok(uint16_t id, uint16_t device, uint16_t mask, uint16_t alt)
{
	id &= mask;
	return id == device || (alt != 0u && id == alt);
}

#endif
