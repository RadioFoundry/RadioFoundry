// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DAC C (boards/dm32/af_bias.h) by mode, RF section and band: DMR on UHF on the classic section takes the measured
// level, which keeps the end of a burst followed by no carrier (hardware-dm32.md 8.10); VHF, FM and the newer section
// keep the start-up level
#include <stdio.h>
#include "af_bias.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int main(void)
{
	CHECK(dm32_dac_c(true, false, true) == 0x0728u);
	// VHF keeps the start-up level: 0x0728 moved its best carrier offset to -1 kHz and lost frames on weak calls
	CHECK(dm32_dac_c(true, false, false) == DM32_DAC_C_INIT);
	for (int uhf = 0; uhf < 2; uhf++) {
		CHECK(dm32_dac_c(false, false, uhf) == DM32_DAC_C_INIT);
		CHECK(dm32_dac_c(true, true, uhf) == DM32_DAC_C_INIT);
		CHECK(dm32_dac_c(false, true, uhf) == DM32_DAC_C_INIT);
	}
	CHECK(DM32_DAC_C_INIT == 0x06E2u);
	printf("afBiasTest: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
