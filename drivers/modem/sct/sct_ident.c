// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The SCT baseband's identity queries (sct_ident.h)
#include <string.h>
#include "sct_ident.h"
#include "sct_dmr.h"
#include "sct_pkt.h"

#define IDENT_TRIES	3
#define IDENT_RETRY_MS	1000	// a query unanswered: asked again this much later, IDENT_TRIES times in a pass
#define IDENT_GAP_MS	50	// between queries, so a field user waiting for the slot gets it
#define IDENT_AGAIN_MS	30000	// a pass left some unanswered: another pass for those this much later
#define UNKNOWN		"unknown"
#define F_MEMORY_RW	0x3Fu	// MEMORY_RW (docs/spec/modem-sct.md 8)

static const uint8_t ident_id[SCT_IDENTITY] = {
	[SCT_IDENT_SW] = SCT_F_Q_SW_VER, [SCT_IDENT_PRO] = SCT_F_Q_PRO_STR, [SCT_IDENT_HW] = SCT_F_Q_HW_VER,
	[SCT_IDENT_CID] = SCT_F_Q_CID_SN, [SCT_IDENT_WORD] = F_MEMORY_RW,
};
static struct {
	// codec=: the prefix, then the software version answer in place, made printable and ended by a NUL (the last
	// byte is never written)
	char codec[SCT_IDENT_PREFIX_MAX + SCT_DMR_FIELD_MAX + 1];
	uint8_t d[SCT_IDENTITY - 1][SCT_DMR_FIELD_MAX];	// the others, by q - 1
	volatile int8_t n[SCT_IDENTITY];	// bytes answered; -1 not yet
	volatile bool wanted;	// sct_ident_get was called
	uint8_t q;		// the query asked now or next
	uint8_t tries;		// ... its answers missed
	bool asked;		// ... it is out, since at
	uint8_t plen;		// the prefix's length
	uint32_t at;
	uint32_t next_ms;	// none goes before this
	uint16_t word;		// SCT_IDENT_WORD's address
	uint16_t want;		// ... the value a supported version holds there
} ident = { .n = { [SCT_IDENT_SW] = -1, [SCT_IDENT_PRO] = -1, [SCT_IDENT_HW] = -1, [SCT_IDENT_CID] = -1 } };

static uint8_t *ident_buf(uint8_t q)
{
	return q == SCT_IDENT_SW ? (uint8_t *)ident.codec + ident.plen : ident.d[q - 1];
}

void sct_ident_word(uint16_t addr, uint16_t want)
{
	ident.word = addr;
	ident.want = want;
	ident.n[SCT_IDENT_WORD] = addr != 0 ? -1 : 0;
}

void sct_ident_init(const char *prefix)
{
	size_t n = strlen(prefix);

	ident.plen = (uint8_t)(n < SCT_IDENT_PREFIX_MAX ? n : SCT_IDENT_PREFIX_MAX);
	memcpy(ident.codec, prefix, ident.plen);
	memcpy(ident.codec + ident.plen, UNKNOWN, sizeof(UNKNOWN));
}

// The software version answer, polled into place, as codec= text: printable, no spaces or NULs at the end; unknown
// for none. In place, so the modem task's stack carries no copy (the step is inlined into it)
static void codec_text(uint8_t n)
{
	char *v = ident.codec + ident.plen;
	uint8_t k = 0;

	while (k < n && v[k] != 0) {
		char c = v[k];
		v[k++] = (c > 0x20 && c < 0x7F) ? c : '.';
	}
	while (k > 0 && v[k - 1] == '.')
		k--;	// trailing spaces or padding
	if (k == 0)
		memcpy(v, UNKNOWN, sizeof(UNKNOWN));
	else
		v[k] = 0;
}

void sct_ident_step(const sct_ident_slot_t *slot, uint32_t now)
{
	// Without a diagnostics page only the software version and the word are wanted
	uint8_t last = ident.wanted ? SCT_IDENTITY : SCT_IDENT_WORD + 1;

	if (!ident.asked) {
		while (ident.q < last && ident.n[ident.q] >= 0)
			ident.q++;	// answered in an earlier pass
		if (ident.q >= last) {
			uint8_t q = 0;
			while (q < last && ident.n[q] >= 0)
				q++;
			if (q >= last || (int32_t)(now - ident.next_ms) < 0)
				return;	// all answered, or the next pass not due
			ident.q = q;
		}
		if ((int32_t)(now - ident.next_ms) < 0 || !slot->take())
			return;
		const uint8_t at[2] = { (uint8_t)(ident.word >> 8), (uint8_t)ident.word };
		bool sent = ident.q == SCT_IDENT_WORD ?
			sct_dmr_field_begin(SCT_TYPE_CONTROL | SCT_TYPE_READ, ident_id[ident.q], at, sizeof(at), false) :
			sct_dmr_field_begin(0x03, ident_id[ident.q], NULL, 0, true);
		if (!sent) {
			slot->give();	// the engine not running (FM) or busy: later, not counted
			ident.next_ms = now + IDENT_RETRY_MS;
			return;
		}
		ident.asked = true;
		ident.at = now;
		return;
	}
	uint8_t got = 0;
	int r = sct_dmr_field_poll(ident_buf(ident.q), SCT_DMR_FIELD_MAX, &got);

	if (r == 0 && (int32_t)(now - ident.at) < SCT_FIELD_WAIT_MS)
		return;
	if (r == 0)
		sct_dmr_field_cancel();
	slot->give();
	ident.asked = false;
	if (r > 0) {
		if (ident.q == SCT_IDENT_SW)
			codec_text(got);
		if (ident.q == SCT_IDENT_WORD && got >= 2u) {	// the word is the answer's last two bytes
			uint8_t *w = ident_buf(ident.q);
			w[0] = w[got - 2u];
			w[1] = w[got - 1u];
			got = 2;
		}
		ident.n[ident.q] = (int8_t)got;
	} else if (++ident.tries < IDENT_TRIES) {
		ident.next_ms = now + IDENT_RETRY_MS;
		return;
	}
	ident.q++;
	ident.tries = 0;
	ident.next_ms = now + (ident.q < last ? IDENT_GAP_MS : IDENT_AGAIN_MS);
}

int sct_ident_get(uint8_t q, const uint8_t **d)
{
	if (q > SCT_IDENT_WORD)
		ident.wanted = true;
	if (q >= SCT_IDENTITY || ident.n[q] < 0)
		return -1;
	*d = ident_buf(q);
	return ident.n[q];
}

const char *sct_ident_codec(void)
{
	return ident.codec;
}

int8_t sct_ident_supported(void)
{
	const uint8_t *w = NULL;

	if (ident.word == 0 || sct_ident_get(SCT_IDENT_WORD, &w) != 2) {
		return -1;
	}
	return (uint16_t)(w[0] << 8 | w[1]) == ident.want ? 1 : 0;
}

bool sct_ident_version_unsupported(void)
{
	return sct_ident_supported() == 0;
}

const uint8_t sct3258_tx_aux[4] = { 0x3C, 0xE6, 0x3D, 0x55 };

bool sct3258_tx_aux_ok(void)
{
	return strcmp(ident.codec, "sct3258-V2.01.07BA") == 0 || strcmp(ident.codec, "sct3258-V2.01.07BF") == 0;
}

const uint8_t sct3288_tx_aux[4] = { 0x3B, 0x45, 0x3B, 0xB5 };

bool sct3288_tx_aux_ok(void)
{
	return strcmp(ident.codec, "sct3288-V3.01.01A5") == 0 || strcmp(ident.codec, "sct3288-V3.01.01A6") == 0;
}
