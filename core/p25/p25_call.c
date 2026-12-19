// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A conventional P25 voice call (p25.h): on receive, the units of p25_rx.c become a call with its fields and its
// voice frames in order; on transmit, the units are built and released symbol by symbol. Clause numbers are
// TIA-102.BAAA-A's.

#include "p25.h"
#if CONFIG_P25_TRUNK
#include "p25_tsbk.h"
#endif

#include <string.h>

// ── Receive ──
static void call_start(p25_call_rx_t *c, const p25_rx_unit_t *u, bool late)
{
	memset(&c->call, 0, sizeof c->call);
	c->call.nac = u->nac;
	c->call.late = late;
	c->call.algid = P25_ALGID_CLEAR;
	c->call.rssi_dbm = u->rssi_dbm;
	c->active = true;
	c->stats.calls++;
}

#if CONFIG_P25_AES
// The keystream of the superframe that begins with this LDU1, or that this LDU2 belongs to (es_mi: the next
// superframe's MI its encryption sync carried, 0 if undecodable). The header's MI is the first superframe's; each
// LDU2 gives the next one's, which is also the LFSR's step from the current one, so a lost LDU2 costs nothing. A late
// entry at an LDU2 steps back from its MI and decrypts that LDU2 at once (docs/spec/p25-aes.md 3)
static void aes_superframe(p25_call_rx_t *c, bool ldu2, uint64_t es_mi)
{
	uint64_t mi;

	if (!ldu2)
		mi = c->next_mi ? c->next_mi : c->sf.ready ? p25_aes_mi_next(c->sf.mi) : 0;
	else if (es_mi)
		mi = p25_aes_mi_prev(es_mi);
	else
		mi = c->sf.ready ? c->sf.mi : 0;	// (this superframe's, from its LDU1)
	c->next_mi = ldu2 ? (es_mi ? es_mi : mi ? p25_aes_mi_next(mi) : 0) : 0;
	if (!mi) {
		p25_aes_sf_clear(&c->sf);
		return;
	}
	if (!c->sf.ready || c->sf.mi != mi)
		p25_aes_superframe(&c->sf, c->aes, mi, false);
}

void p25_call_rx_aes_key(p25_call_rx_t *c, const aes256_ctx_t *aes)
{
	if (aes == c->aes)
		return;
	c->aes = aes;
	c->call.decrypted = aes != NULL;
	p25_aes_sf_clear(&c->sf);	// (made with the key before)
}
#endif

static void call_end(p25_call_rx_t *c)
{
#if CONFIG_P25_AES
	c->aes = NULL;
	c->next_mi = 0;
	p25_aes_sf_clear(&c->sf);
#endif
	if (!c->active)
		return;
	c->active = false;
	if (c->sink->end)
		c->sink->end(c->ctx);
}

static bool voice_lc(const p25_call_rx_t *c, uint8_t *raw, p25_lc_t *lc)
{
#if CONFIG_P25_TRUNK
	// AABH 5.2.1 uses the standard group address and source positions.
	if (c->rx.trunk && raw[0] == P25_LCF_GROUP && raw[1] == 0x90) {
		raw[1] = 0;
		p25_lc_parse(raw, lc);
		lc->mfid = 0x90;
		lc->emergency = false;
		lc->regroup_enc = (raw[2] & 0x40) != 0;
		return true;
	}
#else
	(void)c;
#endif
	return p25_lc_parse(raw, lc);
}

