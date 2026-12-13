// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// MD-9600 calibration as the RF code uses it (md9600.h; docs/spec/hardware-md9600.md 11, 19.8): the PA drive per power
// level and the squelch thresholds, on top of the row reader (cal_md9600.h). The layout is unverified, so the squelch
// rows count only when they look plausible: present and level 1 apart from level 9, else the noise reading stays
// unscaled. The PA rows are judged where they are used: a power level is refused only when its row holds no value at
// the frequency, or it would drive no harder than the level below. A bad point elsewhere in the band refuses nothing
// there (hardware-md9600.md 5.6).
#include "md9600.h"
#include "radio/pa_level.h"

// The factory PA rows, lowest first
static const md9600_cal_row_t pa_row[MD9600_FACTORY_PA_ROWS] = {
	MD9600_CAL_POWER_LOW, MD9600_CAL_POWER_MID_LOW, MD9600_CAL_POWER_MID, MD9600_CAL_POWER_HIGH,
};

// The ramp's ends: the drive where the PA's output reaches the exciter's leak, from one radio's sweep
static const uint16_t pa_floor[2] = { [MD9600_UHF] = 440, [MD9600_VHF] = 870 };

// The levels under the lowest row (1, 2.5 and 5 W): a part of that row's drive, per mille, the part closest to the
// power at every point swept (hardware-md9600.md 5.6). The rows carry each radio's PA, so the parts follow it
static const uint16_t low_part[2][MD9600_LOW_LEVELS] = {
	[MD9600_UHF] = { 645, 765, 890 },
	[MD9600_VHF] = { 875, 910, 945 },
};
// The low levels drive at least one stored count (16) per level over the ramp floor, where the PA's output turns on,
// so they stay apart and in order on a radio whose lowest row is low. The floor only bounds them from below (the
// power loop loses control under it); the drives themselves are parts of the radio's own row (radio/pa_level.h)
#define LOW_FLOOR_STEP	16u
// The turn-on moves with the PA as the rows do, so that bound is never over this part of the lowest row, per mille: VHF
// just above the highest turn-on seen (0.79 of the row, 137-174 MHz); UHF's floor is far under every row, so none
static const uint16_t floor_part[2] = { [MD9600_UHF] = 1000, [MD9600_VHF] = 800 };

// The floor where the lowest row is at hz: the band's, never over floor_part of that row
static uint16_t floor_of_row(uint8_t b, uint16_t row0)
{
	uint16_t f = pa_level_part(row0, floor_part[b]);
	return f < pa_floor[b] ? f : pa_floor[b];
}

static bool pa_ok(uint8_t band)
{
	for (uint8_t i = 0; i < md9600_cal_points(band); i++) {
		int32_t prev = 0;
		for (uint8_t l = 0; l < MD9600_FACTORY_PA_ROWS; l++) {
			int32_t v;
			if (!md9600_cal_row(pa_row[l], md9600_cal_point_hz(band, i), &v) || v <= prev) {
				return false;
			}
			prev = v;
		}
	}
	return true;
}

static bool sql_ok(uint8_t band)
{
	for (uint8_t i = 0; i < md9600_cal_points(band); i++) {
		int32_t l1, l9;
		if (!md9600_cal_row(MD9600_CAL_SQ1_OPEN, md9600_cal_point_hz(band, i), &l1) ||
		    !md9600_cal_row(MD9600_CAL_SQ9_OPEN, md9600_cal_point_hz(band, i), &l9) || l1 == l9) {
			return false;
		}
	}
	return true;
}

uint8_t md9600_cal_rf_rows(uint8_t band)
{
	int32_t v;
	uint8_t r = 0;
	if (md9600_cal_row(MD9600_CAL_RX_TUNE, md9600_cal_point_hz(band, 0), &v)) {
		r |= MD9600_CALOK_RX;
	}
	if (pa_ok(band)) {
		r |= MD9600_CALOK_PA;
	}
	if (sql_ok(band)) {
		r |= MD9600_CALOK_SQL;
	}
	return r;
}

static uint8_t band_of_hz(uint32_t hz)
{
	return hz < MD9600_BAND_SPLIT_HZ ? MD9600_VHF : MD9600_UHF;
}

static uint16_t x16(int32_t v)
{
	v *= 16;	// DAC values and 12-bit readings are the stored byte x 16
	return (uint16_t)(v < 0 ? 0 : v > 4095 ? 4095 : v);
}

bool md9600_cal_pa_row(uint32_t hz, uint8_t row, uint16_t *dac)
{
	int32_t v;
	if (row >= MD9600_FACTORY_PA_ROWS || !md9600_cal_row_near(pa_row[row], hz, &v)) {
		return false;
	}
	*dac = x16(v);
	return *dac != 0;
}

static uint16_t apc_clamp(uint16_t d)
{
	return d > MD9600_APC_MAX ? MD9600_APC_MAX : d;	// as the key-up plan: the output is flat well before it (5.6)
}

bool md9600_cal_apc(uint32_t hz, uint8_t power, uint16_t *dac)
{
	int32_t v;
	if (power >= MD9600_POWER_LEVELS || !md9600_cal_row(MD9600_CAL_RX_TUNE, hz, &v)) {
		return false;	// no factory block for this band: nothing says the radio was calibrated here
	}
	// Each level from 10 W up is its factory row: the rows carry each radio's own PA, which a fixed drive or step
	// can't (hardware-md9600.md 5.6). A row level must drive harder than the row below it; a low level, less than the
	// lowest row. Every level needs the lowest row here, so a band the factory never set up for transmit stays refused.
	// The order holds after the clamp to MD9600_APC_MAX, so no two levels send the same drive
	uint16_t row0;
	if (!md9600_cal_pa_row(hz, 0, &row0)) {
		return false;
	}
	if (power < MD9600_LOW_LEVELS) {
		uint8_t b = band_of_hz(hz);
		uint16_t d = pa_level_part(row0, low_part[b][power]);
		uint16_t min = (uint16_t)(floor_of_row(b, row0) + LOW_FLOOR_STEP * (power + 1u));
		*dac = apc_clamp(d > min ? d : min);
		return *dac < apc_clamp(row0);
	}
	uint8_t row = (uint8_t)(power - MD9600_LOW_LEVELS);
	uint16_t below = 0;
	if (!md9600_cal_pa_row(hz, row, dac) || (row != 0u && !md9600_cal_pa_row(hz, (uint8_t)(row - 1u), &below))) {
		return false;
	}
	*dac = apc_clamp(*dac);
	return *dac > apc_clamp(below);
}

uint16_t md9600_cal_apc_floor(uint32_t hz, uint16_t apc)
{
	uint8_t b = band_of_hz(hz);
	uint16_t row0, f = pa_floor[b];
	if (f >= apc && md9600_cal_pa_row(hz, 0, &row0)) {
		f = floor_of_row(b, row0);	// a drive under the band's floor: this radio's PA turns on lower (5.6)
	}
	return f < apc ? f : 0u;
}

bool md9600_cal_squelch(uint32_t hz, uint16_t *l1_open, uint16_t *l9_open)
{
	int32_t l1, l9;
	if (!sql_ok(band_of_hz(hz)) || !md9600_cal_row(MD9600_CAL_SQ1_OPEN, hz, &l1) ||
	    !md9600_cal_row(MD9600_CAL_SQ9_OPEN, hz, &l9)) {
		return false;
	}
	*l1_open = x16(l1);	// the thresholds are 8-bit readings: the 12-bit average >> 4 (unverified)
	*l9_open = x16(l9);
	return *l1_open != *l9_open;
}
