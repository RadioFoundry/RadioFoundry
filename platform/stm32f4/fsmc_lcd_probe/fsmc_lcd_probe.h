// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Bring-up probe of an 8080 LCD on FSMC bank 1 whose command/data (RS) line and enable lines (chip select, reset or
// supply switch) aren't known. The bus is the chip's only one for NE1: D0-D7 (STM32_FSMC_D0_D3, STM32_FSMC_D4_D7),
// NOE PD4, NWE PD5, NE1 PD7, 8 bits wide, with the slowest timings. NOE, NWE and NE1 stay with the FSMC, which
// holds them high between cycles. The data lines carry pull-ups throughout, so a bus nobody drives reads 0xFF, and
// are left as inputs with the pull the board asks for (a keypad may share them).
//
// 1. Static: D0-D7 read as GPIO inputs (no bus cycle), then with each RS candidate's pin driven low, then high.
// 2. Baseline: the ID registers (drivers/display/lcd_id) read with no address line and no enable pin.
// 3. Cold: for each enable pin held low, then high (a GPIO output, 150 ms to settle), the ID registers read through
//    each RS candidate on another pin. Reads only.
// 4. Wake: the same combinations again, each with a software reset (0x01) and sleep out (0x11) before the reads. These
//    are the only writes besides the read commands. Every combination is woken: the cold pass runs whole first.
// Each pin under test goes back to a floating input (its reset state) afterwards. About 10 s: call it from a task.
// A board adds platform/stm32f4/fsmc_lcd_probe and drivers/display/lcd_id to BOARD_DIRS.
#ifndef STM32_FSMC_LCD_PROBE_H
#define STM32_FSMC_LCD_PROBE_H

#include <stdint.h>
#include <stdbool.h>
#include "platform.h"

#define STM32_LCD_PROBE_MAX_RS	6
#define STM32_LCD_PROBE_MAX_EN	3

typedef struct {
	const char *name;	// the view key part: "a16"
	GPIO_TypeDef *port;
	uint16_t pin;
	uint8_t line;		// FSMC address line n (A16-A23 on the LQFP100's ports D and E); unused for an enable pin
} stm32_lcd_pin_t;

typedef struct {
	const stm32_lcd_pin_t *rs;	// FSMC address lines that may be RS
	uint8_t rs_count;
	const stm32_lcd_pin_t *en;	// pins that may enable the panel; an RS candidate on the same pin is skipped
	uint8_t en_count;
	uint32_t data_rest_pull;	// GPIO_PULLUP, GPIO_PULLDOWN or GPIO_NOPULL for D0-D7 afterwards
} stm32_lcd_probe_cfg_t;

// Run the probe (again: the results are replaced)
void stm32_fsmc_lcd_probe(const stm32_lcd_probe_cfg_t *cfg);
// The results as debug link view lines for board.view_line (lcd.*); false past the last, and for every line before
// the first probe
bool stm32_fsmc_lcd_probe_view_line(uint8_t i, char *buf, uint8_t len);

#endif
