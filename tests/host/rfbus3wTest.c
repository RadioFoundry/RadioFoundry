// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The 3-wire bit-banged bus (drivers/rf/rfbus): frames on a model chip that samples the data line on each rising clock
// edge and answers reads on the falling ones, in each configuration a board can pick (normal or fast timing, either
// address format). Time moves only in the bus's waits, the worst case for a fast MCU. Each frame's waits are recorded
// in order and checked against the sequence the rfbus.h timing gives, and that timing's values are pinned below. A
// board passes hal_delay_us as delay_us and picks only fast, so a change to the shared timing fails here
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "../../drivers/rf/rfbus/rfbus.h"

static int failures;

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

#define MAX_WAITS	64u
#define NS(us)		((us) * 1000u)

// The timing every board runs: a write's half bits 1 us each, a reply bit's settle 4 us (at 1 us some radios read their
// chip ID wrong, #1753), the fast bus's address gap the BK4819 class's 1 us tNXT
_Static_assert(RFBUS_3W_BIT_US == 1u, "write half bit");
_Static_assert(RFBUS_3W_READ_BIT_US == 4u, "read settle");
_Static_assert(RFBUS_3W_READ_TURN_US == 2u, "read turn-around");
_Static_assert(RFBUS_3W_ADDR_GAP_US == 1u, "fast address gap");

static struct {
	bool cs, clk, data, driven;
	uint32_t now_ns;		// advanced by the waits only
	uint32_t waits[MAX_WAITS];	// this frame's waits in order (us)
	uint32_t n_waits;
	uint32_t bits, shift;		// rising edges and what they sampled, this frame
	uint32_t fall_ns, rise_ns;	// the last falling and rising clock edges
	uint32_t fall8_ns;		// the 8th bit's falling edge
	uint32_t gap_ns;		// from it to the 9th rising edge
	uint32_t low_min, low_max;	// clock low times of the bits the CPU drove and every high time, this frame
	uint32_t high_min, high_max;
	uint16_t reply;			// what the chip answers a read with
	uint32_t drive_ns;		// when the chip last changed the line, reading
	uint32_t settle_min, settle_max;	// from a change to the sample after it, bits 2-16 of a reply
	bool reading;
	bool fast;			// the bus under test is fast (rfbus_3w_pins_t.fast)
	bool lsb;			// the read flag is address bit 0 (rfbus_3w_attach_lsb), else bit 7
	uint32_t frames;
	uint32_t last;			// the last frame's 24 bits (a read's: the address only)
} m;

static void cs(bool v)
{
	if (!v && m.cs) {
		m.bits = 0;
		m.shift = 0;
		m.reading = false;
		m.gap_ns = 0;
		m.n_waits = 0;
		m.fall_ns = m.rise_ns = m.now_ns;	// bit 1's low time from the frame's start, not the last frame's edge
		m.low_min = m.high_min = m.settle_min = UINT32_MAX;
		m.low_max = m.high_max = m.settle_max = 0;
	} else if (v && !m.cs) {
		m.frames++;
		m.last = m.shift;
	}
	m.cs = v;
}

static void span(uint32_t *lo, uint32_t *hi, uint32_t ns)
{
	*lo = ns < *lo ? ns : *lo;
	*hi = ns > *hi ? ns : *hi;
}

static void clk(bool v)
{
	if (!m.cs) {
		if (v && !m.clk) {
			if (m.bits == 8) {
				m.gap_ns = m.now_ns - m.fall8_ns;
			}
			// The first reply bit's settle includes the turn-around; the others have only the clock low time
			if (m.reading && m.bits > 8) {
				span(&m.settle_min, &m.settle_max, m.now_ns - m.drive_ns);
			}
			if (!m.reading) {
				m.shift = m.shift << 1 | (m.data ? 1u : 0u);
				if (!m.fast || m.bits != 8) {	// fast: only the 9th low time, the address gap, waits
					span(&m.low_min, &m.low_max, m.now_ns - m.fall_ns);
				}
			}
			m.bits++;
			if (m.bits == 8 && (m.shift & (m.lsb ? 0x01u : 0x80u)) != 0) {
				m.reading = true;
			}
			m.rise_ns = m.now_ns;
		} else if (!v && m.clk) {
			if (m.bits == 8) {
				m.fall8_ns = m.now_ns;
			}
			span(&m.high_min, &m.high_max, m.now_ns - m.rise_ns);
			if (m.reading && m.bits >= 8 && m.bits < 24) {
				m.data = ((m.reply >> (23u - m.bits)) & 1u) != 0;	// the chip drives the next bit
				m.drive_ns = m.now_ns;
			}
			m.fall_ns = m.now_ns;
		}
	}
	m.clk = v;
}

static void data_out(bool v) { m.data = v; m.driven = true; }
static void data_release(void) { m.driven = false; }
static bool data_in(void) { return m.data; }

