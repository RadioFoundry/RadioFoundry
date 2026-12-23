// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The power switch, a knob or a button (core/radio/power_switch.h)
#include <stdio.h>
#include "radio/power_switch.h"

static int failures;
static int checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

enum { KNOB, BUTTON };

// n polls at one level; returns the last answer
static bool feed(pwrsw_t *s, bool button, bool active, unsigned n)
{
	bool off = false;

	for (unsigned i = 0; i < n; i++)
		off = pwrsw_off(s, button, active);
	return off;
}

static void test_knob(void)
{
	pwrsw_t s = { 0 };

	CHECK(!feed(&s, KNOB, false, 10));
	CHECK(!feed(&s, KNOB, true, PWRSW_KNOB_POLLS - 1));
	CHECK(feed(&s, KNOB, true, 1));
	CHECK(feed(&s, KNOB, true, 1000));	// and stays off
	CHECK(!feed(&s, KNOB, false, 1));	// on at the first poll that says so
	// A bouncing contact, never at off for PWRSW_KNOB_POLLS polls in a row
	for (int i = 0; i < 50; i++) {
		CHECK(!feed(&s, KNOB, true, PWRSW_KNOB_POLLS - 1));
		CHECK(!feed(&s, KNOB, false, 1));
	}
}

// Turned off before the first poll: the position counts, no change has to be seen
static void test_knob_off_from_the_start(void)
{
	pwrsw_t s = { 0 };

	CHECK(feed(&s, KNOB, true, PWRSW_KNOB_POLLS));
}

static void test_button(void)
{
	pwrsw_t s = { 0 };

	// The press that switched the radio on, held long past 2 s, never switches it off
	CHECK(!feed(&s, BUTTON, true, 100));
	CHECK(!feed(&s, BUTTON, false, 1));
	// A press short of 2 s isn't off, and it doesn't add up with the next one
	CHECK(!feed(&s, BUTTON, true, PWRSW_BUTTON_POLLS - 1));
	CHECK(!feed(&s, BUTTON, false, 1));
	CHECK(!feed(&s, BUTTON, true, PWRSW_BUTTON_POLLS - 1));
	CHECK(feed(&s, BUTTON, true, 1));
	CHECK(feed(&s, BUTTON, true, 1));	// stays off while still held
}

// The times a user meets, whatever the poll counts are: a knob is off in 300 ms, a button takes a 2 s hold
static void test_times(void)
{
	pwrsw_t knob = { 0 }, button = { 0 };

	CHECK(!feed(&knob, KNOB, true, 200 / PWRSW_POLL_MS));
	CHECK(feed(&knob, KNOB, true, 100 / PWRSW_POLL_MS));
	CHECK(!feed(&button, BUTTON, false, 1));
	CHECK(!feed(&button, BUTTON, true, 1900 / PWRSW_POLL_MS));
	CHECK(feed(&button, BUTTON, true, 100 / PWRSW_POLL_MS));
}

// A knob sensed through the battery line: a flat pack still reads on, the broken line off
static void test_battery_line(void)
{
	CHECK(!pwrsw_battery_off(6000));
	CHECK(!pwrsw_battery_off(PWRSW_OFF_MV));
	CHECK(pwrsw_battery_off(PWRSW_OFF_MV - 1));
	CHECK(pwrsw_battery_off(0));
}

int main(void)
{
	test_knob();
	test_battery_line();
	test_knob_off_from_the_start();
	test_button();
	test_times();
	printf("# powerSwitchTest: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
