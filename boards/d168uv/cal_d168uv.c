// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The factory calibration: two 128 KB copies in the NAND, read only. A copy is current when its marks say written and
// not superseded (the last 8 bytes: 0xAAAA5555 superseded, then 0x5555AAAA written)
#include "d168uv.h"

#define CAL_A		0x02F60000u
#define CAL_B		0x02F80000u
#define CAL_MARKS	0x1FFF8u

static uint32_t base;
static bool looked;

static bool current(uint32_t at)
{
	uint8_t m[8];

	if (!nand_store_read_any(at + CAL_MARKS, m, sizeof(m), NULL))
		return false;
	bool superseded = m[0] == 0xAA && m[1] == 0xAA && m[2] == 0x55 && m[3] == 0x55;
	bool written = m[4] == 0x55 && m[5] == 0x55 && m[6] == 0xAA && m[7] == 0xAA;
	return written && !superseded;
}

bool d168uv_cal_read(uint32_t offset, void *buf, uint32_t len)
{
	if (!looked && nand_store_ready()) {
		looked = true;
		base = current(CAL_A) ? CAL_A : current(CAL_B) ? CAL_B : 0;
	}
	return base != 0 && nand_store_read_any(base + offset, buf, len, NULL);
}
