// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DM-1702 calibration reader (boards/dm1702/cal_dm1702.c, hardware-dm1702.md 15.14) on a made-up block: the
// fields at their offsets, the five-point and three-point curves, the FM modulation scaling, and every erased or
// implausible field refused, since the stock firmware would key a blank block at full power.
#include <stdio.h>
#include <string.h>
#include "cal_dm1702.h"

static int failures;

#define CHECK(cond) do { \
	if (!(cond)) { \
		printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		failures++; \
	} \
} while (0)

static uint8_t blk[DM1702_CAL_SIZE];

// A plausible block: UHF 400-470 MHz, VHF 136-174 MHz (BCD in 0.1 MHz, the last byte most significant)
static void make_block(void)
{
	memset(blk, 0x00, sizeof blk);
	blk[0x00] = 0x00; blk[0x01] = 0x40;	// 400.0
	blk[0x02] = 0x00; blk[0x03] = 0x47;	// 470.0
	blk[0xCC] = 0x60; blk[0xCD] = 0x13;	// 136.0
	blk[0xCE] = 0x40; blk[0xCF] = 0x17;	// 174.0
	const uint8_t uhf_low[5] = { 10, 20, 30, 40, 50 }, uhf_high[5] = { 100, 104, 108, 112, 116 };
	const uint8_t vhf_low[5] = { 30, 30, 34, 38, 38 }, vhf_high[5] = { 80, 90, 100, 110, 120 };
	memcpy(blk + 0x40, uhf_low, 5);
	memcpy(blk + 0x45, uhf_high, 5);
	memcpy(blk + 0xD0, vhf_low, 5);
	memcpy(blk + 0xD5, vhf_high, 5);
	const uint8_t uhf_mod[5] = { 40, 42, 44, 46, 48 }, vhf_mod[5] = { 200, 200, 200, 200, 200 };
	memcpy(blk + 0x17, uhf_mod, 5);
	memcpy(blk + 0xA6, vhf_mod, 5);
	const uint8_t uhf_dev[3] = { 90, 92, 94 }, vhf_dev[3] = { 100, 110, 100 };
	memcpy(blk + 0x1C, uhf_dev, 3);
	memcpy(blk + 0xAB, vhf_dev, 3);
	blk[0x27] = 0x34; blk[0x28] = 0xFE;	// bias 0x234: the high byte's bits 7-2 aren't part of it
	blk[0x16] = 0x20;
	blk[0x201] = 0x0B; blk[0x202] = 0x4C;	// 0x4C: bits 7-6 dropped
	blk[0x204] = 12;
}

static void test_fields(void)
{
	dm1702_cal_t c;
	const char *why = "x";
	make_block();
	CHECK(dm1702_cal_parse(blk, &c, &why));
	CHECK(why == NULL);
	CHECK(c.lo_khz[DM1702_CAL_UHF] == 400000u && c.hi_khz[DM1702_CAL_UHF] == 470000u);
	CHECK(c.lo_khz[DM1702_CAL_VHF] == 136000u && c.hi_khz[DM1702_CAL_VHF] == 174000u);
	CHECK(c.bias == 0x234u);
	CHECK(c.offset == 0x21u);
	CHECK(c.sub_dev[0] == 0x0Bu && c.sub_dev[1] == 0x0Cu);
	CHECK(c.at11_tx == 12u);
	blk[0x204] = 40;	// 32 or more: the stock firmware's 9
	CHECK(dm1702_cal_parse(blk, &c, NULL) && c.at11_tx == 9u);
	blk[0x16] = 0xFF;	// an erased offset is 0, not refused (15.14)
	CHECK(dm1702_cal_parse(blk, &c, NULL) && c.offset == 0u);
}

