// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DM-1702 factory calibration (cal_dm1702.h): the transmit fields of block 0x02, by the offsets of hardware-dm1702.md
// 15.14.
#include "cal_dm1702.h"
#include "radio/cal_curve.h"

// Block offsets (15.14)
#define OFF_RANGE_UHF	0x00u	// low edge, high edge: 2 bytes each
#define OFF_RANGE_VHF	0xCCu
#define OFF_POWER_UHF	0x40u	// low power 5 bytes, then high power 5 bytes
#define OFF_POWER_VHF	0xD0u
#define OFF_MOD_UHF	0x17u	// 5 bytes
#define OFF_MOD_VHF	0xA6u
#define OFF_DEV_UHF	0x1Cu	// 3 bytes
#define OFF_DEV_VHF	0xABu
#define OFF_BIAS	0x27u	// 2 bytes, low first
#define OFF_OFFSET	0x16u
#define OFF_SUB_DEV	0x201u	// CTCSS, DCS
#define OFF_AT11_TX	0x204u

// The radio's bands (hardware-dm1702.md 5) and the spans a band's calibration range may plausibly have
#define VHF_LO_KHZ	136000u
#define VHF_HI_KHZ	174000u
#define UHF_LO_KHZ	400000u
#define UHF_HI_KHZ	470000u

static bool erased(const uint8_t *p, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		if (p[i] == 0xFFu) {
			return true;
		}
	}
	return false;
}

// Two BCD digits; 0xFF for a byte that isn't BCD
static uint32_t bcd(uint8_t b)
{
	uint8_t hi = b >> 4, lo = b & 0x0Fu;
	return hi > 9u || lo > 9u ? 0xFFu : hi * 10u + lo;
}

// A range edge: 2 bytes BCD, the last byte most significant, in 0.1 MHz, truncated to whole MHz (15.14). 0 if not BCD
static uint32_t edge_khz(const uint8_t *p)
{
	uint32_t lo = bcd(p[0]), hi = bcd(p[1]);
	if (lo == 0xFFu || hi == 0xFFu) {
		return 0;
	}
	return (hi * 100u + lo) / 10u * 1000u;
}

static bool range_ok(uint32_t lo, uint32_t hi, uint32_t band_lo, uint32_t band_hi)
{
	// The range lies around the band: a little wider than it at most, and at least half of it
	return lo < hi && lo + 20000u >= band_lo && hi <= band_hi + 20000u && hi - lo >= (band_hi - band_lo) / 2u;
}

