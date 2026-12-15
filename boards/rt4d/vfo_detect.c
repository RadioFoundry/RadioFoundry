// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D VFO modulation auto-detect: host-testable DMR/P25/NXDN sync detector.
#include "vfo_detect.h"

#include <string.h>

// DMR 48-bit sync words in bitstream order, as used by core/dmr/sfr.c (ETSI TS 102 361-1 9.1.1):
// four voice and four data variants (BS/MS, slot 1/2). A 2-bit dibit code 00/01/10/11 is the
// +1/+3/-1/-3 FSK level, so packing 24 symbols into a 48-bit shift register compares directly.
static const uint64_t DMR_SYNC[] = {
	0x7F7D5DD57DFDULL, 0x755FD7DF75F7ULL, 0x5D577F7757FFULL, 0x7DFFD5F55D5FULL,
	0xD5D7F77FD757ULL, 0xDFF57D75DF5DULL, 0xF7FDD5DDFD55ULL, 0xD7557F5FF7F5ULL,
};
// P25 Phase 1 frame sync: 24 packed dibits (TIA-102.BAAA 8.3), 48-bit value.
#define P25_SYNC_PAT	0x5575F5FF77FFULL
// NXDN FSW: 10 packed dibits (nxdn_rx.c NXDN_SYNCS, id 0); top 20 bits of CD F5 90.
#define NXDN_SYNC_PAT	0x0000000CDF59ULL

typedef struct {
	uint8_t mode;
	uint8_t nsyms;
	uint8_t max_errs;
	bool symbol_errors;
	uint64_t pat;
} sync_pat_t;

static const sync_pat_t P25_PAT = { RT4D_VFO_MODE_P25, RT4D_VFO_P25_SYNC_SYMS,
				    RT4D_VFO_P25_SYNC_ERRORS, true, P25_SYNC_PAT };
static const sync_pat_t NXDN_PAT = { RT4D_VFO_MODE_NXDN, RT4D_VFO_NXDN_SYNC_SYMS,
				     RT4D_VFO_NXDN_SYNC_ERRORS, true, NXDN_SYNC_PAT };

static uint8_t bit_errors(uint64_t a, uint64_t b)
{
	uint64_t x = a ^ b;
	uint8_t n = 0;

	while (x != 0) {
		x &= x - 1u;
		n++;
	}
	return n;
}

static uint8_t sym_errors(uint64_t a, uint64_t b, uint8_t nsyms)
{
	uint8_t n = 0;

	for (uint8_t i = 0; i < nsyms; i++) {
		if (((a >> (2u * i)) & 3u) != ((b >> (2u * i)) & 3u)) {
			n++;
		}
	}
	return n;
}

static uint8_t sym_get(const uint8_t *p, uint16_t i)
{
	return (uint8_t)((p[i >> 2] >> (6u - 2u * (i & 3u))) & 3u);
}

static bool near_u32(uint32_t value, uint32_t want)
{
	return value >= want - RT4D_VFO_SYNC_SPACING_TOL &&
	       value <= want + RT4D_VFO_SYNC_SPACING_TOL;
}

static bool spacing_ok(uint8_t mode, uint32_t delta)
{
	switch (mode) {
	case RT4D_VFO_MODE_DMR:
		return near_u32(delta, RT4D_VFO_SYNC_SPACING_A) ||
		       near_u32(delta, RT4D_VFO_SYNC_SPACING_B);
	case RT4D_VFO_MODE_P25:
		return near_u32(delta, RT4D_VFO_P25_SYNC_SPACING);
	case RT4D_VFO_MODE_NXDN:
		return near_u32(delta, RT4D_VFO_NXDN_SYNC_SPACING);
	default:
		return false;
	}
}

static uint8_t confirm_hits(uint8_t mode)
{
	return mode == RT4D_VFO_MODE_NXDN ? RT4D_VFO_NXDN_CONFIRM_HITS : 2u;
}

static void clear_runtime(rt4d_vfo_detect_t *d)
{
	d->reg = 0;
	d->sym_pos = 0;
	d->last_sync_ms = 0;
	d->symbols = 0;
	d->mode = RT4D_VFO_MODE_NONE;
	d->sync_errors = 0;
	memset(d->cand_valid, 0, sizeof(d->cand_valid));
	memset(d->cand_pos, 0, sizeof(d->cand_pos));
	memset(d->cand_hits, 0, sizeof(d->cand_hits));
	memset(d->cand_errors, 0, sizeof(d->cand_errors));
}

void rt4d_vfo_detect_init_rate(rt4d_vfo_detect_t *d, uint32_t hold_ms, uint32_t rate_hz)
{
	if (d == NULL) {
		return;
	}
	memset(d, 0, sizeof(*d));
	d->hold_ms = hold_ms != 0u ? hold_ms : RT4D_VFO_HOLD_MS_DEFAULT;
	d->rate_hz = rate_hz == 2400u ? 2400u : 4800u;
}

void rt4d_vfo_detect_init(rt4d_vfo_detect_t *d, uint32_t hold_ms)
{
	rt4d_vfo_detect_init_rate(d, hold_ms, 4800u);
}

void rt4d_vfo_detect_reset(rt4d_vfo_detect_t *d)
{
	if (d == NULL) {
		return;
	}
	uint32_t hold = d->hold_ms, rate = d->rate_hz;
	clear_runtime(d);
	d->hold_ms = hold != 0u ? hold : RT4D_VFO_HOLD_MS_DEFAULT;
	d->rate_hz = rate == 2400u ? 2400u : 4800u;
}

