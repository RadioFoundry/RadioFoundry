// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A conventional NXDN voice call (nxdn.h): on receive, the frames of nxdn_rx.c become a call with its fields and its
// voice frames in order; on transmit, the frames are built and released symbol by symbol. Section numbers are NXDN
// TS 1-B's (Basic Operation) where the text says so, else TS 1-A's.

#include "nxdn.h"
#include "config.h"
#if CONFIG_NXDN_SCRAMBLER
#include "nxdn_scramble.h"
#endif

#include <string.h>


static uint8_t bit_get(const uint8_t *p, uint16_t i)
{
	return (uint8_t)((p[i >> 3] >> (7 - (i & 7))) & 1);
}

static void bit_put(uint8_t *p, uint16_t i, uint8_t b)
{
	uint8_t m = (uint8_t)(0x80u >> (i & 7));

	p[i >> 3] = (uint8_t)(b ? (p[i >> 3] | m) : (p[i >> 3] & ~m));
}

// ── Receive ──
#if CONFIG_NXDN_AES
void nxdn_call_rx_clear_aes(nxdn_call_rx_t *c)
{
	aes256Wipe(&c->aes_key, sizeof c->aes_key);
	aes256Wipe(&c->aes, sizeof c->aes);
	c->aes_have_key = false;
	c->aes_have_time = false;
	c->call.aes_ready = false;
	c->aes_seed = c->aes_pending = 0;
	c->aes_half = c->aes_part = 0;
}

static void aes_sync(nxdn_call_rx_t *c, bool ready)
{
	if (c->call.aes_ready == ready)
		return;
	c->call.aes_ready = ready;
	if (c->sink->update)
		c->sink->update(&c->call, c->ctx);
}

static void aes_rx_frame(nxdn_call_rx_t *c, const nxdn_rx_frame_t *f)
{
	if (!c->active || c->call.vcall.cipher != NXDN_CIPHER_AES)
		return;
	unsigned frame_us = (c->call.vcall.voice_opt & 7) == NXDN_VOICE_9600_EHR ? 40000u : 80000u;
	uint32_t gap = f->t_us - c->aes_t_us;
	bool missed = c->aes_have_time && (gap > frame_us * 3u / 2u || gap < frame_us / 2u);

	c->aes_t_us = f->t_us;
	c->aes_have_time = true;
	if (missed || f->sacch_errs < 0 || f->lich < 0) {
		c->aes_pending = 0;
		aes_sync(c, false);
	}
	if (f->sacch_errs < 0 || f->lich < 0)
		return;
	uint8_t part = NXDN_SR_PART(f->sacch[0]);

	if (part == 0 && c->aes_pending) {
		c->aes_seed = c->aes_pending;
		c->aes_pending = 0;
		c->aes_half = 0;
		c->aes_part = 1;
		if (c->aes_have_key)
			nxdn_aes_start(&c->aes, &c->aes_key, c->aes_seed);
		aes_sync(c, c->aes_have_key);
		return;
	}
	if (part == 0 && c->aes_part == 0 && c->aes_half == 0) {
		c->aes_half = 1;
	} else if (part != c->aes_part || part == 0) {
		aes_sync(c, false);
	}
	c->aes_part = (part + 1) & 3u;
}
#endif

static void call_start(nxdn_call_rx_t *c, const nxdn_rx_frame_t *f, bool late)
{
	memset(&c->call, 0, sizeof c->call);
	c->sf_vcall_seen = false;
	c->ran_next = 0;
	c->call.late = late;
	c->call.ran = f->sacch_errs >= 0 ? NXDN_SR_RAN(f->sacch[0]) : c->rx.ran;
	c->call.rssi_dbm = f->rssi_dbm;
	c->active = true;
	c->stats.calls++;
	if (c->sink->start)
		c->sink->start(&c->call, c->ctx);
}

