// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A simulated SPI NAND at the pin level, behind the stubs' pin functions (stub/common/stubnand.h): ID (9F), get feature
// (0F C0, busy for a few polls after a page read), page read to the cache (13), cache read (03, 3B dual), with the
// two-byte column or GigaDevice's three-byte address. Its main area byte at a linear address is stubnand_sim_byte().
#include <string.h>
#include "stubnand_sim.h"

static struct {
	uint32_t page_size;
	bool gigadevice;
	uint8_t mfr;
	uint8_t dev;		// the device ID's first byte: mfr + 1
	bool cs_low, clk, io0_out, io0_in;	// pins as driven
	uint8_t in, bits;			// the byte coming in
	uint8_t cmd[8];
	unsigned pos;				// bytes of this transaction so far
	uint8_t out;				// the byte going out
	uint32_t page;				// the page in the cache
	uint8_t cache[4096];
	unsigned busy;				// status polls left with OIP set
	uint32_t col;
	bool data;				// in a cache read's data phase
	uint32_t bad_page;			// stubnand_sim_bad_page()
	uint8_t bad_status;
} c;

#ifdef STUBNAND_COUNT_BAD
volatile uint32_t stubnand_bad_pages;
#endif

uint8_t stubnand_sim_byte(uint32_t addr)
{
	return (uint8_t)(addr * 7u + (addr >> 9) * 13u + (addr >> 17));
}

void stubnand_sim_reset(uint32_t page_size, bool gigadevice, uint8_t mfr)
{
	memset(&c, 0, sizeof c);
	c.page_size = page_size;
	c.gigadevice = gigadevice;
	c.mfr = mfr;
	c.dev = (uint8_t)(mfr + 1u);
	c.page = 0xFFFFFFFFu;
	c.bad_page = 0xFFFFFFFFu;
	stubnand_sim_stats.page_reads = 0;
	stubnand_sim_stats.busy_polls = 0;
}

void stubnand_sim_bad_page(uint32_t page, uint8_t status)
{
	c.bad_page = page;
	c.bad_status = status;
}

stubnand_sim_stats_t stubnand_sim_stats;

static unsigned hdr_len(void)
{
	return c.gigadevice ? 5u : 4u;	// 03, [0,] column, column, dummy
}

// The byte the chip sends at position pos of the transaction (the first being the command's)
static uint8_t reply(unsigned pos)
{
	switch (c.cmd[0]) {
	case 0x9F:
		// GigaDevice answers maker and device right after the command, the others after a dummy byte
		if (c.mfr == 0xC8u) {
			return pos == 1u ? c.mfr : pos == 2u ? c.dev : 0x00u;
		}
		return pos == 1u ? 0xFFu : pos == 2u ? c.mfr : pos == 3u ? c.dev : 0x00u;
	case 0x0F:
		if (pos == 2u && c.cmd[1] == 0xC0u) {
			stubnand_sim_stats.busy_polls++;
			if (c.busy > 0) {
				c.busy--;
				return 0x01u;
			}
			return c.page == c.bad_page ? c.bad_status : 0x00u;
		}
		return 0xFFu;
	default:
		return 0xFFu;
	}
}

static void byte_in(uint8_t b)
{
	if (c.pos < sizeof c.cmd) {
		c.cmd[c.pos] = b;
	}
	c.pos++;
	if ((c.cmd[0] == 0x03u || c.cmd[0] == 0x3Bu) && c.pos == hdr_len()) {
		c.col = (uint32_t)c.cmd[hdr_len() - 3u] << 8 | c.cmd[hdr_len() - 2u];
		c.data = true;
	}
	c.out = c.data ? 0 : reply(c.pos);
}

static uint8_t data_byte(void)
{
	uint8_t v = c.col < c.page_size ? c.cache[c.col] : 0xFFu;
	c.col++;
	return v;
}

void stubnand_hi(unsigned pin)
{
	switch (pin) {
	case STUBNAND_CS:
		if (c.cs_low && c.cmd[0] == 0x13u && c.pos == 4u) {
			c.page = (uint32_t)c.cmd[1] << 16 | (uint32_t)c.cmd[2] << 8 | c.cmd[3];
			for (uint32_t k = 0; k < c.page_size; k++) {
				c.cache[k] = stubnand_sim_byte(c.page * c.page_size + k);
			}
			c.busy = 3;
			stubnand_sim_stats.page_reads++;
		}
		c.cs_low = false;
		break;
	case STUBNAND_CLK:
		if (c.cs_low && !c.clk) {
			c.clk = true;
			if (c.data && c.cmd[0] == 0x3Bu) {
				if (c.bits == 0) {
					c.out = data_byte();
				}
				c.bits = (uint8_t)(c.bits + 2u);
			} else {
				if (c.bits == 0 && c.data) {
					c.out = data_byte();
				}
				c.in = (uint8_t)(c.in << 1 | (c.io0_out ? 1u : 0u));
				c.bits++;
			}
		}
		break;
	case STUBNAND_IO0:
		c.io0_out = true;
		break;
	default:
		break;
	}
}

void stubnand_lo(unsigned pin)
{
	switch (pin) {
	case STUBNAND_CS:
		c.cs_low = true;
		c.pos = 0;
		c.bits = 0;
		c.in = 0;
		c.data = false;
		memset(c.cmd, 0, sizeof c.cmd);
		break;
	case STUBNAND_CLK:
		if (c.clk) {
			c.clk = false;
			if (c.bits >= 8u) {
				c.bits = 0;
				if (!c.data) {
					byte_in(c.in);
				}
				c.in = 0;
			}
		}
		break;
	case STUBNAND_IO0:
		c.io0_out = false;
		break;
	default:
		break;
	}
}

// While the clock is high: the bit for this clock. A single read sends the byte's bits from the top, a dual read two
// at a time, IO1 the higher
bool stubnand_rd(unsigned pin)
{
	unsigned b = c.bits;
	if (c.data && c.cmd[0] == 0x3Bu) {
		if (!c.io0_in) {
			return false;	// IO0 must have turned input before the data
		}
		unsigned sh = 8u - b;	// bits b-2, b-1 from the top
		return pin == STUBNAND_IO1 ? (c.out >> (sh + 1u)) & 1u : pin == STUBNAND_IO0 ? (c.out >> sh) & 1u : false;
	}
	if (pin != STUBNAND_IO1 || b == 0) {
		return false;
	}
	return (c.out >> (8u - b)) & 1u;
}

void stubnand_io0_input(bool input)
{
	c.io0_in = input;
}
