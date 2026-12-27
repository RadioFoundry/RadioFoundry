// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A volume potentiometer read on an ADC (volume_pot.h)
#include "radio/volume_pot.h"
#include "radio/cal_curve.h"

int8_t volume_pot_percent(volume_pot_t *s, const volume_pot_cal_t *cal, int32_t raw)
{
	if (cal->mute != VOLUME_POT_NO_MUTE) {
		s->turned_up = raw > cal->min + cal->mute + (s->turned_up ? 0 : VOLUME_POT_HYSTERESIS);
		if (!s->turned_up) {
			return 0;
		}
	}
	const uint32_t points[] = { (uint32_t)cal->min, (uint32_t)cal->mid, (uint32_t)cal->max };
	static const int32_t percents[] = { 0, 50, 100 };
	int32_t pct = cal_curve_at(points, percents, 3, (uint32_t)raw, 0);
	return (int8_t)(pct < 1 ? 1 : pct);	// 0 is kept for silence
}

int32_t volume_pot_position(const volume_pot_steps_t *cal, int32_t raw)
{
	uint32_t points[VOLUME_POT_POINTS_MAX];
	int32_t percents[VOLUME_POT_POINTS_MAX];
	uint8_t n = cal->n > VOLUME_POT_POINTS_MAX ? VOLUME_POT_POINTS_MAX : cal->n;
	if (n < 2) {
		return 0;
	}
	for (uint8_t i = 0; i < n; i++) {
		points[i] = cal->points[i];
		percents[i] = (int32_t)i * 100 / (n - 1);
	}
	return cal_curve_at(points, percents, n, raw < 0 ? 0u : (uint32_t)raw, 0);
}

int8_t volume_pot_step_percent(volume_pot_t *s, const volume_pot_steps_t *cal, int32_t raw)
{
	uint8_t levels = cal->levels < 2 ? 2 : cal->levels;
	int32_t step = 100 / (levels - 1);
	int32_t pct = volume_pot_position(cal, raw);
	int32_t lo = (int32_t)s->level * step;
	if (pct <= 0 || pct >= 100 || pct + cal->hyst_pct < lo || pct >= lo + step + cal->hyst_pct) {
		int32_t l = pct <= 0 ? 0 : pct >= 100 ? levels - 1 : pct / step;
		s->level = (uint8_t)(l >= (int32_t)levels ? levels - 1u : (uint32_t)l);
	}
	return (int8_t)((uint32_t)s->level * 100u / (levels - 1u));
}

_Static_assert(VOLUME_KNOB_SLACK >= 0 && VOLUME_KNOB_LIMIT > 0 && VOLUME_KNOB_LIMIT <= 1000 && VOLUME_KNOB_END > 0 &&
	       VOLUME_KNOB_END <= UINT8_MAX, "the knob filter's settings fit volume_knob_t");

int8_t volume_knob_follow(volume_knob_t *k, int seen, int percent)
{
	int now = seen < 0 ? percent : seen;
	bool end = (percent == 0 || percent == 100) && percent != seen;
	k->end = end ? (uint8_t)(k->end + 1) : 0;
	if (k->end >= VOLUME_KNOB_END) {
		now = percent;
	}
	for (unsigned i = 0; i < 2 && now == seen; i++) {
		int sign = i == 0 ? 1 : -1;
		int sum = k->sum[i] + sign * (percent - seen) - VOLUME_KNOB_SLACK;
		if (sum <= 0) {
			k->sum[i] = 0;
			k->n[i] = 0;
			continue;
		}
		k->sum[i] = (int16_t)sum;
		k->n[i] = (uint8_t)(k->n[i] < UINT8_MAX ? k->n[i] + 1u : UINT8_MAX);
		if (sum >= VOLUME_KNOB_LIMIT) {
			now = seen + sign * (VOLUME_KNOB_SLACK + (sum + k->n[i] / 2) / k->n[i]);
		}
	}
	if (now != seen) {
		*k = (volume_knob_t){ 0 };
	}
	return (int8_t)now;
}
