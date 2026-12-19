// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The analyzer's settle time follows the board's retune time (scan.h SCAN_SETTLE_MS) unless a board measured its own.
#include <stdio.h>
#include "radio/scan.h"
#include "radio/spectrum.h"

static unsigned failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %d: %s\n", __LINE__, #c); } } while (0)

#ifndef SPECTRUM_SETTLE_OVERRIDDEN
_Static_assert(SPECTRUM_SETTLE_MS == SCAN_SETTLE_MS, "the analyzer settles as long as a scan stop");
#endif

int main(void)
{
	spectrum_t s;
	CHECK(spectrum_start(&s, 446000000, 400000000, 480000000, 12500, 65, 1000));
	CHECK(s.dwell_ms == SPECTRUM_SETTLE_MS && s.due_ms == 1000 + SPECTRUM_SETTLE_MS);
	// Readings before the settle time belong to the previous bin.
	CHECK(!spectrum_sample(&s, -120, 1000 + SPECTRUM_SETTLE_MS - 1));
	CHECK(spectrum_sample(&s, -120, 1000 + SPECTRUM_SETTLE_MS));
	// The minimum dwell is the settle time.
	CHECK(!spectrum_adjust(&s, SPECTRUM_DWELL, (int32_t)SPECTRUM_SETTLE_MS - 1, 2000));
	CHECK(spectrum_adjust(&s, SPECTRUM_DWELL, (int32_t)SPECTRUM_SETTLE_MS, 2000) && s.dwell_ms == SPECTRUM_SETTLE_MS);
	CHECK(spectrum_adjust(&s, SPECTRUM_DWELL, SPECTRUM_DWELL_MAX_MS, 2000));
	CHECK(!spectrum_adjust(&s, SPECTRUM_DWELL, SPECTRUM_DWELL_MAX_MS + 1, 2000));
	printf("%u checks, %u failures\n", checks, failures);
	return failures != 0;
}
