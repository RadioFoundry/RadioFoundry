// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Fox hunt's pure part (radio_hunt.h)
#include "config.h"
#if CONFIG_FOX_HUNT
#include "radio/radio_hunt.h"
#include <string.h>

void hunt_reset(hunt_t *h)
{
	memset(h, 0, sizeof(*h));
}

static void span_follow(hunt_t *h)
{
	if (h->level > h->lo + HUNT_SPAN_DB - HUNT_SPAN_EDGE_DB) {
		h->lo = (int16_t)(h->level - HUNT_SPAN_DB + HUNT_SPAN_MARGIN_DB);
	} else if (h->level < h->lo + HUNT_SPAN_EDGE_DB) {
		h->lo = (int16_t)(h->level - HUNT_SPAN_MARGIN_DB);
	}
}

void hunt_sample(hunt_t *h, int16_t dbm, uint32_t now_ms)
{
	int32_t x = (int32_t)dbm * 16;
	if (!h->have) {
		h->avg_q4 = x;
		h->have = true;
		h->peak = dbm;
		h->lo = (int16_t)(dbm - HUNT_SPAN_DB / 2);
		h->hist_ms = now_ms - HUNT_HIST_MS;	// the first reading is a history sample at once
	} else {
		h->avg_q4 += (x - h->avg_q4) / 4;	// a quarter of the way each 25 ms poll: about 100 ms to settle
	}
	// Rounded to the nearest dB, halves away from zero, so a steady -80 reads -80 and not -81
	h->level = (int16_t)(h->avg_q4 >= 0 ? (h->avg_q4 + 8) / 16 : -((-h->avg_q4 + 8) / 16));
	if (h->level > h->peak) {
		h->peak = h->level;
	}
	span_follow(h);
	if (now_ms - h->hist_ms >= HUNT_HIST_MS) {
		h->hist_ms = now_ms;
		h->hist[h->hist_pos] = (int8_t)(h->level < -128 ? -128 : h->level > 127 ? 127 : h->level);
		h->hist_pos = (uint8_t)((h->hist_pos + 1u) % HUNT_HIST_N);
		if (h->hist_n < HUNT_HIST_N) {
			h->hist_n++;
		}
	}
}

void hunt_peak_reset(hunt_t *h)
{
	h->peak = h->level;
}

void hunt_zero(hunt_t *h, bool on)
{
	h->zeroed = on && h->have;
	h->ref = h->level;
}

uint8_t hunt_strength(const hunt_t *h)
{
	if (!h->have) {
		return 0;
	}
	int32_t s = h->zeroed ? ((int32_t)h->level - h->ref + HUNT_ZERO_SPAN_DB) * 100 / (2 * HUNT_ZERO_SPAN_DB)
			      : ((int32_t)h->level - h->lo) * 100 / HUNT_SPAN_DB;
	return (uint8_t)(s < 0 ? 0 : s > 100 ? 100 : s);
}

uint8_t hunt_history(const hunt_t *h, int8_t *out, uint8_t n)
{
	uint8_t k = h->hist_n < n ? h->hist_n : n;
	uint8_t start = (uint8_t)((h->hist_pos + HUNT_HIST_N - k) % HUNT_HIST_N);	// the newest k
	for (uint8_t i = 0; i < k; i++) {
		out[i] = h->hist[(start + i) % HUNT_HIST_N];
	}
	return k;
}

// The tick's period at each tenth of the strength: about a third shorter a step, as a Geiger counter speeds up
static const uint16_t tick_ms[11] = { 1000, 750, 560, 420, 320, 240, 180, 135, 100, 80, 60 };

uint32_t hunt_tick_period_ms(uint8_t s)
{
	if (s >= 100) {
		return tick_ms[10];
	}
	uint8_t i = s / 10u, f = s % 10u;
	return tick_ms[i] - (uint32_t)(tick_ms[i] - tick_ms[i + 1]) * f / 10u;
}

uint16_t hunt_pitch_hz(uint8_t s)
{
	if (s > 100) {
		s = 100;
	}
	return (uint16_t)(HUNT_PITCH_LO_HZ + (uint32_t)(HUNT_PITCH_HI_HZ - HUNT_PITCH_LO_HZ) * s / 100u);
}

bool hunt_sound_due(hunt_t *h, uint8_t mode, uint8_t s, uint32_t now_ms, uint16_t *hz, uint16_t *ms)
{
	uint32_t period;
	switch (mode) {
	case HUNT_AUDIO_TICKS:
		period = hunt_tick_period_ms(s);
		*hz = HUNT_TICK_HZ;
		*ms = HUNT_TICK_MS;
		break;
	case HUNT_AUDIO_PITCH:
		period = HUNT_TONE_PERIOD_MS;
		*hz = hunt_pitch_hz(s);
		*ms = HUNT_TONE_MS;
		break;
	case HUNT_AUDIO_BOTH:
		period = hunt_tick_period_ms(s);
		*hz = hunt_pitch_hz(s);
		*ms = HUNT_TICK_MS;
		break;
	default:
		return false;
	}
	// A stronger signal shortens the wait already running, so the sound answers a turn of the antenna at once
	if (now_ms - h->sound_ms < period) {
		return false;
	}
	h->sound_ms = now_ms;
	return true;
}

uint32_t hunt_offset_hz(uint8_t step, bool wide)
{
	static const uint16_t khz[HUNT_OFFSET_STEPS] = { 0, 5, 10, 15, 25 };
	if (step >= HUNT_OFFSET_STEPS) {
		step = HUNT_OFFSET_STEPS - 1u;
	}
	return (uint32_t)khz[step] * 1000u * (wide ? 2u : 1u);
}

uint32_t hunt_rx_hz(uint32_t rx_hz, uint8_t n, uint32_t offset_hz)
{
	uint64_t hz = ((uint64_t)rx_hz + offset_hz) * (n == 0 ? 1u : n);
	return hz > UINT32_MAX ? 0u : (uint32_t)hz;
}

uint8_t hunt_harmonics(uint32_t rx_hz, bool (*rx_ok)(uint32_t hz), uint8_t out[HUNT_HARM_MAX])
{
	uint8_t k = 0;
	out[k++] = 1;
	for (uint8_t n = 2; n <= HUNT_HARM_MAX; n++) {
		uint32_t hz = hunt_rx_hz(rx_hz, n, 0);
		if (hz != 0 && rx_ok(hz)) {
			out[k++] = n;
		}
	}
	return k;
}
#endif	// CONFIG_FOX_HUNT