static void call_end(nxdn_call_rx_t *c)
{
	c->sf_parts = 0;
	c->sf_next = -1;
#if CONFIG_NXDN_AES
	nxdn_call_rx_clear_aes(c);
#endif
#if CONFIG_NXDN_SCRAMBLER
	c->sr_part = -1;
	c->sr_sure = false;
#endif
	if (!c->active)
		return;
	c->active = false;
	if (c->sink->end)
		c->sink->end(c->ctx);
}

// Voice that can be played: the call's VCALL is in (a late entry waits for a whole superframe of SACCH, TS 1-B
// 4.1.6), clear (TS 1-B 4.1.7: encrypted voice is noise without the key) and half rate (the vocoder's)
static bool playable(const nxdn_call_rx_t *c)
{
	const nxdn_call_t *call = &c->call;
	uint8_t mode = call->vcall.voice_opt & 7;

	if (mode != NXDN_VOICE_4800_EHR && mode != NXDN_VOICE_9600_EHR)
		return false;
#if CONFIG_NXDN_AES
	if (call->vcall.cipher == NXDN_CIPHER_AES)
		return call->have_vcall && call->aes_ready;
#endif
	return call->have_vcall && (call->vcall.cipher == NXDN_CIPHER_NONE ||
	       (CONFIG_NXDN_SCRAMBLER && call->vcall.cipher == NXDN_CIPHER_SCRAMBLE && c->scramble_key)) && !call->iv;
}

// A layer 3 message from a FACCH1 or a superframe's SACCH. head: from a call's first frame (non-superframe); sacch_msg:
// the superframe's SACCH message (sf_vcall)
static void on_msg(nxdn_call_rx_t *c, const nxdn_rx_frame_t *f, const uint8_t *msg, bool head, bool sacch_msg)
{
	nxdn_vcall_t v;

	switch (nxdn_msg_type(msg)) {
	case NXDN_MSG_VCALL:
		if (!nxdn_vcall_parse(msg, &v))
			return;
#if CONFIG_NXDN_AES
		if (c->active && c->call.have_vcall && c->call.vcall.cipher == NXDN_CIPHER_AES) {
			if (head && c->call.iv)
				call_end(c);
			else if (!head && (v.cipher != NXDN_CIPHER_AES || v.key_id != c->call.vcall.key_id))
				return;	// Cipher and Key ID are fixed for the call.
		}
#endif
		if (sacch_msg && c->active && c->call.have_vcall) {
			bool confirmed = c->sf_vcall_seen && !memcmp(&v, &c->sf_vcall, sizeof v);
			bool same = !memcmp(&v, &c->call.vcall, sizeof v);
			c->sf_vcall = v;
			c->sf_vcall_seen = !same && !confirmed;
			if (!same && !confirmed)
				return;
		}
		// A header after voice: a new call whose start the old one's release was lost before
		if (c->active && head && c->call.have_vcall && memcmp(&v, &c->call.vcall, sizeof v))
			call_end(c);
		if (!c->active)
			call_start(c, f, !head);
		if (!c->call.have_vcall || memcmp(&v, &c->call.vcall, sizeof v)) {
			c->call.vcall = v;
			c->call.have_vcall = true;
			if (c->sink->update)
				c->sink->update(&c->call, c->ctx);
		}
		break;
	case NXDN_MSG_VCALL_IV:
		// An IV belongs to a VCALL that already identified an IV-based cipher.
		if (!c->active || !c->call.have_vcall ||
		    (c->call.vcall.cipher != NXDN_CIPHER_AES && c->call.vcall.cipher != NXDN_CIPHER_DES))
			break;
#if CONFIG_NXDN_AES
		if (c->call.vcall.cipher == NXDN_CIPHER_AES && (head || sacch_msg)) {
			uint64_t seed = nxdn_aes_read_seed(msg + 1);

			if (head || !c->call.aes_ready ||
			    (c->aes_half == 1 && seed == aes_iv64_next_seed(c->aes_seed)))
				c->aes_pending = seed;
			if (head) {
				c->aes_t_us = f->t_us;
				c->aes_have_time = true;
			}
		}
#endif
		if (!c->call.iv) {
			c->call.iv = true;
			if (c->sink->update)
				c->sink->update(&c->call, c->ctx);
		}
		break;
	case NXDN_MSG_TX_REL:
		call_end(c);
		break;
	default:
		break;
	}
}

