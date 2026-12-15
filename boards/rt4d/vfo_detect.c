// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D VFO modulation auto-detect: host-testable DMR sync detector.
#include "vfo_detect.h"

#include <string.h>

// DMR 48-bit sync words in bitstream order, as used by core/dmr/sfr.c (ETSI TS 102 361-1 9.1.1):
// four voice and four data variants (BS/MS, slot 1/2). A 2-bit dibit code 00/01/10/11 is the
// +1/+3/-1/-3 FSK level, so packing 24 symbols into a 48-bit shift register compares directly.
static const uint64_t DMR_SYNC[] = {
	0x7F7D5DD57DFDULL, 0x755FD7DF75F7ULL, 0x5D577F7757FFULL, 0x7DFFD5F55D5FULL,
	0xD5D7F77FD757ULL, 0xDFF57D75DF5DULL, 0xF7FDD5DDFD55ULL, 0xD7557F5FF7F5ULL,
};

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

static uint8_t sym_get(const uint8_t *p, uint16_t i)
{
	return (uint8_t)((p[i >> 2] >> (6u - 2u * (i & 3u))) & 3u);
}

static bool spacing_ok(uint32_t delta)
{
	if (delta >= RT4D_VFO_SYNC_SPACING_A - RT4D_VFO_SYNC_SPACING_TOL &&
	    delta <= RT4D_VFO_SYNC_SPACING_A + RT4D_VFO_SYNC_SPACING_TOL) {
		return true;
	}
	return delta >= RT4D_VFO_SYNC_SPACING_B - RT4D_VFO_SYNC_SPACING_TOL &&
	       delta <= RT4D_VFO_SYNC_SPACING_B + RT4D_VFO_SYNC_SPACING_TOL;
}

static void clear_runtime(rt4d_vfo_detect_t *d)
{
	d->reg = 0;
	d->sym_pos = 0;
	d->last_sync_ms = 0;
	d->symbols = 0;
	d->mode = RT4D_VFO_MODE_NONE;
	d->sync_errors = 0;
	d->cand_valid = false;
	d->cand_pos = 0;
	d->cand_errors = 0;
}

void rt4d_vfo_detect_init(rt4d_vfo_detect_t *d, uint32_t hold_ms)
{
	if (d == NULL) {
		return;
	}
	memset(d, 0, sizeof(*d));
	d->hold_ms = hold_ms != 0u ? hold_ms : RT4D_VFO_HOLD_MS_DEFAULT;
}

void rt4d_vfo_detect_reset(rt4d_vfo_detect_t *d)
{
	if (d == NULL) {
		return;
	}
	uint32_t hold = d->hold_ms;
	clear_runtime(d);
	d->hold_ms = hold != 0u ? hold : RT4D_VFO_HOLD_MS_DEFAULT;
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

		uint8_t err = 0xFFu;
		for (unsigned k = 0; k < sizeof(DMR_SYNC) / sizeof(DMR_SYNC[0]); k++) {
			uint8_t e = bit_errors(d->reg, DMR_SYNC[k]);
			if (e <= RT4D_VFO_DMR_SYNC_ERRORS) {
				err = e;
				break;
			}
		}
		if (err == 0xFFu) {
			continue;
		}

		if (d->mode == RT4D_VFO_MODE_DMR) {
			d->last_sync_ms = now_ms;
			d->sync_errors = err;
			events |= RT4D_VFO_EV_SYNC;
		} else if (d->cand_valid && spacing_ok(d->sym_pos - d->cand_pos)) {
			// Second sync at a legal slot/TDMA spacing: reject a lone
			// accidental correlation and lock DMR.
			d->mode = RT4D_VFO_MODE_DMR;
			d->sync_errors = err;
			d->last_sync_ms = now_ms;
			d->cand_valid = false;
			events |= RT4D_VFO_EV_LOCK;
		} else {
			d->cand_valid = true;
			d->cand_pos = d->sym_pos;
			d->cand_errors = err;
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
	uint32_t hold = d->hold_ms;
	clear_runtime(d);
	d->hold_ms = hold;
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
