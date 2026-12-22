// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DAC C (boards/dm32/af_bias.h) by mode and RF section: DMR on the classic section takes the measured level, which
// keeps the end of a burst followed by no carrier (hardware-dm32.md 8.10); FM and the newer section keep the start-up
// level
#include <stdio.h>
#include "af_bias.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int main(void)
{
	CHECK(dm32_dac_c(true, false) == 0x0728u);
	CHECK(dm32_dac_c(false, false) == DM32_DAC_C_INIT);
	CHECK(dm32_dac_c(true, true) == DM32_DAC_C_INIT);
	CHECK(dm32_dac_c(false, true) == DM32_DAC_C_INIT);
	CHECK(DM32_DAC_C_INIT == 0x06E2u);
	// The start-up level pulled the end of every such burst half a symbol step low: the DMR level must differ
	CHECK(dm32_dac_c(true, false) != dm32_dac_c(false, false));
	printf("afBiasTest: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
