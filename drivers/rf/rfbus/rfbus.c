// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RF chip register bus and its 3-wire bit-banged implementation (rfbus.h)
#include "rfbus.h"

#define READ_BIT	0x80u
#define BIT_US		1u	// clock low and high time, writing: the chip samples a level the CPU set
// Reading, the chip drives the line: it changes each bit on the falling edge and the CPU samples it on the rising one,
// so the low time is how long the chip's output has to settle, and that depends on the board (the line's capacitance
// and pull, the chip batch's drive). At 1 us some radios read the chip ID as 0x0008 and found no RF chips (#1753).
// That was the time once hal_delay_us() stopped folding the clock (#1439); before, each wait ran several microseconds
// and every radio read correctly. The high time is as long as the low, the shape that worked before, until a radio
// shows which edge the chip's output follows. Writes, most of the frames, keep BIT_US. A read frame holds the critical
// section about three times as long as a write (about 150 us): the ID and setup, and a few registers a status poll
#define READ_BIT_US	4u	// clock low and high time, reading
#define READ_TURN_US	2u	// after releasing the data line, before clocking the reply in (then READ_BIT_US low)
#define ADDR_GAP_US	1u	// fast: after the address's last falling edge, before the data's first rising one

void rfbus_write_table(rfbus_t *bus, const rfbus_regval_t *t, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		rfbus_write(bus, t[i].reg, t[i].val);
	}
}

static uint32_t enter(const rfbus_3w_pins_t *p)
{
	return p->crit_enter != NULL ? p->crit_enter() : 0;
}

static void leave(const rfbus_3w_pins_t *p, uint32_t s)
{
	if (p->crit_exit != NULL) {
		p->crit_exit(s);
	}
}

static void send_bits(const rfbus_3w_pins_t *p, uint32_t v, int n)
{
	for (int i = n - 1; i >= 0; i--) {
		p->clk(false);
		p->data_out(((v >> i) & 1u) != 0);
		if (!p->fast) {
			p->delay_us(BIT_US);
		}
		p->clk(true);	// sampled by the chip on this edge
		if (!p->fast) {
			p->delay_us(BIT_US);
		}
	}
}

// One frame; addr is the address byte as sent (the read flag already in it). Inlined into each frame format's pair, so
// the 7-bit format's code is what it was before the second format
static inline __attribute__((always_inline)) void write_frame(rfbus_t *bus, uint32_t addr, uint16_t val)
{
	const rfbus_3w_pins_t *p = ((rfbus_3w_t *)bus)->pins;
	uint32_t s = enter(p);
	p->cs(false);
	if (p->fast) {
		send_bits(p, addr, 8);
		p->clk(false);
		p->delay_us(ADDR_GAP_US);
		send_bits(p, val, 16);
	} else {
		send_bits(p, addr << 16 | val, 24);
	}
	p->clk(false);
	p->cs(true);
	leave(p, s);
}

static inline __attribute__((always_inline)) uint16_t read_frame(rfbus_t *bus, uint32_t addr)
{
	const rfbus_3w_pins_t *p = ((rfbus_3w_t *)bus)->pins;
	uint32_t s = enter(p);
	p->cs(false);
	send_bits(p, addr, 8);
	p->clk(false);
	p->data_release();
	p->delay_us(READ_TURN_US);
	uint16_t v = 0;
	for (int i = 0; i < 16; i++) {
		p->clk(false);
		if (!p->fast) {
			p->delay_us(READ_BIT_US);
		}
		p->clk(true);
		v = (uint16_t)((v << 1) | (p->data_in() ? 1u : 0u));	// read while the clock is high
		if (!p->fast) {
			p->delay_us(READ_BIT_US);
		}
	}
	p->clk(false);
	p->cs(true);
	leave(p, s);
	return v;
}

// Bit 7 of the address is the read flag: a write never sets it
static void write_3w(rfbus_t *bus, uint8_t reg, uint16_t val)
{
	write_frame(bus, reg & 0x7Fu, val);
}

static uint16_t read_3w(rfbus_t *bus, uint8_t reg)
{
	return read_frame(bus, (reg & 0x7Fu) | READ_BIT);
}

// Bit 0 of the address is the read flag, the register in bits 7..1
static void write_3w_lsb(rfbus_t *bus, uint8_t reg, uint16_t val)
{
	write_frame(bus, (reg & 0x7Fu) << 1, val);
}

static uint16_t read_3w_lsb(rfbus_t *bus, uint8_t reg)
{
	return read_frame(bus, (reg & 0x7Fu) << 1 | 1u);
}

void rfbus_3w_attach(rfbus_3w_t *b, const rfbus_3w_pins_t *pins)
{
	b->bus.write = write_3w;
	b->bus.read = read_3w;
	b->bus.delay_ms = pins->delay_ms;
	b->bus.writes = 0;
	b->pins = pins;
	pins->cs(true);		// lines idle: deselected, clock low
	pins->clk(false);
}

void rfbus_3w_attach_lsb(rfbus_3w_t *b, const rfbus_3w_pins_t *pins)
{
	rfbus_3w_attach(b, pins);
	b->bus.write = write_3w_lsb;
	b->bus.read = read_3w_lsb;
}
