// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV: frequency plans computed outside the RF chips: the air band LO
// and the PA5 device's trims from the calibration. Pure, so the host tests check them;
// radio_d578uv.c applies them.
#ifndef D578UV_RF_PLAN_H
#define D578UV_RF_PLAN_H

#include <stdbool.h>
#include <stdint.h>
#include "rf/cal_curve/cal_curve.h"

// --- The model, by the name the update mode answers with ("D578UV", "D578UVA": the standard models; "D578UV2",
// "578UV2A": the PLUS). The name lies in the update mode's own flash, which no install writes. The models' receivers
// have different first IFs, and nothing on the RF bus or in the calibration tells them apart ---
typedef enum { D578UV_MODEL_UNKNOWN, D578UV_MODEL_STANDARD, D578UV_MODEL_PLUS } d578uv_model_t;
#define D578UV_NAME_MAX		8u	// the longest name and its NUL

// The model named in n bytes at p, the name to name[]. A name starts a string: after any printable character it is part
// of other text ("AT-D578UV"), which names no model. UNKNOWN with "" when none is found, with "??" for names of both models
static inline d578uv_model_t d578uv_model_find(const uint8_t *p, uint32_t n, char name[D578UV_NAME_MAX])
{
	d578uv_model_t found = D578UV_MODEL_UNKNOWN;
	name[0] = '\0';
	for (uint32_t i = 0; i + 6u <= n; i++) {
		if (p[i] != '5' || p[i + 1u] != '7' || p[i + 2u] != '8' || p[i + 3u] != 'U' || p[i + 4u] != 'V') {
			continue;
		}
		uint32_t from = i > 0 && p[i - 1u] == 'D' ? i - 1u : i, k = 0;
		if (from > 0 && p[from - 1u] >= ' ' && p[from - 1u] <= '~') {
			continue;
		}
		uint32_t end = i + 5u;
		bool plus = p[end] == '2';
		end += plus ? 1u : 0u;
		end += end < n && p[end] == 'A' ? 1u : 0u;
		// The name ends in a NUL, or runs straight into its version ("578UV2AV100" on an AT32 PLUS)
		bool version = end + 1u < n && p[end] == 'V' && p[end + 1u] >= '0' && p[end + 1u] <= '9';
		if (end >= n || (p[end] != '\0' && !version)) {
			continue;	// a longer word: not the name
		}
		d578uv_model_t m = plus ? D578UV_MODEL_PLUS : D578UV_MODEL_STANDARD;
		if (found != D578UV_MODEL_UNKNOWN) {
			if (m != found) {
				name[0] = name[1] = '?';
				name[2] = '\0';
				return D578UV_MODEL_UNKNOWN;
			}
			continue;
		}
		for (; from + k < end && k < D578UV_NAME_MAX - 1u; k++) {
			name[k] = (char)p[from + k];
		}
		name[k] = '\0';
		found = m;
	}
	return found;
}

// The model a side is set up for: the one named, else by the RF chips. A QA4818N behind a WX4818N LO then counts as a
// PLUS (one such radio, a PLUS, heard nothing at the other models' IFs), any other side as a standard model
static inline d578uv_model_t side_model(d578uv_model_t named, bool trx_wx, bool lo_wx)
{
	return named != D578UV_MODEL_UNKNOWN ? named : !trx_wx && lo_wx ? D578UV_MODEL_PLUS : D578UV_MODEL_STANDARD;
}

// --- The first IF of a side (0 side A, 1 side B). The PLUS has 49.95 / 46.35 MHz whatever its RF chips; the standard
// models have 38.85 / 38.55 MHz with a QA4818N transceiver and the PLUS's with a WX4818N. A WX4818N on side B whose
// revision code (0x51) reads 3 takes 49.65 MHz. model: side_model's ---
#define IF_A_HZ			38850000u
#define IF_B_HZ			38550000u
#define IF_A_HIGH_HZ		49950000u
#define IF_B_HIGH_HZ		46350000u
#define IF_B_REV3_HZ		49650000u

static inline uint32_t rx_if_hz(d578uv_model_t model, uint8_t side, bool trx_wx, bool rev3)
{
	bool high = trx_wx || model == D578UV_MODEL_PLUS;
	if (side == 0) {
		return high ? IF_A_HIGH_HZ : IF_A_HZ;
	}
	return !high ? IF_B_HZ : trx_wx && rev3 ? IF_B_REV3_HZ : IF_B_HIGH_HZ;
}

// --- A QA4818N transceiver's values by model, for the channel at hz: 0x49, the VCO sub-band the side receives its IF
// in, and 0x13 on an analog and a digital channel. The PLUS's side A IF lies in sub-band 6. The PLUS with the AT32
// (at32) has its own 0x13. model: side_model's, so the values go with the IF ---
typedef struct {
	uint16_t r49, r13, r13_digital;
	uint8_t if_subband;
} d578uv_qa_set_t;

static inline d578uv_qa_set_t qa_set(d578uv_model_t model, uint8_t side, uint32_t hz, bool at32)
{
	d578uv_qa_set_t s = { 0x26AC, 0x0396, 0x0375, 7 };
	if (model == D578UV_MODEL_PLUS) {
		s.r49 = 0x29AA;
		s.if_subband = side == 0 ? 6 : 7;
		if (at32) {
			s.r13 = hz >= 400000000u ? 0x0376 : 0x0396;
			s.r13_digital = 0x0376;
		}
	}
	return s;
}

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

// --- PA5 device trims: each from three calibration bytes (rf/cal_curve). Frequencies are in 10 Hz units here ---
// UHF: 400-520 MHz in 10 MHz cells. VHF: 136-174 MHz in 1 MHz cells, then 220-225 MHz (cells 39-44); p1 is the
// value at 174 MHz, p2 at 225 MHz. Air band: TRIM_AM
#define TRIM_UHF	((trim_shape_t){ 6, 12, 6, 6, false })
#define TRIM_VHF	((trim_shape_t){ 38, 44, 38, 51, true })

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

// The PA DAC word (12 bits) for power level 0-3: the factory value for that level and frequency (8 bits) x16, every
// level, so each one carries its factory calibration. 0 where the factory value is 0 (no transmission)
static inline uint16_t pa_drive(uint8_t level, uint8_t factory)
{
	return level > 3u ? 0u : (uint16_t)(factory * 16u);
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
