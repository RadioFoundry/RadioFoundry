// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV: frequency plans computed outside the RF chips: the air band LO
// and the PA5 device's trims from the calibration. Pure, so the host tests check them;
// radio_d578uv.c applies them.
#ifndef D578UV_RF_PLAN_H
#define D578UV_RF_PLAN_H

#include <stdbool.h>
#include <stdint.h>

// --- Air band: chip 3's LO for the KTMicro receiver's 29.25 MHz IF ---
// The radio's "AM Offset" menu setting puts the LO 29.25 MHz below the signal (its default) or above it. Below keeps
// the LO (78.75-107.75 MHz for 108-137 MHz) clear of the air band itself. The VCO sub-band by the LO: 3 at or above 140
// MHz, 4 at or above 85 MHz, else 5
#define AM_IF_HZ		29250000u

static inline uint32_t am_lo_hz(uint32_t hz, bool below)
{
	return below ? hz - AM_IF_HZ : hz + AM_IF_HZ;
}

static inline uint8_t am_lo_subband(uint32_t lo_hz)
{
	return lo_hz >= 140000000u ? 3u : lo_hz >= 85000000u ? 4u : 5u;
}

// --- PA5 device trims. Each trim is interpolated from three calibration bytes p0, p1, p2 into a table of byte
// cells, then a frequency's value between two cells. Steps are signed divisions truncated toward zero, cells wrap
// modulo 256, and the fraction is taken of the difference as an unsigned 16-bit value (so a falling table doesn't
// interpolate downward). Frequencies are in 10 Hz units here ---
typedef struct {
	uint8_t mid, end;	// cells of p1 and p2 (p0 is cell 0)
	uint8_t div1, div2;	// the two segments' divisors
	bool down;		// the second segment is filled down from p2, not up from p1
} trim_shape_t;

// UHF: 400-520 MHz in 10 MHz cells. VHF: 136-174 MHz in 1 MHz cells, then 220-225 MHz (cells 39-44); p1 is the
// value at 174 MHz, p2 at 225 MHz. Air band: 108-145 MHz in 1 MHz cells, p1 at 127 MHz
#define TRIM_UHF	((trim_shape_t){ 6, 12, 6, 6, false })
#define TRIM_VHF	((trim_shape_t){ 38, 44, 38, 51, true })
#define TRIM_AM		((trim_shape_t){ 19, 37, 19, 18, true })

static inline uint8_t trim_cell(trim_shape_t sh, const uint8_t p[3], uint8_t i)
{
	if (i <= sh.mid) {
		if (i == sh.mid) {
			return p[1];
		}
		int s1 = ((int)p[1] - (int)p[0]) / (int)sh.div1;
		return (uint8_t)(p[0] + i * s1);
	}
	int s2 = ((int)p[2] - (int)p[1]) / (int)sh.div2;
	if (i >= sh.end) {
		return p[2];
	}
	return sh.down ? (uint8_t)(p[2] - (sh.end - i) * s2) : (uint8_t)(p[1] + (i - sh.mid) * s2);
}

// Cell i plus m tenths of the way to cell i + 1, in unsigned arithmetic
static inline uint8_t trim_between(trim_shape_t sh, const uint8_t p[3], uint8_t i, uint8_t m)
{
	uint8_t a = trim_cell(sh, p, i), b = trim_cell(sh, p, (uint8_t)(i + 1u));
	uint16_t diff = (uint16_t)((int)b - (int)a);
	return (uint8_t)(a + (uint16_t)(diff * m) / 10u);
}

#define F10(mhz)	((uint32_t)(mhz) * 100000u)	// MHz in 10 Hz units

// Register 0xA's value for side A at f (10 Hz units) from the band's block bytes 0x0A..0x0C (register 0xC uses the
// same lookup with bytes 0x0D..0x0F)
static inline uint8_t trim_lookup(const uint8_t p[3], uint32_t f, bool vhf220)
{
	if (f > F10(300)) {
		uint32_t d = f - F10(400);
		uint8_t i = (uint8_t)(d / 1000000u), m = (uint8_t)((uint8_t)(d / 100000u) % 10u);
		return i < 12u ? trim_between(TRIM_UHF, p, i, m) : p[2];
	}
	uint32_t d = f - (vhf220 ? F10(220) : F10(136));
	uint8_t i = (uint8_t)(d / 100000u), m = (uint8_t)((uint8_t)(d / 10000u) % 10u);
	if (vhf220) {
		return i < 5u ? trim_between(TRIM_VHF, p, (uint8_t)(39u + i), m) : p[2];
	}
	return i < 38u ? trim_between(TRIM_VHF, p, i, m) : trim_cell(TRIM_VHF, p, 38);
}

