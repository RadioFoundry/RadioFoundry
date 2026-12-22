// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-88 factory calibration, the "TUNE" page: PA drive, RX front-end tuning, TX center
// and modulation, TX switching delays, squelch thresholds. Each SoC has its own page, in the layout of
// hardware-db25d.md 6.
//
// Two copies exist, one in NAND and one in program flash. The higher save counter wins, and nothing is ever written
// back. The chosen page is copied into RAM, so the lookups below cost no flash access. Only the
// NAND copy's header is read before the choice.
#include <string.h>
#include "gd88_cal.h"
#include "radio/cal_curve.h"
#include "radio/radio_squelch.h"

#define OFF_RX_TUNE		0x02Cu
#define OFF_TX_CENTER		0x43Fu		// VHF half only, used for both bands
// The factory's two power rows: at 445 MHz 0x045 gave about 5.6 W, 0x056 about 2.1 W
#define OFF_PA_HIGH		0x045u		// power level 1 of the factory set-up
#define OFF_PA_LOW		0x056u		// every other level
#define OFF_MOD			0x067u		// (u8, u8) pairs, the first byte used
#define OFF_MAIN_PA		0x09Bu		// u8 per point: an FD6818-family main chip's PA gain
#define OFF_TX_DELAY		0x0AEu		// (u16 on, u16 off) pairs in us
#define OFF_SQUELCH		0x0CFu		// 8 segments x 9 levels x u16
#define HALF			0x400u		// the VHF half
#define HEADER_LEN		8u		// "TUNE" and the save counter

#define VHF_BELOW_HZ		280000000u
#define TX_DELAY_MAX_US		GD88_CAL_TX_DELAY_MAX_US	// a larger value counts as 0
#define DAC_MAX			4095u
#define SQUELCH_LEVEL0_DB	136u

static const uint32_t points_uhf[GD88_CAL_POINTS] = {
	403175000, 414175000, 425175000, 436625000, 447775000, 458775000, 469825000, 478825000,
};
static const uint32_t points_vhf[GD88_CAL_POINTS] = {
	136125000, 142125000, 146125000, 152125000, 156125000, 162125000, 166125000, 173125000,
};
// Upper edges of squelch segments 1..7; segment 8 is everything above
static const uint32_t segments_uhf[GD88_CAL_POINTS - 1] = {
	410000000, 420000000, 430000000, 440000000, 450000000, 460000000, 470000000,
};
static const uint32_t segments_vhf[GD88_CAL_POINTS - 1] = {
	142000000, 146000000, 152000000, 156000000, 162000000, 166000000, 173000000,
};

static uint8_t page[GD88_CAL_LEN];
static bool valid;
static gd88_cal_source_t source;
static uint32_t counter;

static uint16_t rd16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool tagged(const uint8_t *p)
{
	return p != NULL && memcmp(p, "TUNE", 4) == 0;
}

gd88_cal_source_t gd88_cal_choose(const uint8_t *flash_copy, const uint8_t *nand_copy)
{
	bool f = tagged(flash_copy), n = tagged(nand_copy);
	if (f && n) {
		// Equal counters mean the same save, so either copy will do
		return rd32(flash_copy + 4) > rd32(nand_copy + 4) ? GD88_CAL_FLASH : GD88_CAL_NAND;
	}
	return f ? GD88_CAL_FLASH : n ? GD88_CAL_NAND : GD88_CAL_NONE;
}

bool gd88_cal_load(const uint8_t *flash_copy, gd88_cal_read_fn nand_read)
{
	uint8_t header[HEADER_LEN];
	bool nand = nand_read != NULL && nand_read(GD88_CAL_NAND_ADDR, header, sizeof(header));
	source = gd88_cal_choose(flash_copy, nand ? header : NULL);
	// The NAND page goes straight into RAM; if it can't be read whole, the flash copy if there is one
	if (source == GD88_CAL_NAND && !(nand_read(GD88_CAL_NAND_ADDR, page, GD88_CAL_LEN) && tagged(page))) {
		source = tagged(flash_copy) ? GD88_CAL_FLASH : GD88_CAL_NONE;
	}
	if (source == GD88_CAL_FLASH) {
		memcpy(page, flash_copy, GD88_CAL_LEN);
	}
	valid = source != GD88_CAL_NONE;
	counter = valid ? rd32(page + 4) : 0;
	return valid;
}

bool gd88_cal_valid(void)
{
	return valid;
}

gd88_cal_source_t gd88_cal_source(void)
{
	return source;
}

uint32_t gd88_cal_counter(void)
{
	return counter;
}

static bool is_vhf(uint32_t hz)
{
	return hz < VHF_BELOW_HZ;
}

// The page's half for hz plus off
static const uint8_t *at(uint32_t hz, uint32_t off)
{
	return page + off + (is_vhf(hz) ? HALF : 0);
}

