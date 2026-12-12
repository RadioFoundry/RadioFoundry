// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The receiver's floor per band (core/radio/sql_floor.c): the rules the core's voice-peak hold (track_floor) and the
// FD6818's FM squelch value (fd6818_fm_sql_noise) share. Cases from the DM-32UV's 2026-12-08 readings (gotchas 17.5)
#include <stdio.h>
#include "radio/sql_floor.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static const uint32_t vhf = 146520000u, noaa = 162550000u, uhf = 446000000u;

// A start value: the band's first idle reading at or over it sets the floor at once; lower ones need
// SQL_FLOOR_FALL_POLLS polls; each band learns on its own
static void test_start(void)
{
	sql_floor_t f;
	sql_floor_init(&f, -95, 40);
	CHECK(sql_floor_dbm(&f, vhf) == -95 && !sql_floor_learned(&f, vhf) && !sql_floor_learned(&f, uhf));
	sql_floor_idle(&f, vhf, -86);
	CHECK(sql_floor_learned(&f, vhf) && sql_floor_dbm(&f, vhf) == -86);
	CHECK(!sql_floor_learned(&f, uhf) && sql_floor_dbm(&f, uhf) == -95);
	CHECK(sql_floor_band(299999999u) == 0 && sql_floor_band(SQL_FLOOR_UHF_HZ) == 1);

	sql_floor_init(&f, -95, 40);
	for (unsigned i = 0; i + 1 < SQL_FLOOR_FALL_POLLS; i++) {
		sql_floor_idle(&f, vhf, -109);
		CHECK(!sql_floor_learned(&f, vhf) && sql_floor_dbm(&f, vhf) == -95);
	}
	sql_floor_idle(&f, vhf, -109);
	CHECK(sql_floor_learned(&f, vhf) && sql_floor_dbm(&f, vhf) == -109);

	// "Not known" (the core): no reading is at or over INT16_MAX, so it takes SQL_FLOOR_FALL_POLLS polls, to the
	// highest of them
	sql_floor_init(&f, INT16_MAX, 4);
	static const int16_t first[] = { -125, -120, -128, -126 };
	for (unsigned i = 0; i < sizeof(first) / sizeof(first[0]); i++) {
		CHECK(sql_floor_dbm(&f, vhf) == INT16_MAX);
		sql_floor_idle(&f, vhf, first[i]);
	}
	CHECK(sql_floor_learned(&f, vhf) && sql_floor_dbm(&f, vhf) == -120);
}

// Up 1 dB every rise_polls idle polls over the floor, with no ceiling; a reading under the floor starts the count again
static void test_rise(void)
{
	sql_floor_t f;
	sql_floor_init(&f, -95, 40);
	for (unsigned i = 0; i < SQL_FLOOR_FALL_POLLS; i++) {
		sql_floor_idle(&f, vhf, -109);
	}
	CHECK(sql_floor_dbm(&f, vhf) == -109);
	for (unsigned i = 0; i < 40; i++) {
		sql_floor_idle(&f, vhf, -100);
	}
	CHECK(sql_floor_dbm(&f, vhf) == -108);
	for (int i = 0; i < 2000; i++) {
		sql_floor_idle(&f, vhf, -60);
	}
	CHECK(sql_floor_dbm(&f, vhf) == -60);

	sql_floor_init(&f, INT16_MAX, 4);
	for (int i = 0; i < 10; i++) {
		sql_floor_idle(&f, vhf, -125);
	}
	CHECK(sql_floor_dbm(&f, vhf) == -125);
	for (int i = 0; i < 3; i++) {
		sql_floor_idle(&f, vhf, -70);	// a carrier in the idle polls before the squelch opens: under 4, no rise
	}
	CHECK(sql_floor_dbm(&f, vhf) == -125);
	sql_floor_idle(&f, vhf, -70);
	CHECK(sql_floor_dbm(&f, vhf) == -124);
}