static uint8_t match_mode(rt4d_vfo_detect_t *d, uint64_t reg)
{
	for (unsigned k = 0; k < sizeof(DMR_SYNC) / sizeof(DMR_SYNC[0]); k++) {
		if (d->rate_hz == 4800u && bit_errors(reg, DMR_SYNC[k]) <= RT4D_VFO_DMR_SYNC_ERRORS) {
			return RT4D_VFO_MODE_DMR;
		}
	}
	const sync_pat_t *pats[2] = { &P25_PAT, &NXDN_PAT };
	for (unsigned k = 0; k < 2u; k++) {
		const sync_pat_t *p = pats[k];
		if (p->mode == RT4D_VFO_MODE_P25 && d->rate_hz != 4800u) {
			continue;
		}
		uint64_t mask = (1ULL << (2u * p->nsyms)) - 1u;
		uint8_t e = p->symbol_errors ? sym_errors(reg & mask, p->pat, p->nsyms)
					     : bit_errors(reg & mask, p->pat);
		if (e <= p->max_errs) {
			d->sync_errors = e;
			return p->mode;
		}
	}
	return RT4D_VFO_MODE_NONE;
}

static uint8_t match_errors(const rt4d_vfo_detect_t *d, uint64_t reg, uint8_t mode)
{
	if (mode == RT4D_VFO_MODE_DMR) {
		uint8_t best = 0xFFu;
		for (unsigned k = 0; k < sizeof(DMR_SYNC) / sizeof(DMR_SYNC[0]); k++) {
			uint8_t e = bit_errors(reg, DMR_SYNC[k]);
			if (e < best) {
				best = e;
			}
		}
		return best;
	}
	const sync_pat_t *p = mode == RT4D_VFO_MODE_P25 ? &P25_PAT : &NXDN_PAT;
	uint64_t mask = (1ULL << (2u * p->nsyms)) - 1u;
	return sym_errors(reg & mask, p->pat, p->nsyms);
}

uint32_t rt4d_vfo_detect_feed(rt4d_vfo_detect_t *d, const uint8_t *syms, uint16_t nsyms,
			      uint32_t now_ms, rt4d_vfo_event_t *ev)
{
	uint32_t events = 0;

	if (ev != NULL) {
		memset(ev, 0, sizeof(*ev));
	}
	if (d == NULL || syms == NULL) {
		return 0u;
	}
	for (uint16_t i = 0; i < nsyms; i++) {
		d->reg = ((d->reg << 2) | sym_get(syms, i)) & 0xFFFFFFFFFFFFULL;
		if (d->symbols < RT4D_VFO_DMR_SYNC_SYMS) {
			d->symbols++;
		}
		d->sym_pos++;
		if (d->symbols < RT4D_VFO_DMR_SYNC_SYMS) {
			continue;
		}
		uint8_t hit = match_mode(d, d->reg);
		if (hit == RT4D_VFO_MODE_NONE) {
			continue;
		}
		uint8_t err = match_errors(d, d->reg, hit);
		if (d->mode == hit) {
			d->last_sync_ms = now_ms;
			d->sync_errors = err;
			events |= RT4D_VFO_EV_SYNC;
			continue;
		}
		if (d->mode != RT4D_VFO_MODE_NONE) {
			continue;	// already locked to a different mode
		}
		unsigned ci = (unsigned)(hit - 1u);
		if (d->cand_valid[ci] && spacing_ok(hit, d->sym_pos - d->cand_pos[ci])) {
			d->cand_hits[ci]++;
			d->cand_pos[ci] = d->sym_pos;
			d->cand_errors[ci] = err;
			if (d->cand_hits[ci] >= confirm_hits(hit)) {
				d->mode = hit;
				d->sync_errors = err;
				d->last_sync_ms = now_ms;
				memset(d->cand_valid, 0, sizeof(d->cand_valid));
				memset(d->cand_hits, 0, sizeof(d->cand_hits));
				events |= RT4D_VFO_EV_LOCK;
			}
		} else {
			d->cand_valid[ci] = true;
			d->cand_pos[ci] = d->sym_pos;
			d->cand_hits[ci] = 1u;
			d->cand_errors[ci] = err;
		}
	}

	if (events != 0u && ev != NULL) {
		ev->events = events;
		ev->mode = d->mode;
		ev->sync_errors = d->sync_errors;
	}
	return events;
}

uint32_t rt4d_vfo_detect_tick(rt4d_vfo_detect_t *d, uint32_t now_ms, rt4d_vfo_event_t *ev)
{
	if (ev != NULL) {
		memset(ev, 0, sizeof(*ev));
	}
	if (d == NULL || d->mode == RT4D_VFO_MODE_NONE) {
		return 0u;
	}
	if ((uint32_t)(now_ms - d->last_sync_ms) < d->hold_ms) {
		return 0u;
	}
	uint8_t old = d->mode;
	uint32_t hold = d->hold_ms, rate = d->rate_hz;
	clear_runtime(d);
	d->hold_ms = hold;
	d->rate_hz = rate;
	if (ev != NULL) {
		ev->events = RT4D_VFO_EV_REARM;
		ev->mode = old;
	}
	return RT4D_VFO_EV_REARM;
}

rt4d_vfo_mode_t rt4d_vfo_detect_mode(const rt4d_vfo_detect_t *d)
{
	return d == NULL ? RT4D_VFO_MODE_NONE : (rt4d_vfo_mode_t)d->mode;
}

bool rt4d_vfo_detect_locked(const rt4d_vfo_detect_t *d)
{
	return d != NULL && d->mode != RT4D_VFO_MODE_NONE;
}