// Value at point p (0-based) of a per-point table whose entries are size bytes (the first u16 of each entry)
static int32_t entry(const uint8_t *table, uint8_t p, uint8_t size, bool byte)
{
	const uint8_t *e = table + 1 + (uint32_t)size * p;
	return byte ? e[0] : rd16(e);
}

// Flat at and below point 1, linear between the two points around hz, rounded half up; point 8 above point 8
static int32_t interpolate(uint32_t hz, const uint8_t *table, uint8_t size, bool byte)
{
	int32_t v[GD88_CAL_POINTS];
	for (uint8_t p = 0; p < GD88_CAL_POINTS; p++) {
		v[p] = entry(table, p, size, byte);
	}
	return cal_curve_at(is_vhf(hz) ? points_vhf : points_uhf, v, GD88_CAL_POINTS, hz, CAL_CURVE_ROUND);
}

uint16_t gd88_cal_pa(uint32_t hz, bool high)
{
	if (!valid) {
		return 0;
	}
	int32_t v = interpolate(hz, at(hz, high ? OFF_PA_HIGH : OFF_PA_LOW), 2, false);
	// 0 or an erased 0xFFFF is no calibration; anything above the DAC's range isn't one either
	return v > 0 && v <= (int32_t)DAC_MAX ? (uint16_t)v : 0;
}

// The power levels, [VHF, UHF], per mille along the page's rows at each calibration point. From drive sweeps on the SDR
// bench at every point through its calibrated TX path, each level read off the measured curve, then set by a held key
// (within 0.5 dB). Each level is the drive for its power at that point (100 mW, 500 mW, 1 W, 2.5 W, 5 W); zero is the
// drive for about 20 mW
const gd88_power_band_t gd88_tx_levels[2] = {
	{
		.zero = { -373, -422, -491, -549, -599, -639, -671, -503 },
		.level = {
			{ -304, -346, -406, -460, -505, -542, -572, -424 },
			{ -159, -190, -236, -275, -299, -327, -350, -247 },
			{ -42, -69, -104, -131, -146, -149, -179, -113 },
			{ 194, 185, 172, 175, 175, 195, 179, 171 },
			{ 632, 618, 592, 592, 627, 640, 625, 518 },
		},
	},
	{
		.zero = { -383, -353, -405, -439, -429, -414, -434, -439 },
		.level = {
			{ -327, -315, -348, -380, -371, -347, -362, -364 },
			{ -175, -182, -222, -243, -227, -201, -210, -206 },
			{ -59, -74, -115, -131, -112, -88, -91, -83 },
			{ 163, 140, 125, 122, 154, 179, 206, 199 },
			{ 475, 472, 474, 504, 543, 594, 635, 653 },
		},
	},
};

uint16_t gd88_power_drive(int32_t permille, uint16_t low_row, uint16_t high_row)
{
	if (low_row == 0 || high_row < low_row) {
		return 0;
	}
	// Rounded half up, below the low row too (a floor, not C's truncation toward zero)
	int64_t t = (int64_t)(high_row - low_row) * permille * 2 + 1000;
	int64_t q = t / 2000;
	if (t < 0 && q * 2000 != t) {
		q--;
	}
	int32_t d = low_row + (int32_t)q;
	return d > 0 && d <= (int32_t)DAC_MAX ? (uint16_t)d : 0;
}

static const gd88_power_band_t *power_band(uint32_t hz)
{
	return &gd88_tx_levels[is_vhf(hz) ? 0 : 1];
}

// A row of the table at hz, interpolated between the calibration points
static int32_t permille_at(uint32_t hz, const int16_t *row)
{
	int32_t v[GD88_CAL_POINTS];
	for (uint8_t p = 0; p < GD88_CAL_POINTS; p++) {
		v[p] = row[p];
	}
	return cal_curve_at(is_vhf(hz) ? points_vhf : points_uhf, v, GD88_CAL_POINTS, hz, CAL_CURVE_ROUND);
}

static uint16_t drive_at(uint32_t hz, const int16_t *row)
{
	return gd88_power_drive(permille_at(hz, row), gd88_cal_pa(hz, false), gd88_cal_pa(hz, true));
}

bool gd88_cal_tx_plan(uint32_t hz, uint8_t level, gd88_tx_plan_t *p)
{
	if (level >= GD88_POWER_LEVELS) {
		return false;
	}
	uint16_t pa = drive_at(hz, power_band(hz)->level[level]);
	if (pa == 0) {
		return false;
	}
	p->pa = pa;
	gd88_cal_tx_delays(hz, &p->on_us, &p->off_us);
	return true;
}

uint16_t gd88_cal_zero(uint32_t hz)
{
	return valid ? drive_at(hz, power_band(hz)->zero) : 0u;
}

uint16_t gd88_apc_level(uint16_t target, uint16_t step)
{
	if (step >= GD88_APC_STEPS) {
		return target;
	}
	// Smoothstep 3x^2 - 2x^3 of x = step / STEPS: no jump at either end
	uint64_t n = GD88_APC_STEPS;
	uint64_t x = step;
	return (uint16_t)((uint64_t)target * x * x * (3u * n - 2u * x) / (n * n * n));
}