static void test_curves(void)
{
	dm1702_cal_t c;
	make_block();
	CHECK(dm1702_cal_parse(blk, &c, NULL));
	// UHF points at 400, 417.5, 435, 452.5, 470 MHz
	CHECK(dm1702_cal_power(&c, DM1702_CAL_UHF, false, 400000000u) == 10);
	CHECK(dm1702_cal_power(&c, DM1702_CAL_UHF, false, 435000000u) == 30);
	CHECK(dm1702_cal_power(&c, DM1702_CAL_UHF, false, 426250000u) == 25);	// halfway between points 1 and 2
	CHECK(dm1702_cal_power(&c, DM1702_CAL_UHF, false, 445000000u) == 35);	// 10 / 17.5 of the way: 35.7, truncated
	CHECK(dm1702_cal_power(&c, DM1702_CAL_UHF, false, 470000000u) == 50);
	CHECK(dm1702_cal_power(&c, DM1702_CAL_UHF, true, 470000000u) == 116);
	// Clamped into the range on both sides
	CHECK(dm1702_cal_power(&c, DM1702_CAL_UHF, false, 380000000u) == 10);
	CHECK(dm1702_cal_power(&c, DM1702_CAL_UHF, false, 480000000u) == 50);
	// VHF points at 136, 145.5, 155, 164.5, 174 MHz
	CHECK(dm1702_cal_power(&c, DM1702_CAL_VHF, false, 144525000u) == 30);
	CHECK(dm1702_cal_power(&c, DM1702_CAL_VHF, true, 150250000u) == 95);
	// FM modulation: x1.5 wide, x0.8 narrow UHF, x0.7 narrow VHF, at most 255
	CHECK(dm1702_cal_mod_fm(&c, DM1702_CAL_UHF, true, 400000000u) == 60);
	CHECK(dm1702_cal_mod_fm(&c, DM1702_CAL_UHF, false, 400000000u) == 32);
	CHECK(dm1702_cal_mod_fm(&c, DM1702_CAL_VHF, false, 150000000u) == 140);
	CHECK(dm1702_cal_mod_fm(&c, DM1702_CAL_VHF, true, 150000000u) == 255);
	// DMR modulation: the same points, unscaled
	CHECK(dm1702_cal_mod_dmr(&c, DM1702_CAL_UHF, 426250000u) == 43);	// halfway between 42 and 44
	CHECK(dm1702_cal_mod_dmr(&c, DM1702_CAL_VHF, 150000000u) == 200);
	// Deviation: three points, the range's ends and middle
	CHECK(dm1702_cal_dev(&c, DM1702_CAL_UHF, 435000000u) == 92);
	CHECK(dm1702_cal_dev(&c, DM1702_CAL_VHF, 155000000u) == 110);
	CHECK(dm1702_cal_dev(&c, DM1702_CAL_VHF, 145500000u) == 105);
}

static void test_bands(void)
{
	CHECK(dm1702_cal_band(144525000u) == DM1702_CAL_VHF);
	CHECK(dm1702_cal_band(136000000u) == DM1702_CAL_VHF);
	CHECK(dm1702_cal_band(445250000u) == DM1702_CAL_UHF);
	CHECK(dm1702_cal_band(245250000u) == -1);
	CHECK(dm1702_cal_band(480000000u) == -1);
}

// Every field the transmitter uses, erased, refuses the whole block
static void test_refused(void)
{
	static const uint16_t offs[] = { 0x00, 0x03, 0xCC, 0xCF, 0x40, 0x49, 0xD0, 0xD9, 0x17, 0x1B, 0xA6, 0xAA, 0x1C,
					 0x1E, 0xAB, 0xAD, 0x27, 0x28, 0x201, 0x202, 0x204 };
	dm1702_cal_t c;
	for (unsigned i = 0; i < sizeof(offs) / sizeof(offs[0]); i++) {
		const char *why = NULL;
		make_block();
		blk[offs[i]] = 0xFF;
		CHECK(!dm1702_cal_parse(blk, &c, &why));
		CHECK(why != NULL);
	}
	// A wholly erased block
	memset(blk, 0xFF, sizeof blk);
	CHECK(!dm1702_cal_parse(blk, &c, NULL));
	// Ranges that don't fit their band: swapped, too narrow, in the other band, not BCD
	make_block();
	blk[0x00] = 0x00; blk[0x01] = 0x47; blk[0x02] = 0x00; blk[0x03] = 0x40;
	CHECK(!dm1702_cal_parse(blk, &c, NULL));
	make_block();
	blk[0x02] = 0x00; blk[0x03] = 0x41;	// 400-410 MHz: too narrow
	CHECK(!dm1702_cal_parse(blk, &c, NULL));
	make_block();
	blk[0xCC] = 0x00; blk[0xCD] = 0x40; blk[0xCE] = 0x00; blk[0xCF] = 0x47;	// UHF numbers in the VHF range
	CHECK(!dm1702_cal_parse(blk, &c, NULL));
	make_block();
	blk[0x01] = 0x4A;
	CHECK(!dm1702_cal_parse(blk, &c, NULL));
}

int main(void)
{
	test_fields();
	test_curves();
	test_bands();
	test_refused();
	if (failures) {
		printf("dm1702CalTest: %d failure(s)\n", failures);
		return 1;
	}
	printf("dm1702CalTest: ok\n");
	return 0;
}