static void on_unit(const p25_rx_unit_t *u, void *ctx)
{
	p25_call_rx_t *c = ctx;
	uint8_t buf[P25_HDR_BYTES];
	bool fresh = false, changed = false;
#if CONFIG_P25_AES
	bool aes = false;	// this unit's voice is decrypted
	uint64_t es_mi = 0;	// an LDU2's: the next superframe's MI
#endif

	c->stats.units++;
	if (p25_unit_sys_no_tx(u))
		c->stats.sys_no_tx++;
#if CONFIG_P25_TRUNK
	// A conventional channel on a blocked system's control channel (a trunked one's follower checks the status itself)
	if (!c->rx.trunk && p25_tsdu_sys_no_tx(u))
		c->stats.sys_no_tx++;
	if (c->sink->unit)
		c->sink->unit(u, c->ctx);
	// A stray header or late-entry voice unit on the control channel has no grant and may have no terminator.
	if (c->control_only)
		return;
#endif
	switch (u->duid) {
	case P25_DUID_HDU:
		// A header opens a call, also on top of one whose terminator was missed
		call_end(c);
		call_start(c, u, false);
		fresh = true;
		if (p25_hdu_get(u->air, buf) >= 0) {
			c->call.have_alg = true;
			c->call.algid = buf[10];
			c->call.kid = (uint16_t)(buf[11] << 8 | buf[12]);
			c->call.lc.mfid = buf[9];
			c->call.lc.tgid = (uint16_t)(buf[13] << 8 | buf[14]);
#if CONFIG_P25_AES
			c->next_mi = p25_aes_mi_get(buf);	// the first superframe's
#endif
		}
		break;
	case P25_DUID_LDU1:
	case P25_DUID_LDU2:
		if (!c->active) {
			call_start(c, u, true);
			fresh = true;
		}
		if (u->duid == P25_DUID_LDU1) {
			uint8_t raw[P25_LC_BYTES];
			p25_lc_t lc;
			bool lc_ok = p25_ldu_lc_get(u->air, raw) >= 0;

#if CONFIG_P25_AES
			// An LDU1 begins a superframe: its keystream first, for the link control
			if (c->aes && c->call.algid == P25_ALGID_AES256) {
				aes_superframe(c, false, 0);
				aes = c->sf.ready;
			}
			// Protected link control: its last 8 octets are encrypted with the call's key (TIA-102.AAAD-B 5.3).
			// Without the key it stays unread, as a manufacturer's own format does; the flag still says why
			if (lc_ok && (raw[0] & P25_LCF_PROTECTED)) {
				if (aes) {
					p25_aes_xor(&c->sf, P25_AES_LC_OCTET, raw + 1, P25_LC_BYTES - 1);
					raw[0] &= (uint8_t)~P25_LCF_PROTECTED;
				}
				if (!c->call.lc_protected)
					changed = true;
				c->call.lc_protected = true;
			}
#endif
			if (!lc_ok) {
				c->stats.lc_fail++;
			} else if (voice_lc(c, raw, &lc)) {
				if (!c->call.have_lc || memcmp(&lc, &c->call.lc, sizeof lc))
					changed = true;
				c->call.lc = lc;
				c->call.have_lc = true;
			}
		} else {
			uint8_t es[P25_ES_BYTES];

			if (p25_ldu_es_get(u->air, es) < 0) {
				c->stats.es_fail++;
			} else {
				uint16_t kid = (uint16_t)(es[10] << 8 | es[11]);

				if (!c->call.have_alg || es[9] != c->call.algid || kid != c->call.kid)
					changed = true;
				c->call.have_alg = true;
				c->call.algid = es[9];
				c->call.kid = kid;
#if CONFIG_P25_AES
				es_mi = p25_aes_mi_get(es);
#endif
			}
		}
		break;
	case P25_DUID_TDU:
	case P25_DUID_TDULC:
		call_end(c);
		return;
	default:
		return;
	}
	if (u->rssi_dbm)
		c->call.rssi_dbm = u->rssi_dbm;
	// (the sink gives the call's key here, once its ALGID and key ID are in: p25_call_rx_aes_key)
	if (fresh) {
		if (c->sink->start)
			c->sink->start(&c->call, c->ctx);
	} else if (changed && c->sink->update) {
		c->sink->update(&c->call, c->ctx);
	}
	if (u->duid == P25_DUID_HDU)
		return;
#if CONFIG_P25_AES
	if (c->aes && c->call.algid == P25_ALGID_AES256) {
		if (u->duid == P25_DUID_LDU2)
			aes_superframe(c, true, es_mi);
		aes = c->sf.ready;	// (an LDU1's, unless the key changed in the sink since)
		if (!aes)
			return;		// the key is here, the MI not yet: nothing to play
	} else {
		aes = false;
	}
#else
	const bool aes = false;
#endif
	// Encrypted voice decodes to noise: it stays here, unless the key is here. (A late entry learns the algorithm
	// with its first LDU2; an LDU1 before that is taken as clear, as a call without encryption sync is)
#if CONFIG_P25_TRUNK
	if (c->call.have_lc && c->call.lc.regroup_enc && !aes)
		return;
#endif
	if (c->call.algid != P25_ALGID_CLEAR && !aes)
		return;
	for (uint8_t n = 0; n < P25_VOICE_FRAMES; n++) {
		uint8_t imbe[P25_IMBE_BYTES];
		int errs = p25_ldu_voice_get(u->air, n, imbe);

		c->stats.voice++;
		c->stats.voice_bits += (uint32_t)P25_VOICE_ERRS_TOTAL(errs);
		if (P25_VOICE_ERRS_BAD(errs))
			c->stats.voice_bad++;
#if CONFIG_P25_AES
		if (aes)
			p25_aes_xor(&c->sf, p25_aes_voice_octet(u->duid == P25_DUID_LDU2, n), imbe, P25_IMBE_BYTES);
#endif
		if (c->sink->voice)
			c->sink->voice(imbe, (uint8_t)errs, c->ctx);
	}
}

