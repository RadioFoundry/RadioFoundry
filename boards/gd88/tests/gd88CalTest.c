// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-88 factory calibration (boards/gd88/common/calibration_gd88.c, the layout of hardware-db25d.md 6) on synthetic
// "TUNE" pages: the choice between the two copies, band halves, interpolation and its edges, the PA and delay limits,
// squelch segments
#include <stdio.h>
#include <string.h>
#include "gd88_cal.h"
#include "radio/radio_squelch.h"
#include "dmr_rfburst_timing.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static uint8_t flash_page[GD88_CAL_LEN], nand_page[GD88_CAL_LEN];

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
	put16(p, (uint16_t)v);
	put16(p + 2, (uint16_t)(v >> 16));
}

// Per-point u16 table at off in one half: value = base + step x point (0-based)
static void table16(uint8_t *pg, uint32_t off, uint8_t stride, uint16_t base, int16_t step)
{
	for (int p = 0; p < 8; p++) {
		put16(pg + off + 1 + stride * p, (uint16_t)(base + step * p));
	}
}

static void build(uint8_t *pg, uint32_t count)
{
	memset(pg, 0xFF, GD88_CAL_LEN);
	memcpy(pg, "TUNE", 4);
	put32(pg + 4, count);
	for (uint32_t h = 0; h <= 0x400; h += 0x400) {
		uint16_t band = h ? 1000 : 0;			// VHF values 1000 above UHF
		table16(pg, h + 0x02C, 2, (uint16_t)(2000 + band), 10);	// RX tune
		table16(pg, h + 0x045, 2, (uint16_t)(1500 + band), 100);	// PA high
		table16(pg, h + 0x056, 2, (uint16_t)(900 + band), -20);	// PA low, falling
		table16(pg, h + 0x0AE, 4, 100, 50);		// TX on delay
		table16(pg, h + 0x0AE + 2, 4, 1800, 100);	// TX off delay: points 4..7 over 2000
		for (int p = 0; p < 8; p++) {
			pg[h + 0x067 + 1 + 2 * p] = (uint8_t)(40 + p);
			pg[h + 0x067 + 2 + 2 * p] = 0xEE;
		}
		for (int seg = 0; seg < 8; seg++) {
			for (int lvl = 1; lvl <= 9; lvl++) {
				// v = 120 + segment - level, high byte noise that must be ignored
				put16(pg + h + 0x0CF + 1 + 18 * seg + 2 * (lvl - 1),
					(uint16_t)(0xAB00 | (uint8_t)(120 + seg - lvl + (h ? 10 : 0))));
			}
		}
	}
	pg[0x43F] = 0x90;
}

// The NAND as the board reads it: nand_page at GD88_CAL_NAND_ADDR; reads longer than fail_above fail
static uint32_t fail_above = 0xFFFFFFFFu, nand_reads;
static bool nand_reader(uint32_t addr, void *buf, uint32_t len)
{
	nand_reads++;
	if (len > fail_above || addr < GD88_CAL_NAND_ADDR || addr + len > GD88_CAL_NAND_ADDR + GD88_CAL_LEN) {
		return false;
	}
	memcpy(buf, nand_page + (addr - GD88_CAL_NAND_ADDR), len);
	return true;
}

static void test_nand_load(void)
{
	// NAND newer: read whole, straight from the reader
	build(flash_page, 3);
	build(nand_page, 4);
	put16(nand_page + 0x045 + 1, 1234);
	nand_reads = 0;
	CHECK(gd88_cal_load(flash_page, nand_reader));
	CHECK(gd88_cal_source() == GD88_CAL_NAND && gd88_cal_counter() == 4 && nand_reads == 2);
	CHECK(gd88_cal_pa(403175000, true) == 1234);
	// Flash newer: only the NAND header is read
	put32(flash_page + 4, 9);
	nand_reads = 0;
	CHECK(gd88_cal_load(flash_page, nand_reader));
	CHECK(gd88_cal_source() == GD88_CAL_FLASH && gd88_cal_counter() == 9 && nand_reads == 1);
	CHECK(gd88_cal_pa(403175000, true) == 1500);
	// NAND wins on its header but the page read fails: the flash copy, or nothing without one
	put32(flash_page + 4, 2);
	fail_above = 8;
	CHECK(gd88_cal_load(flash_page, nand_reader));
	CHECK(gd88_cal_source() == GD88_CAL_FLASH && gd88_cal_counter() == 2);
	CHECK(!gd88_cal_load(NULL, nand_reader));
	CHECK(gd88_cal_source() == GD88_CAL_NONE && !gd88_cal_valid());
	// The header read fails too: as if there were no NAND
	fail_above = 0;
	CHECK(gd88_cal_load(flash_page, nand_reader) && gd88_cal_source() == GD88_CAL_FLASH);
	CHECK(!gd88_cal_load(NULL, nand_reader));
	fail_above = 0xFFFFFFFFu;
	// No NAND at all
	CHECK(!gd88_cal_load(NULL, NULL));
}

