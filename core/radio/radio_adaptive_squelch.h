// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 ChrisVDev
#ifndef RFOUNDRY_RADIO_ADAPTIVE_SQUELCH_H
#define RFOUNDRY_RADIO_ADAPTIVE_SQUELCH_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// Provisional values for 25 ms polls.
#define ADAPTIVE_LEARN_POLLS 40
#define ADAPTIVE_BUCKET_MAX 10

typedef struct {
	int32_t rssi_sum, noise_sum;
	int32_t rssi_floor, noise_floor;	// units x 256
	int16_t rssi_min, rssi_max;
	uint8_t noise_min, noise_max;
	uint8_t samples, bucket;
	bool ready, open;
} radio_adaptive_squelch_t;

static inline void radio_adaptive_reset(radio_adaptive_squelch_t *s)
{
	memset(s, 0, sizeof(*s));
}

static inline int32_t radio_adaptive_filter_delta(int32_t delta, int32_t divisor)
{
	int32_t step = delta / divisor;
	return step != 0 || delta == 0 ? step : delta > 0 ? 1 : -1;
}

static inline bool radio_adaptive_step_track(radio_adaptive_squelch_t *s, int16_t rssi, uint8_t noise, bool tone,
					     uint8_t level, bool track)
{
	if (noise == UINT8_MAX) {
		radio_adaptive_reset(s);
		return false;
	}
	if (!s->ready) {
		if (s->samples == 0) {
			s->rssi_min = s->rssi_max = rssi;
			s->noise_min = s->noise_max = noise;
		}
		if (rssi < s->rssi_min) s->rssi_min = rssi;
		if (rssi > s->rssi_max) s->rssi_max = rssi;
		if (noise < s->noise_min) s->noise_min = noise;
		if (noise > s->noise_max) s->noise_max = noise;
		if ((int32_t)s->rssi_max - s->rssi_min > 8 || s->noise_max - s->noise_min > 12) {
			radio_adaptive_reset(s);
			return false;
		}
		s->rssi_sum += rssi;
		s->noise_sum += noise;
		if (++s->samples == ADAPTIVE_LEARN_POLLS) {
			s->rssi_floor = s->rssi_sum * 256 / ADAPTIVE_LEARN_POLLS;
			s->noise_floor = s->noise_sum * 256 / ADAPTIVE_LEARN_POLLS;
			s->ready = true;
		}
		return false;
	}
	int32_t rd = (int32_t)rssi * 256 - s->rssi_floor;
	int32_t nd = s->noise_floor - (int32_t)noise * 256;
	int32_t margin = (s->open ? 2 : (int32_t)level + 2) * 256;
	bool carrier = rd >= margin && nd >= margin;
	if (!tone) {
		s->bucket = 0;
		s->open = false;
	} else if (carrier) {
		s->bucket = s->bucket >= ADAPTIVE_BUCKET_MAX - 2 ? ADAPTIVE_BUCKET_MAX : s->bucket + 2;
	} else if (s->bucket != 0) {
		s->bucket--;
	}
	if (!s->open && s->bucket >= 6) s->open = true;
	if (s->open && s->bucket == 0) s->open = false;
	if (track && !s->open && !carrier && s->bucket == 0) {
		s->rssi_floor += radio_adaptive_filter_delta(rd, rd < 0 ? 4 : 128);
		s->noise_floor -= radio_adaptive_filter_delta(nd, nd < 0 ? 4 : 128);
	}
	return s->open;
}

static inline bool radio_adaptive_step(radio_adaptive_squelch_t *s, int16_t rssi, uint8_t noise, bool tone,
				       uint8_t level)
{
	return radio_adaptive_step_track(s, rssi, noise, tone, level, true);
}

#endif
