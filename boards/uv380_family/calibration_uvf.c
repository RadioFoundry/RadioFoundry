// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// UV380 family factory calibration reader (docs/spec/hardware-dm1701.md section 12).
// Read only: the working copy at 0x010000 is used when it carries the marker, otherwise the factory table in the
// SPI flash security registers 1-2 is converted in RAM the way a working copy would be. Each band comes from the working
// copy when it passes the checks there, else from the factory table. Nothing is ever written.
#include <string.h>
#include "uvf.h"
#include "radio/cal_curve.h"

#define CAL_SIZE		512u
#define CAL_WORKING_ADDR	0x010000u
#define CAL_MARKER_OFFSET	0x1B0u

// Used when there is no usable table for the band: a low APC reference (a guess, not measured; callers should limit
// TX when valid is false), I/Q gains at mid scale, no reference oscillator correction
#define SAFE_DAC		384u
#define SAFE_GAIN		0x80u

enum { BAND_VHF, BAND_UHF, BAND_COUNT };

// Row offsets in the 512-byte table (12.2): UHF rows have 9 points, VHF rows 5
typedef struct {
	uint16_t at[BAND_COUNT];
} row_t;

static const row_t ROW_HIGH = { { 0x019, 0x010 } };
static const row_t ROW_LOW = { { 0x029, 0x020 } };
static const row_t ROW_MID = { { 0x199, 0x190 } };
static const row_t ROW_VLOW = { { 0x1A9, 0x1A0 } };
static const row_t ROW_DMR_I = { { 0x139, 0x130 } };
static const row_t ROW_DMR_Q = { { 0x149, 0x140 } };
static const row_t ROW_FM_I = { { 0x179, 0x170 } };
static const row_t ROW_FM_Q = { { 0x189, 0x180 } };
// Every byte a band reads from the table: its eight rows and its reference tune byte
static const row_t *const BAND_ROWS[] = {
	&ROW_HIGH, &ROW_LOW, &ROW_MID, &ROW_VLOW, &ROW_DMR_I, &ROW_DMR_Q, &ROW_FM_I, &ROW_FM_Q,
};
static const uint16_t REF_TUNE[BAND_COUNT] = { 0x00C, 0x009 };
static const uint8_t POINTS[BAND_COUNT] = { 5, 9 };

// Calibration points (12.3): the first and last entry of the band's frequency list (BCD, the upper two bytes of the
// entry, 100 kHz units) split by halving, as the single band radios do it (radio/cal_curve.h). When they are not BCD or out of range,
// the band's standard ends
static const uint16_t LIST_FIRST[BAND_COUNT] = { 0x102, 0x1B2 };
static const uint16_t LIST_LAST[BAND_COUNT] = { 0x122, 0x1F2 };
static const uint16_t END_MIN[BAND_COUNT] = { 1300, 3900 }, END_MAX[BAND_COUNT] = { 1800, 4900 };
static const uint16_t END_LO[BAND_COUNT] = { 1360, 4000 }, END_HI[BAND_COUNT] = { 1740, 4800 };

// Working-copy conversion of the factory power rows (12.1), the radio's factors per mille (uvf_variant.cal_k):
// very low = low x k0, low x= k1, mid x= k2, high x= k3
#define K_VLOW(band)	(uvf_variant.cal_k[band][0])
#define K_LOW(band)	(uvf_variant.cal_k[band][1])
#define K_MID(band)	(uvf_variant.cal_k[band][2])
#define K_HIGH(band)	(uvf_variant.cal_k[band][3])

static const uint8_t MARKER[8] = { 0x00, 0x25, 0x00, 0x40, 0x00, 0x45, 0x01, 0x40 };

typedef enum { CAL_NONE, CAL_WORKING, CAL_FACTORY, CAL_MIXED } cal_source_t;

static uint8_t table[CAL_SIZE];
static bool band_ok[BAND_COUNT];
static cal_source_t source;	// for the debugger
// Why each copy was rejected, for the diagnostics page: "<copy>:" then three characters per band (VHF, UHF):
// check and point, or "ok" ("w:mark", "w:VG2UO3", "f:VG2ok ")
static char why_working[12], why_factory[12];
static char *why;	// the one being filled
static uint8_t marker_seen[8];
typedef struct {
	uint32_t f[9];	// 100 kHz units
	bool from_table;
} points_t;
static points_t points[BAND_COUNT];

