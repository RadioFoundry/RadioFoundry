// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A fake rfbus_t for the host tests: a register file a chip driver writes and reads, register 0 reading the chip ID
#ifndef RFBUS_FAKE_H
#define RFBUS_FAKE_H

#include <stdint.h>
#include <stdbool.h>
#include "rf/rfbus/rfbus.h"

typedef struct rfbus_fake rfbus_fake_t;
struct rfbus_fake {
	rfbus_t bus;			// first: a chip driver gets &x.bus
	uint16_t regs[256];		// what a read returns, and what a write leaves
	uint16_t id;			// register 0 reads this; a write to it doesn't change it
	unsigned id_after_resets;	// register 0 reads 0 until this many soft resets (0x8000 to register 0)
	// Optional: after a soft reset's release, register 0 reads settle_id until settle_ms of delay have passed
	uint32_t settle_ms;
	uint16_t settle_id;
	uint32_t released_at;		// the fake clock at the last release
	bool in_reset;
	// Optional: the value a read returns, from what the register file holds (lock and status bits)
	uint16_t (*read_hook)(rfbus_fake_t *b, uint8_t reg, uint16_t v);
	void *ctx;
};

void rfbus_fake_init(rfbus_fake_t *b, uint16_t id);

#endif
