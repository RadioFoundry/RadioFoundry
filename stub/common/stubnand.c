// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The stubs' SPI NAND reader (stubnand.h).
#include "stubnand.h"

#define CMD_PAGE_READ		0x13u
#define CMD_GET_FEATURE		0x0Fu
#define CMD_READ_CACHE		0x03u
#define CMD_READ_CACHE_X2	0x3Bu
#define CMD_READ_ID		0x9Fu
#define FEATURE_STATUS		0xC0u
#define STATUS_OIP		0x01u
#define ECC_MASK		0x30u	// the ECC field and its "more bit errors than it corrects" value; GigaDevice's has
#define ECC_FAILED		0x20u	// 3 bits (drivers/flash/spi_nand/spi_nand.c)
#define ECC_GD			0x70u
#define MFR_GIGADEVICE		0xC8u
#define BUSY_POLLS		20000u	// a page read takes at most about 100 us; each poll is a few us

static bool dual, gigadevice;
static unsigned page_shift;	// 11 or 12: 2 KB or 4 KB pages

bool stubnand_parse(const uint8_t *p, uint8_t max_port, stubnand_cfg_t *c)
{
	for (unsigned i = 0; i < 4u; i++) {
		c->pin[i] = p[STUBNAND_REC_CS + i];
		if ((c->pin[i] >> 4) > max_port) {
			return false;
		}
		for (unsigned j = 0; j < i; j++) {
			if (c->pin[j] == c->pin[i]) {
				return false;	// two roles on one pin
			}
		}
	}
	c->flags = p[STUBNAND_REC_FLAGS];
	c->mb = (uint16_t)(p[STUBNAND_REC_MB] << 8 | p[STUBNAND_REC_MB + 1]);
	return (c->flags & ~(STUBNAND_DUAL | STUBNAND_PAGE_4K)) == 0 && p[STUBNAND_REC_ZERO] == 0 && c->mb != 0 &&
	       c->mb <= STUBNAND_MB_MAX;
}

static uint8_t xfer(uint8_t out)
{
	uint8_t in = 0;
	for (uint8_t m = 0x80u; m != 0; m >>= 1) {
		if (out & m) {
			stubnand_hi(STUBNAND_IO0);
		} else {
			stubnand_lo(STUBNAND_IO0);
		}
		stubnand_hi(STUBNAND_CLK);
		if (stubnand_rd(STUBNAND_IO1)) {
			in |= m;
		}
		stubnand_lo(STUBNAND_CLK);
	}
	return in;
}

// Two bits a clock, IO1 the higher (the chip drives both from the clock's falling edge)
static uint8_t xfer_x2(void)
{
	uint8_t in = 0;
	for (unsigned i = 0; i < 4u; i++) {
		stubnand_hi(STUBNAND_CLK);
		in = (uint8_t)(in << 2 | (stubnand_rd(STUBNAND_IO1) ? 2u : 0u) | (stubnand_rd(STUBNAND_IO0) ? 1u : 0u));
		stubnand_lo(STUBNAND_CLK);
	}
	return in;
}

static void cmd(const uint8_t *b, unsigned n)
{
	stubnand_lo(STUBNAND_CS);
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
		stubnand_hi(STUBNAND_CS);
		if (!(st & STATUS_OIP)) {
#ifdef STUBNAND_COUNT_BAD
			if (gigadevice ? (st & ECC_GD) == ECC_GD : (st & ECC_MASK) == ECC_FAILED) {
				stubnand_bad_pages++;
			}
#endif
			return true;
		}
	}
	return false;
}

static bool load(uint32_t page)
{
	const uint8_t c[4] = { CMD_PAGE_READ, (uint8_t)(page >> 16), (uint8_t)(page >> 8), (uint8_t)page };
	cmd(c, 4);
	stubnand_hi(STUBNAND_CS);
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
		stubnand_io0_input(true);
		while (n-- > 0) {
			*dst++ = xfer_x2();
		}
		stubnand_io0_input(false);
	} else {
		while (n-- > 0) {
			*dst++ = xfer(0xFFu);
		}
	}
	stubnand_hi(STUBNAND_CS);
}

bool stubnand_init(const stubnand_cfg_t *c, uint8_t id[3])
{
	dual = (c->flags & STUBNAND_DUAL) != 0;
	page_shift = (c->flags & STUBNAND_PAGE_4K) ? 12u : 11u;
	// The ID: some parts answer the command's dummy byte with the maker, some after it: the first byte that isn't 0xFF,
	// then the device's first byte. The host sizes the chip by the two (HELLO)
	const uint8_t rid[1] = { CMD_READ_ID };
	cmd(rid, 1);
	uint8_t mfr = 0xFFu;
	for (unsigned i = 0; i < 3u && mfr == 0xFFu; i++) {
		mfr = xfer(0x00u);
	}
	id[0] = mfr;
	id[1] = xfer(0x00u);
	id[2] = 0;
	stubnand_hi(STUBNAND_CS);
	gigadevice = mfr == MFR_GIGADEVICE;
	return mfr != 0xFFu && mfr != 0x00u;
}

bool stubnand_read(uint32_t addr, void *dst, uint32_t n)
{
	uint8_t *p = dst;
	while (n > 0) {
		uint32_t page = addr >> page_shift;
		uint16_t col = (uint16_t)(addr & ((1u << page_shift) - 1u));
		uint32_t k = (1u << page_shift) - col;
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