static void reject(int band, char check, uint8_t point)
{
	if (why == NULL) {
		return;
	}
	char *w = &why[2 + band * 3];
	w[0] = band ? 'U' : 'V';
	w[1] = check;
	w[2] = (char)('0' + point % 10);
}

static const uint8_t *row(const row_t *r, int band)
{
	return &table[r->at[band]];
}

static bool all_same(const uint8_t *p, uint8_t n, uint8_t v)
{
	for (uint8_t i = 0; i < n; i++) {
		if (p[i] != v) {
			return false;
		}
	}
	return true;
}

// A band is usable when no power point is 0, very low <= low < high at every point, the very-low, low and mid rows
// and the four gain rows are not erased (all 0xFF); a gain row may be all 0. The high row may legitimately be
// all 0xFF: the UHF conversion (x 1.7) saturates high factory values at 255
static bool band_sane(int band)
{
	uint8_t n = POINTS[band];
	const uint8_t *vlow = row(&ROW_VLOW, band), *low = row(&ROW_LOW, band);
	const uint8_t *mid = row(&ROW_MID, band), *high = row(&ROW_HIGH, band);
	if (all_same(low, n, 0xFF) || all_same(mid, n, 0xFF) || all_same(vlow, n, 0xFF)) {
		reject(band, 'E', 0);
		return false;
	}
	for (uint8_t i = 0; i < n; i++) {
		if (vlow[i] == 0 || low[i] == 0 || mid[i] == 0 || high[i] == 0) {
			reject(band, 'Z', i);
			return false;
		}
		if (vlow[i] > low[i] || low[i] >= high[i]) {
			reject(band, 'O', i);
			return false;
		}
	}
	const row_t *gains[] = { &ROW_DMR_I, &ROW_DMR_Q, &ROW_FM_I, &ROW_FM_Q };
	for (unsigned g = 0; g < sizeof(gains) / sizeof(gains[0]); g++) {
		const uint8_t *p = row(gains[g], band);
		// All zero is real data: the bench DM-1701's factory table has FM I = 0 on both bands (2026-10-09)
		if (all_same(p, n, 0xFF)) {
			reject(band, 'G', (uint8_t)g);
			return false;
		}
	}
	return true;
}

static uint8_t scale(uint8_t v, uint16_t per_mille)
{
	uint32_t r = ((uint32_t)v * per_mille + 500u) / 1000u;
	return r > 255u ? 255u : (uint8_t)r;
}

// The factory table has no very-low row and different power units: derive both in RAM (12.1)
static void derive_working(void)
{
	for (int band = 0; band < BAND_COUNT; band++) {
		uint8_t *vlow = &table[ROW_VLOW.at[band]], *low = &table[ROW_LOW.at[band]];
		uint8_t *mid = &table[ROW_MID.at[band]], *high = &table[ROW_HIGH.at[band]];
		for (uint8_t i = 0; i < POINTS[band]; i++) {
			vlow[i] = scale(low[i], K_VLOW(band));
			low[i] = scale(low[i], K_LOW(band));
			mid[i] = scale(mid[i], K_MID(band));
			high[i] = scale(high[i], K_HIGH(band));
		}
	}
	memcpy(&table[CAL_MARKER_OFFSET], MARKER, sizeof(MARKER));
}

// Only the even points of a row are measured: each odd one is the mean of its neighbors, rounded down, whatever the
// table holds there (the old DM-1701's DMR Q row has other values in them). The VHF rows' 5 points are all real
static void fill_odd_points(void)
{
	for (unsigned r = 0; r < sizeof(BAND_ROWS) / sizeof(BAND_ROWS[0]); r++) {
		cal_fill_odd_points(&table[BAND_ROWS[r]->at[BAND_UHF]], POINTS[BAND_UHF]);
	}
}

static void load_points(int band)
{
	uint32_t lo, hi;
	points_t *p = &points[band];
	p->from_table = cal_band_ends(&table[LIST_FIRST[band]], &table[LIST_LAST[band]], END_MIN[band], END_MAX[band], &lo, &hi);
	if (!p->from_table) {
		lo = END_LO[band];
		hi = END_HI[band];
	}
	cal_halving_points(p->f, POINTS[band], lo, hi);
}

static bool check_bands(void)
{
	bool any = false;
	fill_odd_points();
	for (int band = 0; band < BAND_COUNT; band++) {
		load_points(band);
		band_ok[band] = band_sane(band);
		if (band_ok[band] && why != NULL) {
			char *w = &why[2 + band * 3];
			w[0] = band ? 'U' : 'V';
			w[1] = 'o';
			w[2] = 'k';
		}
		any = any || band_ok[band];
	}
	return any;
}

