// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A dPMR voice call (dpmr.h): on receive, the frames of dpmr_rx.c become a call with its addresses and its voice
// frames in order; on transmit, the frames are built and released symbol by symbol. Clause numbers are ETSI
// TS 102 490's.

#include "dpmr.h"

#include <string.h>

#include "../air/air_syms.h"

#define CC_ERRS_MAX	2	// symbols of a channel code read wrong and still ours: the codes differ in three or more
#define FOREIGN_PAIRS	2	// pairs of another code in a row that end a call: one can be noise

// ── Receive ──
static bool voice_mode(uint8_t mode)
{
	return mode == DPMR_MODE_VOICE || mode == DPMR_MODE_VOICE_SLD || mode == DPMR_MODE_VOICE_DATA;
}

static void call_start(dpmr_call_rx_t *c, const dpmr_rx_frame_t *f, bool late)
{
	memset(&c->call, 0, sizeof c->call);
	c->call.late = late;
	c->call.format = DPMR_FMT_P2P;
	c->call.rssi_dbm = f->rssi_dbm;
	c->pend = false;
	c->foreign = 0;
	c->active = true;
	c->stats.calls++;
}

static void call_end(dpmr_call_rx_t *c)
{
	c->parts = 0;
	c->pend = false;
	if (!c->active)
		return;
	c->active = false;
	if (c->sink->end)
		c->sink->end(c->ctx);
}

static void on_header(dpmr_call_rx_t *c, const dpmr_rx_frame_t *f)
{
	dpmr_hi_t h;
	int errs;

	// A header is a new transmission: whatever call was in hand lost its end frame
	call_end(c);
	c->cc_seen = dpmr_cc_errs(f->hard, DPMR_HDR_CC_SYM, c->cc) <= CC_ERRS_MAX;
	if (!c->cc_seen) {
		c->stats.cc_rejects++;
		return;
	}
	errs = dpmr_hi_get(f->hard, DPMR_HDR_HI0_SYM, &h);
	if (errs < 0) {
		c->stats.hi_fail++;
		errs = dpmr_hi_get(f->hard, DPMR_HDR_HI1_SYM, &h);
	}
	if (errs < 0) {
		c->stats.hi_fail++;
		return;			// the superframes bring the addresses (late entry)
	}
	c->stats.fec_bits += (uint32_t)errs;
	// Only a header that a superframe follows starts a call (5.11): the others stand alone or with an end frame
	if (h.type != DPMR_HT_START)
		return;
	call_start(c, f, false);
	c->call.have_ids = true;
	c->call.called = h.called;
	c->call.own = h.own;
	c->call.mode = h.mode;
	c->call.format = h.format;
	if (c->sink->start)
		c->sink->start(&c->call, c->ctx);
}

// A superframe's addresses are whole (9.1)
static void on_ids(dpmr_call_rx_t *c, const dpmr_cch_t *last)
{
	uint32_t called = (uint32_t)c->part[0] << 12 | c->part[1], own = (uint32_t)c->part[2] << 12 | c->part[3];
	bool same = c->call.have_ids && called == c->call.called && own == c->call.own;

	if (c->call.have_ids && !same) {
		// Four fields with a 7-bit CRC each: a change counts once the next set says the same
		bool confirmed = c->pend && called == c->pend_called && own == c->pend_own;

		c->pend = !confirmed;
		c->pend_called = called;
		c->pend_own = own;
		if (!confirmed)
			return;
	}
	c->pend = false;
	if (same && c->call.mode == last->mode && c->call.format == last->format)
		return;
	c->call.have_ids = true;
	c->call.called = called;
	c->call.own = own;
	c->call.mode = last->mode;
	c->call.format = last->format;
	if (c->sink->update)
		c->sink->update(&c->call, c->ctx);
}

