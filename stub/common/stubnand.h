// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The stubs' SPI NAND reader (docs/spec/stub-gd32f30x.md 5): a bit-banged mode 0 bus on four GPIO pins the board record
// names, read only. Shared by the GD32F30x and AT32F43x stubs; each target gives its pin access in stubnand_port.h.
// The record part (8 bytes after the board record's first 8) is parsed here too, so both targets take the same layout.
#ifndef STUBNAND_H
#define STUBNAND_H

#include <stdbool.h>
#include <stdint.h>

// The NAND part of a layout 2 board record, offsets from its start (byte 8 of the record)
enum {
	STUBNAND_REC_CS		= 0,	// the pins, each port << 4 | pin (port 0 = A): chip select, clock, IO0, IO1
	STUBNAND_REC_CLK	= 1,
	STUBNAND_REC_IO0	= 2,
	STUBNAND_REC_IO1	= 3,
	STUBNAND_REC_FLAGS	= 4,	// u8: STUBNAND_DUAL
	STUBNAND_REC_ZERO	= 5,	// u8 reserved, 0
	STUBNAND_REC_MB		= 6,	// u16 big endian: the largest part fitted, in MB (main areas), 1 to STUBNAND_MB_MAX;
					// the host sizes the chip by its ID (HELLO) within it
	STUBNAND_REC_LEN	= 8,
};
#define STUBNAND_DUAL		0x01u	// read in dual SPI (0x3B): IO0 turns input for the data
#define STUBNAND_PAGE		2048u	// main area bytes per page
#define STUBNAND_MB_MAX		2048u

typedef struct {
	uint8_t pin[4];			// CS, CLK, IO0, IO1 (port << 4 | pin)
	uint8_t flags;
	uint16_t mb;
} stubnand_rec_t;

// Check and decode the NAND part of a record (portable: the host tests run it). ports: how many GPIO ports the target
// has (5 for A-E, 8 for A-H). False for a pin past them, two roles on one pin, unknown flags, a nonzero reserved byte or
// a size out of range
bool stubnand_rec_parse(const uint8_t *rec, uint8_t ports, stubnand_rec_t *r);

// Target only (stubnand.c): set the pins up and read the ID (id[0] the maker, id[1] the device's first byte, id[2] 0).
// False when no chip answers
bool stubnand_init(const stubnand_rec_t *r, uint8_t id[3]);
// n bytes of main areas from addr, linear (2 KB a page). The chip's ECC result isn't checked: a page that fails ECC is
// passed on as read, as a backup wants it. False when the chip stays busy
bool stubnand_read(uint32_t addr, void *dst, uint32_t n);

#endif
