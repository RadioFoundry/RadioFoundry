// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// An RF chip's register bus: 8-bit register address, 16-bit values. The chip drivers (BK4819, FD6818, AT1141 and the
// like) take an rfbus_t and never see the wires; a board gives each chip one, usually an rfbus_3w_t.
//
// rfbus_3w_t is the 3-wire serial bus these chips share, bit-banged: an enable per chip (low = selected), clock and a
// bidirectional data line; 8-bit address (bit 7 = read, or bit 0 with rfbus_3w_attach_lsb), then 16 data bits, MSB
// first, data changed while the clock is low and sampled on the rising edge. Each frame runs inside the board's
// critical section so an interrupt can use the bus too; crit_enter / crit_exit may be NULL where nothing else touches
// it.
#ifndef RFBUS_H
#define RFBUS_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct rfbus rfbus_t;

struct rfbus {
	void (*write)(rfbus_t *bus, uint8_t reg, uint16_t val);
	uint16_t (*read)(rfbus_t *bus, uint8_t reg);
	void (*delay_ms)(uint32_t ms);	// init and resets only; NULL = no wait
	uint32_t writes;		// frames written (diagnostics)
};

typedef struct {
	uint8_t reg;
	uint16_t val;
} rfbus_regval_t;

static inline void rfbus_write(rfbus_t *bus, uint8_t reg, uint16_t val)
{
	bus->write(bus, reg, val);
	bus->writes++;
}

static inline uint16_t rfbus_read(rfbus_t *bus, uint8_t reg)
{
	return bus->read(bus, reg);
}

static inline void rfbus_delay_ms(rfbus_t *bus, uint32_t ms)
{
	if (bus->delay_ms != NULL) {
		bus->delay_ms(ms);
	}
}

void rfbus_write_table(rfbus_t *bus, const rfbus_regval_t *t, size_t n);

#define RFBUS_REG_PAGE	0x7F	// the page select of the chips that have pages (the FD6818 family)

// The debug link's CHIP_REG (debuglink.md 3.24) for a chip on this bus: registers 0x00-0x7F, 16 bits, one frame each.
// paged: the chip has pages and its driver works on page 0, so a write to RFBUS_REG_PAGE is refused. False for a
// NULL bus (not attached yet) or anything out of range. No driver follows a write: its next set-up overwrites the value
bool rfbus_chip_reg(rfbus_t *bus, uint8_t reg, uint32_t *val, bool write, bool paged);

// ---- The 3-wire bit-banged bus ----

// Its timing. A board picks it only with rfbus_3w_pins_t.fast (then just the address gap and the read turn-around) and
// passes its plain microsecond wait as delay_us, never a scaled one, so every board's bus runs these numbers
#define RFBUS_3W_BIT_US		1u	// clock low and high time, writing: the chip samples a level the CPU set
// Reading, the chip changes the line on the falling edge, and how long its output takes to settle depends on the
// board. At 1 us some radios read their chip ID as 0x0008 (#1753); 4 us gives each bit more than it had before #1439
#define RFBUS_3W_READ_BIT_US	4u	// clock low time, reading (high: RFBUS_3W_BIT_US); a read frame waits 98 us
#define RFBUS_3W_READ_TURN_US	2u	// after releasing the data line, before the reply's first bit (then the low time)
#define RFBUS_3W_ADDR_GAP_US	1u	// fast: after the address's last falling edge, before the data's first rising one

typedef struct {
	void (*cs)(bool level);		// this chip's enable (low = selected)
	void (*clk)(bool level);
	void (*data_out)(bool level);	// drive the data pin (makes it an output)
	void (*data_release)(void);	// data pin to input
	bool (*data_in)(void);
	void (*delay_us)(uint32_t us);
	uint32_t (*crit_enter)(void);	// optional
	void (*crit_exit)(uint32_t saved);
	void (*delay_ms)(uint32_t ms);	// init only
	// No 1 us wait per half bit, only the 1 us after the address (BK4819 class: SCK to 8 MHz, 25 ns high and low,
	// 1 us from the address's last falling edge to the next rising one). The pin writes alone make each half bit
	// longer than 25 ns; a bus whose chips or wiring weren't checked at that speed leaves it false
	bool fast;
} rfbus_3w_pins_t;

typedef struct {
	rfbus_t bus;			// first: a chip driver gets &x.bus
	const rfbus_3w_pins_t *pins;
} rfbus_3w_t;

void rfbus_3w_attach(rfbus_3w_t *b, const rfbus_3w_pins_t *pins);
// The same wires and timing, the other address format: register in bits 7..1, bit 0 = read (the WX4818N class). Two
// rfbus_3w_t on the same pins may differ only in this, so a probe can try each format on one chip
void rfbus_3w_attach_lsb(rfbus_3w_t *b, const rfbus_3w_pins_t *pins);

#endif