// One SACCH of a superframe: its 18 bits go to their part of the message, which is whole once the four came in order
static void sf_part(nxdn_call_rx_t *c, const nxdn_rx_frame_t *f)
{
	uint8_t part = NXDN_SR_PART(f->sacch[0]);

	if (part == 0) {
		memset(c->sf, 0, sizeof c->sf);
		c->sf_parts = 0;
	} else if (part != c->sf_next) {
		c->sf_parts = 0;
		c->sf_next = -1;
		return;
	}
	for (uint8_t i = 0; i < 18; i++)
		bit_put(c->sf, (uint16_t)(part * 18 + i), bit_get(f->sacch, (uint16_t)(8 + i)));
	c->sf_parts |= (uint8_t)(1u << part);
	c->sf_next = (int8_t)(part + 1);
	if (part == 3 && c->sf_parts == 0x0F) {
		c->sf_next = -1;
		on_msg(c, f, c->sf, false, true);
	}
}

// The frame before this one's lock, whose FSW was lost: a header starts the call, a superframe's SACCH is its first
// part (the voice it carried was never playable)
static void prior_frame(nxdn_call_rx_t *c, const nxdn_rx_frame_t *f)
{
	const nxdn_rx_prior_t *p = f->prior;

	for (uint8_t i = 0; i < p->nmsg && !c->active; i++)
		on_msg(c, f, p->msg[i], true, false);
	if (!c->active && p->lich >= 0 && (NXDN_LICH_USC(p->lich) == NXDN_USC_SACCH_SF ||
					    NXDN_LICH_USC(p->lich) == NXDN_USC_SACCH_SF_IDLE)) {
		nxdn_rx_frame_t pf = { .lich = p->lich, .sacch_errs = 0, .rssi_dbm = f->rssi_dbm };

		memcpy(pf.sacch, p->sacch, sizeof pf.sacch);
		call_start(c, &pf, true);
		sf_part(c, &pf);
	}
}