static void test_choice(void)
{
	build(flash_page, 5);
	build(nand_page, 7);
	CHECK(gd88_cal_choose(flash_page, nand_page) == GD88_CAL_NAND);
	put32(flash_page + 4, 8);
	CHECK(gd88_cal_choose(flash_page, nand_page) == GD88_CAL_FLASH);
	CHECK(gd88_cal_choose(flash_page, NULL) == GD88_CAL_FLASH);
	CHECK(gd88_cal_choose(NULL, nand_page) == GD88_CAL_NAND);
	CHECK(gd88_cal_choose(NULL, NULL) == GD88_CAL_NONE);
	flash_page[0] = 'X';
	CHECK(gd88_cal_choose(flash_page, nand_page) == GD88_CAL_NAND);
	nand_page[3] = 0xFF;
	CHECK(gd88_cal_choose(flash_page, nand_page) == GD88_CAL_NONE);

	CHECK(!gd88_cal_load(flash_page, nand_reader));
	CHECK(!gd88_cal_valid() && gd88_cal_source() == GD88_CAL_NONE && gd88_cal_counter() == 0);
	CHECK(gd88_cal_pa(446000000, true) == 0 && gd88_cal_rx_tune(446000000) == 0);
	CHECK(gd88_cal_tx_center() == 0x80 && gd88_cal_squelch_db(446000000, 5) == 136);

	build(flash_page, 12);
	CHECK(gd88_cal_load(flash_page, NULL));
	CHECK(gd88_cal_valid() && gd88_cal_source() == GD88_CAL_FLASH && gd88_cal_counter() == 12);
	// The page is copied: later changes to the source don't show
	put16(flash_page + 0x045 + 1, 7);
	CHECK(gd88_cal_pa(403175000, true) == 1500);
}

static void test_interpolation(void)
{
	build(flash_page, 1);
	gd88_cal_load(flash_page, NULL);
	// UHF: at and below point 1 flat, exact points, midpoint, above point 8 flat at point 8
	CHECK(gd88_cal_pa(400000000, true) == 1500);
	CHECK(gd88_cal_pa(403175000, true) == 1500);
	CHECK(gd88_cal_pa(414175000, true) == 1600);
	CHECK(gd88_cal_pa(408675000, true) == 1550);
	CHECK(gd88_cal_pa(478825000, true) == 2200);
	CHECK(gd88_cal_pa(480000000, true) == 2200);
	// Points 3 -> 4 are 11.45 MHz apart: a quarter of the way is 25.0, a third 33.33 -> 33
	CHECK(gd88_cal_pa(425175000 + 2862500, true) == 1725);
	CHECK(gd88_cal_pa(425175000 + 3816667, true) == 1733);
	// Rounding half up on a falling table: 900 -> 880 over 11 MHz, at 0.55 MHz -1.0, at 0.275 MHz -0.5 -> 900
	CHECK(gd88_cal_pa(403175000 + 550000, false) == 899);
	CHECK(gd88_cal_pa(403175000 + 275000, false) == 900);
	CHECK(gd88_cal_pa(403175000 + 275001, false) == 899);
	// VHF half
	CHECK(gd88_cal_pa(136000000, true) == 2500);
	CHECK(gd88_cal_pa(144125000, true) == 2650);
	CHECK(gd88_cal_pa(174000000, false) == 1760);
	CHECK(gd88_cal_rx_tune(146125000) == 3020);
	CHECK(gd88_cal_rx_tune(436625000) == 2030);
	// Modulation: the first byte of each pair
	CHECK(gd88_cal_mod(403175000) == 40 && gd88_cal_mod(478825000) == 47);
	CHECK(gd88_cal_mod(419675000) == 42);	// halfway 41 -> 42 rounds up
	CHECK(gd88_cal_tx_center() == 0x90);
}

