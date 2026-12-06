// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// An STM32F4 peripheral helper only this board uses so far: the synthesizers' and IF receivers' three-wire bus on GPIO
// (wire3_md9600.c). It moves to platform/stm32f4 when a second radio needs it. The ADC1 scan, which did, is in
// platform/stm32f4/adc_scan.
// Firmware only: the host tests include md9600.h, not this file.
#ifndef PERIPH_MD9600_H
#define PERIPH_MD9600_H

#include "platform.h"
#include "adc_scan/adc_scan.h"

// A three-wire bus bit-banged on GPIO, the transport behind drivers/bus/wire3.h: pass a stm32_wire3_t as
// the bus context. The pins must already be outputs at their idle levels (chip selects high)
typedef struct {
	GPIO_TypeDef *clk_port, *data_port;
	uint16_t clk_pin, data_pin;
	GPIO_TypeDef *cs_port[2];
	uint16_t cs_pin[2];
	uint8_t cs_count;
	uint16_t half_period_ns;	// clock high and low time
} stm32_wire3_t;
bool stm32_wire3_write(void *ctx, uint8_t cs, uint32_t word, uint8_t bits);
// A read frame for a chip whose data line turns around (the AK2365A): head_bits of head out, MSB first, each taken on
// a rising edge; then the data line becomes an input with its pull up (true) or down and settles for settle_us before
// the clock goes on; then n samples (at most 32) into *out, MSB first, one after each falling edge from the one that
// ends the last head bit. The data line is an output again, low, when it returns
bool stm32_wire3_read(void *ctx, uint8_t cs, uint32_t head, uint8_t head_bits, bool pull_up, uint32_t settle_us,
		      uint8_t n, uint32_t *out);

#endif
