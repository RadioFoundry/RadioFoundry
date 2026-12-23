// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DAC C, the bias of the modem's AF ADC (its N input), by mode, RF section and band (radio_dm32.c rx_tune).
// Table-free, so the host test (boards/dm32/tests/afBiasTest.c) checks it. Measurements: hardware-dm32.md 8.10
#ifndef DM32_AF_BIAS_H
#define DM32_AF_BIAS_H

#include <stdbool.h>
#include <stdint.h>

#define DM32_DAC_C_INIT		0x06E2u	// at start-up and in FM

// DMR on UHF, the classic RF section: an on-channel carrier's AF level with the no-carrier level, so a burst followed by
// no carrier keeps its last symbols. VHF keeps the start-up level: with this one its best carrier offset moved to -1 kHz
// and weak calls lost more frames. A board that shares this file without a measurement of its own sets its start-up level
#ifndef BOARD_DMR_DAC_C
#define BOARD_DMR_DAC_C		0x0728u
#endif

// DMR on set-up B: not measured, so the start-up level. A bench knob sets another (config.mk)
#ifndef DM32_RF_B_DMR_DAC_C
#define DM32_RF_B_DMR_DAC_C	DM32_DAC_C_INIT
#endif
_Static_assert(DM32_RF_B_DMR_DAC_C >= 0 && DM32_RF_B_DMR_DAC_C <= 0xFFF, "DM32_RF_B_DMR_DAC_C is DAC C's 12 bits");

static inline uint16_t dm32_dac_c(bool dmr, bool rf_b, bool uhf)
{
	if (!dmr) {
		return DM32_DAC_C_INIT;
	}
	return rf_b ? (uint16_t)DM32_RF_B_DMR_DAC_C : uhf ? (uint16_t)BOARD_DMR_DAC_C : (uint16_t)DM32_DAC_C_INIT;
}

#endif