static void on_frame(const nxdn_rx_frame_t *f, void *ctx)
{
	nxdn_call_rx_t *c = ctx;
	// A frame placed without its LICH continues the superframe: four voice channels
	int16_t lich = f->lich >= 0 ? f->lich : NXDN_LICH(NXDN_RF_RDCH, NXDN_USC_SACCH_SF, NXDN_STEAL_NONE, 0);
	uint8_t usc = NXDN_LICH_USC(lich), opt = NXDN_LICH_OPT(lich), msg[NXDN_FACCH1_BYTES];
	bool sf = usc == NXDN_USC_SACCH_SF || usc == NXDN_USC_SACCH_SF_IDLE;

	c->stats.frames++;
	if (f->prior && !c->active)
		prior_frame(c, f);
	if (f->lich < 0)
		c->stats.lich_fail++;
	if (f->rssi_dbm)
		c->call.rssi_dbm = f->rssi_dbm;
#if CONFIG_NXDN_AES
	if (sf)
		aes_rx_frame(c, f);
#endif
	if (f->sacch_errs < 0) {
		c->stats.sacch_fail++;
		c->sf_parts = 0;
		c->sf_next = -1;
	} else {
		c->stats.fec_bits += (uint32_t)f->sacch_errs;
		uint8_t ran = NXDN_SR_RAN(f->sacch[0]);

		if (!c->active || c->call.ran == ran) {
			c->ran_next = 0;
		} else if (c->ran_next != ran + 1u) {
			// One SACCH that passes its 6-bit CRC can still be wrong: a RAN change waits for the next to confirm it
			c->ran_next = (uint8_t)(ran + 1u);
		} else {
			// A call started on a header whose SACCH was lost has no RAN yet: every SACCH carries it
			c->ran_next = 0;
			c->call.ran = ran;
			if (c->sink->update)
				c->sink->update(&c->call, c->ctx);
		}
		if (sf) {
			// A late entry: the call is there, its fields come with the superframe's last SACCH
			if (!c->active)
				call_start(c, f, true);
			sf_part(c, f);
		} else {
			c->sf_parts = 0;
			c->sf_next = -1;
		}
	}
	// FACCH1 in the halves the LICH names; an idle FACCH1 frame carries nothing (TS 1-B 4.1.2.1)
	for (uint8_t h = 0; h < 2; h++) {
		int errs;

		if (opt == NXDN_STEAL_NONE || (opt == NXDN_STEAL_FIRST && h == 1) || (opt == NXDN_STEAL_SECOND && h == 0))
			continue;
		if (usc == NXDN_USC_SACCH_SF_IDLE && opt == NXDN_STEAL_BOTH)
			continue;
		errs = nxdn_facch1_get(f->hard, f->soft, h, &c->rx.work, msg);
		if (errs < 0) {
			c->stats.facch_fail++;
			continue;
		}
		c->stats.fec_bits += (uint32_t)errs;
		// (both halves are read: an encrypted call's header carries its VCALL_IV in the second, TS 1-B 4.1.5)
		on_msg(c, f, msg, !sf, false);
	}
#if CONFIG_NXDN_SCRAMBLER
	// The superframe part the scrambler's sequence follows. A failed SACCH takes the one after the last, as frames
	// come one after another until the framer loses the call (a refused frame ends it), but only once a valid SACCH
	// has followed the one before it in sequence (one can pass its 6-bit CRC by chance) and with the frame's LICH read
	// (else it may be no voice frame). A SACCH that breaks a sure sequence is such a chance: the part is carried on,
	// and the next SACCH decides
	bool part_ok = false;
	if (!sf) {
		c->sr_part = -1;
		c->sr_sure = false;
	} else if (f->sacch_errs >= 0) {
		int8_t p = (int8_t)NXDN_SR_PART(f->sacch[0]), next = (int8_t)((c->sr_part + 1) & 3);
		bool in_order = c->sr_part >= 0 && p == next;
		c->sr_part = c->sr_sure && f->lich >= 0 ? next : p;
		c->sr_sure = in_order;
		part_ok = true;
	} else if (c->sr_part >= 0) {
		c->sr_part = (int8_t)((c->sr_part + 1) & 3);
		part_ok = c->sr_sure && f->lich >= 0;
	}
#endif
	// Voice in the halves not taken
	for (uint8_t n = 0; n < NXDN_VOICE_FRAMES; n++) {
		uint8_t ehr[NXDN_EHR_BYTES];

		if (opt == NXDN_STEAL_BOTH || (opt == NXDN_STEAL_FIRST && n < 2) || (opt == NXDN_STEAL_SECOND && n >= 2))
			continue;
		if (!c->active || !playable(c)) {
			c->stats.voice_held++;
			continue;
		}
		nxdn_vch_get(f->hard, n, ehr);
#if CONFIG_NXDN_AES
		if (c->call.vcall.cipher == NXDN_CIPHER_AES &&
		    (!sf || f->sacch_errs < 0 ||
		     !nxdn_aes_voice(&c->aes, 4 * c->aes_half + NXDN_SR_PART(f->sacch[0]), n, ehr))) {
			c->stats.voice_held++;
			continue;
		}
#endif
#if CONFIG_NXDN_SCRAMBLER
		if (c->call.vcall.cipher == NXDN_CIPHER_SCRAMBLE) {
			// No part, no key or an uncorrectable C0 word: held, since a modem vocoder could play the scrambled
			// bits as noise
			if (!part_ok || !nxdn_scramble_vch(c->scramble_key, (uint8_t)c->sr_part, n, ehr, true)) {
				c->stats.voice_held++;
				continue;
			}
		}
#endif
		c->stats.voice++;
		if (c->sink->voice)
			c->sink->voice(ehr, c->ctx);
	}
}

static void on_lost(void *ctx)
{
	call_end(ctx);
}