static void why_set(char *w, char copy, const char *s)
{
	w[0] = copy;
	w[1] = ':';
	strncpy(&w[2], s, 9);
	w[11] = '\0';
}

static bool load_working(void)
{
	why = why_working;
	why_set(why, 'w', "------");
	if (!stm32_spi_flash.read(CAL_WORKING_ADDR, table, CAL_SIZE)) {
		why_set(why, 'w', "read");
		return false;
	}
	memcpy(marker_seen, &table[CAL_MARKER_OFFSET], sizeof(marker_seen));
	if (memcmp(&table[CAL_MARKER_OFFSET], MARKER, sizeof(MARKER)) != 0) {
		why_set(why, 'w', "mark");
		return false;
	}
	return check_bands();
}

static bool load_factory(void)
{
	why = why_factory;
	why_set(why, 'f', "------");
	if (!stm32_spi_flash_read_security(1, 0, &table[0], 256) || !stm32_spi_flash_read_security(2, 0, &table[256], 256)) {
		why_set(why, 'f', "read");
		return false;
	}
	derive_working();
	return check_bands();
}

#define BAND_BYTES	(sizeof(BAND_ROWS) / sizeof(BAND_ROWS[0]) * 9u + 1u)

static void band_save(int band, uint8_t *out)
{
	for (unsigned r = 0; r < sizeof(BAND_ROWS) / sizeof(BAND_ROWS[0]); r++) {
		memcpy(out, row(BAND_ROWS[r], band), POINTS[band]);
		out += POINTS[band];
	}
	*out = table[REF_TUNE[band]];
}

static void band_restore(int band, const uint8_t *in)
{
	for (unsigned r = 0; r < sizeof(BAND_ROWS) / sizeof(BAND_ROWS[0]); r++) {
		memcpy(&table[BAND_ROWS[r]->at[band]], in, POINTS[band]);
		in += POINTS[band];
	}
	table[REF_TUNE[band]] = *in;
}

// Out of line: its copies would sit on the start task's stack under the whole radio start
__attribute__((noinline))
bool uvf_cal_load(void)
{
	source = CAL_NONE;
	bool working = load_working();
	if (working && band_ok[BAND_VHF] && band_ok[BAND_UHF]) {
		source = CAL_WORKING;
		return true;
	}
	// One band of the working copy failed (a converter that wrapped a high row at 8 bits instead of saturating, issues
	// 508/510): keep the good band, take the other from the factory table rather than refusing it
	int keep = working ? (band_ok[BAND_VHF] ? BAND_VHF : BAND_UHF) : -1;
	uint8_t saved[BAND_BYTES];
	points_t kept;
	if (keep >= 0) {
		band_save(keep, saved);
		kept = points[keep];
	}
	bool factory = load_factory();
	if (keep >= 0) {
		band_restore(keep, saved);
		points[keep] = kept;
		band_ok[keep] = true;
		source = factory && band_ok[!keep] ? CAL_MIXED : CAL_WORKING;
	} else if (factory) {
		source = CAL_FACTORY;
	} else {
		band_ok[BAND_VHF] = band_ok[BAND_UHF] = false;
	}
	return source != CAL_NONE;
}

// Linear over the band's points (12.3, radio/cal_curve.h): clamped below the first and above the last, truncated.
// f in 100 kHz units, truncated. Kept out of line: power_at and gain_at would each carry a copy
__attribute__((noinline))
static int32_t interpolate(const uint8_t *p, int band, uint32_t f10, int32_t mul)
{
	int32_t v[CAL_CURVE_MAX_POINTS];
	uint8_t n = POINTS[band];
	for (uint8_t i = 0; i < n; i++) {
		v[i] = p[i] * mul;
	}
	return cal_curve_at(points[band].f, v, n, f10 / 10000u, 0);
}

static int32_t clamp(int32_t v, int32_t hi)
{
	return v < 0 ? 0 : (v > hi ? hi : v);
}

static uint16_t power_at(const row_t *r, int band, uint32_t f10)
{
	int32_t v = interpolate(row(r, band), band, f10, 16);
	return (uint16_t)clamp(v, 4095);
}

static uint8_t gain_at(const row_t *r, int band, uint32_t f10)
{
	int32_t v = interpolate(row(r, band), band, f10, 1);
	return (uint8_t)clamp(v, 255);
}

