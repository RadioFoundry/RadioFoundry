// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FD6818 register map access (fd6818_io.h)
#include "fd6818_io.h"

const fd6818_subband_t fd6818_subbands[FD6818_SUBBANDS] = {
	{ 0x1000, 0x9D8A, 0x1F50, 0x22F2, 0x38D0 },
	{ 0x1000, 0xEC4F, 0x1F30, 0x92F2, 0x375C },
	{ 0x1001, 0x3B14, 0x1F48, 0x32F2, 0x37D0 },
	{ 0x1001, 0xD89E, 0x1F28, 0xA2F2, 0x366C },
	{ 0x1002, 0x7627, 0x1F44, 0x42F2, 0x36D0 },
	{ 0x1003, 0xB13B, 0x1F24, 0xB2F2, 0x355C },
	{ 0x1004, 0xEC4F, 0x1F42, 0x52F2, 0x35D0 },
	{ 0x1007, 0x6276, 0x1F22, 0xC2F2, 0x345C },
	{ 0x1009, 0xD89E, 0x1F41, 0x62F2, 0x34DA },
};

void fd6818_io_attach(fd6818_io_t *io, rfbus_t *bus)
{
	io->bus = bus;
	io->page = 0;
	io->page1_or = 0;
}

static uint8_t addr(const fd6818_io_t *io, uint8_t reg)
{
	return io->page != 0 ? (uint8_t)(reg | io->page1_or) : reg;
}

void fd6818_io_wr(fd6818_io_t *io, uint8_t reg, uint16_t val)
{
	if (reg == FD6818_REG_PAGE) {
		io->page = (uint8_t)val;
		rfbus_write(io->bus, reg, val);
		return;
	}
	rfbus_write(io->bus, addr(io, reg), val);
}

uint16_t fd6818_io_rd(fd6818_io_t *io, uint8_t reg)
{
	return rfbus_read(io->bus, addr(io, reg));
}

void fd6818_io_table(fd6818_io_t *io, const rfbus_regval_t *t, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		fd6818_io_wr(io, t[i].reg, t[i].val);
	}
}

void fd6818_io_page(fd6818_io_t *io, uint8_t page)
{
	fd6818_io_wr(io, FD6818_REG_PAGE, page);
}

void fd6818_io_reset(fd6818_io_t *io)
{
	fd6818_io_wr(io, FD6818_REG_RESET, 0x8000);
	fd6818_io_wr(io, FD6818_REG_RESET, 0x0000);
}

uint16_t fd6818_io_reg(fd6818_io_t *io, uint8_t pg, uint8_t reg, uint16_t val, bool write)
{
	uint8_t was = io->page;
	if (pg != was) {
		fd6818_io_page(io, pg);
	}
	if (write) {
		fd6818_io_wr(io, reg, val);
	}
	uint16_t v = fd6818_io_rd(io, reg);
	if (pg != was) {
		fd6818_io_page(io, was);
	}
	return v;
}

void fd6818_io_cal(fd6818_io_t *io, uint16_t from, uint16_t to, uint32_t wait_ms)
{
	fd6818_io_wr(io, FD6818_REG_STATE, FD6818_STATE_CAL);
	fd6818_io_wr(io, FD6818_REG_CAL, from);
	fd6818_io_wr(io, FD6818_REG_CAL, to);
	rfbus_delay_ms(io->bus, wait_ms);
	fd6818_io_wr(io, FD6818_REG_STATE, FD6818_STATE_IDLE);
}

void fd6818_io_gpio(fd6818_io_t *io, uint16_t *shadow, uint16_t mask, uint16_t val)
{
	uint16_t g = (uint16_t)((*shadow & ~mask) | (val & mask));
	if (g == *shadow) {
		return;
	}
	*shadow = g;
	// A caller on another task can come in between a page-1 block's writes (the caller's bus lock keeps these
	// three together)
	uint8_t was = io->page;
	if (was != 0) {
		fd6818_io_page(io, 0);
	}
	fd6818_io_wr(io, FD6818_REG_GPIO_OUT, g);
	if (was != 0) {
		fd6818_io_page(io, was);
	}
}

void fd6818_io_freq(fd6818_io_t *io, uint32_t word)
{
	fd6818_io_wr(io, FD6818_REG_FREQ_LO, (uint16_t)(word & 0xFFFFu));
	fd6818_io_wr(io, FD6818_REG_FREQ_HI, (uint16_t)(word >> 16));
}

void fd6818_io_dcs(fd6818_io_t *io, uint32_t word)
{
	fd6818_io_wr(io, FD6818_REG_DCS, (uint16_t)(word & 0xFFFu));
	fd6818_io_wr(io, FD6818_REG_DCS, (uint16_t)(0x8000u | ((word >> 12) & 0x7FFu)));
}