static void on_payload(dpmr_call_rx_t *c, const dpmr_rx_frame_t *f)
{
	c->stats.frames++;
	if (f->second) {
		if (dpmr_cc_errs(f->hard, 0, c->cc) <= CC_ERRS_MAX) {
			c->cc_seen = true;
			c->foreign = 0;
		} else if (c->active) {
			// Another code inside a call: noise, or another station that took the channel over. This frame is not
			// played, nor what follows until our code is read again, and a second such pair ends the call
			c->stats.cc_rejects++;
			c->cc_seen = false;
			c->parts = 0;
			if (++c->foreign >= FOREIGN_PAIRS)
				call_end(c);
			return;
		} else {
			// Another system's frames, or noise where the code belongs: nothing of ours to join
			if (!c->cc_seen)
				c->stats.cc_rejects++;
			c->cc_seen = false;
			c->parts = 0;
		}
	}
	if (f->rssi_dbm)
		c->call.rssi_dbm = f->rssi_dbm;
	if (c->active && !c->cc_seen) {
		c->stats.voice_held += DPMR_VOICE_FRAMES;	// after a pair of another code: whose frame this is isn't known
		return;
	}
	if (f->cch_errs < 0) {
		c->stats.cch_fail++;
		c->parts = 0;
	} else {
		c->stats.fec_bits += (uint32_t)f->cch_errs;
		// A late entry: the call is there once its channel code is ours; its addresses come with the superframe
		if (!c->active && c->cc_seen) {
			call_start(c, f, true);
			c->call.mode = f->cch.mode;
			c->call.format = f->cch.format;
			if (c->sink->start)
				c->sink->start(&c->call, c->ctx);
		}
		c->part[f->cch.fn & 3] = f->cch.id;
		c->parts |= (uint8_t)(1u << (f->cch.fn & 3));
		if (c->parts == 0x0F) {
			c->parts = 0;
			if (c->active)
				on_ids(c, &f->cch);
		}
	}
	for (uint8_t n = 0; n < DPMR_VOICE_FRAMES; n++) {
		uint8_t v[DPMR_VOICE_BYTES];

		if (!c->active || !c->call.have_ids || !voice_mode(c->call.mode)) {
			c->stats.voice_held++;
			continue;
		}
		dpmr_tch_get(f->hard, n, v);
		c->stats.voice++;
		if (c->sink->voice)
			c->sink->voice(v, c->ctx);
	}
}

static void on_frame(const dpmr_rx_frame_t *f, void *ctx)
{
	dpmr_call_rx_t *c = ctx;

	switch (f->kind) {
	case DPMR_RX_HEADER:
		on_header(c, f);
		break;
	case DPMR_RX_FRAME:
		on_payload(c, f);
		break;
	default:
		c->stats.ends++;
		c->cc_seen = false;
		call_end(c);
		break;
	}
}

static void on_lost(void *ctx)
{
	dpmr_call_rx_t *c = ctx;

	c->cc_seen = false;
	call_end(c);
}

void dpmr_call_rx_init(dpmr_call_rx_t *c, uint8_t cc, const dpmr_call_sink_t *sink, void *ctx)
{
	memset(c, 0, sizeof *c);
	c->sink = sink;
	c->ctx = ctx;
	c->cc = (uint8_t)(cc % DPMR_CC_COUNT);
	// (on_frame's context is c; the framer's is c->rx, the same address)
	dpmr_rx_init(&c->rx, on_frame, on_lost, c);
}

// ── Transmit (4.2.3, 9.1, 9.5, 9.6) ──
enum { TX_HEAD, TX_SF, TX_END, TX_DONE };

