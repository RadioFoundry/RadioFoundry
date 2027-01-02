// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// UV380 family calibration reader against synthetic flash: working copy, factory table in the security registers,
// blank chip, and that it never writes. Built once per radio's power conversion: the DM-1701's (default) and, with
// -DTEST_MDUV380, the MD-UV380 5 W's (boards/dm1701/board.c, boards/mduv380/board.c uvf_variant.cal_k)
#include <stdio.h>
#include <string.h>
#include "uvf.h"

// Only cal_k is read by the reader
#if TEST_MDUV380
const uvf_variant_t uvf_variant = { .cal_k = { { 630, 1000, 1000, 1100 }, { 720, 1000, 1050, 1250 } } };
#define TEST_NAME	"calibrationTest (MD-UV380)"
// UHF point 0: very low 64 x 0.72 = 46.1, mid 100 x 1.05 = 105, high 160 x 1.25 = 200; VHF point 1 (145 MHz): very
// low 62 x 0.63 = 39.1, high 121 x 1.1 = 133.1
#define UHF_VLOW	46
#define UHF_MID		105
#define UHF_HIGH	200
#define VHF_VLOW	39
#define VHF_HIGH	133
#else
const uvf_variant_t uvf_variant = { .cal_k = { { 610, 1000, 850, 1300 }, { 650, 1000, 860, 1700 } } };
#define TEST_NAME	"calibrationTest"
// UHF point 0: very low = 64 x 0.65 = 41.6 -> 42, mid 100 x 0.86, high = 160 x 1.7 = 272 -> 255; VHF point 1: round(62 x
// 0.61) = 37.8 -> 38, round(121 x 1.3) = 157.3
#define UHF_VLOW	42
#define UHF_MID		86
#define UHF_HIGH	255
#define VHF_VLOW	38
#define VHF_HIGH	157
#endif

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static uint8_t working[512];
static uint8_t security[3][256];
static int writes;

static bool fake_init(void) { return true; }
static bool fake_read(uint32_t addr, void *buf, uint32_t len)
{
	if (addr != 0x010000 || len != 512) {
		return false;
	}
	memcpy(buf, working, len);
	return true;
}
static bool fake_write(uint32_t addr, const void *buf, uint32_t len) { writes++; return false; }
static bool fake_erase(uint32_t addr) { writes++; return false; }

hal_flash_t stm32_spi_flash = { .init = fake_init, .size = 16u << 20, .erase_size = 4096,
				.read = fake_read, .write = fake_write, .erase = fake_erase };

bool stm32_spi_flash_read_security(uint8_t reg, uint32_t offset, void *buf, uint32_t len)
{
	if (reg < 1 || reg > 3 || offset + len > 256) {
		return false;
	}
	memcpy(buf, &security[reg - 1][offset], len);
	return true;
}

static void fill(uint8_t *t, uint16_t off, uint8_t n, uint8_t first, int8_t step)
{
	for (uint8_t i = 0; i < n; i++) {
		t[off + i] = (uint8_t)(first + step * i);
	}
}

// A factory-style table: no very-low rows, no marker
static void build_factory(uint8_t *t)
{
	memset(t, 0xFF, 512);
	t[0x009] = 130;			// UHF tune: +2
	t[0x00C] = 120;			// VHF tune: -8
	fill(t, 0x010, 9, 160, 2);	// UHF high
	fill(t, 0x019, 5, 120, 1);	// VHF high
	fill(t, 0x020, 9, 64, 1);	// UHF low
	fill(t, 0x029, 5, 60, 2);	// VHF low
	fill(t, 0x190, 9, 100, 1);	// UHF mid
	fill(t, 0x199, 5, 90, 1);	// VHF mid
	fill(t, 0x130, 9, 0x70, 1);	// UHF DMR I
	fill(t, 0x139, 5, 0x60, 1);
	fill(t, 0x140, 9, 0x50, 1);	// UHF DMR Q
	fill(t, 0x149, 5, 0x40, 1);
	fill(t, 0x170, 9, 0x90, -1);	// UHF FM I
	fill(t, 0x179, 5, 0xA0, -2);
	fill(t, 0x180, 9, 0x30, 2);	// UHF FM Q
	fill(t, 0x189, 5, 0x20, 2);
}

