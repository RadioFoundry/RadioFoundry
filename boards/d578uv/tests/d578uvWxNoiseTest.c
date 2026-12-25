// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The WX4818N-class chips' noise reading (wx_noise.h)
#include <stdio.h>
#include "wx_noise.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

int main(void)
{
	// FM without the carrier flag: full, whatever the chip reads
	for (unsigned n = 0; n <= 0xFFu; n++) {
		CHECK(wx_noise_raw((uint8_t)n, false, true) == WX_NOISE_FULL);
	}
	// FM with it, and DMR either way: the scaled reading, 0x50 at the QA4818N's close point 0x2B, never over full
	for (unsigned n = 0; n <= 0xFFu; n++) {
		unsigned want = n * 0x2Bu / 0x50u > WX_NOISE_FULL ? WX_NOISE_FULL : n * 0x2Bu / 0x50u;
		CHECK(wx_noise_raw((uint8_t)n, true, true) == want);
		CHECK(wx_noise_raw((uint8_t)n, true, false) == want);
		CHECK(wx_noise_raw((uint8_t)n, false, false) == want);
	}
	CHECK(wx_noise_raw(0x50, true, true) == 0x2Bu);
	if (failures) {
		printf("%d failures\n", failures);
		return 1;
	}
	printf("d578uvWxNoiseTest: ok\n");
	return 0;
}
