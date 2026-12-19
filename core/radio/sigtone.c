// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Signaling tones (sigtone.h)
#include <string.h>
#include "radio/sigtone.h"
#include "radio/beep.h"
#include "hal_audio.h"
#include "config.h"

#if CONFIG_SIG_TONES

#define RAMP_SAMPLES	16	// 2 ms, as beep.c: no clicks

// Pitches follow the beeps' (beep.c): a sequence reads as the same family of sounds
static const beep_seg_t s_permit[] = { { 1600, 50 }, { 0, 40 }, { 1600, 50 } };
static const beep_seg_t s_end[] = { { 1200, 50 }, { 0, 30 }, { 900, 70 } };
// Power-on: three rising notes, slower and lower than the message tone's, a sound no other event makes
static const beep_seg_t s_power_on[] = { { 700, 100 }, { 0, 30 }, { 900, 100 }, { 0, 30 }, { 1200, 160 } };

__attribute__((noinline)) bool sig_out_ok(uint8_t out, sig_event_t ev)
{
	if (ev == SIG_EV_POWER_ON) {
		return out <= SIG_POWER_CUSTOM;
	}
	return out < SIG_OUT_COUNT && (sig_ev_air(ev) || (out != SIG_OUT_AIR && out != SIG_OUT_BOTH));
}

uint8_t sig_out_clean(uint8_t out, sig_event_t ev)
{
	if (!sig_out_ok(out, ev) || (ev == SIG_EV_POWER_ON && out == SIG_POWER_OFF)) {
		return SIG_OUT_DEFAULT;
	}
	return out;
}

// Byte offsets of step i's frequency and length in a record: the first SIG_REC_BASE steps as in the first version, then
// the rest to SIG_STEPS, then (the power-on record) the rest to SIG_POWER_STEPS
static unsigned rec_hz(unsigned i)
{
	if (i < SIG_REC_BASE) {
		return 2u + 2u * i;
	}
	if (i < SIG_STEPS) {
		return 2u + 3u * SIG_REC_BASE + 2u * (i - SIG_REC_BASE);
	}
	return SIG_REC_LEN + 2u * (i - SIG_STEPS);
}

static unsigned rec_ms(unsigned i)
{
	if (i < SIG_REC_BASE) {
		return 2u + 2u * SIG_REC_BASE + i;
	}
	if (i < SIG_STEPS) {
		return 2u + 3u * SIG_REC_BASE + 2u * (SIG_STEPS - SIG_REC_BASE) + (i - SIG_REC_BASE);
	}
	return SIG_REC_LEN + 2u * (SIG_POWER_STEPS - SIG_STEPS) + (i - SIG_STEPS);
}

// Byte i of a value of n bytes, 0 past its end: a shorter record reads with the missing fields zero, with no copy of it
// on the stack
static uint8_t rec_at(const uint8_t *v, unsigned n, unsigned i)
{
	return i < n ? v[i] : 0u;
}

bool sig_rec_decode(const uint8_t *v, int len, sig_event_t ev, sig_rec_t *r)
{
	if (len < 1) {
		return false;
	}
	unsigned n = (unsigned)len < sig_rec_len(ev) ? (unsigned)len : sig_rec_len(ev);
	memset(r, 0, sizeof *r);
	r->dmr = rec_at(v, n, 0);
	r->fm = ev == SIG_EV_POWER_ON ? r->dmr : rec_at(v, n, 1);	// power-on: one output for every mode, the FM byte not read
	for (unsigned i = 0; i < sig_steps(ev); i++) {
		r->hz[i] = (uint16_t)(rec_at(v, n, rec_hz(i)) | rec_at(v, n, rec_hz(i) + 1) << 8);
		r->ms10[i] = rec_at(v, n, rec_ms(i));
		if (r->hz[i] > SIG_HZ_MAX || r->hz[i] % SIG_HZ_UNIT != 0 || r->ms10[i] > SIG_STEP_MAX_MS / SIG_MS_UNIT) {
			return false;
		}
	}
	if (!sig_out_ok(r->dmr, ev) || !sig_out_ok(r->fm, ev)) {
		return false;
	}
	if (ev == SIG_EV_POWER_ON && r->dmr == SIG_POWER_OFF) {
		r->dmr = r->fm = SIG_POWER_NONE;	// Off, as a CPS may write it: no tone, as none
	}
	return true;
}

unsigned sig_rec_encode(const sig_rec_t *r, sig_event_t ev, uint8_t *out)
{
	out[0] = r->dmr;
	out[1] = r->fm;
	for (unsigned i = 0; i < sig_steps(ev); i++) {
		out[rec_hz(i)] = (uint8_t)(r->hz[i] & 0xFFu);
		out[rec_hz(i) + 1] = (uint8_t)(r->hz[i] >> 8);
		out[rec_ms(i)] = r->ms10[i];
	}
	return sig_rec_len(ev);
}

bool sig_rec_same(const sig_rec_t *a, const sig_rec_t *b, sig_event_t ev)
{
	if (a->dmr != b->dmr || a->fm != b->fm) {
		return false;
	}
	for (unsigned i = 0; i < sig_steps(ev); i++) {
		if (a->hz[i] != b->hz[i] || a->ms10[i] != b->ms10[i]) {
			return false;
		}
	}
	return true;
}

uint8_t sig_chain(const uint16_t *hz, const uint8_t *ms10, sig_event_t ev, beep_seg_t *out)
{
	uint32_t left = sig_max_ms(ev);
	uint8_t m = 0;
	for (uint8_t i = 0; i < sig_steps(ev) && ms10[i] != 0 && left != 0; i++) {
		uint32_t ms = (uint32_t)ms10[i] * SIG_MS_UNIT;
		out[m].hz = hz[i] > SIG_HZ_MAX ? SIG_HZ_MAX : hz[i];
		out[m].ms = (uint16_t)(ms > left ? left : ms);
		left -= out[m].ms;
		m++;
	}
	if (m != 0) {
		return m;
	}
	const beep_seg_t *src = s_end;
	m = sizeof(s_end) / sizeof(s_end[0]);
	if (ev == SIG_EV_BEGIN) {
		src = s_permit;
		m = sizeof(s_permit) / sizeof(s_permit[0]);
	} else if (ev == SIG_EV_POWER_ON) {
		src = s_power_on;
		m = sizeof(s_power_on) / sizeof(s_power_on[0]);
	}
	memcpy(out, src, m * sizeof(beep_seg_t));
	return m;
}

#endif
