// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio's own clock (hal_time.h), which core/position and the open-firmware CPS read a fix's time from: a fake for
// the host tests that link them and do not carry their own. The real one is the SoC's RTC (platform/stm32f4/rtc.c).
// aprsRadioTest.c, cpsTest.c and radioCoreTest.c check the clock itself and define their own, so those rules leave this
// file out.
#include <stdint.h>
#include <stdbool.h>

#include "hal_time.h"

static uint32_t clock_utc;
static bool clock_valid;

bool hal_time_valid(void)
{
	return clock_valid;
}

uint32_t hal_time_utc(void)
{
	return clock_valid ? clock_utc : 0;
}

bool hal_time_set(uint32_t unix_utc)
{
	if (unix_utc == 0)
		return false;		// the radio refuses a clock with no time in it
	clock_utc = unix_utc;
	clock_valid = true;
	return true;
}