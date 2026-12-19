// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DAC1: the two 12-bit outputs (channel 1 on PA4, channel 2 on PA5; 0 and 1 here), normal mode with the output buffer
// on, so a load such as a bias network doesn't pull the level down (the buffer stops about 0.2 V short of each rail),
// written by software.
// The bus interface runs above 80 MHz here, so the high-frequency mode is on (RM0456, DAC_MCR HFSEL). Writes are
// single stores, so any task (and a fault handler) may write
#include "platform.h"

#define MODE_BUFFERED_PIN	0u	// normal mode, buffer on, connected to the pin
#define HFSEL_80_160		1u

void u5_dac_init(uint8_t ch)
{
	RCC->AHB3ENR |= RCC_AHB3ENR_DAC1EN;
	(void)RCC->AHB3ENR;
	DAC1->MCR = (DAC1->MCR & ~DAC_MCR_HFSEL) | (HFSEL_80_160 << DAC_MCR_HFSEL_Pos);
	if (ch == 0) {
		u5_pin_analog(GPIOA, U5_PIN(4));
		DAC1->CR &= ~DAC_CR_EN1;
		DAC1->MCR = (DAC1->MCR & ~DAC_MCR_MODE1) | (MODE_BUFFERED_PIN << DAC_MCR_MODE1_Pos);
		DAC1->DHR12R1 = 0;
		DAC1->CR |= DAC_CR_EN1;
	} else {
		u5_pin_analog(GPIOA, U5_PIN(5));
		DAC1->CR &= ~DAC_CR_EN2;
		DAC1->MCR = (DAC1->MCR & ~DAC_MCR_MODE2) | (MODE_BUFFERED_PIN << DAC_MCR_MODE2_Pos);
		DAC1->DHR12R2 = 0;
		DAC1->CR |= DAC_CR_EN2;
	}
}

void u5_dac_write(uint8_t ch, uint16_t value)
{
	if (ch == 0) {
		DAC1->DHR12R1 = value & 0xFFFu;
	} else {
		DAC1->DHR12R2 = value & 0xFFFu;
	}
}
