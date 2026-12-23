// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host stand-in for platform.h, for the dataFlash tests only: what the two data flash files (platform/stm32f4/spi_flash,
// platform/hrc7000/flash_spi0.c) use of it. The second sits beside its own platform.h, so the Makefile includes this one
// first and the guard below leaves that one empty
#ifndef PLATFORM_HRC7000_H
#define PLATFORM_HRC7000_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "hal_flash.h"

// STM32F4
typedef struct { int unused; } SPI_TypeDef;
typedef struct { int unused; } GPIO_TypeDef;
#define GPIO_NOPULL	0u
void stm32_pin_out(GPIO_TypeDef *port, uint16_t pins, bool level, bool open_drain);
void stm32_pin_af(GPIO_TypeDef *port, uint16_t pins, uint8_t af, bool open_drain, uint32_t pull);
void stm32_pin_write(GPIO_TypeDef *port, uint16_t pins, bool level);
void stm32_spi_master_init(SPI_TypeDef *spi, bool cpol, bool cpha, uint8_t br);
bool stm32_spi_xfer(SPI_TypeDef *spi, const uint8_t *tx, uint8_t *rx, uint32_t len);

// HR_C7000
#define SPI0_BASE	0u
typedef struct {
	uint8_t cs_pin;
	uint32_t write_floor;
	const hal_flash_map_t *map;
} hrc_flash_cfg_t;
extern hal_flash_t hrc_flash_spi0;
void hrc_flash_spi0_configure(const hrc_flash_cfg_t *cfg);
uint32_t hrc_flash_spi0_jedec(void);
const char *hrc_flash_spi0_holder(uint32_t *held_ms);
void hrc_pin_out(uint8_t pin, bool level);
void hrc_pin_write(uint8_t pin, bool level);
void hrc_ssi_init(uint32_t base, uint16_t baudr);
void hrc_ssi_select(uint32_t base, bool active);
bool hrc_ssi_xfer(uint32_t base, const uint8_t *tx, uint8_t *rx, uint32_t len);
void hrc_chip_set_uid(const uint8_t *id, uint32_t len);

#endif
