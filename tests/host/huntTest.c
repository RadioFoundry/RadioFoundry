// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Fox hunt's pure part (core/radio/radio_hunt.c): the smoothing, peak, zero, history, the meter's window, the sound's
// period and pitch, the attenuator's steps and the harmonics a radio can receive (with RX past bands off and on)
#include <stdio.h>
#include <string.h>
#include "radio/radio_hunt.h"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// The level sits inside the meter's window, clear of both edges (where the window would move)
static bool inside(const hunt_t *h)
{
	return h->level >= h->lo + HUNT_SPAN_EDGE_DB && h->level <= h->lo + HUNT_SPAN_DB - HUNT_SPAN_EDGE_DB;
}

// n polls of 25 ms at dbm from t; returns the time after them
static uint32_t feed(hunt_t *h, int16_t dbm, unsigned n, uint32_t t)
{
	for (unsigned i = 0; i < n; i++, t += 25) {
		hunt_sample(h, dbm, t);
	}
	return t;
}

static void test_level(void)
{
	hunt_t h;
	hunt_reset(&h);
	CHECK(hunt_strength(&h) == 0 && hunt_history(&h, (int8_t[4]){ 0 }, 4) == 0);
	uint32_t t = feed(&h, -80, 1, 1000);
	CHECK(h.level == -80 && h.peak == -80);
	// The window starts centered on the first reading
	CHECK(h.lo == -95 && hunt_strength(&h) == 50);
	// A step up settles in about 100 ms (4 polls) to within a few dB, and fully in a while
	t = feed(&h, -60, 4, t);
	CHECK(h.level >= -67 && h.level < -60);
	t = feed(&h, -60, 40, t);
	CHECK(h.level == -60 && h.peak == -60);
	// The window followed it up: the level near its top
	CHECK(inside(&h) && hunt_strength(&h) >= 70 && hunt_strength(&h) <= 90);
	// Back down: the peak stays, the window follows down
	t = feed(&h, -110, 60, t);
	CHECK(h.level == -110 && h.peak == -60 && inside(&h) && hunt_strength(&h) >= 10 && hunt_strength(&h) <= 30);
	hunt_peak_reset(&h);
	CHECK(h.peak == -110);
	// A change that stays inside the window leaves it where it is
	int16_t lo = h.lo;
	t = feed(&h, (int16_t)(lo + HUNT_SPAN_DB / 2), 60, t);
	CHECK(h.lo == lo);
	t = feed(&h, -100, 60, t);
	// Zeroed: 50 at the zero, 0 and 100 at 15 dB either side, clamped past them
	hunt_zero(&h, true);
	CHECK(h.zeroed && h.ref == -100 && hunt_strength(&h) == 50);
	t = feed(&h, -85, 60, t);
	CHECK(hunt_strength(&h) == 100);
	t = feed(&h, -130, 60, t);
	CHECK(hunt_strength(&h) == 0);
	hunt_zero(&h, false);
	CHECK(!h.zeroed);
	(void)t;
	// Can't zero before a reading
	hunt_reset(&h);
	hunt_zero(&h, true);
	CHECK(!h.zeroed);
}

static void test_history(void)
{
	hunt_t h;
	hunt_reset(&h);
	int8_t out[HUNT_HIST_N];
	// One sample at the first reading, then one each 250 ms: 10 polls of 25 ms per sample
	uint32_t t = feed(&h, -90, 1, 0);
	CHECK(hunt_history(&h, out, HUNT_HIST_N) == 1 && out[0] == -90);
	t = feed(&h, -90, 9, t);
	CHECK(hunt_history(&h, out, HUNT_HIST_N) == 1);
	t = feed(&h, -90, 1, t);
	CHECK(hunt_history(&h, out, HUNT_HIST_N) == 2);
	// 40 s of a rising level: the ring keeps the last 30 s, oldest first
	for (int i = 0; i < 160; i++) {
		t = feed(&h, (int16_t)(-120 + i / 4), 10, t);
	}
	uint8_t n = hunt_history(&h, out, HUNT_HIST_N);
	CHECK(n == HUNT_HIST_N);
	bool rising = true;
	for (uint8_t i = 1; i < n; i++) {
		rising = rising && out[i] >= out[i - 1];
	}
	CHECK(rising && out[n - 1] == h.level);
	// Fewer asked: the newest
	int8_t last[3];
	CHECK(hunt_history(&h, last, 3) == 3 && last[2] == out[n - 1] && last[0] == out[n - 3]);
	// A level under -128 dBm is stored as -128
	hunt_reset(&h);
	feed(&h, -140, 1, 0);
	CHECK(hunt_history(&h, out, 1) == 1 && out[0] == -128);
}