static void test_limits(void)
{
	build(flash_page, 1);
	put16(flash_page + 0x045 + 1 + 2 * 3, 0xFFFF);	// point 4 erased
	put16(flash_page + 0x056 + 1 + 2 * 0, 0);
	gd88_cal_load(flash_page, NULL);
	CHECK(gd88_cal_pa(436625000, true) == 0);
	CHECK(gd88_cal_pa(400000000, false) == 0);
	CHECK(gd88_cal_pa(414175000, true) == 1600);

	uint16_t on, off;
	gd88_cal_tx_delays(403175000, &on, &off);
	CHECK(on == 100 && off == 1800);
	gd88_cal_tx_delays(425175000, &on, &off);
	CHECK(on == 200 && off == 2000);
	gd88_cal_tx_delays(436625000, &on, &off);
	CHECK(on == 250 && off == 0);	// 2100 > 2000
	gd88_cal_tx_delays(146125000, &on, &off);
	CHECK(on == 200 && off == 2000);
}

static void test_squelch(void)
{
	build(flash_page, 1);
	gd88_cal_load(flash_page, NULL);
	CHECK(gd88_cal_squelch_db(446000000, 0) == 136);
	CHECK(gd88_cal_squelch_db(446000000, 10) == 136);
	CHECK(gd88_cal_squelch_db(405000000, 1) == 119);	// segment 1
	CHECK(gd88_cal_squelch_db(409999999, 9) == 111);
	CHECK(gd88_cal_squelch_db(410000000, 1) == 120);	// an edge belongs to the next segment
	CHECK(gd88_cal_squelch_db(469999999, 3) == 123);	// segment 7
	CHECK(gd88_cal_squelch_db(470000000, 3) == 124);	// segment 8
	CHECK(gd88_cal_squelch_db(479000000, 9) == 118);
	CHECK(gd88_cal_squelch_db(141999999, 1) == 129);	// VHF segment 1
	CHECK(gd88_cal_squelch_db(142000000, 1) == 130);
	CHECK(gd88_cal_squelch_db(173000000, 2) == 135);	// VHF segment 8

}

// The main chip reads the front end's gain high on both bands
static void test_rssi(void)
{
	CHECK(gd88_rssi_antenna_dbm(-74) == -100);
	CHECK(gd88_rssi_antenna_dbm(-160) == -186);
}

static void test_main_pa(void)
{
	gd88_cal_load(NULL, NULL);
	CHECK(gd88_cal_main_pa(446000000) == GD88_MAIN_PA_MAX);	// no page: the top
	build(flash_page, 1);
	const uint8_t uhf[GD88_CAL_POINTS] = { 9, 10, 11, 12, 13, 14, 15, 0xFF }, vhf[GD88_CAL_POINTS] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	memcpy(flash_page + 0x09C, uhf, sizeof(uhf));
	memcpy(flash_page + 0x400 + 0x09C, vhf, sizeof(vhf));
	gd88_cal_load(flash_page, NULL);
	CHECK(gd88_cal_main_pa(400000000) == 9);		// below point 1: point 1's
	CHECK(gd88_cal_main_pa(414174999) == 9);
	CHECK(gd88_cal_main_pa(414175000) == 10);		// a step at each point, no interpolation
	CHECK(gd88_cal_main_pa(469825000) == 15);
	CHECK(gd88_cal_main_pa(478825000) == GD88_MAIN_PA_MAX);	// unwritten: the top
	CHECK(gd88_cal_main_pa(136000000) == 1);
	CHECK(gd88_cal_main_pa(152125000) == 4);
	CHECK(gd88_cal_main_pa(174000000) == 8);
}

static void test_tx_plan(void)
{
	gd88_tx_plan_t p = { 11, 22, 33 };
	// No page: refused, and the plan isn't touched
	CHECK(!gd88_cal_load(NULL, NULL));
	CHECK(!gd88_cal_tx_plan(403175000, 4, &p) && p.pa == 11 && p.on_us == 22 && p.off_us == 33);
	CHECK(gd88_cal_zero(403175000) == 0);

	build(flash_page, 1);
	gd88_cal_load(flash_page, NULL);
	// Each level is its place along the rows at the frequency: UHF 900 (0x056) and 1500 (0x045) at 403.175 MHz, the
	// first point; the delays come with them
	const gd88_power_band_t *u = &gd88_tx_levels[1], *v = &gd88_tx_levels[0];
	CHECK(gd88_cal_tx_plan(403175000, 0, &p) && p.pa == gd88_power_drive(u->level[0][0], 900, 1500) &&
		p.on_us == 100 && p.off_us == 1800);
	CHECK(gd88_cal_tx_plan(403175000, 2, &p) && p.pa == gd88_power_drive(u->level[2][0], 900, 1500));
	CHECK(gd88_cal_tx_plan(403175000, 4, &p) && p.pa == gd88_power_drive(u->level[4][0], 900, 1500));
	// VHF: 1860 and 2700 at 146.125 MHz (point 3)
	CHECK(gd88_cal_tx_plan(146125000, 1, &p) && p.pa == gd88_power_drive(v->level[1][2], 1860, 2700) && p.on_us == 200);
	CHECK(gd88_cal_tx_plan(146125000, 4, &p) && p.pa == gd88_power_drive(v->level[4][2], 1860, 2700));
	CHECK(gd88_cal_zero(403175000) == gd88_power_drive(u->zero[0], 900, 1500));
	CHECK(gd88_cal_zero(146125000) == gd88_power_drive(v->zero[2], 1860, 2700));
	CHECK(!gd88_cal_tx_plan(403175000, GD88_POWER_LEVELS, &p));
	// A PA row that isn't one (erased, or beyond the DAC) refuses just that frequency, every level
	put16(flash_page + 0x045 + 1 + 2 * 3, 0xFFFF);
	put16(flash_page + 0x056 + 1 + 2 * 0, 0);
	gd88_cal_load(flash_page, NULL);
	CHECK(!gd88_cal_tx_plan(436625000, 4, &p) && !gd88_cal_tx_plan(436625000, 0, &p));
	CHECK(!gd88_cal_tx_plan(400000000, 0, &p));
	CHECK(gd88_cal_tx_plan(414175000, 4, &p));
}

