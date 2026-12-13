// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// An 8080 LCD on FSMC bank 1 as the st7735 driver's bus (drivers/display/st7735): 8 bits wide on D0-D7
// (STM32_FSMC_D0_D3, STM32_FSMC_D4_D7), NOE PD4, NWE PD5, RS (D/C) on one FSMC address line, chip select either NE1
// (PD7, under the FSMC: asserted for each cycle) or a GPIO the bus drives around each burst. One panel a radio.
//
// The data lines may be a keypad's too (fsmc_keypad): every burst holds the board's LCD bus lock and puts D0-D7 back
// on the FSMC first, so a key scan may leave them as GPIO when it unlocks. The FSMC drives them only during a bus
// cycle; between bursts they keep the pull the board asks for. A board adds platform/stm32f4/fsmc_lcd and
// drivers/display/st7735 to BOARD_DIRS.
#ifndef STM32_FSMC_LCD_H
#define STM32_FSMC_LCD_H

#include <stdint.h>
#include <stdbool.h>
#include "platform.h"
#include "display/st7735/st7735.h"

typedef struct {
	uint8_t rs_line;		// the FSMC address line on RS: A<rs_line> (RS high = data)
	GPIO_TypeDef *rs_port;		// its pin, handed to the FSMC
	uint16_t rs_pin;
	GPIO_TypeDef *cs_port;		// a GPIO chip select, low = selected; NULL: NE1 on PD7
	uint16_t cs_pin;
	GPIO_TypeDef *rst_port;		// the reset pin, low = in reset; NULL: none (the bus's reset does nothing)
	uint16_t rst_pin;
	// Write cycle in HCLK cycles (RM0090 FSMC_BTR, mode 1): address set-up, data phase (the WR strobe), turnaround
	uint8_t addset, datast, busturn;
	uint32_t data_pull;		// GPIO_NOPULL, GPIO_PULLUP or GPIO_PULLDOWN on D0-D7 while they serve the FSMC
	bool park_low;			// with a GPIO chip select: each burst ends with 0x00 written after the deselect, so the
					// shared lines rest low for an active-high key scan
	void (*lock)(void);		// the LCD bus lock (recursive), held for every burst
	void (*unlock)(void);
} stm32_fsmc_lcd_cfg_t;

// The pins and FSMC bank 1. Call once, before the bus is used
void stm32_fsmc_lcd_init(const stm32_fsmc_lcd_cfg_t *cfg);
// The st7735 driver's bus over it (delays through hal_delay_ms)
extern const st7735_bus_t stm32_fsmc_lcd_bus;
// A read command: c, its dummy byte dropped, then n bytes, with a slow cycle every controller's read fits. A burst of
// its own (the lock taken)
void stm32_fsmc_lcd_read(uint8_t c, uint8_t *out, uint32_t n);

#endif
