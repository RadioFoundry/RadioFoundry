// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A dPMR channel's block and the radio-wide own ID as bytes (dpmr_codeplug.h, docs/spec/dpmr-codeplug.md 1 to 3),
// and what a channel runs with on air. Bytes in, values out: no storage here (dpmr_codeplug.c)
#include "config.h"
#include "dpmr/dpmr_codeplug.h"
#include "dpmr/dpmr.h"

#if CONFIG_DPMR

static uint32_t get24(const uint8_t *b, int len, int at)
{
	return len >= at + 3 ? (uint32_t)b[at] | ((uint32_t)b[at + 1] << 8) | ((uint32_t)b[at + 2] << 16) : 0u;
}

static void put24(uint8_t *b, uint32_t v)
{
	b[0] = (uint8_t)v;
	b[1] = (uint8_t)(v >> 8);
	b[2] = (uint8_t)(v >> 16);
}

void dpmr_chan_decode(const uint8_t *b, int len, dpmr_chan_t *out)
{
	uint8_t flags = len >= 1 ? b[0] : 0u, cc = len >= 2 ? b[1] : 0u, cid = len >= 3 ? b[2] : 0u;

	out->csf = (flags & DPMR_CP_FLAG_CSF) != 0;
	out->cc_set = (flags & DPMR_CP_FLAG_CC) != 0 && cc <= DPMR_CP_CC_MAX;
	out->cc = out->cc_set ? cc : 0u;
	out->open = (flags & DPMR_CP_FLAG_OPEN) != 0;
	out->cid = cid ? cid : 1u;
	out->called = get24(b, len, 3);
	out->own = get24(b, len, 6);
}

void dpmr_chan_encode(const dpmr_chan_t *c, uint8_t out[DPMR_CP_CHAN_LEN])
{
	bool cc_set = c->cc_set && c->cc <= DPMR_CP_CC_MAX;

	out[0] = (uint8_t)((c->csf ? DPMR_CP_FLAG_CSF : 0u) | (cc_set ? DPMR_CP_FLAG_CC : 0u) |
			   (c->open ? DPMR_CP_FLAG_OPEN : 0u));
	out[1] = cc_set ? c->cc : 0u;
	out[2] = c->cid ? c->cid : 1u;
	put24(&out[3], c->called & DPMR_CP_ID_MAX);
	put24(&out[6], c->own & DPMR_CP_ID_MAX);
}

uint32_t dpmr_own_decode(const uint8_t *b, int len, uint32_t dmr_id)
{
	uint32_t own = get24(b, len, 0), n = dmr_id % 10000000u;
	char dial[8];

	if (own != 0)
		return own;
	// The DMR ID's last seven digits as a dialed number (dpmr-codeplug.md 3)
	if (n == 0)
		n = 1;
	for (int8_t k = 6; k >= 0; k--) {
		dial[k] = (char)('0' + n % 10u);
		n /= 10u;
	}
	dial[7] = '\0';
	(void)dpmr_dial_to_id(dial, &own);	// seven digits, not all 0: always a number
	return own;
}

void dpmr_chan_air(const dpmr_chan_t *c, uint32_t tx_hz, uint32_t radio_own, dpmr_chan_air_t *out)
{
	out->cc = c->cc_set ? c->cc : dpmr_cc_auto(tx_hz, c->csf);
	if (c->csf) {
		out->own = c->own ? c->own : radio_own;
		out->called = c->called ? c->called : DPMR_ID_ALL;
	} else {
		// Initial addressing: the Common ID's address both ways (8.1.1.2)
		out->own = out->called = DPMR_ISF_ID(c->cid ? c->cid : 1u);
	}
}

#endif	// CONFIG_DPMR
