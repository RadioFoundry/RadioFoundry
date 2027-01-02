// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// BK48xx shared low-level register primitives (bk48xx_io.h)
#include "bk48xx_io.h"
#include "rf/subaudio/subaudio.h"

#define DCS_HIGH_HALF	0x8000u

uint32_t bk48xx_io_write_freq_bus(rfbus_t *bus, uint32_t hz)
{
	uint32_t f = (hz + 5u) / 10u;
	rfbus_write(bus, BK48XX_REG_FREQ_LO, (uint16_t)(f & 0xFFFFu));
	rfbus_write(bus, BK48XX_REG_FREQ_HI, (uint16_t)(f >> 16));
	return f;
}

void bk48xx_io_dcs_bus(rfbus_t *bus, uint16_t code)
{
	uint32_t word = subaudio_dcs_word(code);
	rfbus_write(bus, BK48XX_REG_DCS_CODE, (uint16_t)(word & 0xFFFu));
	rfbus_write(bus, BK48XX_REG_DCS_CODE, (uint16_t)(DCS_HIGH_HALF | ((word >> 12) & 0xFFFu)));
}

void bk48xx_io_set_state(bk48xx_io_t *io, uint16_t state)
{
	if (state == BK48XX_STATE_IDLE) {
		state = io->idle;
	}
	if (state != io->idle && io->state != io->idle) {
		bk48xx_io_wr(io, BK48XX_REG_STATE, io->idle);
	}
	bk48xx_io_wr(io, BK48XX_REG_STATE, state);
}

bool bk48xx_sql_carrier(uint16_t r65, uint16_t r6a, uint16_t r67, bool wide)
{
	if ((r6a & 0xFFu) > (wide ? 120u : 140u)) {
		return false;
	}
	// 82.5 - 0.38 x raw in hundredths, one division: rounding 0.38 x raw first would let a noise 1 over the limit pass
	int32_t raw = (int32_t)(r67 & 0x1FFu);
	int32_t limit = (8250 - 38 * raw) / 100;
	if (limit > 45) {
		limit = 45;
	}
	int32_t floor = wide ? 39 : 41;
	if (limit < floor) {
		limit = floor;
	}
	return (int32_t)(r65 & 0xFFu) <= limit;
}

bool bk48xx_tone_found(uint16_t r0c, bk48xx_tone_t type)
{
	switch (type) {
	case BK48XX_TONE_CTCSS: return (r0c & (1u << 10)) != 0;
	case BK48XX_TONE_DCS: return (r0c & (1u << 14)) != 0;
	case BK48XX_TONE_DCS_INV: return (r0c & (1u << 15)) != 0;
	default: return true;
	}
}
