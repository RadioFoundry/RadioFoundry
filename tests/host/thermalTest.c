// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The over-temperature monitor's decisions (core/radio/thermal.c): the warning after THERM_CONFIRM_MS at 85 C and its
// hysteresis down to 80 C, the reminders, the halt after the same hold at 100 C (latched), and the start-up halt on a
// first reading already at 100 C. Readings a second apart, as the radio core takes them.
#include <stdio.h>
#include "radio/thermal.h"

static int failures, checks;

#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static thermal_t t;
static uint32_t now;

// n readings of c10 a second apart; the last event that wasn't NONE (NONE if none)
static therm_event_t feed(int16_t c10, int n)
{
	therm_event_t last = THERM_EV_NONE;
	for (int i = 0; i < n; i++) {
		now += THERM_PERIOD_MS;
		therm_event_t ev = thermal_update(&t, c10, now);
		if (ev != THERM_EV_NONE)
			last = ev;
	}
	return last;
}

static void reset(void)
{
	thermal_init(&t);
	now = 5000;
}

static void warning(void)
{
	reset();
	CHECK(t.level == THERM_OK && t.c10 == THERM_NONE && !t.seen);
	CHECK(thermal_update(&t, THERM_NONE, now) == THERM_EV_NONE && !t.seen);	// no reading: ignored
	CHECK(feed(450, 5) == THERM_EV_NONE && t.level == THERM_OK && t.c10 == 450);
	// 85 C: the first reading starts the hold; 3 s later (the fourth reading) the warning
	CHECK(feed(850, 3) == THERM_EV_NONE && t.level == THERM_OK);
	CHECK(feed(850, 1) == THERM_EV_WARN && t.level == THERM_WARN && t.warnings == 1);
	// A dip under 85 C restarts the hold
	reset();
	feed(300, 1);
	feed(860, 3);
	feed(849, 1);
	CHECK(feed(860, 3) == THERM_EV_NONE && t.level == THERM_OK);
	CHECK(feed(860, 1) == THERM_EV_WARN);
	// Hysteresis: anywhere from 80 C up keeps it, under 80 C clears it at once
	CHECK(feed(800, 10) == THERM_EV_NONE && t.level == THERM_WARN);
	CHECK(feed(799, 1) == THERM_EV_NONE && t.level == THERM_OK);
	// Back up: the hold again, then a second warning
	CHECK(feed(870, 3) == THERM_EV_NONE && t.level == THERM_OK);
	CHECK(feed(870, 1) == THERM_EV_WARN && t.warnings == 2);
}

static void reminders(void)
{
	reset();
	feed(900, 4);
	CHECK(t.level == THERM_WARN && t.reminders == 0);
	// Every THERM_REMIND_MS while it lasts, never in between
	int n = (int)(THERM_REMIND_MS / THERM_PERIOD_MS);
	CHECK(feed(900, n - 1) == THERM_EV_NONE);
	CHECK(feed(900, 1) == THERM_EV_REMIND && t.reminders == 1);
	CHECK(feed(900, n - 1) == THERM_EV_NONE);
	CHECK(feed(900, 1) == THERM_EV_REMIND && t.reminders == 2 && t.warnings == 1);
}

static void halt(void)
{
	reset();
	feed(300, 2);
	// 100 C: 3 s, as for the warning; the warning comes on the same reading and the halt wins
	CHECK(feed(1000, 3) == THERM_EV_NONE && t.level == THERM_OK);
	CHECK(feed(1000, 1) == THERM_EV_HALT && t.level == THERM_HALT && t.halts == 1);
	// Latched: nothing more, whatever the readings
	CHECK(feed(200, 10) == THERM_EV_NONE && t.level == THERM_HALT && t.halts == 1);
	CHECK(feed(1200, 10) == THERM_EV_NONE && t.level == THERM_HALT);
	// From the warning, a dip under 100 C restarts the halt's hold
	reset();
	feed(900, 4);
	CHECK(t.level == THERM_WARN);
	feed(1005, 3);
	feed(995, 1);
	CHECK(feed(1005, 3) == THERM_EV_NONE && t.level == THERM_WARN);
	CHECK(feed(1005, 1) == THERM_EV_HALT);
}

static void startup(void)
{
	// The first reading already at 100 C: halt at once, no hold (a reset loop can't keep the radio cooking)
	reset();
	CHECK(feed(1000, 1) == THERM_EV_HALT && t.level == THERM_HALT);
	// Missing readings before it don't count as the first
	reset();
	CHECK(thermal_update(&t, THERM_NONE, now) == THERM_EV_NONE);
	CHECK(feed(1001, 1) == THERM_EV_HALT);
	// Just under: the hold applies
	reset();
	CHECK(feed(999, 10) == THERM_EV_WARN && t.level == THERM_WARN);
	// Only the first reading: a later one at 100 C holds 3 s
	reset();
	feed(250, 1);
	CHECK(feed(1000, 1) == THERM_EV_NONE && t.level == THERM_OK);
	// The clock at 0 (the hold start must not read as "none")
	thermal_init(&t);
	CHECK(thermal_update(&t, 900, 0) == THERM_EV_NONE);
	CHECK(thermal_update(&t, 900, 3000) == THERM_EV_WARN);
}

int main(void)
{
	warning();
	reminders();
	halt();
	startup();
	printf("thermalTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
