// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D VFO modulation auto-detect: host-testable DMR/P25/NXDN/YSF/M17/D-STAR sync detector.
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
// YSF frame sync: 40 bits / 20 C4FM dibits (Yaesu Amateur Radio Digital Standards v1.02, FS).
#define YSF_SYNC_PAT	0xD471C9634DULL
// M17 sync bursts (M17 spec, frame sync values are the packed dibits of the 8 symbols):
// LSF 0x55F7, BERT 0xDF55, Stream 0xFF5D, Packet 0x75FF. The LSF burst must follow an alternating
// outer-symbol preamble; 16 preamble symbols always end with +3,-3 pairs (packed 0x77777777).
#define M17_LSF_SYNC		0x55F7u
#define M17_PREAMBLE_PACKED	0x77777777ULL
#define DSTAR_FRAME_SYNC	0x7650u	// JARL 15-bit frame sync 111011001010000
#define DSTAR_FRAME_SYNC_INV	0x09AFu	// same 15-bit field with inverted GMSK polarity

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
static const sync_pat_t YSF_PAT = { RT4D_VFO_MODE_YSF, RT4D_VFO_YSF_SYNC_SYMS,
				    RT4D_VFO_YSF_SYNC_ERRORS, false, YSF_SYNC_PAT };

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

static bool near_tol(uint32_t value, uint32_t want, uint32_t tol)
{
	return value >= want - tol && value <= want + tol;
}

static bool near_u32(uint32_t value, uint32_t want)
{
	return near_tol(value, want, RT4D_VFO_SYNC_SPACING_TOL);
}