// One bad strength reading doesn't take the floor down (the radio, 2026-12-08: empty 2 m repeater channels at -87 to
// -97 dBm opened to static). With a floor that went down at once, a -160 dBm reading (the register read as 0) set it
// to -160 and the channel passed level 5 for about 800 polls
static void test_bad_readings(void)
{
	sql_floor_t f;
	sql_floor_init(&f, -95, 40);
	for (int i = 0; i < 20; i++) {
		sql_floor_idle(&f, vhf, -105);
	}
	CHECK(sql_floor_dbm(&f, vhf) == -105);
	for (int i = 0; i < 20; i++) {
		sql_floor_idle(&f, vhf, -160);	// under SQL_FLOOR_RSSI_MIN_DBM: never taken
	}
	CHECK(sql_floor_dbm(&f, vhf) == -105);
	sql_floor_idle(&f, vhf, -125);	// one dip, then the channel again
	for (int i = 0; i < 1000; i++) {
		sql_floor_idle(&f, vhf, -105);
	}
	CHECK(sql_floor_dbm(&f, vhf) == -105);
	// Dips spread over the channel's readings never add up to a fall: a reading at the floor starts the count again
	for (int i = 0; i < 40; i++) {
		sql_floor_idle(&f, vhf, (i % 3) == 0 ? -125 : -105);
	}
	CHECK(sql_floor_dbm(&f, vhf) == -105);
	// ... nor across tunes or frequencies: each starts the count again
	for (unsigned t = 0; t < SQL_FLOOR_FALL_POLLS * 2; t++) {
		sql_floor_retune(&f);
		sql_floor_idle(&f, vhf, -125);
	}
	CHECK(sql_floor_dbm(&f, vhf) == -105);
	for (unsigned t = 0; t < SQL_FLOOR_FALL_POLLS * 2; t++) {
		sql_floor_idle(&f, (t & 1) ? vhf : noaa, -125);
	}
	CHECK(sql_floor_dbm(&f, vhf) == -105);
	// A channel that really reads lower takes the floor down, to the highest of its readings under the floor
	static const int16_t low[] = { -112, -114, -111, -113 };
	sql_floor_retune(&f);
	for (unsigned i = 0; i < sizeof(low) / sizeof(low[0]); i++) {
		CHECK(sql_floor_dbm(&f, vhf) == -105);
		sql_floor_idle(&f, vhf, low[i]);
	}
	CHECK(sql_floor_dbm(&f, vhf) == -111);
	// Under SQL_FLOOR_RSSI_MIN_DBM a band never learns
	sql_floor_init(&f, -95, 40);
	for (int i = 0; i < 20; i++) {
		sql_floor_idle(&f, vhf, -140);
	}
	CHECK(!sql_floor_learned(&f, vhf) && sql_floor_dbm(&f, vhf) == -95);
	sql_floor_init(&f, INT16_MAX, 4);
	for (int i = 0; i < 20; i++) {
		sql_floor_idle(&f, vhf, -160);
	}
	CHECK(!sql_floor_learned(&f, vhf) && sql_floor_dbm(&f, vhf) == INT16_MAX);
}

// The bands keep their own floors and counts
static void test_bands(void)
{
	sql_floor_t f;
	sql_floor_init(&f, -95, 40);
	for (int i = 0; i < 20; i++) {
		sql_floor_idle(&f, vhf, -100);
	}
	CHECK(sql_floor_dbm(&f, vhf) == -100 && sql_floor_dbm(&f, uhf) == -95);
	sql_floor_idle(&f, uhf, -90);
	CHECK(sql_floor_dbm(&f, vhf) == -100 && sql_floor_dbm(&f, uhf) == -90);
}

int main(void)
{
	test_start();
	test_rise();
	test_bad_readings();
	test_bands();
	if (failures) {
		printf("sqlFloorTest: %d failures\n", failures);
		return 1;
	}
	printf("sqlFloorTest: all passed\n");
	return 0;
}
