// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A board's RSSI correction by frequency (drivers/rf/rssi_cal): points within a band, the gap between bands, the ends
#include <stdio.h>
#include <stddef.h>
#include "rf/rssi_cal/rssi_cal.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static void test_rssi_cal(void)
{
	static const rssi_cal_t t[] = { { 136, -26 }, { 140, -36 }, { 174, -40 }, { 400, -25 }, { 446, -25 },
					       { 461, -20 }, { 480, -20 } };
	uint8_t n = sizeof(t) / sizeof(t[0]);
	CHECK(rssi_cal_db(NULL, 0, 146000000u) == 0);
	CHECK(rssi_cal_db(t, n, 100000000u) == -26);	// below the first point
	CHECK(rssi_cal_db(t, n, 136000000u) == -26);
	CHECK(rssi_cal_db(t, n, 138000000u) == -31);	// halfway
	CHECK(rssi_cal_db(t, n, 157000000u) == -38);
	CHECK(rssi_cal_db(t, n, 174000000u) == -40);
	CHECK(rssi_cal_db(t, n, 220000000u) == -40);	// between the bands: the nearer end
	CHECK(rssi_cal_db(t, n, 350000000u) == -25);
	CHECK(rssi_cal_db(t, n, 449000000u) == -24);
	CHECK(rssi_cal_db(t, n, 470000000u) == -20);
	CHECK(rssi_cal_db(t, n, 520000000u) == -20);	// past the last point
	CHECK(rssi_cal_db(t, 1, 446000000u) == -26);
}

int main(void)
{
	test_rssi_cal();
	printf("# rssiCalTest: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
