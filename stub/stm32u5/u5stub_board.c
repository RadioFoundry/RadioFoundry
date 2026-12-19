// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32U5 stub's chip facts and its board record check (u5stub.h). Portable: the host tests run it too.
#include "u5stub.h"

const stubeng_run_t u5_page_runs[1] = {
	{ U5_SECTOR_SIZE, U5_STUB_PAGES },
};

// The unique ID and the flash size word; SRAM1 (192 KB on every part of the family; SRAM2 and up differ by part)
const stubeng_range_t u5_peek_ranges[2] = {
	{ 0x0BFA0700u, 0x0BFA07A4u },
	{ 0x20000000u, 0x20030000u },
};

stubeng_flash_t u5_flash(uint16_t flash_kb)
{
	uint32_t size = (uint32_t)flash_kb * 1024u;
	stubeng_flash_t f = {
		.base = U5_FLASH_START,
		.size = size < U5_STUB_FLASH_MAX ? size : U5_STUB_FLASH_MAX,
		.runs = u5_page_runs,
		.nruns = 1,
		.prog_unit = U5_PROG_UNIT,
		.min_app_base = U5_MIN_APP_BASE,
	};
	return f;
}

static uint32_t get32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

bool u5_board_parse(const uint8_t *rec, uint32_t n, u5_board_t *b)
{
	bool nand = n == U5_REC_LEN_NAND && rec[U5_REC_FORMAT] == U5_REC_LAYOUT_NAND;
	if (!(nand || (n == U5_REC_LEN && rec[U5_REC_FORMAT] == U5_REC_LAYOUT)) || rec[U5_REC_BOARD] == 0 ||
	    rec[U5_REC_ZERO] != 0 || rec[U5_REC_ZERO + 1] != 0) {
		return false;
	}
	b->board = rec[U5_REC_BOARD];
	b->app_base = get32(rec + U5_REC_APP_BASE);
	b->nand = nand;
	return !nand || stubnand_parse(rec + U5_REC_NAND, U5_GPIO_PORT_MAX, &b->nand_cfg);
}
