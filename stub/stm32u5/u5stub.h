// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32U5 flash stub's target facts (docs/spec/stub-stm32u5.md): the flash map the protocol engine sees, PEEK's
// ranges, and the board record the host sends in CONFIG. The protocol engine and the USB device are shared
// (stub/common); u5stub_main.c is the glue, u5stub_board.c checks a board record (portable, host tested).
#ifndef U5STUB_H
#define U5STUB_H

#include <stdbool.h>
#include <stdint.h>
#include "u5stub_header.h"
#include "stubeng.h"
#include "stubnand.h"

#define U5STUB_NAME		"U5STUB"
#define U5STUB_MAGIC		0x55355342u	// 'U5SB': ERASE and RESET carry it (big endian on the wire)

#define U5_FLASH_START		0x08000000u
// 8 KB pages on every part of the family, two banks of half the flash each (RM0456, embedded flash memory). The map
// covers up to the family's largest flash (4 MB, 512 pages); ERASE carries a page past 255 in two bytes
#define U5_SECTOR_SIZE		0x2000u
#define U5_STUB_PAGES		512u
#define U5_STUB_FLASH_MAX	(U5_STUB_PAGES * U5_SECTOR_SIZE)
// Programming is by quad-word: 16 bytes at a 16-byte boundary, once between erases (the flash's ECC covers each)
#define U5_PROG_UNIT		16u
// No board record opens page 0 (the vector table the chip boots from) for writing
#define U5_MIN_APP_BASE		0x08002000u

// The board record (CONFIG payload, big endian): layout 1, 8 bytes, the AT32F43x stub's; layout 2, 16 bytes, adds an
// SPI NAND as the GD32F30x stub's (stub/common/stubnand.h)
#define U5_REC_LEN		8u
#define U5_REC_LAYOUT		1u
#define U5_REC_LEN_NAND		16u
#define U5_REC_LAYOUT_NAND	2u
#define U5_GPIO_PORT_MAX	8u	// ports A to I
enum {
	U5_REC_BOARD		= 0,	// u8, nonzero: the host's board id, echoed by HELLO
	U5_REC_FORMAT		= 1,	// u8, U5_REC_LAYOUT or U5_REC_LAYOUT_NAND
	U5_REC_ZERO		= 2,	// u16 reserved, 0
	U5_REC_APP_BASE		= 4,	// u32: the first writable flash address, the end of the bootloader
	U5_REC_NAND		= 8,	// layout 2: the NAND's 8 bytes
};

// HELLO flags (the target's bits)
#define U5_HELLO_USB_ADOPTED	0x01u	// the stub took over RadioFoundry's configured USB device (no re-enumeration)

typedef struct {
	uint8_t board;
	uint32_t app_base;
	bool nand;			// layout 2
	stubnand_cfg_t nand_cfg;
} u5_board_t;

bool u5_board_parse(const uint8_t *rec, uint32_t n, u5_board_t *b);

// The SPI NAND's pins (u5stub_nand.c, target only): set them up, then the shared reader reads the ID
bool u5nand_init(const u5_board_t *b, uint8_t id[3]);

extern const stubeng_run_t u5_page_runs[1];
extern const stubeng_range_t u5_peek_ranges[2];
// The engine's flash description for a part with flash_kb of flash (cut to U5_STUB_FLASH_MAX)
stubeng_flash_t u5_flash(uint16_t flash_kb);

#endif
