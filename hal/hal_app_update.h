// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The update mode a radio's application serves (docs/spec/app-update.md): on a radio whose own bootloader installs
// firmware from a copy staged in its NAND, the application receives the update over the host port and stages it. A
// radio whose bootloader takes updates itself has none of this. Only in a build whose board.mk says
// BOARD_APP_UPDATE := y (RFOUNDRY_APP_UPDATE, hal_traits.h)
#ifndef HAL_APP_UPDATE_H
#define HAL_APP_UPDATE_H

#include <stdint.h>
#include <stdbool.h>

typedef struct {
	// Keys held at power-on that enter update mode: every bit of the mask in hal_input_t.scan()
	uint32_t keys;
	// The identity the update protocol reports: model (at most 7 characters), firmware version (4 characters)
	const char *model;
	const char *version;
	// The staging window in bytes, [first, end): frames outside it are refused. Erase blocks of block_size bytes,
	// programmed a page of page_size bytes at a time, each page once and in ascending order within a block
	uint32_t first;
	uint32_t end;
	uint32_t block_size;
	uint32_t page_size;
	// A buffer of page_size bytes for the page being received
	uint8_t *page_buf;
	// Open the staging window for writes (the only writes the mode makes); false: no staging possible
	bool (*begin)(void);
	// Erase the block at addr (block aligned); false if refused or failed (a bad block included)
	bool (*erase)(uint32_t addr);
	// Program the page at addr (page aligned) from page_buf; false if refused or failed
	bool (*program)(uint32_t addr, const uint8_t *data);
} hal_app_update_t;

#endif
