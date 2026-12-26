// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the battery meter. The cell is on PA1 (ADC 1) behind a divider by two. The scale and the
// levels are the stock firmware's (BT01 1.03): 0.01 V = raw x 660 / 4096 + 25; bars change at 3.65, 3.75 and 4.00 V, up
// again 0.05 V higher; low at 3.40 V, over again above 3.44 V. The 0.25 V it adds isn't checked against a meter
#include "hw.h"
#include "batt.h"

#define SAMPLE_MS	500u

static const uint16_t step[3] = {365, 375, 400};
static uint32_t next_ms, sum;	// sum: 16 times the smoothed reading
static uint16_t cv;
static uint8_t bars;
static bool low;

void batt_poll(void)
{
	if (cv != 0u && (int32_t)(ms_now - next_ms) < 0) {
		return;
	}
	next_ms = ms_now + SAMPLE_MS;
	uint16_t r = adc_read(1);
	if (r > 4095u) {
		return;			// the converter didn't answer
	}
	bool first = cv == 0u;
	sum = first ? r * 16u : sum - sum / 16u + r;
	cv = (uint16_t)(sum / 16u * 660u / 4096u + 25u);
	if (first) {
		while (bars < 3u && cv >= step[bars]) {
			bars++;
		}
	} else if (bars < 3u && cv >= step[bars] + 5u) {
		bars++;
	} else if (bars > 0u && cv < step[bars - 1u]) {
		bars--;
	}
	low = low ? cv <= 344u : cv <= 340u;
}

uint16_t batt_cv(void)
{
	return cv;
}

uint8_t batt_bars(void)
{
	return bars;
}

bool batt_low(void)
{
	return low;
}
