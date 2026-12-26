// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the battery log. Which ADC input is the cell, and its scale, aren't known yet: every
// minute both candidates (PA1, PC4), 8 readings averaged, go in a ring the bench reads back (bt01_debug.py read_mem at
// batlog's address) over a discharge run, to fit the battery meter's curve
#include <stdint.h>
#include "hw.h"
#include "batlog.h"

#define BATLOG_N	240u	// 4 hours at one a minute
#define BATLOG_MS	60000u

typedef struct {
	uint32_t magic;		// 'BLOG': the bench finds the ring by it
	uint16_t n, head;	// entries kept, the next slot
	uint32_t first_ms;	// the uptime at the first entry
	uint16_t pa1[BATLOG_N], pc4[BATLOG_N];
} batlog_t;
batlog_t batlog = {.magic = 0x474F4C42u};
static uint32_t next_ms;

static uint16_t avg(unsigned ch)
{
	uint32_t s = 0;
	for (unsigned i = 0; i < 8u; i++) {
		s += adc_read(ch);
	}
	return (uint16_t)(s / 8u);
}

void batlog_poll(void)
{
	if ((int32_t)(ms_now - next_ms) < 0) {
		return;
	}
	if (batlog.n == 0u) {
		batlog.first_ms = ms_now;
	}
	next_ms = ms_now + BATLOG_MS;
	batlog.pa1[batlog.head] = avg(1);
	batlog.pc4[batlog.head] = avg(14);
	batlog.head = (uint16_t)((batlog.head + 1u) % BATLOG_N);
	if (batlog.n < BATLOG_N) {
		batlog.n++;
	}
}

uint16_t batlog_last(unsigned which)
{
	if (batlog.n == 0u) {
		return 0;
	}
	unsigned i = (batlog.head + BATLOG_N - 1u) % BATLOG_N;
	return which == 0u ? batlog.pa1[i] : batlog.pc4[i];
}