static void test_factory(void)
{
	uint8_t t[512];
	build_factory(t);
	memcpy(security[0], t, 256);
	memcpy(security[1], t + 256, 256);
	memset(working, 0xFF, sizeof(working));	// no working copy yet

	CHECK(uvf_cal_load());
	uvf_cal_point_t p;

	// UHF 400 MHz exactly: point 0, the radio's conversion (above)
	CHECK(uvf_cal_at(400000000, &p) && p.valid);
	CHECK(p.power_dac[0] == UHF_VLOW * 16);
	CHECK(p.power_dac[1] == 64 * 16);
	CHECK(p.power_dac[2] == UHF_MID * 16);
	CHECK(p.power_dac[3] == UHF_HIGH * 16);
	CHECK(p.dmr_i == 0x70 && p.dmr_q == 0x50 && p.fm_i == 0x90 && p.fm_q == 0x30);
	CHECK(p.ref_offset == 2);

	// Halfway between 430 and 440 MHz: low 67 -> 68, x16 midway = 1080
	CHECK(uvf_cal_at(435000000, &p));
	CHECK(p.power_dac[1] == 1080);
	CHECK(p.fm_q == 0x30 + 7);		// 0x36 .. 0x38: 0x37

	// Past the last point (480 MHz, the band's standard end: this table's list is erased): the last value holds
	CHECK(uvf_cal_at(490000000, &p));
	CHECK(p.power_dac[1] == (64 + 8) * 16);
	CHECK(uvf_cal_at(480000000, &p) && p.power_dac[1] == (64 + 8) * 16);

	// VHF: the standard ends 136 and 174 MHz, five points; point 1 is 145.5 MHz
	CHECK(uvf_cal_at(145500000, &p) && p.valid);
	CHECK(p.power_dac[1] == 62 * 16);	// point 1 of the low row
	CHECK(p.power_dac[0] == VHF_VLOW * 16);
	CHECK(p.power_dac[3] == VHF_HIGH * 16);
	CHECK(p.dmr_i == 0x61);
	CHECK(p.ref_offset == -8);
	CHECK(uvf_cal_grid_fallback());		// no list ends in this table

	// Below the first point: clamped to point 0
	CHECK(uvf_cal_at(130000000, &p));
	CHECK(p.power_dac[1] == 60 * 16);
	CHECK(writes == 0);
}

static void test_working(void)
{
	uint8_t t[512];
	build_factory(t);
	fill(t, 0x1A0, 9, 30, 1);	// very low rows present
	fill(t, 0x1A9, 5, 30, 1);
	static const uint8_t marker[8] = { 0x00, 0x25, 0x00, 0x40, 0x00, 0x45, 0x01, 0x40 };
	memcpy(&t[0x1B0], marker, 8);
	memcpy(working, t, 512);
	memset(security, 0xFF, sizeof(security));

	CHECK(uvf_cal_load());
	uvf_cal_point_t p;
	CHECK(uvf_cal_at(400000000, &p) && p.valid);
	CHECK(p.power_dac[0] == 30 * 16 && p.power_dac[1] == 64 * 16 && p.power_dac[3] == 160 * 16);	// used as stored
	CHECK(writes == 0);
}

// One band of the working copy broken, the other good: the broken band comes from the factory table, not refused. The
// UHF high row here wrapped at 8 bits on its last point, as a converter without saturation leaves it (x 1.7: 156 ->
// 265 -> 9), so the order check fails there (diagnostics "w:VokUO8"); VHF stays the working copy's (issues 508, 510)
static void test_working_one_band_bad(void)
{
	uint8_t f[512], t[512];
	build_factory(f);
	memcpy(security[0], f, 256);
	memcpy(security[1], f + 256, 256);
	memcpy(t, f, 512);
	fill(t, 0x1A0, 9, 30, 1);	// very low rows present
	fill(t, 0x1A9, 5, 30, 1);
	t[0x010 + 8] = 9;		// UHF high, point 8: below the low row's 72
	static const uint8_t marker[8] = { 0x00, 0x25, 0x00, 0x40, 0x00, 0x45, 0x01, 0x40 };
	memcpy(&t[0x1B0], marker, 8);
	memcpy(working, t, 512);

	CHECK(uvf_cal_load());
	uvf_cal_point_t p;
	CHECK(uvf_cal_at(145500000, &p) && p.valid);
	CHECK(p.power_dac[0] == 31 * 16);	// VHF: the working copy's very low row, point 1
	CHECK(uvf_cal_at(400000000, &p) && p.valid);
	CHECK(p.power_dac[0] == UHF_VLOW * 16 && p.power_dac[3] == UHF_HIGH * 16);	// UHF: the factory table, converted
	CHECK(uvf_cal_at(446000000, &p) && p.valid);
	CHECK(writes == 0);
}

