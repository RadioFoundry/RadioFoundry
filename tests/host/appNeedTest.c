// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The first stage's memory check (platform/cortexm/app_need.h): an image refused only on a chip that reports less SRAM
// or flash than the image needs; an unknown field (0, 0xFFFF) in either word passes
#include <stdio.h>
#include "../../platform/cortexm/app_need.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define MEM(ram_kb, flash_kb)	((uint32_t)(ram_kb) << 16 | (uint32_t)(flash_kb))

int main(void)
{
	CHECK(!app_mem_short(MEM(96, 1024), MEM(96, 540)));	// enough of both
	CHECK(!app_mem_short(MEM(96, 1024), MEM(96, 1024)));	// exactly enough
	CHECK(app_mem_short(MEM(64, 512), MEM(96, 540)));	// a smaller part of the family: both short
	CHECK(app_mem_short(MEM(64, 1024), MEM(96, 540)));	// SRAM alone short
	CHECK(app_mem_short(MEM(96, 512), MEM(96, 540)));	// flash alone short
	CHECK(!app_mem_short(0u, MEM(96, 540)));		// the platform can't tell
	CHECK(!app_mem_short(0xFFFFFFFFu, MEM(96, 540)));	// an erased or missing word
	CHECK(app_mem_short(MEM(0, 512), MEM(96, 540)));		// flash known and short, SRAM unknown
	CHECK(app_mem_short(MEM(64, 0xFFFF), MEM(96, 540)));		// SRAM known and short, flash unknown
	CHECK(!app_mem_short(MEM(64, 512), 0u));		// an image without needs
	if (fails) {
		printf("appNeedTest: %d failed\n", fails);
		return 1;
	}
	printf("appNeedTest: passed\n");
	return 0;
}