bool dm1702_cal_parse(const uint8_t *b, dm1702_cal_t *c, const char **why)
{
	static const struct {
		uint16_t off, len;
		const char *name;
	} fields[] = {
		{ OFF_RANGE_UHF, 4, "UHF range" }, { OFF_RANGE_VHF, 4, "VHF range" },
		{ OFF_POWER_UHF, 10, "UHF power" }, { OFF_POWER_VHF, 10, "VHF power" },
		{ OFF_MOD_UHF, 5, "UHF modulation" }, { OFF_MOD_VHF, 5, "VHF modulation" },
		{ OFF_DEV_UHF, 3, "UHF deviation" }, { OFF_DEV_VHF, 3, "VHF deviation" },
		{ OFF_BIAS, 2, "bias" }, { OFF_SUB_DEV, 2, "sub-audio deviation" }, { OFF_AT11_TX, 1, "AT1846S 0x11" },
	};
	const char *dummy;
	if (why == NULL) {
		why = &dummy;
	}
	for (uint32_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
		if (erased(b + fields[i].off, fields[i].len)) {
			*why = fields[i].name;
			return false;
		}
	}
	c->lo_khz[DM1702_CAL_UHF] = edge_khz(b + OFF_RANGE_UHF);
	c->hi_khz[DM1702_CAL_UHF] = edge_khz(b + OFF_RANGE_UHF + 2);
	c->lo_khz[DM1702_CAL_VHF] = edge_khz(b + OFF_RANGE_VHF);
	c->hi_khz[DM1702_CAL_VHF] = edge_khz(b + OFF_RANGE_VHF + 2);
	if (!range_ok(c->lo_khz[DM1702_CAL_UHF], c->hi_khz[DM1702_CAL_UHF], UHF_LO_KHZ, UHF_HI_KHZ)) {
		*why = "UHF range";
		return false;
	}
	if (!range_ok(c->lo_khz[DM1702_CAL_VHF], c->hi_khz[DM1702_CAL_VHF], VHF_LO_KHZ, VHF_HI_KHZ)) {
		*why = "VHF range";
		return false;
	}
	for (int band = 0; band < 2; band++) {
		const uint8_t *pw = b + (band == DM1702_CAL_UHF ? OFF_POWER_UHF : OFF_POWER_VHF);
		const uint8_t *mod = b + (band == DM1702_CAL_UHF ? OFF_MOD_UHF : OFF_MOD_VHF);
		const uint8_t *dev = b + (band == DM1702_CAL_UHF ? OFF_DEV_UHF : OFF_DEV_VHF);
		for (int i = 0; i < 5; i++) {
			c->power[band][0][i] = pw[i];
			c->power[band][1][i] = pw[5 + i];
			c->mod[band][i] = mod[i];
		}
		for (int i = 0; i < 3; i++) {
			c->dev[band][i] = dev[i];
		}
	}
	c->bias = (uint16_t)(b[OFF_BIAS] | (b[OFF_BIAS + 1] & 0x03u) << 8);
	c->offset = b[OFF_OFFSET] == 0xFFu ? 0u : (uint8_t)(b[OFF_OFFSET] + 1u);
	c->sub_dev[0] = b[OFF_SUB_DEV] & 0x3Fu;
	c->sub_dev[1] = b[OFF_SUB_DEV + 1] & 0x3Fu;
	c->at11_tx = b[OFF_AT11_TX] >= 32u ? 9u : b[OFF_AT11_TX];	// as the stock firmware takes it (15.14)
	*why = NULL;
	return true;
}

int dm1702_cal_band(uint32_t hz)
{
	uint32_t khz = hz / 1000u;
	if (khz >= VHF_LO_KHZ && khz <= VHF_HI_KHZ) {
		return DM1702_CAL_VHF;
	}
	if (khz >= UHF_LO_KHZ && khz <= UHF_HI_KHZ) {
		return DM1702_CAL_UHF;
	}
	return -1;
}

// n points evenly spaced across the band's range, the frequency clamped into it, truncated
static int32_t curve(const dm1702_cal_t *c, int band, const uint8_t *v, uint8_t n, uint32_t hz)
{
	int32_t values[5];
	for (uint8_t i = 0; i < n; i++) {
		values[i] = v[i];
	}
	uint32_t lo = c->lo_khz[band], step = (c->hi_khz[band] - lo) / (n - 1u);
	return cal_curve_grid_at(lo, step, values, n, hz / 1000u, 0);
}

uint8_t dm1702_cal_power(const dm1702_cal_t *c, int band, bool high, uint32_t hz)
{
	return (uint8_t)curve(c, band, c->power[band][high ? 1 : 0], 5, hz);
}

uint8_t dm1702_cal_mod_fm(const dm1702_cal_t *c, int band, bool wide, uint32_t hz)
{
	uint32_t v = (uint32_t)curve(c, band, c->mod[band], 5, hz);
	v = wide ? v * 15u / 10u : v * (band == DM1702_CAL_UHF ? 8u : 7u) / 10u;
	return (uint8_t)(v > 255u ? 255u : v);
}

uint8_t dm1702_cal_mod_dmr(const dm1702_cal_t *c, int band, uint32_t hz)
{
	return (uint8_t)curve(c, band, c->mod[band], 5, hz);
}

uint8_t dm1702_cal_dev(const dm1702_cal_t *c, int band, uint32_t hz)
{
	return (uint8_t)curve(c, band, c->dev[band], 3, hz);
}
