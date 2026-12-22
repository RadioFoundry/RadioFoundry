// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FM transmit's tones through a line input (drivers/audio/line_tones): the line taken and given back, the peaks, a
// keyed tone, a DTMF pair, and a refused line or player leaving the microphone in place
#include <stdio.h>
#include <string.h>
#include "audio/line_tones/line_tones.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static bool line, line_ok = true, play_ok = true;
static int line_offs, stops;
static uint16_t f1, f2;
static uint8_t a1, a2;

static bool fake_line(bool on)
{
	if (on && !line_ok)
		return false;
	if (!on)
		line_offs++;
	line = on;
	return true;
}

static bool fake_play(uint16_t x1, uint8_t y1, uint16_t x2, uint8_t y2)
{
	if (!play_ok)
		return false;
	f1 = x1, a1 = y1, f2 = x2, a2 = y2;
	return true;
}

static void fake_stop(void)
{
	stops++;
}

static const line_tones_t t = {
	.line_in = fake_line, .play = fake_play, .stop = fake_stop, .tone_amp = 56, .dtmf_low = 18, .dtmf_high = 24,
};

int main(void)
{
	// Off before any tone: the microphone stays, nothing written
	line_tones_off(&t);
	CHECK(line_offs == 0 && stops == 0);
	CHECK(!line_tones_key(&t, true));	// no tone to key

	// A tone: the line, the tone's peak; keyed up and down keeps the frequency
	CHECK(line_tones_tone(&t, 1750) && line && f1 == 1750 && a1 == 56 && a2 == 0);
	CHECK(line_tones_key(&t, false) && f1 == 1750 && a1 == 0);
	CHECK(line_tones_key(&t, true) && a1 == 56);
	CHECK(line_tones_tone(&t, 0) && !line && line_offs == 1 && stops == 1);
	CHECK(!line_tones_key(&t, true));

	// DTMF: the pair at the low and high peaks; a new digit changes only the pair; 0 the microphone back once
	CHECK(line_tones_dtmf(&t, '1') && line && f1 == 697 && a1 == 18 && f2 == 1209 && a2 == 24);
	CHECK(line_tones_dtmf(&t, 'D') && f1 == 941 && f2 == 1633 && line_offs == 1);
	CHECK(!line_tones_key(&t, true));	// a DTMF pair isn't a keyed tone
	CHECK(!line_tones_dtmf(&t, 'x') && line);	// not a digit: refused, the pair plays on
	CHECK(line_tones_dtmf(&t, 0) && !line && line_offs == 2);
	line_tones_off(&t);
	CHECK(line_offs == 2);	// given back once only

	// The line refused: false and nothing to give back
	line_ok = false;
	CHECK(!line_tones_tone(&t, 1750) && !line && stops == 3 && line_offs == 3);
	line_ok = true;
	// The player refused: the line given back at once
	play_ok = false;
	CHECK(!line_tones_dtmf(&t, '5') && !line && line_offs == 4);
	play_ok = true;

	printf("%s: %s\n", __FILE__, failures ? "FAILED" : "ok");
	return failures != 0;
}