static void on_lost(void *ctx)
{
	call_end(ctx);
}

void p25_call_rx_init(p25_call_rx_t *c, uint16_t nac, const p25_call_sink_t *sink, void *ctx)
{
	memset(c, 0, sizeof *c);
	c->sink = sink;
	c->ctx = ctx;
	// (on_unit's context is c; the framer's is c->rx, the same address)
	p25_rx_init(&c->rx, nac, on_unit, on_lost, c);
}

// ── Transmit ──
enum { TX_HDU, TX_LDU1, TX_LDU2, TX_TERM, TX_DONE };

static void tx_unit(p25_call_tx_t *t, uint8_t state)
{
	t->state = state;
	t->sent = 0;
	t->nvoice = 0;
	if (state == TX_HDU) {
		uint8_t hdr[P25_HDR_BYTES] = { 0 };	// no message indicator: clear voice

		hdr[10] = P25_ALGID_CLEAR;
#if CONFIG_P25_AES
		if (t->aes) {
			p25_aes_mi_put(hdr, t->mi);
			hdr[10] = P25_ALGID_AES256;
			hdr[11] = (uint8_t)(t->kid >> 8);
			hdr[12] = (uint8_t)t->kid;
		}
#endif
		hdr[13] = (uint8_t)(t->tgid >> 8);
		hdr[14] = (uint8_t)t->tgid;
		t->nsyms = t->ready = P25_HDU_SYMS;
		p25_unit_begin(t->unit, t->nsyms, t->nac, P25_DUID_HDU, t->ss);
		p25_hdu_put(t->unit, hdr);
	} else if (state == TX_LDU1 || state == TX_LDU2) {
		uint8_t lsd[2] = { 0, 0 };

		// Nothing of an LDU goes out before its first voice frame: an end that comes first sends the terminator
		// right after the LDU before (8.2.2), not an LDU of silence
		t->nsyms = P25_LDU_SYMS;
		t->ready = 0;
		p25_unit_begin(t->unit, t->nsyms, t->nac, state == TX_LDU1 ? P25_DUID_LDU1 : P25_DUID_LDU2, t->ss);
#if CONFIG_P25_AES
		// An LDU1 begins a superframe and its keystream; the LDU2 after it tells the next superframe's MI. Low speed
		// data is encrypted as the voice is (zeros: none to send)
		if (t->aes) {
			if (state == TX_LDU1) {
				p25_aes_superframe(&t->sf, t->aes, t->mi, false);
				t->superframes++;
			} else {
				t->mi = p25_aes_mi_next(t->sf.mi);
			}
			p25_aes_xor(&t->sf, p25_aes_lsd_octet(state == TX_LDU2), lsd, sizeof lsd);
		}
#endif
		if (state == TX_LDU1) {
#if CONFIG_P25_AES
			if (t->aes && t->lc_protect) {
				uint8_t lc[P25_LC_BYTES];

				memcpy(lc, t->lc, sizeof lc);
				lc[0] |= P25_LCF_PROTECTED;
				p25_aes_xor(&t->sf, P25_AES_LC_OCTET, lc + 1, P25_LC_BYTES - 1);
				p25_ldu_lc_put(t->unit, lc);
			} else {
				p25_ldu_lc_put(t->unit, t->lc);
			}
#else
			p25_ldu_lc_put(t->unit, t->lc);
#endif
		} else {
			uint8_t es[P25_ES_BYTES] = { 0 };

			es[9] = P25_ALGID_CLEAR;
#if CONFIG_P25_AES
			if (t->aes) {
				p25_aes_mi_put(es, t->mi);
				es[9] = P25_ALGID_AES256;
				es[10] = (uint8_t)(t->kid >> 8);
				es[11] = (uint8_t)t->kid;
			}
#endif
			p25_ldu_es_put(t->unit, es);
		}
		p25_ldu_lsd_put(t->unit, lsd);
	} else if (state == TX_TERM) {
		t->nsyms = t->ready = P25_TDU_SYMS;
		p25_unit_begin(t->unit, t->nsyms, t->nac, P25_DUID_TDU, t->ss);
	} else {
		t->nsyms = t->ready = 0;
#if CONFIG_P25_AES
		p25_aes_sf_clear(&t->sf);
#endif
	}
}