void nxdn_call_rx_decoded(nxdn_call_rx_t *c, uint8_t lich, int8_t ran, int16_t rssi_dbm, const uint8_t (*msg)[NXDN_FACCH1_BYTES],
			  const bool *sacch, uint8_t n, uint8_t fails)
{
	uint8_t usc = NXDN_LICH_USC(lich);
	bool sf = usc == NXDN_USC_SACCH_SF || usc == NXDN_USC_SACCH_SF_IDLE;
	// What call_start and on_msg read of a frame: its SACCH's RAN and its level
	nxdn_rx_frame_t f = { .lich = lich, .sacch_errs = (int8_t)(ran >= 0 ? 0 : -1), .rssi_dbm = rssi_dbm };

	f.sacch[0] = NXDN_SR(3, ran >= 0 ? (uint8_t)ran : 0);
	c->stats.frames++;
	c->stats.facch_fail += fails;
	if (rssi_dbm)
		c->call.rssi_dbm = rssi_dbm;
	if (c->rx.ran != NXDN_RAN_ANY && ran >= 0 && (uint8_t)ran != c->rx.ran) {
		c->rx.ran_rejects++;
		return;
	}
	if (ran >= 0 && c->active && c->call.ran != (uint8_t)ran) {
		c->call.ran = (uint8_t)ran;
		if (c->sink->update)
			c->sink->update(&c->call, c->ctx);
	}
	// A late entry: the call is there, its fields come with the superframe's SACCH message
	if (sf && !c->active && ran >= 0)
		call_start(c, &f, true);
	for (uint8_t i = 0; i < n; i++)
		on_msg(c, &f, msg[i], !sf && !sacch[i], sacch[i]);
}

void nxdn_call_rx_lost(nxdn_call_rx_t *c)
{
	call_end(c);
}

void nxdn_call_rx_init(nxdn_call_rx_t *c, uint8_t ran, const nxdn_call_sink_t *sink, void *ctx)
{
	memset(c, 0, sizeof *c);
	c->sink = sink;
	c->ctx = ctx;
	c->sf_next = -1;
#if CONFIG_NXDN_SCRAMBLER
	c->sr_part = -1;
#endif
	// (on_frame's context is c; the framer's is c->rx, the same address)
	nxdn_rx_init(&c->rx, ran, on_frame, on_lost, c);
}

// ── Transmit (TS 1-B 4.1.3, figure 4.1-7) ──
enum { TX_PRE, TX_HEAD, TX_SF, TX_END, TX_DONE };

// A FACCH1 frame of a superframe at 9600 bit/s: the second and fourth (TS 1-B 4.1.2.1)
static bool facch_frame(const nxdn_call_tx_t *t)
{
	return t->rate9600 && (t->sf_frame & 1);
}

// The SACCH: SR, then 18 bits of msg from bit `from` (an IDLE message: from = 0 of a one-octet IDLE)
static void sacch(nxdn_call_tx_t *t, uint8_t part, const uint8_t *msg, uint16_t from)
{
	uint8_t in[NXDN_SACCH_BYTES] = { NXDN_SR(part, t->ran), 0, 0, 0 };

	for (uint8_t i = 0; i < 18; i++)
		bit_put(in, (uint16_t)(8 + i), bit_get(msg, (uint16_t)(from + i)));
	nxdn_sacch_put(t->frame, in);
}