// A table as the DM-1701's: the frequency list is in it and the UHF rows hold odd points that are not the means of their
// neighbors (the old unit's DMR Q row: even points 37 35 35 33 32, odd ones 15 above their neighbors' mean). The reader
// uses the even points only, on the halving grid between the list's ends (hardware-md380.md 11.3). Synthetic bytes
static void put_list(uint8_t *t, uint16_t off, uint8_t n, const uint32_t *f10)
{
	for (uint8_t i = 0; i < n; i++) {
		uint32_t v = f10[i];	// BCD, 10 Hz units, least significant byte first, the RX and TX halves alike
		uint8_t b[4];
		for (int k = 0; k < 4; k++) {
			b[k] = (uint8_t)(((v / 10u % 10u) << 4) | (v % 10u));
			v /= 100u;
		}
		memcpy(&t[off + i * 8], b, 4);
		memcpy(&t[off + i * 8 + 4], b, 4);
	}
}

static void build_dm1701(uint8_t *t)
{
	static const uint32_t uhf[9] = { 40002500, 40875500, 41752500, 42625500, 43502500, 44375500, 45252500, 46125500,
					 46999500 };
	static const uint32_t vhf[5] = { 13602500, 14542500, 15482500, 16422500, 17399500 };
	build_factory(t);
	put_list(t, 0x1B0, 9, uhf);
	put_list(t, 0x100, 5, vhf);
	fill(t, 0x1A0, 9, 30, 1);	// very low rows present: a working copy
	fill(t, 0x1A9, 5, 30, 1);
	static const uint8_t marker[8] = { 0x00, 0x25, 0x00, 0x40, 0x00, 0x45, 0x01, 0x40 };
	memcpy(&t[0x1B0], marker, 8);
	static const uint8_t q[9] = { 37, 52, 35, 50, 35, 49, 33, 47, 32 };
	memcpy(&t[0x140], q, 9);
	// Power high: flat, then rising at the last points; odd slots not the means
	static const uint8_t high[9] = { 130, 200, 130, 100, 130, 90, 130, 149, 168 };
	memcpy(&t[0x010], high, 9);
	fill(t, 0x020, 9, 40, 1);	// low stays below high everywhere
}

static void test_odd_points_ignored(void)
{
	uint8_t t[512];
	build_dm1701(t);
	memcpy(working, t, 512);
	memset(security, 0xFF, sizeof(security));
	CHECK(uvf_cal_load());
	CHECK(!uvf_cal_grid_fallback());
	uvf_cal_point_t p;

	// The points are 400.0, 408.7, 417.4, 426.1, 434.9, 443.6, 452.3, 461.1 and 469.9 MHz (halving 4000 and 4699, in 100
	// kHz units: 4000 4087 4174 4261 4349 4436 4524 4611 4699). Even points of DMR Q: 37 35 35 33 32
	CHECK(uvf_cal_at(400000000, &p) && p.dmr_q == 37);
	CHECK(uvf_cal_at(417400000, &p) && p.dmr_q == 35);	// point 2
	CHECK(uvf_cal_at(434900000, &p) && p.dmr_q == 35);	// point 4
	CHECK(uvf_cal_at(452400000, &p) && p.dmr_q == 33);	// just above point 6 (4524)
	CHECK(uvf_cal_at(469900000, &p) && p.dmr_q == 32);	// point 8
	// Between two even points the line passes the odd point at the neighbors' mean
	CHECK(uvf_cal_at(433400000, &p) && p.dmr_q == 35);	// the stored odd point there is 50
	CHECK(uvf_cal_at(430000000, &p) && p.dmr_q == 35);
	CHECK(uvf_cal_at(439000000, &p) && p.dmr_q == 35);	// 4390 is between 35 (4349) and the mean 34 (4436), truncated
	// Past the last point the value holds, and so does the power drive
	CHECK(uvf_cal_at(480000000, &p) && p.dmr_q == 32 && p.power_dac[3] == 168 * 16);
	CHECK(uvf_cal_at(469900000, &p) && p.power_dac[3] == 168 * 16);
	// The power rows' odd points are filled too: point 1 of the high row is the mean of 130 and 130
	CHECK(uvf_cal_at(408700000, &p) && p.power_dac[3] == 130 * 16);
	// VHF's five points are all real, on the list's ends 136.0 and 173.9 MHz: 1360 1455 1549 1644 1739
	CHECK(uvf_cal_at(145500000, &p) && p.dmr_q == 0x41);
	CHECK(writes == 0);

	// List ends that are not BCD: the band's standard ends
	t[0x1F3] = 0xAA;
	memcpy(working, t, 512);
	CHECK(uvf_cal_load() && uvf_cal_grid_fallback());
}

static void test_blank(void)
{
	memset(working, 0xFF, sizeof(working));
	memset(security, 0xFF, sizeof(security));
	CHECK(!uvf_cal_load());
	uvf_cal_point_t p;
	CHECK(!uvf_cal_at(446000000, &p));
	CHECK(!p.valid && p.power_dac[3] == p.power_dac[0] && p.power_dac[0] < 1024);
	CHECK(p.fm_i == 0x80 && p.ref_offset == 0);

	// A table with low above high is refused
	uint8_t t[512];
	build_factory(t);
	fill(t, 0x020, 9, 255, 0);
	fill(t, 0x029, 5, 250, 0);
	memcpy(security[0], t, 256);
	memcpy(security[1], t + 256, 256);
	CHECK(!uvf_cal_load());
	CHECK(writes == 0);
}