static bool near_multiple(uint32_t value, uint32_t unit)
{
	uint32_t r = value % unit;

	return r <= RT4D_VFO_SYNC_SPACING_TOL || unit - r <= RT4D_VFO_SYNC_SPACING_TOL;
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
	case RT4D_VFO_MODE_YSF:
		return near_u32(delta, RT4D_VFO_YSF_FRAME_SYMS);
	case RT4D_VFO_MODE_M17:
		return near_u32(delta, RT4D_VFO_M17_FRAME_SYMS);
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
	d->gmsk_reg = 0;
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

static uint8_t m17_sync_errors(uint64_t reg, uint8_t *out)
{
	static const uint16_t syncs[4] = { 0x55F7u, 0xDF55u, 0xFF5Du, 0x75FFu };
	uint8_t best = 0xFFu;

	for (unsigned k = 0; k < 4u; k++) {
		uint8_t e = sym_errors(reg & 0xFFFFu, syncs[k], RT4D_VFO_M17_SYNC_SYMS);
		if (e < best) {
			best = e;
		}
	}
	if (out != NULL) {
		*out = best;
	}
	return best;
}

static bool m17_lsf_preamble_ok(uint64_t reg)
{
	return (reg >> 16) == M17_PREAMBLE_PACKED &&
	       sym_errors(reg & 0xFFFFu, M17_LSF_SYNC, RT4D_VFO_M17_SYNC_SYMS) <= RT4D_VFO_M17_SYNC_ERRORS;
}

// The GMSK sign-bit stream is compared against both polarities: alternating 32-bit preamble
// (0xAAAAAAAA / 0x55555555) followed by the 15-bit frame sync, either polarity.
static bool dstar_signature(uint64_t g)
{
	static const uint32_t alt[2] = { 0xAAAAAAAAu, 0x55555555u };
	static const uint16_t sync[2] = { DSTAR_FRAME_SYNC, DSTAR_FRAME_SYNC_INV };

	for (unsigned a = 0; a < 2u; a++) {
		for (unsigned s = 0; s < 2u; s++) {
			uint64_t pat = ((uint64_t)alt[a] << RT4D_VFO_DSTAR_SYNC_BITS) | sync[s];
			if (g == pat) {
				return true;
			}
		}
	}
	return false;
}

// Published slow-data sync 0x55 2D 16 plus the JARL resync bit pattern 0xAA B4 68, and each with
// inverted polarity. Capture validation will select the on-air variant; requiring two words
// 2016 bits apart keeps a false match from refreshing the hold.
static bool dstar_resync_match(uint64_t g)
{
	static const uint32_t pats[4] = { 0x552D16u, 0xAAD2E9u, 0xAAB468u, 0x554B97u };
	uint32_t v = (uint32_t)(g & 0xFFFFFFu);

	for (unsigned k = 0; k < 4u; k++) {
		if (v == pats[k]) {
			return true;
		}
	}
	return false;
}

static uint8_t match_mode(rt4d_vfo_detect_t *d, uint64_t reg)
{
	if (d->rate_hz == 4800u) {
		uint8_t me;
		if (m17_sync_errors(reg, &me) <= RT4D_VFO_M17_SYNC_ERRORS) {
			unsigned ci = (unsigned)(RT4D_VFO_MODE_M17 - 1u);
			if (d->mode == RT4D_VFO_MODE_M17) {
				return RT4D_VFO_MODE_M17;
			}
			if (d->cand_valid[ci]) {
				// A bare 8-symbol burst appears in payload often enough; only accept it at the
				// expected frame spacing, unless a fresh preamble+LSF restarts the candidate.
				if (spacing_ok(RT4D_VFO_MODE_M17, d->sym_pos - d->cand_pos[ci]) ||
				    m17_lsf_preamble_ok(reg)) {
					return RT4D_VFO_MODE_M17;
				}
			} else if (m17_lsf_preamble_ok(reg)) {
				return RT4D_VFO_MODE_M17;
			}
		}
		for (unsigned k = 0; k < sizeof(DMR_SYNC) / sizeof(DMR_SYNC[0]); k++) {
			if (bit_errors(reg, DMR_SYNC[k]) <= RT4D_VFO_DMR_SYNC_ERRORS) {
				return RT4D_VFO_MODE_DMR;
			}
		}
	}
	const sync_pat_t *pats[3] = { &P25_PAT, &NXDN_PAT, &YSF_PAT };
	for (unsigned k = 0; k < 3u; k++) {
		const sync_pat_t *p = pats[k];
		if ((p->mode == RT4D_VFO_MODE_P25 || p->mode == RT4D_VFO_MODE_YSF) && d->rate_hz != 4800u) {
			continue;
		}
		uint64_t mask = (1ULL << (2u * p->nsyms)) - 1u;
		uint8_t e = p->symbol_errors ? sym_errors(reg & mask, p->pat, p->nsyms)
					     : bit_errors(reg & mask, p->pat);
		if (e <= p->max_errs) {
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
	if (mode == RT4D_VFO_MODE_M17) {
		uint8_t best = 0xFFu;
		(void)m17_sync_errors(reg, &best);
		return best;
	}
	const sync_pat_t *p = mode == RT4D_VFO_MODE_P25 ? &P25_PAT :
			       mode == RT4D_VFO_MODE_YSF ? &YSF_PAT : &NXDN_PAT;
	uint64_t mask = (1ULL << (2u * p->nsyms)) - 1u;
	return p->symbol_errors ? sym_errors(reg & mask, p->pat, p->nsyms) :
				  bit_errors(reg & mask, p->pat);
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
		uint8_t s = sym_get(syms, i);
		d->reg = ((d->reg << 2) | s) & 0xFFFFFFFFFFFFULL;
		// 2-level hard decision from the same 4FSK symbol: the dibit MSB is the sign (-1/+1).
		// Bit 1 is positive deviation (M17/YSF/C4FM use 0=positive, 1=negative; only polarity is
		// ambiguous, and dstar_signature checks both).
		uint8_t gbit = (uint8_t)(((s >> 1) & 1u) ^ 1u);
		d->gmsk_reg = ((d->gmsk_reg << 1) | gbit) & ((1ULL << 47) - 1u);
		if (d->symbols < RT4D_VFO_DMR_SYNC_SYMS) {
			d->symbols++;
		}
		d->sym_pos++;
		if (d->symbols < RT4D_VFO_DMR_SYNC_SYMS) {
			continue;
		}
		if (d->rate_hz == 4800u) {
			if (d->mode == RT4D_VFO_MODE_DSTAR) {
				if (dstar_resync_match(d->gmsk_reg)) {
					unsigned ci = (unsigned)(RT4D_VFO_MODE_DSTAR - 1u);
					if (!d->cand_valid[ci]) {
						d->cand_valid[ci] = true;
						d->cand_pos[ci] = d->sym_pos;
					} else {
						uint32_t delta = d->sym_pos - d->cand_pos[ci];
						if (near_tol(delta, RT4D_VFO_DSTAR_RESYNC_BITS,
							     RT4D_VFO_DSTAR_RESYNC_TOL)) {
							d->last_sync_ms = now_ms;
							d->sync_errors = 0;
							events |= RT4D_VFO_EV_SYNC;
						}
						d->cand_pos[ci] = d->sym_pos;
					}
				}
				continue;
			}
			if (d->mode == RT4D_VFO_MODE_NONE && dstar_signature(d->gmsk_reg)) {
				d->mode = RT4D_VFO_MODE_DSTAR;
				d->sync_errors = 0;
				d->last_sync_ms = now_ms;
				memset(d->cand_valid, 0, sizeof(d->cand_valid));
				memset(d->cand_hits, 0, sizeof(d->cand_hits));
				events |= RT4D_VFO_EV_LOCK;
				continue;
			}
		}
		uint8_t hit = match_mode(d, d->reg);
		if (hit == RT4D_VFO_MODE_NONE) {
			continue;
		}
		uint8_t err = match_errors(d, d->reg, hit);
		if (d->mode == hit) {
			if (hit == RT4D_VFO_MODE_M17) {
				unsigned ci = (unsigned)(hit - 1u);
				uint32_t delta = d->sym_pos - d->cand_pos[ci];
				if (!near_multiple(delta, RT4D_VFO_M17_FRAME_SYMS)) {
					continue;
				}
				d->cand_pos[ci] = d->sym_pos;
			}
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
				if (hit == RT4D_VFO_MODE_M17) {
					d->cand_pos[ci] = d->sym_pos;
				}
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