// The rule, and the table itself: at every calibration point, on rows from the bench radio's page,
// every level rises with its number and the zero point sits under the lowest
static void test_power_drive(void)
{
	CHECK(gd88_power_drive(0, 1177, 3024) == 1177);
	CHECK(gd88_power_drive(1000, 1177, 3024) == 3024);
	CHECK(gd88_power_drive(100, 1177, 3024) == 1177 + 185);	// 184.7 rounds up
	CHECK(gd88_power_drive(-300, 1177, 3024) == 1177 - 554);	// -554.1
	CHECK(gd88_power_drive(-1, 1000, 1500) == 1000);		// -0.5 rounds up
	CHECK(gd88_power_drive(-3, 1000, 1500) == 999);			// -1.5 rounds up
	CHECK(gd88_power_drive(500, 1000, 1000) == 1000);
	CHECK(gd88_power_drive(0, 0, 3024) == 0);
	CHECK(gd88_power_drive(0, 2000, 1000) == 0);
	CHECK(gd88_power_drive(-2000, 1000, 1500) == 0);		// at 0: no drive
	CHECK(gd88_power_drive(2000, 2000, 4000) == 0);			// past the DAC
	// [VHF, UHF][point]: low row, high row
	static const uint16_t rows[2][GD88_CAL_POINTS][2] = {
		{ { 1281, 3019 }, { 1316, 2982 }, { 1373, 2959 }, { 1415, 2929 }, { 1433, 2855 }, { 1456, 2840 },
			{ 1472, 2825 }, { 1353, 2959 } },
		{ { 976, 3007 }, { 922, 2989 }, { 988, 3000 }, { 1114, 3028 }, { 1198, 3023 }, { 1250, 2999 },
			{ 1326, 2993 }, { 1363, 3000 } },
	};
	for (int b = 0; b < 2; b++) {
		const gd88_power_band_t *g = &gd88_tx_levels[b];
		for (uint8_t pt = 0; pt < GD88_CAL_POINTS; pt++) {
			const uint16_t *r = rows[b][pt];
			uint16_t prev = gd88_power_drive(g->zero[pt], r[0], r[1]);
			CHECK(prev > 0);
			for (uint8_t lv = 0; lv < GD88_POWER_LEVELS; lv++) {
				uint16_t d = gd88_power_drive(g->level[lv][pt], r[0], r[1]);
				CHECK(d > prev);
				prev = d;
			}
		}
	}
}

static void test_apc(void)
{
	CHECK(gd88_apc_level(1500, 0) == 0);
	CHECK(gd88_apc_level(1500, GD88_APC_STEPS) == 1500);
	CHECK(gd88_apc_level(1500, GD88_APC_STEPS + 50) == 1500);
	CHECK(gd88_apc_level(1500, GD88_APC_STEPS / 2) == 750);
	CHECK(gd88_apc_level(0, 77) == 0);
	for (uint16_t t = 1; t <= 4095; t = (uint16_t)(t * 3 / 2 + 1)) {
		uint16_t prev = 0;
		for (uint16_t i = 0; i <= GD88_APC_STEPS; i++) {
			uint16_t v = gd88_apc_level(t, i);
			CHECK(v >= prev && v <= t);	// monotonic, never above the target
			prev = v;
		}
	}
	// Slow at both ends: the first and last steps move far less than the middle ones
	CHECK(gd88_apc_level(4095, 1) < 4 && gd88_apc_level(4095, 179) > 4095 - 4);
}