void p25_call_tx_begin(p25_call_tx_t *t, uint16_t nac, const p25_lc_t *lc, uint8_t ss)
{
	memset(t, 0, sizeof *t);
	t->nac = nac;
	t->ss = ss;
	t->tgid = lc->lcf == P25_LCF_GROUP ? lc->tgid : 0;
	p25_lc_build(lc, t->lc);
	tx_unit(t, TX_HDU);
}

#if CONFIG_P25_AES
void p25_call_tx_aes(p25_call_tx_t *t, const aes256_ctx_t *aes, uint16_t kid, uint64_t mi, bool lc_protect)
{
	t->aes = mi ? aes : NULL;	// (an MI of 0 is a clear call's)
	t->kid = kid;
	t->mi = mi;
	t->lc_protect = lc_protect;
	t->superframes = 0;
	tx_unit(t, TX_HDU);		// (the header again, now with them)
}
#endif

uint16_t p25_call_tx_ready(const p25_call_tx_t *t, uint16_t *first)
{
	*first = t->sent;
	return (uint16_t)(t->ready - t->sent);
}

void p25_call_tx_sent(p25_call_tx_t *t, uint16_t n)
{
	t->sent = (uint16_t)(t->sent + n);
	if (t->sent < t->nsyms || t->state == TX_DONE)
		return;
	switch (t->state) {
	case TX_HDU:
		tx_unit(t, t->ending ? TX_TERM : TX_LDU1);
		break;
	case TX_LDU1:
		// A terminator may follow either LDU (8.2.2)
		tx_unit(t, t->ending ? TX_TERM : TX_LDU2);
		break;
	case TX_LDU2:
#if CONFIG_P25_AES
		// A call's MIs are the seeds reserved for it: past them, the call ends rather than send another's
		if (t->aes && t->superframes >= AES_IV64_RESERVATION_STEPS)
			t->ending = true;
#endif
		tx_unit(t, t->ending ? TX_TERM : TX_LDU1);
		break;
	default:
		tx_unit(t, TX_DONE);
		break;
	}
}

bool p25_call_tx_wants_voice(const p25_call_tx_t *t)
{
	return (t->state == TX_LDU1 || t->state == TX_LDU2) && t->nvoice < P25_VOICE_FRAMES;
}

void p25_call_tx_voice(p25_call_tx_t *t, const uint8_t imbe[P25_IMBE_BYTES])
{
	if (!p25_call_tx_wants_voice(t))
		return;
#if CONFIG_P25_AES
	if (t->aes) {
		uint8_t enc[P25_IMBE_BYTES];

		memcpy(enc, imbe, sizeof enc);
		p25_aes_xor(&t->sf, p25_aes_voice_octet(t->state == TX_LDU2, t->nvoice), enc, sizeof enc);
		p25_ldu_voice_put(t->unit, t->nvoice, enc);
		t->nvoice++;
		t->ready = p25_ldu_voice_sym(t->nvoice);
		return;
	}
#endif
	p25_ldu_voice_put(t->unit, t->nvoice, imbe);
	t->nvoice++;
	t->ready = p25_ldu_voice_sym(t->nvoice);
}

void p25_call_tx_end(p25_call_tx_t *t, const uint8_t silence[P25_IMBE_BYTES])
{
	t->ending = true;
	// An LDU without a voice frame yet has nothing of it on air: not sent at all
	if ((t->state == TX_LDU1 || t->state == TX_LDU2) && t->nvoice == 0) {
		tx_unit(t, TX_TERM);
		return;
	}
	while (p25_call_tx_wants_voice(t))
		p25_call_tx_voice(t, silence);
}

bool p25_call_tx_done(const p25_call_tx_t *t)
{
	return t->state == TX_DONE;
}

#if CONFIG_P25_TRUNK
void p25_call_tx_single(p25_call_tx_t *t, uint16_t nsyms)
{
	// As a terminator: the unit goes out whole, then the transmission is done
	t->state = TX_TERM;
	t->ending = true;
	t->nvoice = 0;
	t->nsyms = t->ready = nsyms;
	t->sent = 0;
}
#endif