static void tx_frame(nxdn_call_tx_t *t, uint8_t state)
{
	static const uint8_t idle[3] = { NXDN_MSG_IDLE, 0, 0 };
	const uint8_t *sf_msg = t->msg;
#if CONFIG_NXDN_AES
	if (t->aes.key && t->aes_second)
		sf_msg = t->aes_iv;
#endif

	t->state = state;
	t->sent = 0;
	t->nvoice = 0;
	switch (state) {
	case TX_PRE:
		memcpy(t->frame, nxdn_preamble, sizeof nxdn_preamble);
		t->nsyms = t->ready = NXDN_PREAMBLE_SYMS;
		break;
	case TX_HEAD:
	case TX_END:
		// Non-superframe: SACCH IDLE alone (structure 4/4), the message twice in FACCH1
		nxdn_frame_begin(t->frame, NXDN_LICH(NXDN_RF_RDCH, NXDN_USC_SACCH_NS, NXDN_STEAL_BOTH, t->dir));
		sacch(t, 3, idle, 0);
		nxdn_facch1_put(t->frame, 0, state == TX_HEAD ? t->msg : t->rel);
		const uint8_t *second = state == TX_HEAD ? t->msg : t->rel;
#if CONFIG_NXDN_AES
		if (state == TX_HEAD && t->aes.key)
			second = t->aes_iv;
#endif
		nxdn_facch1_put(t->frame, 1, second);
		t->nsyms = t->ready = NXDN_FRAME_SYMS;
		break;
	case TX_SF:
		// SACCH part k of the VCALL (structure 1/4 .. 4/4)
		t->nsyms = NXDN_FRAME_SYMS;
		if (facch_frame(t)) {
			// (what a FACCH1 frame carries in a call is open: the VCALL again, nxdn.md 9)
			nxdn_frame_begin(t->frame, NXDN_LICH(NXDN_RF_RDCH, NXDN_USC_SACCH_SF, NXDN_STEAL_BOTH, t->dir));
			sacch(t, t->sf_frame, sf_msg, (uint16_t)(18 * t->sf_frame));
			nxdn_facch1_put(t->frame, 0, t->msg);
			nxdn_facch1_put(t->frame, 1, t->msg);
			t->ready = NXDN_FRAME_SYMS;
		} else {
			// Nothing of a voice frame goes out before its first VCH: an end that comes first sends the release
			// frame right after the frame before
			nxdn_frame_begin(t->frame, NXDN_LICH(NXDN_RF_RDCH, NXDN_USC_SACCH_SF, NXDN_STEAL_NONE, t->dir));
			sacch(t, t->sf_frame, sf_msg, (uint16_t)(18 * t->sf_frame));
			t->ready = 0;
		}
		break;
	default:
		t->nsyms = t->ready = 0;
		break;
	}
}

static void tx_begin(nxdn_call_tx_t *t, const nxdn_vcall_t *v, uint8_t ran, uint8_t dir, bool rate9600)
{
	nxdn_vcall_t rel = *v;

	memset(t, 0, sizeof *t);
	t->ran = ran;
	t->dir = dir;
	t->rate9600 = rate9600;
	nxdn_vcall_build(v, t->msg, sizeof t->msg);
	rel.msg = NXDN_MSG_TX_REL;
	nxdn_vcall_build(&rel, t->rel, sizeof t->rel);
	tx_frame(t, TX_PRE);
}

void nxdn_call_tx_begin(nxdn_call_tx_t *t, const nxdn_vcall_t *v, uint8_t ran, uint8_t dir, bool rate9600)
{
	if (v->cipher == NXDN_CIPHER_AES) {
		// An AES call must acquire both its key and its IV before it can produce any symbols.
		memset(t, 0, sizeof *t);
		t->state = TX_DONE;
		return;
	}
	tx_begin(t, v, ran, dir, rate9600);
}

#if CONFIG_NXDN_AES
bool nxdn_call_tx_begin_aes(nxdn_call_tx_t *t, const nxdn_vcall_t *v, uint8_t ran, uint8_t dir, bool rate9600,
			  const aes256_ctx_t *key, uint64_t seed)
{
	if (v->cipher != NXDN_CIPHER_AES || !key || !seed) {
		aes256Wipe(t, sizeof *t);
		t->state = TX_DONE;
		return false;
	}
	tx_begin(t, v, ran, dir, rate9600);
	t->aes_seed = seed;
	t->aes_sessions = 1;
	t->aes_iv[0] = NXDN_MSG_VCALL_IV;
	nxdn_aes_write_seed(t->aes_iv + 1, seed);
	nxdn_aes_start(&t->aes, key, seed);
	return true;
}