static void test_sound(void)
{
	CHECK(hunt_tick_period_ms(0) == 1000 && hunt_tick_period_ms(100) == 60 && hunt_tick_period_ms(200) == 60);
	CHECK(hunt_tick_period_ms(50) == 240 && hunt_tick_period_ms(55) == 210);
	bool falls = true;
	for (uint8_t s = 1; s <= 100; s++) {
		falls = falls && hunt_tick_period_ms(s) <= hunt_tick_period_ms((uint8_t)(s - 1));
	}
	CHECK(falls);
	CHECK(hunt_pitch_hz(0) == HUNT_PITCH_LO_HZ && hunt_pitch_hz(100) == HUNT_PITCH_HI_HZ && hunt_pitch_hz(50) == 1200);

	hunt_t h;
	hunt_reset(&h);
	uint16_t hz, ms;
	CHECK(!hunt_sound_due(&h, HUNT_AUDIO_OFF, 50, 5000, &hz, &ms));
	// Ticks: a fixed pitch, the period from the strength
	CHECK(hunt_sound_due(&h, HUNT_AUDIO_TICKS, 0, 5000, &hz, &ms) && hz == HUNT_TICK_HZ && ms == HUNT_TICK_MS);
	CHECK(!hunt_sound_due(&h, HUNT_AUDIO_TICKS, 0, 5999, &hz, &ms));
	CHECK(hunt_sound_due(&h, HUNT_AUDIO_TICKS, 0, 6000, &hz, &ms));
	// A jump in strength shortens the wait already running
	CHECK(hunt_sound_due(&h, HUNT_AUDIO_TICKS, 100, 6060, &hz, &ms));
	// Pitch: a tone at a fixed rate whose pitch follows the strength
	CHECK(hunt_sound_due(&h, HUNT_AUDIO_PITCH, 100, 7000, &hz, &ms) && hz == HUNT_PITCH_HI_HZ && ms == HUNT_TONE_MS);
	CHECK(!hunt_sound_due(&h, HUNT_AUDIO_PITCH, 0, 7000 + HUNT_TONE_PERIOD_MS - 1, &hz, &ms));
	// Both: the ticks' period at the pitch's tone
	CHECK(hunt_sound_due(&h, HUNT_AUDIO_BOTH, 0, 9000, &hz, &ms) && hz == HUNT_PITCH_LO_HZ && ms == HUNT_TICK_MS);
	CHECK(!hunt_sound_due(&h, HUNT_AUDIO_COUNT, 0, 20000, &hz, &ms));
}

static void test_steps(void)
{
	CHECK(hunt_gain_db(0) == 0 && hunt_gain_db(HUNT_GAIN_STEPS - 1) == 60);
	CHECK(hunt_offset_hz(0, false) == 0 && hunt_offset_hz(1, false) == 5000 && hunt_offset_hz(4, false) == 25000);
	CHECK(hunt_offset_hz(4, true) == 50000 && hunt_offset_hz(99, false) == 25000);
	CHECK(hunt_rx_hz(146520000, 1, 0) == 146520000 && hunt_rx_hz(146520000, 3, 0) == 439560000);
	CHECK(hunt_rx_hz(146520000, 3, 10000) == 439590000 && hunt_rx_hz(146520000, 0, 0) == 146520000);
	CHECK(hunt_rx_hz(3000000000u, 2, 0) == 0);
}

// A radio's bands: 136-174 and 400-480 MHz, and a receive-only extension 480-520 MHz counted only while ext is on
static bool ext;
static bool rx_ok(uint32_t hz)
{
	return (hz >= 136000000u && hz <= 174000000u) || (hz >= 400000000u && hz <= 480000000u) ||
	       (ext && hz > 480000000u && hz <= 520000000u);
}

static void test_harmonics(void)
{
	uint8_t h[HUNT_HARM_MAX];
	// 2 m: the 3rd harmonic in 70 cm; the 2nd (293 MHz) and the 4th and 5th are out of band
	ext = false;
	CHECK(hunt_harmonics(146520000, rx_ok, h) == 2 && h[0] == 1 && h[1] == 3);
	// 162.5 MHz: the 3rd (487.5 MHz) only in the extension: hidden with RX past bands off, offered with it on
	CHECK(hunt_harmonics(162500000, rx_ok, h) == 1);
	ext = true;
	CHECK(hunt_harmonics(162500000, rx_ok, h) == 2 && h[1] == 3);
	ext = false;
	// The band edges: 160 MHz x 3 = 480 MHz is in; 160.01 MHz x 3 isn't
	CHECK(hunt_harmonics(160000000, rx_ok, h) == 2 && h[1] == 3);
	CHECK(hunt_harmonics(160010000, rx_ok, h) == 1);
	// 70 cm: none on this radio; the fox's own frequency always
	CHECK(hunt_harmonics(446000000, rx_ok, h) == 1 && h[0] == 1);
	// A low channel offers several
	CHECK(hunt_harmonics(34000000, rx_ok, h) == 3 && h[1] == 4 && h[2] == 5);	// 136 and 170 MHz
}

int main(void)
{
	test_level();
	test_history();
	test_sound();
	test_steps();
	test_harmonics();
	if (failures) {
		printf("huntTest: %d of %d checks failed\n", failures, checks);
		return 1;
	}
	printf("# huntTest PASSED (%d checks)\n", checks);
	return 0;
}