static void tx_frame(dpmr_call_tx_t *t, uint8_t state)
{
	t->state = state;
	t->sent = 0;
	t->nvoice = 0;
	switch (state) {
	case TX_HEAD: {
		// The preamble, FS1, then the header information twice around the channel code: 80 ms (4.2.2)
		dpmr_hi_t h = {
			.type = DPMR_HT_START, .called = t->called, .own = t->own, .mode = DPMR_MODE_VOICE,
			.format = t->format,
		};

		memset(t->frame, 0x5F, DPMR_PREAMBLE_SYMS / 4);
		memcpy(&t->frame[DPMR_PREAMBLE_SYMS / 4], dpmr_fs1, sizeof dpmr_fs1);
		dpmr_hi_put(t->frame, DPMR_PREAMBLE_SYMS + DPMR_HDR_HI0_SYM, &h);
		dpmr_cc_put(t->frame, DPMR_PREAMBLE_SYMS + DPMR_HDR_CC_SYM, t->cc);
		dpmr_hi_put(t->frame, DPMR_PREAMBLE_SYMS + DPMR_HDR_HI1_SYM, &h);
		t->nsyms = t->ready = DPMR_PREAMBLE_SYMS + DPMR_HDR_SYMS;
		break;
	}
	case TX_SF: {
		static const uint8_t shift[4] = { 12, 0, 12, 0 };
		dpmr_cch_t c = {
			.fn = t->sf_frame, .mode = DPMR_MODE_VOICE, .format = t->format,
			.id = (uint16_t)(((t->sf_frame < 2 ? t->called : t->own) >> shift[t->sf_frame]) & 0xFFF),
		};

		if (t->sf_frame & 1)
			dpmr_cc_put(t->frame, 0, t->cc);
		else
			memcpy(t->frame, dpmr_fs2, sizeof dpmr_fs2);
		dpmr_cch_put(t->frame, DPMR_CCH_SYM, &c);
		t->nsyms = DPMR_FRAME_SYMS;
		// Nothing of a frame goes out before its first voice frame; after the operator let go the rest of the
		// superframe is silence (9.1)
		t->ready = 0;
		while (t->ending && dpmr_call_tx_voice(t, t->silence))
			;
		break;
	}
	case TX_END: {
		dpmr_end_t e = { 0 };

		memcpy(t->frame, dpmr_fs3, sizeof dpmr_fs3);
		dpmr_end_put(t->frame, DPMR_FS_SYMS, &e);
		t->nsyms = t->ready = DPMR_ENDF_SYMS;
		break;
	}
	default:
		t->nsyms = t->ready = 0;
		break;
	}
}

void dpmr_call_tx_begin(dpmr_call_tx_t *t, uint8_t cc, uint32_t called, uint32_t own, uint8_t format)
{
	memset(t, 0, sizeof *t);
	t->cc = (uint8_t)(cc % DPMR_CC_COUNT);
	t->called = called & DPMR_ID_MASK;
	t->own = own & DPMR_ID_MASK;
	t->format = format;
	tx_frame(t, TX_HEAD);
}

uint16_t dpmr_call_tx_ready(const dpmr_call_tx_t *t, uint16_t *first)
{
	*first = t->sent;
	return (uint16_t)(t->ready - t->sent);
}

const uint8_t *dpmr_call_tx_syms(const dpmr_call_tx_t *t)
{
	return t->frame;
}

void dpmr_call_tx_sent(dpmr_call_tx_t *t, uint16_t n)
{
	t->sent = (uint16_t)(t->sent + n);
	if (t->sent < t->nsyms || t->state == TX_DONE)
		return;
	switch (t->state) {
	case TX_HEAD:
		t->sf_frame = 0;
		tx_frame(t, t->ending ? TX_END : TX_SF);
		break;
	case TX_SF:
		// The end frame follows a whole superframe only (4.2.3)
		t->sf_frame = (uint8_t)((t->sf_frame + 1) & 3);
		tx_frame(t, t->ending && t->sf_frame == 0 ? TX_END : TX_SF);
		break;
	default:
		tx_frame(t, TX_DONE);
		break;
	}
}

bool dpmr_call_tx_wants_voice(const dpmr_call_tx_t *t)
{
	return t->state == TX_SF && t->nvoice < DPMR_VOICE_FRAMES;
}

bool dpmr_call_tx_voice(dpmr_call_tx_t *t, const uint8_t v[DPMR_VOICE_BYTES])
{
	if (!dpmr_call_tx_wants_voice(t))
		return false;
	dpmr_tch_put(t->frame, t->nvoice, v);
	t->nvoice++;
	t->ready = DPMR_TCH_SYM(t->nvoice);
	return true;
}

void dpmr_call_tx_end(dpmr_call_tx_t *t, const uint8_t silence[DPMR_VOICE_BYTES])
{
	t->ending = true;
	memcpy(t->silence, silence, sizeof t->silence);
	// A superframe with nothing on air yet is not sent at all
	if (t->state == TX_SF && t->sf_frame == 0 && t->sent == 0 && t->nvoice == 0) {
		tx_frame(t, TX_END);
		return;
	}
	while (dpmr_call_tx_voice(t, silence))
		;
}

bool dpmr_call_tx_done(const dpmr_call_tx_t *t)
{
	return t->state == TX_DONE;
}