static void test_direct_tx_ref(void)
{
	int8_t v = 0;
	CHECK(uvf_direct_tx_ref(463612500u, -49, 0, &v) && v == -49 + UVF_DIRECT_TX_REF_STEPS);
	CHECK(uvf_direct_tx_ref(463612500u, 127 - UVF_DIRECT_TX_REF_STEPS, 0, &v) && v == 127);
	v = 5;
	CHECK(!uvf_direct_tx_ref(463612500u, 128 - UVF_DIRECT_TX_REF_STEPS, 0, &v) && v == 5);	// overflow: idle path
	CHECK(!uvf_direct_tx_ref(146520000u, 0, 0, &v) && v == 5);	// VHF: idle path
	// A synthesizer 875 Hz below near 461 MHz (a DMR receive offset): 11.8 steps of about 74 Hz, taken back as 11
	// (whole steps toward zero), and as many off for one above
	CHECK(uvf_direct_tx_ref(461187500u, -49, -875, &v) && v == -49 + UVF_DIRECT_TX_REF_STEPS + 11);
	CHECK(uvf_direct_tx_ref(461187500u, -49, 875, &v) && v == -49 + UVF_DIRECT_TX_REF_STEPS - 11);
	// The step is a share of the carrier: the same offset is fewer steps higher in the band
	int8_t lo = 0, hi = 0;
	CHECK(uvf_direct_tx_ref(403000000u, 0, -875, &lo) && uvf_direct_tx_ref(479000000u, 0, -875, &hi) && lo > hi);
	// The take-back alone past the register: idle path
	CHECK(uvf_direct_tx_ref(461187500u, 80, 0, &v) && v == 80 + UVF_DIRECT_TX_REF_STEPS);
	v = 5;
	CHECK(!uvf_direct_tx_ref(461187500u, 80, -875, &v) && v == 5);
	// The 32-bit math against the exact formula over the band and either side of the receive offsets
	for (uint32_t hz = 300000001u; hz < 600000000u; hz += 312497u) {
		for (int32_t off = -5000; off <= 5000; off += 25) {
			int64_t step = (int64_t)hz * UVF_REF_TRIM_PPB_PER_STEP / 1000000;
			int64_t want = UVF_DIRECT_TX_REF_STEPS - (int64_t)off * 1000 / step;
			bool ok = uvf_direct_tx_ref(hz, 0, off, &v);

			CHECK(ok == (want <= 127 && want >= -128) && (!ok || v == want));
		}
	}
}

static void test_dmr_rx_offset(void)
{
	// UHF on the channel (its receive window is centered there), VHF below; both whole 62.5 Hz synthesizer steps
	CHECK(uvf_dmr_rx_offset_hz(461187500u) == UVF_DMR_RX_OFFSET_UHF_HZ);
	CHECK(uvf_dmr_rx_offset_hz(151625000u) == UVF_DMR_RX_OFFSET_VHF_HZ);
	CHECK(UVF_DMR_RX_OFFSET_UHF_HZ == 0 && UVF_DMR_RX_OFFSET_VHF_HZ < 0);
	CHECK((-UVF_DMR_RX_OFFSET_UHF_HZ * 2) % 125 == 0 && (-UVF_DMR_RX_OFFSET_VHF_HZ * 2) % 125 == 0);
}

static void test_ref_trimmed(void)
{
	CHECK(uvf_ref_trimmed(2, 0) == 2);
	CHECK(uvf_ref_trimmed(2, 1000) == 2 + 6);	// 6.25 steps
	CHECK(uvf_ref_trimmed(2, -1000) == 2 - 6);
	CHECK(uvf_ref_trimmed(0, 80) == 1 && uvf_ref_trimmed(0, 79) == 0 && uvf_ref_trimmed(0, -80) == -1);
	CHECK(uvf_ref_trimmed(-8, 10000) == -8 + 63);	// +10 ppm: 62.5 steps
	CHECK(uvf_ref_trimmed(100, 10000) == 127 && uvf_ref_trimmed(-100, -10000) == -128);
}

int main(void)
{
	test_factory();
	test_working();
	test_working_one_band_bad();
	test_odd_points_ignored();
	test_blank();
	test_direct_tx_ref();
	test_dmr_rx_offset();
	test_ref_trimmed();
	printf(failures ? "# %s FAILED (%d)\n" : "# %s PASSED\n", TEST_NAME, failures);
	return failures ? 1 : 0;
}