static void aes_tx_boundary(nxdn_call_tx_t *t)
{
	if (t->aes_second) {
		if (t->aes_sessions == NXDN_AES_RESERVATION) {
			t->ending = true;
			return;
		}
		t->aes_seed = nxdn_aes_read_seed(t->aes_iv + 1);
		nxdn_aes_start(&t->aes, t->aes.key, t->aes_seed);
		t->aes_sessions++;
	} else {
		nxdn_aes_write_seed(t->aes_iv + 1, aes_iv64_next_seed(t->aes_seed));
	}
	t->aes_second = !t->aes_second;
}
#endif

uint16_t nxdn_call_tx_ready(const nxdn_call_tx_t *t, uint16_t *first)
{
	*first = t->sent;
	return (uint16_t)(t->ready - t->sent);
}

const uint8_t *nxdn_call_tx_syms(const nxdn_call_tx_t *t)
{
	return t->frame;
}

void nxdn_call_tx_sent(nxdn_call_tx_t *t, uint16_t n)
{
	t->sent = (uint16_t)(t->sent + n);
	if (t->sent < t->nsyms || t->state == TX_DONE)
		return;
	switch (t->state) {
	case TX_PRE:
		tx_frame(t, TX_HEAD);
		break;
	case TX_HEAD:
		t->sf_frame = 0;
		tx_frame(t, t->ending ? TX_END : TX_SF);
		break;
	case TX_SF:
		// A release may follow any frame of a superframe (TS 1-B 4.1.3)
		t->sf_frame = (uint8_t)((t->sf_frame + 1) & 3);
#if CONFIG_NXDN_AES
		if (!t->sf_frame && t->aes.key && !t->ending)
			aes_tx_boundary(t);
#endif
		tx_frame(t, t->ending ? TX_END : TX_SF);
		break;
	default:
		tx_frame(t, TX_DONE);
		break;
	}
}

bool nxdn_call_tx_wants_voice(const nxdn_call_tx_t *t)
{
	return t->state == TX_SF && !facch_frame(t) && t->nvoice < NXDN_VOICE_FRAMES;
}

bool nxdn_call_tx_voice(nxdn_call_tx_t *t, const uint8_t ehr[NXDN_EHR_BYTES])
{
	if (!nxdn_call_tx_wants_voice(t))
		return false;
#if CONFIG_NXDN_AES
	if (t->aes.key) {
		uint8_t encrypted[NXDN_EHR_BYTES];

		memcpy(encrypted, ehr, sizeof encrypted);
		if (!nxdn_aes_voice(&t->aes, t->sf_frame + (t->aes_second ? 4 : 0), t->nvoice, encrypted))
			return false;
		nxdn_vch_put(t->frame, t->nvoice, encrypted);
	} else
#endif
#if CONFIG_NXDN_SCRAMBLER
	if (t->scramble_key) {
		uint8_t scrambled[NXDN_EHR_BYTES];
		memcpy(scrambled, ehr, sizeof scrambled);
		if (!nxdn_scramble_vch(t->scramble_key, t->sf_frame, t->nvoice, scrambled, false))
			return false;
		nxdn_vch_put(t->frame, t->nvoice, scrambled);
	} else
#endif
	nxdn_vch_put(t->frame, t->nvoice, ehr);
	t->nvoice++;
	t->ready = NXDN_VCH_SYM(t->nvoice);
	return true;
}

void nxdn_call_tx_end(nxdn_call_tx_t *t, const uint8_t silence[NXDN_EHR_BYTES])
{
	t->ending = true;
	// A superframe frame with nothing on air yet is not sent at all
	if (t->state == TX_SF && t->sent == 0 && (facch_frame(t) || t->nvoice == 0)) {
		tx_frame(t, TX_END);
		return;
	}
	while (nxdn_call_tx_voice(t, silence))
		;
}

bool nxdn_call_tx_done(const nxdn_call_tx_t *t)
{
	return t->state == TX_DONE;
}
