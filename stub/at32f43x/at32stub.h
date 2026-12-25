// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The AT32F43x flash stub's target facts (docs/spec/stub-at32f43x.md): the flash map the protocol engine sees, the
// banks, PEEK's ranges, and the board record the host sends in CONFIG. The protocol engine is shared
// (stub/common/stubeng.h); at32stub_main.c is the glue, at32stub_board.c checks a board record (portable, host tested).
#ifndef AT32STUB_H
#define AT32STUB_H

#include <stdbool.h>
#include <stdint.h>
#include "at32stub_header.h"
#include "stubeng.h"
#include "stubnand.h"

#define AT32STUB_NAME		"ATSTUB"
#define AT32STUB_MAGIC		0x41545342u	// 'ATSB': ERASE and RESET carry it (big endian on the wire)

#define AT32_FLASH_START	0x08000000u
// The engine's sectors are 4 KB everywhere, the larger of the two sector sizes the AT32F435/437 parts have (2 KB or
// 4 KB, by part: the flash driver erases what each 4 KB holds either way, at32stub_flash.c). The map covers the
// part's flash, up to the family's largest (4032 KB, 1008 sectors); ERASE carries a sector past 255 in two bytes
// (docs/spec/stub-at32f43x.md 2)
#define AT32_SECTOR_SIZE	0x1000u
#define AT32_STUB_SECTORS	1008u
#define AT32_STUB_FLASH_MAX	(AT32_STUB_SECTORS * AT32_SECTOR_SIZE)
// The physical erase unit the flash driver steps in: the smaller sector size, so a 4 KB engine sector is never more
// than two of them
#define AT32_ERASE_STEP		0x800u
// No board record opens sector 0 (the vector table the chip boots from) for writing; each board's bootloader end
// comes in its record
#define AT32_MIN_APP_BASE	0x08001000u
// Where bank 2 starts: on parts over 1 MB bank 1 is the first 2 MB (docs/spec/stub-at32f43x.md 2); the 1 MB parts split
// into two 512 KB banks (reference manual); smaller parts have one bank
#define AT32_BANK2_LARGE	0x08200000u
#define AT32_BANK2_1MB		0x08080000u

// The board record (CONFIG payload, big endian): the GD32F30x stub's layouts. Layout 1 (8 bytes) holds only what the
// engine needs; layout 2 (16 bytes) adds a bit-banged SPI NAND the stub reads as the external memory
// (docs/spec/stub-at32f43x.md 5). The stub drives no other board pin. The host keeps one profile per radio
#define AT32_REC_LEN		8u
#define AT32_REC_LAYOUT		1u	// byte 1: this layout
#define AT32_REC_LEN_NAND	16u
#define AT32_REC_LAYOUT_NAND	2u
enum {
	AT32_REC_BOARD		= 0,	// u8, nonzero: the host's board id, echoed by HELLO
	AT32_REC_FORMAT		= 1,	// u8, AT32_REC_LAYOUT or AT32_REC_LAYOUT_NAND
	AT32_REC_ZERO		= 2,	// u16 reserved, 0
	AT32_REC_APP_BASE	= 4,	// u32: the first writable flash address, the end of the bootloader
	AT32_REC_NAND		= 8,	// layout 2: the NAND's pins, flags and size (stub/common/stubnand.h)
};
#define AT32_PORTS		8u	// GPIO ports A-H

// HELLO flags (the target's bits)
#define AT32_HELLO_USB_ADOPTED	0x01u	// the stub took over RadioFoundry's configured USB device (no re-enumeration)

typedef struct {
	uint8_t board;
	uint32_t app_base;
	bool nand;			// layout 2
	stubnand_cfg_t nand_cfg;
} at32_board_t;

// The SPI NAND's pins (at32stub_nand.c, target only): set them up, then the shared reader reads the ID into id
bool at32nand_init(const at32_board_t *b, uint8_t id[3]);

// Check a board record and decode it. The application base is only decoded here; the engine checks it against the
// flash map
bool at32_board_parse(const uint8_t *rec, uint32_t n, at32_board_t *b);

extern const stubeng_run_t at32_sector_runs[1];
extern const stubeng_range_t at32_peek_ranges[3];
// The engine's flash description for a part with flash_kb of flash (cut to AT32_STUB_FLASH_MAX)
stubeng_flash_t at32_flash(uint16_t flash_kb);
// The first address of bank 2 on a part with flash_kb of flash, 0 for a part with one bank
uint32_t at32_bank2_start(uint16_t flash_kb);

#endif
