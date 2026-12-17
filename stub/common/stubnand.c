// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The stubs' SPI NAND reader (stubnand.h). A page is read to the chip's cache (0x13), then its main area out of the cache
// (0x03, or 0x3B in dual SPI with IO0 turned input for the data). Kioxia and the other vendors take the cache read with
// a two-byte column; GigaDevice with a three-byte address (the column in the low 16 bits). The pins go through the
// target's stubnand_port.h: snpin_t, snpin_setup, snpin_hi, snpin_lo, snpin_rd, snpin_out, snpin_in_pullup.
#include "stubnand.h"
#include "stubnand_port.h"

#define CMD_PAGE_READ		0x13u
#define CMD_GET_FEATURE		0x0Fu
#define CMD_READ_CACHE		0x03u
#define CMD_READ_CACHE_X2	0x3Bu
#define CMD_READ_ID		0x9Fu
#define FEATURE_STATUS		0xC0u
#define STATUS_OIP		0x01u
#define MFR_GIGADEVICE		0xC8u
#define BUSY_POLLS		20000u	// a page read takes at most about 100 us; each poll is a few us

static snpin_t pins[4];		// CS, CLK, IO0, IO1 (the record's order)
#define cs	pins[0]
#define clk	pins[1]
#define io0	pins[2]
#define io1	pins[3]
static bool dual, gigadevice;

static uint8_t xfer(uint8_t out)
{
	uint8_t in = 0;
	for (uint8_t m = 0x80u; m != 0; m >>= 1) {
		if (out & m) {
			snpin_hi(&io0);
		} else {
			snpin_lo(&io0);
		}
		snpin_hi(&clk);
		if (snpin_rd(&io1)) {
			in |= m;
		}
		snpin_lo(&clk);
	}
	return in;
}

// Two bits a clock, IO1 the higher (the chip drives both from the clock's falling edge)
static uint8_t xfer_x2(void)
{
	uint8_t in = 0;
	for (unsigned i = 0; i < 4u; i++) {
		snpin_hi(&clk);
		in = (uint8_t)(in << 2 | (snpin_rd(&io1) ? 2u : 0u) | (snpin_rd(&io0) ? 1u : 0u));
		snpin_lo(&clk);
	}
	return in;
}

static void cmd(const uint8_t *b, unsigned n)
{
	snpin_lo(&cs);
	while (n-- > 0) {
		(void)xfer(*b++);
	}
}

static bool wait_ready(void)
{
	for (uint32_t i = 0; i < BUSY_POLLS; i++) {
		const uint8_t c[2] = { CMD_GET_FEATURE, FEATURE_STATUS };
		cmd(c, 2);
		uint8_t st = xfer(0xFFu);
		snpin_hi(&cs);
		if (!(st & STATUS_OIP)) {
			return true;
		}
	}
	return false;
}

static bool load(uint32_t page)
{
	const uint8_t c[4] = { CMD_PAGE_READ, (uint8_t)(page >> 16), (uint8_t)(page >> 8), (uint8_t)page };
	cmd(c, 4);
	snpin_hi(&cs);
	return wait_ready();
}

static void read_cache(uint16_t col, uint8_t *dst, uint32_t n)
{
	uint8_t c[5];
	unsigned k = 0;
	c[k++] = dual ? CMD_READ_CACHE_X2 : CMD_READ_CACHE;
	if (gigadevice) {
		c[k++] = 0;
	}
	c[k++] = (uint8_t)(col >> 8);
	c[k++] = (uint8_t)col;
	c[k++] = 0;		// the dummy byte
	cmd(c, k);
	if (dual) {
		snpin_in_pullup(&io0);
		while (n-- > 0) {
			*dst++ = xfer_x2();
		}
		snpin_out(&io0);
	} else {
		while (n-- > 0) {
			*dst++ = xfer(0xFFu);
		}
	}
	snpin_hi(&cs);
}

bool stubnand_init(const stubnand_rec_t *r, uint8_t id[3])
{
	// CS idles high, CLK low, IO0 an output, IO1 an input with its pull up
	for (unsigned i = 0; i < 4u; i++) {
		snpin_setup(&pins[i], r->pin[i]);
		if (i == 3u) {
			snpin_in_pullup(&pins[i]);
			continue;
		}
		if (i == 1u) {
			snpin_lo(&pins[i]);
		} else {
			snpin_hi(&pins[i]);
		}
		snpin_out(&pins[i]);
	}
	dual = (r->flags & STUBNAND_DUAL) != 0;
	// The ID: some parts answer the command's dummy byte with the maker, some after it: the first byte that isn't 0xFF,
	// then the device ID's first byte
	const uint8_t c[1] = { CMD_READ_ID };
	cmd(c, 1);
	uint8_t mfr = 0xFFu;
	for (unsigned i = 0; i < 3u && mfr == 0xFFu; i++) {
		mfr = xfer(0x00u);
	}
	id[0] = mfr;
	id[1] = xfer(0x00u);
	id[2] = 0;
	snpin_hi(&cs);
	gigadevice = mfr == MFR_GIGADEVICE;
	return mfr != 0xFFu && mfr != 0x00u;
}

bool stubnand_read(uint32_t addr, void *dst, uint32_t n)
{
	uint8_t *p = dst;
	while (n > 0) {
		uint32_t page = addr / STUBNAND_PAGE;
		uint16_t col = (uint16_t)(addr % STUBNAND_PAGE);
		uint32_t k = STUBNAND_PAGE - col;
		if (k > n) {
			k = n;
		}
		if (!load(page)) {
			return false;
		}
		read_cache(col, p, k);
		addr += k;
		p += k;
		n -= k;
	}
	return true;
}