uint16_t gd88_cal_rx_tune(uint32_t hz)
{
	if (!valid) {
		return 0;
	}
	int32_t v = interpolate(hz, at(hz, OFF_RX_TUNE), 2, false);
	return v > 0 && v <= (int32_t)DAC_MAX ? (uint16_t)v : 0;
}

uint8_t gd88_cal_tx_center(void)
{
	return valid ? page[OFF_TX_CENTER] : 0x80u;
}

uint8_t gd88_cal_mod(uint32_t hz)
{
	return valid ? (uint8_t)interpolate(hz, at(hz, OFF_MOD), 2, true) : 0;
}

void gd88_cal_tx_delays(uint32_t hz, uint16_t *on_us, uint16_t *off_us)
{
	int32_t on = 0, off = 0;
	if (valid) {
		on = interpolate(hz, at(hz, OFF_TX_DELAY), 4, false);
		off = interpolate(hz, at(hz, OFF_TX_DELAY) + 2, 4, false);
	}
	*on_us = on > 0 && on <= (int32_t)TX_DELAY_MAX_US ? (uint16_t)on : 0;
	*off_us = off > 0 && off <= (int32_t)TX_DELAY_MAX_US ? (uint16_t)off : 0;
}

uint8_t gd88_cal_main_pa(uint32_t hz)
{
	if (!valid) {
		return GD88_MAIN_PA_MAX;
	}
	const uint32_t *pt = is_vhf(hz) ? points_vhf : points_uhf;
	uint8_t p = 0;
	while (p + 1u < GD88_CAL_POINTS && hz >= pt[p + 1u]) {
		p++;
	}
	uint8_t v = at(hz, OFF_MAIN_PA)[1u + p];
	return v > GD88_MAIN_PA_MAX ? GD88_MAIN_PA_MAX : v;	// an unwritten byte (0xFF) is the top
}

uint8_t gd88_cal_squelch_db(uint32_t hz, uint8_t level)
{
	if (!valid || level == 0 || level > 9) {
		return SQUELCH_LEVEL0_DB;
	}
	const uint32_t *edge = is_vhf(hz) ? segments_vhf : segments_uhf;
	uint8_t seg = 0;
	while (seg < GD88_CAL_POINTS - 1 && hz >= edge[seg]) {
		seg++;
	}
	return at(hz, OFF_SQUELCH)[1 + 18u * seg + 2u * (level - 1u)];
}

// The front end's gain ahead of the main chip: measured conducted, 25-27 dB on both bands
#define FRONT_END_DB		26

int16_t gd88_rssi_antenna_dbm(int16_t chip_dbm)
{
	return (int16_t)(chip_dbm - FRONT_END_DB);
}

// FD6818-family squelch: the noise limit falls as the signal rises (83.5 - 0.38 x 0x67, within 41 or 39 .. 45)
#define FD_NOISE_TOP		45
#define FD_NOISE_FLOOR_12K5	41
#define FD_NOISE_FLOOR_25K	39
#define FD_GLITCH_12K5		141u	// glitch count limits (below)
#define FD_GLITCH_25K		121u
#define FD_RSSI_ZERO		169	// 0x67 = 2 x (169 - v) is v dB under +9 dBm
#define FD_HOLD_STEPS		6	// level 1 holds this many 0x67 steps (3 dB) under its threshold
#define FD_NONE			0x7Fu

uint8_t gd88_fd_squelch_noise(uint32_t hz, uint16_t r67, uint16_t r65, uint16_t r6a, bool wide)
{
	int32_t raw = (int32_t)(r67 & 0x1FFu);
	int32_t lim = (8350 - 38 * raw) / 100;
	int32_t low = wide ? FD_NOISE_FLOOR_25K : FD_NOISE_FLOOR_12K5;
	lim = lim < low ? low : lim > FD_NOISE_TOP ? FD_NOISE_TOP : lim;
	if ((int32_t)(r65 & 0x7Fu) > lim || (r6a & 0xFFu) >= (wide ? FD_GLITCH_25K : FD_GLITCH_12K5)) {
		return FD_NONE;
	}
	for (uint8_t level = RADIO_SQUELCH_MAX; level >= 1; level--) {
		if (raw >= 2 * (FD_RSSI_ZERO - (int32_t)gd88_cal_squelch_db(hz, level))) {
			return (uint8_t)(radio_squelch_open_below(level) - 1u);
		}
	}
	if (raw + FD_HOLD_STEPS >= 2 * (FD_RSSI_ZERO - (int32_t)gd88_cal_squelch_db(hz, 1))) {
		return (uint8_t)(radio_squelch_open_below(1) + RADIO_SQL_HYST_DB - 1u);
	}
	return FD_NONE;
}