static void delay_us(uint32_t us)
{
	m.now_ns += NS(us);
	if (m.n_waits < MAX_WAITS) {
		m.waits[m.n_waits] = us;
	}
	m.n_waits++;
}

// The waits a frame must make, in order, from the rfbus.h timing
static uint32_t want[MAX_WAITS], n_want;

static void want_add(uint32_t us, uint32_t times)
{
	for (uint32_t i = 0; i < times && n_want < MAX_WAITS; i++) {
		want[n_want++] = us;
	}
}

static bool waits_are_wanted(void)
{
	if (m.n_waits != n_want) {
		return false;
	}
	for (uint32_t i = 0; i < n_want; i++) {
		if (m.waits[i] != want[i]) {
			return false;
		}
	}
	return true;
}

static void want_write(bool fast)
{
	n_want = 0;
	if (fast) {
		want_add(RFBUS_3W_ADDR_GAP_US, 1);
	} else {
		want_add(RFBUS_3W_BIT_US, 48);	// 24 bits, low and high
	}
}

static void want_read(bool fast)
{
	n_want = 0;
	if (!fast) {
		want_add(RFBUS_3W_BIT_US, 16);	// the address: 8 bits, low and high
	}
	want_add(RFBUS_3W_READ_TURN_US, 1);
	for (int i = 0; !fast && i < 16; i++) {
		want_add(RFBUS_3W_READ_BIT_US, 1);
		want_add(RFBUS_3W_BIT_US, 1);
	}
}

static void run(bool fast, bool lsb)
{
	rfbus_3w_pins_t pins = { cs, clk, data_out, data_release, data_in, delay_us, NULL, NULL, NULL, fast };
	rfbus_3w_t b;
	m.cs = true;
	m.frames = 0;
	m.lsb = lsb;
	m.fast = fast;
	if (lsb) {
		rfbus_3w_attach_lsb(&b, &pins);
	} else {
		rfbus_3w_attach(&b, &pins);
	}
	uint32_t addr = lsb ? 0x30u << 1 : 0x30u;

	rfbus_write(&b.bus, 0x30, 0xA5C3);
	CHECK(m.frames == 1);
	CHECK(m.last == (addr << 16 | 0xA5C3u));
	CHECK(b.bus.writes == 1);
	want_write(fast);
	CHECK(waits_are_wanted());
	// The fast bus leaves 1 us between the address's last falling edge and the next rising one (the BK4819 class's
	// tNXT); the normal bus holds every half bit of a write RFBUS_3W_BIT_US, the gap included
	if (fast) {
		CHECK(m.gap_ns == NS(RFBUS_3W_ADDR_GAP_US));
	} else {
		CHECK(m.gap_ns == NS(RFBUS_3W_BIT_US));
		CHECK(m.low_min == NS(RFBUS_3W_BIT_US) && m.low_max == NS(RFBUS_3W_BIT_US));
		CHECK(m.high_min == NS(RFBUS_3W_BIT_US) && m.high_max == NS(RFBUS_3W_BIT_US));
	}

	rfbus_write(&b.bus, 0xFF, 0x0001);	// a write never sets the read flag
	CHECK(m.frames == 2);
	CHECK(m.last == ((lsb ? 0x7Fu << 1 : 0x7Fu) << 16 | 0x0001u));

	m.reply = 0x5A3C;
	uint16_t v = rfbus_read(&b.bus, 0x44);
	CHECK(v == 0x5A3C);
	CHECK((m.last & 0xFFu) == (lsb ? (0x44u << 1 | 1u) : (0x44u | 0x80u)));
	CHECK(!m.driven);
	want_read(fast);
	CHECK(waits_are_wanted());
	CHECK(m.gap_ns == NS(RFBUS_3W_READ_TURN_US + (fast ? 0u : RFBUS_3W_READ_BIT_US)));
	if (fast) {
		// The fast bus waits only for the turn-around: no reply bit gets the normal bus's settle time
		CHECK(m.settle_max < NS(RFBUS_3W_READ_BIT_US));
	} else {
		// Each bit settles RFBUS_3W_READ_BIT_US before it is sampled: at 1 us some radios read their chip ID wrong
		// (#1753)
		CHECK(m.settle_min == NS(RFBUS_3W_READ_BIT_US) && m.settle_max == NS(RFBUS_3W_READ_BIT_US));
		CHECK(m.low_min == NS(RFBUS_3W_BIT_US) && m.low_max == NS(RFBUS_3W_BIT_US));	// the address
		CHECK(m.high_min == NS(RFBUS_3W_BIT_US) && m.high_max == NS(RFBUS_3W_BIT_US));
	}
}

int main(void)
{
	for (int fast = 0; fast < 2; fast++) {
		for (int lsb = 0; lsb < 2; lsb++) {
			run(fast != 0, lsb != 0);
		}
	}
	if (failures) {
		printf("rfbus3wTest: %d failures\n", failures);
		return 1;
	}
	printf("rfbus3wTest: all passed\n");
	return 0;
}
