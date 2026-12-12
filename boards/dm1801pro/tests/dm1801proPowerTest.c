// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DM-1801 Pro's power levels (power_levels.h, hardware-dm1801pro.md 6.4): the drives on the rows of the radio they
// were set on, their order on any rows, the band split and the clamp past the last level
#include <stdio.h>
#include "power_levels.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// Rows at 155.5 and 435 MHz of the radio the levels were measured on, and the drives for 250 mW, 1 W, 2.5 W, 4 W, 7 W.
// The PA there turns on under drive 200: the lowest level is at least 3 times that
static void test_measured(void)
{
	static const bf_cal_power_points_t vhf = { .low = 1664, .mid = 2256, .high = 3072 };
	static const bf_cal_power_points_t uhf = { .low = 1488, .mid = 2176, .high = 3040 };
	static const uint16_t want_vhf[DM1801PRO_POWER_LEVELS] = { 682, 1215, 1664, 2256, 3072 };
	static const uint16_t want_uhf[DM1801PRO_POWER_LEVELS] = { 684, 1101, 1488, 2176, 3040 };
	for (uint8_t l = 0; l < DM1801PRO_POWER_LEVELS; l++) {
		CHECK(dm1801pro_level_drive(&vhf, 155500000u, l) == want_vhf[l]);
		CHECK(dm1801pro_level_drive(&uhf, 435000000u, l) == want_uhf[l]);
	}
	CHECK(dm1801pro_level_drive(&vhf, 155500000u, 0) >= 600u && dm1801pro_level_drive(&uhf, 435000000u, 0) >= 600u);
	// Past the last level, and the top request (0xFF): the high row
	CHECK(dm1801pro_level_drive(&uhf, 435000000u, DM1801PRO_POWER_LEVELS) == 3040);
	CHECK(dm1801pro_level_drive(&uhf, 435000000u, 0xFFu) == 3040);
}

// The band follows the rows' split: 200 MHz is VHF, above it UHF
static void test_split(void)
{
	static const bf_cal_power_points_t r = { .low = 1000, .mid = 2000, .high = 3000 };
	CHECK(dm1801pro_level_drive(&r, DM1801PRO_UHF_FROM_HZ, 0) == 410);
	CHECK(dm1801pro_level_drive(&r, DM1801PRO_UHF_FROM_HZ + 1u, 0) == 460);
	CHECK(dm1801pro_level_drive(&r, 146000000u, 1) == 730);
	CHECK(dm1801pro_level_drive(&r, 446000000u, 1) == 740);
}

// Rising on any ordered rows, low to high, over both bands
static void test_order(void)
{
	static const uint32_t hz[2] = { 146000000u, 446000000u };
	for (uint16_t low = 256; low <= 2048; low += 64) {
		bf_cal_power_points_t r = { .low = low, .mid = (uint16_t)(low + low / 3u), .high = (uint16_t)(low * 2u) };
		for (int b = 0; b < 2; b++) {
			for (uint8_t l = 1; l < DM1801PRO_POWER_LEVELS; l++) {
				CHECK(dm1801pro_level_drive(&r, hz[b], l) > dm1801pro_level_drive(&r, hz[b], l - 1u));
			}
		}
	}
}

int main(void)
{
	test_measured();
	test_split();
	test_order();
	if (failures) {
		printf("dm1801proPowerTest: %d failure(s)\n", failures);
		return 1;
	}
	printf("dm1801proPowerTest: ok\n");
	return 0;
}