// Register 0xC in AM, from the UHF block's bytes 0x1B..0x1D
static inline uint8_t trim_am(const uint8_t p[3], uint32_t f)
{
	uint32_t d = f - F10(108);
	uint8_t i = (uint8_t)(d / 100000u), m = (uint8_t)((uint8_t)(d / 10000u) % 10u);
	return i < 37u ? trim_between(TRIM_AM, p, i, m) : p[2];
}

// Register 4 at a TX start: power level 0-3 (Low..Turbo); turbo takes the band's block byte 0x16
static inline uint8_t trim_tx(uint32_t f, uint8_t level, uint8_t uhf_16, uint8_t vhf_16)
{
	if (f >= F10(300)) {
		return level <= 1u ? 0x78u : level == 2u ? 0x82u : uhf_16;
	}
	return level <= 2u ? 0x78u : vhf_16;
}

// Whether the factory calibrated the PA for 220-225 MHz: the power table's six 220 cells (cells 39-44) of the Low and Mid
// rows (the only levels used there). A radio built without the 220 band leaves them all one value per row (measured on
// one: 2A and 48 throughout, beside 2 m rows that change every MHz), or 0; a calibrated row changes over the band
static inline bool pa_220_calibrated(const uint8_t low[6], const uint8_t mid[6])
{
	bool low_flat = true, mid_flat = true;
	for (int i = 0; i < 6; i++) {
		if (low[i] == 0 || mid[i] == 0) {
			return false;
		}
		low_flat = low_flat && low[i] == low[0];
		mid_flat = mid_flat && mid[i] == mid[0];
	}
	return !low_flat || !mid_flat;
}

// The PA DAC word (12 bits) for power level 0-3 from the factory value for that level and frequency (8 bits, 0 = none),
// as measured with a wattmeter: the factory rows put out 1.5-2 times their ratings. The lowest level follows the
// absolute drive at the bottom of the PA's curve, so it is a measured word at the band's reference frequency (the
// power table's reference cell, where the factory value equals the level's base) plus the factory's offset from that
// cell (factory - base, x16): that held the power within 0.6 dB on VHF and 2.7 dB on UHF, where the word alone moved
// 4.3 and 12.1 dB (relative, at 1 W into the SDR bench). The others are the factory value scaled, which holds the
// measured power to 0.5 dB. 0 where the factory value is 0
static inline uint16_t pa_drive(bool uhf, uint8_t level, uint8_t factory, uint8_t base)
{
	static const uint16_t low[2] = { 304u, 316u };			// VHF, UHF: 1 W at the reference frequency
	static const uint16_t scale[2][3] = { { 865u, 890u, 800u },	// VHF 10, 25, 50 W, per mille of the factory
					      { 865u, 883u, 894u } };	// UHF 10, 25, 45 W
	if (factory == 0 || level > 3u) {
		return 0;
	}
	if (level == 0) {
		int32_t d = (int32_t)low[uhf] + 16 * ((int32_t)factory - base);
		return (uint16_t)(d < 16 ? 16 : d);
	}
	return (uint16_t)(((uint32_t)factory * 16u * scale[uhf][level - 1u] + 500u) / 1000u);
}

// --- The DMR modulator's gain by frequency. The VCO's modulation sensitivity changes across a band, so the
// calibration holds a gain word per band and three gain points per band (Q11, 2048 = 1.0): UHF at 400, 460 and 520
// MHz, VHF at 136, 174 and 225 MHz (the last segment also covers 200-300 MHz). Between points the gain is linear in
// whole MHz (the MHz truncated, the result rounded down); below the first point it holds, past the last it goes
// on. The modulator gets word x point / 2048, then x scale / 1000: the calibration's chain puts the outer
// symbols a few percent under 1944 Hz, and scale (per band, measured) brings them to it ---
#define MOD_SCALE_UHF		1033u
#define MOD_SCALE_VHF		1042u

static inline uint16_t mod_gain_at(uint16_t word, const uint16_t g[3], bool uhf, uint32_t hz)
{
	static const uint16_t at[2][3] = { { 136u, 174u, 225u }, { 400u, 460u, 520u } };
	const uint16_t *p = at[uhf];
	int32_t mhz = (int32_t)(hz / 1000000u), v;
	if (mhz <= p[0]) {
		v = g[0];
	} else {
		uint8_t k = mhz < p[1] ? 0u : 1u;
		int32_t num = ((int32_t)g[k + 1u] - g[k]) * (mhz - p[k]), den = p[k + 1u] - p[k];
		v = g[k] + num / den - (num % den < 0 ? 1 : 0);	// floor, also for a falling segment
	}
	if (v <= 0) {
		return 0;
	}
	uint64_t m = (uint64_t)word * (uint32_t)v * (uhf ? MOD_SCALE_UHF : MOD_SCALE_VHF);
	m = (m + 1024000u) / 2048000u;
	return m > 0xFFFFu ? 0xFFFFu : (uint16_t)m;
}

#endif
