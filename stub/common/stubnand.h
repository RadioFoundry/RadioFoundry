// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The stubs' SPI NAND reader (docs/spec/stub-gd32f30x.md 5): a bit-banged mode 0 bus on
// any four GPIO pins a board record names, read only. A page is read to the chip's cache (0x13), then its main area
// out of the cache (0x03, or 0x3B in dual SPI with IO0 turned input for the data). A page that fails the chip's ECC is
// passed on as read, as a backup wants it; a target built with STUBNAND_COUNT_BAD counts such page reads. Kioxia and
// the other vendors take the cache read with a two-byte column; GigaDevice with a three-byte address (the column in
// the low 16 bits).
//
// Portable: the target gives the four pin functions below; the host tests give a simulated chip.
#ifndef STUBNAND_H
#define STUBNAND_H

#include <stdbool.h>
#include <stdint.h>

// A board record's layout 2 carries these 8 bytes after layout 1's 8 (big endian)
enum {
	STUBNAND_REC_CS		= 0,	// the pins, each port << 4 | pin (port 0 = A): chip select, clock,
	STUBNAND_REC_CLK	= 1,	// data out (IO0), data in (IO1)
	STUBNAND_REC_IO0	= 2,
	STUBNAND_REC_IO1	= 3,
	STUBNAND_REC_FLAGS	= 4,	// u8: STUBNAND_*
	STUBNAND_REC_ZERO	= 5,	// u8 reserved, 0
	STUBNAND_REC_MB		= 6,	// u16: the chip's size in MB (main areas), 1 to STUBNAND_MB_MAX
};
#define STUBNAND_REC_LEN	8u
#define STUBNAND_DUAL		0x01u	// read in dual SPI (0x3B): IO0 turns input for the data
#define STUBNAND_PAGE_4K	0x02u	// 4 KB main areas a page (else 2 KB)
#define STUBNAND_MB_MAX		2048u

// The pins in the record's order
enum { STUBNAND_CS, STUBNAND_CLK, STUBNAND_IO0, STUBNAND_IO1 };

typedef struct {
	uint8_t pin[4];		// port << 4 | pin, STUBNAND_CS .. STUBNAND_IO1
	uint8_t flags;
	uint16_t mb;
} stubnand_cfg_t;

// Check and decode a record's 8 NAND bytes: ports up to max_port, no pin in two roles, known flags, a size
bool stubnand_parse(const uint8_t *p, uint8_t max_port, stubnand_cfg_t *c);

// The target's pins (STUBNAND_CS .. STUBNAND_IO1): drive high or low, sample, turn IO0 to an input (with its pull up)
// or back to an output. The target sets the pins up (CS high, CLK low, IO0 out, IO1 in) before stubnand_init
void stubnand_hi(unsigned pin);
void stubnand_lo(unsigned pin);
bool stubnand_rd(unsigned pin);
void stubnand_io0_input(bool input);

// Read the chip's ID into id (maker, device, 0): false when nothing answers
bool stubnand_init(const stubnand_cfg_t *c, uint8_t id[3]);
// n bytes of main area from addr (pages of main area only, one after another); false on a chip that stays busy
bool stubnand_read(uint32_t addr, void *dst, uint32_t n);

#ifdef STUBNAND_COUNT_BAD
// Page reads with more bit errors than the chip's ECC corrects, since the stub started. The target defines it, where the
// host can read it
extern volatile uint32_t stubnand_bad_pages;
#endif

#endif