// DMR keying: the lead is the shortest with the PA up for the first symbol, the page's TX-on delay on top; the shared
// hold ends GD88_DMR_OFF_AHEAD_US before the last symbol, whatever woke the TX-off; past that point it starts at once and
// counts as late
static void test_dmr_timing(void)
{
	CHECK(gd88_dmr_rf_tx_lead(0) == 16);
	CHECK(gd88_dmr_rf_tx_lead(1000) == 26);
	// B's own transmitter: its sequence runs in series
	CHECK(gd88_dmr_own_rf_tx_lead(0) == 25);
	CHECK(gd88_dmr_own_rf_tx_lead(1000) == 35);
	const uint8_t lead = gd88_dmr_rf_tx_lead(0);
	uint32_t at = hrc_rfburst_off_at_us(lead) - GD88_DMR_OFF_AHEAD_US;
	CHECK(at == 1600u + 850u + 27500u - GD88_DMR_OFF_AHEAD_US);
	CHECK(hrc_rfburst_hold_us(GD88_DMR_OFF_AHEAD_US, lead) == at);
	CHECK(hrc_rfburst_hold_us(at + GD88_DMR_OFF_AHEAD_US, lead) == 0);
	CHECK(hrc_rfburst_late_us(at + 900u + GD88_DMR_OFF_AHEAD_US, lead) == 900u);
	CHECK(hrc_rfburst_late_us(20000u + GD88_DMR_OFF_AHEAD_US, lead) == 0);
}

// An FD6818 family main's squelch (segment 1 at 405 MHz: level L's threshold is 120 - L dB, 0x67 = 2 x (49 + L))
static void test_fd_squelch(void)
{
	build(flash_page, 1);
	gd88_cal_load(flash_page, NULL);
	const uint32_t f = 405000000;
	CHECK(gd88_fd_squelch_noise(f, 200, 20, 10, false) == radio_squelch_open_below(9) - 1u);	// strong and quiet
	uint8_t n = gd88_fd_squelch_noise(f, 108, 30, 10, false);	// level 5's threshold exactly
	CHECK(radio_squelch_read(5, n, true).opens && !radio_squelch_read(6, n, true).opens);
	n = gd88_fd_squelch_noise(f, 107, 30, 10, false);	// half a dB under: level 5 holds, doesn't open
	CHECK(!radio_squelch_read(5, n, true).opens && radio_squelch_read(5, n, true).holds);
	n = gd88_fd_squelch_noise(f, 105, 30, 10, false);	// under level 4's: level 5 closes
	CHECK(!radio_squelch_read(5, n, true).holds && radio_squelch_read(3, n, true).opens);
	n = gd88_fd_squelch_noise(f, 95, 30, 10, false);	// level 1 holds 3 dB under its threshold, no further
	CHECK(!radio_squelch_read(1, n, true).opens && radio_squelch_read(1, n, true).holds);
	CHECK(gd88_fd_squelch_noise(f, 93, 30, 10, false) == 0x7F);
	CHECK(gd88_fd_squelch_noise(f, 0xA8, 49, 10, false) == 0x7F);		// noise over the limit (41 here): shut
	CHECK(gd88_fd_squelch_noise(f, 0x1A8, 49, 10, false) == 0x7F);		// 0x67's upper bits ignored
	CHECK(gd88_fd_squelch_noise(f, 60, 44, 10, false) == 0x7F);		// weak: the limit rises to 45, but level 1's isn't met
	CHECK(gd88_fd_squelch_noise(f, 200, 41, 10, false) != 0x7F && gd88_fd_squelch_noise(f, 200, 40, 10, true) == 0x7F);
	CHECK(gd88_fd_squelch_noise(f, 200, 20, 140, false) != 0x7F && gd88_fd_squelch_noise(f, 200, 20, 141, false) == 0x7F);
	CHECK(gd88_fd_squelch_noise(f, 200, 20, 0x178, true) != 0x7F && gd88_fd_squelch_noise(f, 200, 20, 121, true) == 0x7F);
}

int main(void)
{
	test_choice();
	test_nand_load();
	test_interpolation();
	test_limits();
	test_squelch();
	test_rssi();
	test_main_pa();
	test_fd_squelch();
	test_tx_plan();
	test_power_drive();
	test_apc();
	test_dmr_timing();
	if (failures) {
		printf("gd88CalTest: %d failures\n", failures);
		return 1;
	}
	printf("gd88CalTest: all passed\n");
	return 0;
}