bool uvf_cal_at(uint32_t hz, uvf_cal_point_t *out)
{
	int band = hz > 300000000u ? BAND_UHF : BAND_VHF;
	if (!band_ok[band]) {
		*out = (uvf_cal_point_t){
			.valid = false,
			.power_dac = { SAFE_DAC, SAFE_DAC, SAFE_DAC, SAFE_DAC },
			.fm_i = SAFE_GAIN, .fm_q = SAFE_GAIN, .dmr_i = SAFE_GAIN, .dmr_q = SAFE_GAIN,
			.ref_offset = 0,
		};
		return false;
	}
	uint32_t f10 = hz / 10u;
	out->valid = true;
	out->power_dac[0] = power_at(&ROW_VLOW, band, f10);
	out->power_dac[1] = power_at(&ROW_LOW, band, f10);
	out->power_dac[2] = power_at(&ROW_MID, band, f10);
	out->power_dac[3] = power_at(&ROW_HIGH, band, f10);
	out->fm_i = gain_at(&ROW_FM_I, band, f10);
	out->fm_q = gain_at(&ROW_FM_Q, band, f10);
	out->dmr_i = gain_at(&ROW_DMR_I, band, f10);
	out->dmr_q = gain_at(&ROW_DMR_Q, band, f10);
	out->ref_offset = (int8_t)((int)table[REF_TUNE[band]] - 128);
	return true;
}

int32_t uvf_dmr_rx_offset_hz(uint32_t hz)
{
	return hz > 300000000u ? UVF_DMR_RX_OFFSET_UHF_HZ : UVF_DMR_RX_OFFSET_VHF_HZ;
}

bool uvf_direct_tx_ref(uint32_t hz, int8_t ref_offset, int32_t rx_offset_hz, int8_t *out)
{
	// UHF only: at VHF the same carrier shift would need about three times as many steps, past the register's range
	if (hz <= 300000000u) {
		return false;
	}
	// The synthesizer holds the receive frequency, rx_offset_hz from hz: a step is UVF_REF_TRIM_PPB_PER_STEP of the
	// carrier. Whole steps toward zero: mid-band, an offset of -875 Hz is 11.8 steps, and 11 measured about 5 Hz high,
	// 12 about 85 Hz. In the key-up interrupt, so in 32 bits: hz x ppb / 1e6 as the whole megahertz and the rest, and
	// an offset under 2 MHz
	uint32_t ppb = UVF_REF_TRIM_PPB_PER_STEP;
	int32_t step_mhz = (int32_t)(hz / 1000000u * ppb + hz % 1000000u * ppb / 1000000u);	// millihertz
	int32_t back = rx_offset_hz * 1000 / step_mhz;
	int v = ref_offset + UVF_DIRECT_TX_REF_STEPS - back;
	if (v > 127 || v < -128) {
		return false;
	}
	*out = (int8_t)v;
	return true;
}

int8_t uvf_ref_trimmed(int8_t ref_offset, int32_t ppb)
{
	int32_t half = ppb < 0 ? -UVF_REF_TRIM_PPB_PER_STEP / 2 : UVF_REF_TRIM_PPB_PER_STEP / 2;
	int32_t v = ref_offset + (ppb + half) / UVF_REF_TRIM_PPB_PER_STEP;
	return (int8_t)(v > 127 ? 127 : v < -128 ? -128 : v);
}

const char *uvf_cal_source(void)
{
	return source == CAL_WORKING ? "working" : source == CAL_FACTORY ? "factory" : source == CAL_MIXED ? "mixed" : "none";
}

// True when a usable band has no readable band ends in its frequency list, so its points are the standard ones
bool uvf_cal_grid_fallback(void)
{
	for (int band = 0; band < BAND_COUNT; band++) {
		if (band_ok[band] && !points[band].from_table) {
			return true;
		}
	}
	return false;
}

// "w:mark f:UO3" plus the working copy's marker bytes, for the diagnostics page
void uvf_cal_why(char *out, uint8_t len, uint8_t marker[8])
{
	uint8_t n = 0;
	for (const char *s = why_working; *s && n + 1 < len; s++)
		out[n++] = *s;
	if (n + 1 < len)
		out[n++] = ' ';
	for (const char *s = why_factory; *s && n + 1 < len; s++)
		out[n++] = *s;
	out[n] = '\0';
	memcpy(marker, marker_seen, 8);
}

// Raw byte of the table in RAM (the last copy read), for the diagnostics page
uint8_t uvf_cal_byte(uint16_t offset)
{
	return offset < CAL_SIZE ? table[offset] : 0;
}
