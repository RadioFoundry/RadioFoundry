// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A fake rfbus_t (rfbus_fake.h)
#include <string.h>
#include "rfbus_fake.h"

static uint32_t fake_ms;	// the delays so far: the clock settle_ms counts on

static void bus_write(rfbus_t *bus, uint8_t reg, uint16_t val)
{
	rfbus_fake_t *b = (rfbus_fake_t *)bus;
	if (reg == 0x00) {
		if (val == 0x8000u && b->id_after_resets > 0) {
			b->id_after_resets--;
		}
		if (val & 0x8000u) {
			b->in_reset = true;
		} else if (b->in_reset) {
			b->in_reset = false;
			b->released_at = fake_ms;
		}
		return;
	}
	b->regs[reg] = val;
}

static uint16_t bus_read(rfbus_t *bus, uint8_t reg)
{
	rfbus_fake_t *b = (rfbus_fake_t *)bus;
	uint16_t v = reg == 0x00 ? (b->id_after_resets == 0 ? b->id : 0x0000u) : b->regs[reg];
	if (reg == 0x00 && b->settle_ms != 0 && (b->in_reset || fake_ms - b->released_at < b->settle_ms)) {
		v = b->settle_id;
	}
	if (b->read_hook != NULL) {
		v = b->read_hook(b, reg, v);
	}
	return v;
}

static void bus_delay(uint32_t ms)
{
	fake_ms += ms;
}

void rfbus_fake_init(rfbus_fake_t *b, uint16_t id)
{
	memset(b, 0, sizeof *b);
	b->bus.write = bus_write;
	b->bus.read = bus_read;
	b->bus.delay_ms = bus_delay;
	b->id = id;
}
