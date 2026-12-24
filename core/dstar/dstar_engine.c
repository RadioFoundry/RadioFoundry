// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// D-STAR DV on a channel (dstar_engine.h), on the shared voice engine (air_voice.h)
#include "dstar_engine.h"

#include <stddef.h>
#include <string.h>

#include "../air/air_syms.h"
#include "../../hal/hal_radio.h"

_Static_assert(DSTAR_VOICE_BYTES <= AIR_VOICE_FRAME_MAX, "a voice frame fits air_voice's");
_Static_assert(DSTAR_FRAME_BITS <= 255, "a frame's symbols count in a byte");

// ── Receive (provider's task) ──
// Every voice transmission plays: D-STAR has no group or code a receiver must match (dstar.md 5.1). A data
// transmission (flag 1's data bit) is shown and not played
static bool wanted(const dstar_call_t *c)
{
	return !c->has_header || (c->h.flag[0] & DSTAR_FLAG1_DATA) == 0;
}

static void notify(dstar_engine_t *e, air_voice_event_t ev)
{
	if (ev == AIR_VOICE_START && e->hooks.rx_start)
		e->hooks.rx_start(&e->call, e->ctx);
	else if (ev == AIR_VOICE_UPDATE && e->hooks.rx_update)
		e->hooks.rx_update(&e->call, e->ctx);
	else if (ev == AIR_VOICE_END && e->hooks.rx_end)
		e->hooks.rx_end(e->ctx);
}

static void rx_fields(dstar_engine_t *e)
{
	bool start = !e->in_call;

	e->in_call = true;
	notify(e, air_voice_rx_fields(&e->av, &e->call, start, wanted(&e->call), &e->heard, sizeof e->heard));
}

static void on_header(void *ctx, const dstar_header_t *h, bool from_slow)
{
	dstar_engine_t *e = ctx;

	if (!e->in_call)
		memset(&e->call, 0, sizeof e->call);
	e->call.h = *h;
	e->call.has_header = true;
	e->call.from_slow = from_slow;
	rx_fields(e);
}

static void on_voice(void *ctx, const uint8_t v[DSTAR_VOICE_BYTES], uint8_t frame)
{
	dstar_engine_t *e = ctx;

	(void)frame;
	if (!e->in_call) {
		// A late entry the deframer has confirmed: voice before the slow data brings the header
		memset(&e->call, 0, sizeof e->call);
		rx_fields(e);
	} else if (air_voice_recheck_due(&e->av)) {
		rx_fields(e);
	}
	if (air_voice_rx_voice(&e->av) && e->hooks.rx_voice)
		e->hooks.rx_voice(v, e->ctx);
}

static void on_message(void *ctx, const char msg[DSTAR_MSG_LEN])
{
	dstar_engine_t *e = ctx;

	if (!e->in_call || (e->call.has_msg && memcmp(e->call.msg, msg, DSTAR_MSG_LEN) == 0))
		return;		// (it repeats every other superframe)
	memcpy(e->call.msg, msg, DSTAR_MSG_LEN);
	e->call.has_msg = true;
	rx_fields(e);
}

static void on_end(void *ctx, dstar_end_t why)
{
	dstar_engine_t *e = ctx;

	(void)why;
	if (!e->in_call)
		return;
	e->in_call = false;
	notify(e, air_voice_rx_end(&e->av));
}

static const dstar_rx_cb_t rx_cb = { on_header, on_voice, on_message, on_end, NULL };

// The provider's chunks, whole: each symbol is a bit, its soft value the deframer's (the header's decoder uses it)
static void rx_stream(const air_chunk_t *c, void *ctx)
{
	dstar_engine_t *e = ctx;

	if (c->flags & (AIR_CHUNK_GAP | AIR_CHUNK_NO_SIGNAL)) {
		// The count of bits from the last resync pattern means nothing across a hole
		if (dstar_rx_locked(&e->rx))
			e->gaps++;
		dstar_rx_lost(&e->rx);
		if (c->flags & AIR_CHUNK_NO_SIGNAL)
			return;
	}
	if (e->own_recent) {
		// How long ago our transmission ended, by the provider's clock: the deframer's holds count bits, and none
		// come while the channel is squelched
		// (a chunk's time is its first symbol's, which can lie before the moment the transmission was cleared)
		// A chunk from a second or more before it can't be: that is the clock gone half round on a channel quiet
		// for that long (36 minutes), and the holds are long over
		int32_t us = (int32_t)(c->t_us - e->own_end_us);
		uint32_t bits = us > 0 ? (uint32_t)us / (1000000u / 4800u) : us < -1000000 ? DSTAR_OWN_END_BITS : 0;

		dstar_rx_hold_cap(&e->rx, (uint16_t)(bits < DSTAR_OWN_TAIL_BITS ? DSTAR_OWN_TAIL_BITS - bits : 0),
				  (uint16_t)(bits < DSTAR_OWN_END_BITS ? DSTAR_OWN_END_BITS - bits : 0));
		e->own_recent = bits < DSTAR_OWN_END_BITS;
	}
	for (uint16_t i = 0; i < c->nsyms; i++) {
		if ((int16_t)i == c->sync_at && (c->sync_id == DSTAR_AIR_SYNC_FRAME || c->sync_id == DSTAR_AIR_SYNC_FRAME_INV))
			dstar_rx_sync_hint(&e->rx, c->sync_id == DSTAR_AIR_SYNC_FRAME_INV,
					   e->rx_coasting || (c->flags & AIR_CHUNK_FREE_RUN) != 0);
		int16_t s = c->soft ? c->soft[i] : (air_sym_get(c->hard, i) & 2u) ? -AIR_SOFT_OUTER : AIR_SOFT_OUTER;

		dstar_rx_bit(&e->rx, s, AIR_SOFT_OUTER);
	}
	// (a sync's chunk can start after the sync was found, and then says nothing of the timing before it)
	e->rx_coasting = (c->flags & AIR_CHUNK_FREE_RUN) != 0;
}

// A transmission of ours starts or ends: what was being received is over
static void rx_lost(void *ctx)
{
	dstar_engine_t *e = ctx;

	dstar_rx_lost(&e->rx);
}

// A transmission of ours is over: its tail may still come from a repeater (dstar_rx_hold_late)
static void own_ended(dstar_engine_t *e)
{
	const hal_air_t *air = e->av.session.air;

	// The time before the flag: the provider's task may hand rx_stream a chunk between the two, and with the flag
	// set over the last transmission's time it would take the holds for long over and drop them
	if (air != NULL)
		e->own_end_us = air->now_us();
	dstar_rx_hold_late(&e->rx, DSTAR_OWN_TAIL_BITS);
	e->own_recent = air != NULL;
}

const air_mode_t dstar_air_mode = {
	.name = "D-STAR",
	.profile = {
		.sym_rate = DSTAR_BAUD,
		.levels = 2,
		.shape = AIR_SHAPE_GAUSS,
		.shape_param = 50,		// BT 0.5 (JARL 4.1.1)
		.dev_outer_hz = DSTAR_DEV_HZ,
		.timing = AIR_TIMING_CONTINUOUS,
		.bw = RADIO_BW_12K5,
		// The resync pattern is the one 24-symbol pattern that recurs: once a superframe, 21 frames of 96 bits
		.sync_every_syms = DSTAR_SUPERFRAME * DSTAR_FRAME_BITS,
		.idle = 0x77,			// 1010: the preamble's pattern
		.nsyncs = 4,
		.sync = {
			// 1010101010 1101000 1101000, in the data place of a superframe's first frame, after its 72 voice bits
			{ .id = DSTAR_AIR_SYNC_RESYNC, .nsyms = 24, .max_errs = 4, .frame_at = -72,
			  .syms = { 0x77, 0x77, 0x75, 0xDF, 0xD7, 0x7F } },
			// The preamble's last 9 bits and the frame sync, 010101010 111011001010000, once: the header follows.
			// (The sync's 15 bits alone turn up in voice data: one was marked in the tail of our own transmission
			// in 30 keys through a duplex hotspot, and read as a header that failed its check)
			{ .id = DSTAR_AIR_SYNC_FRAME, .nsyms = DSTAR_AIR_SYNC_FRAME_BITS, .max_errs = 2,
			  .flags = AIR_SYNC_START_ONLY, .frame_at = DSTAR_AIR_SYNC_FRAME_BITS,
			  .syms = { 0xDD, 0xDD, 0xD5, 0xD7, 0xDD, 0xFF } },
			// Both again for a station received inverted (a receiver with the discriminator the other way round, a
			// repeater's link radio): a soft modem takes its bit clock from the patterns it is given, and with
			// these two missing such a station was received on a clock that ran free
			{ .id = DSTAR_AIR_SYNC_RESYNC_INV, .nsyms = 24, .max_errs = 4, .frame_at = -72,
			  .syms = { 0xDD, 0xDD, 0xDF, 0x75, 0x7D, 0xD5 } },
			{ .id = DSTAR_AIR_SYNC_FRAME_INV, .nsyms = DSTAR_AIR_SYNC_FRAME_BITS, .max_errs = 2,
			  .flags = AIR_SYNC_START_ONLY, .frame_at = DSTAR_AIR_SYNC_FRAME_BITS,
			  .syms = { 0x77, 0x77, 0x7F, 0x7D, 0x77, 0x55 } },
		},
	},
	.frame_syms = DSTAR_FRAME_BITS,
	.lost_frames = 1,
	.rx_lost = rx_lost,
	.rx_stream = rx_stream,
};

uint32_t dstar_engine_fit(const hal_air_t *air)
{
	return air_session_fit(air, &dstar_air_mode);
}

// ── Transmit: the framing's bit stream behind air_voice's tx_fill ──
// The framing asks for the voice frame after the one on air as that one's voice bits end, and for the first as the
// header ends: before either, the frame must be here (or the operator have let go)
static bool pull_due(const dstar_tx_t *t)
{
	return (t->state == DSTAR_TX_HEADER && t->bit == DSTAR_HEADER_BITS) ||
	       (t->state == DSTAR_TX_VOICE && t->bit == DSTAR_VOICE_BITS);
}

static bool tx_pull(void *ctx, uint8_t frame[DSTAR_VOICE_BYTES])
{
	dstar_engine_tx_t *x = ctx;

	if (!x->has_next)
		return false;		// (only once ending: tx_ready waits otherwise) the end pattern follows
	memcpy(frame, x->next, DSTAR_VOICE_BYTES);
	x->has_next = false;
	return true;
}

static uint16_t t_ready(void *tx, uint16_t *first)
{
	dstar_engine_tx_t *x = tx;

	if (x->sent == x->n) {
		x->n = x->sent = 0;
		while (x->n < DSTAR_FRAME_BITS) {
			int b;

			if (pull_due(&x->t) && !x->has_next && !x->ending)
				break;
			b = dstar_tx_bit(&x->t);
			if (b < 0)
				break;
			air_sym_put(x->syms, x->n++, b ? 1u : 3u);
		}
	}
	*first = x->sent;
	return (uint16_t)(x->n - x->sent);
}

static const uint8_t *t_syms(void *tx) { return ((dstar_engine_tx_t *)tx)->syms; }
static void t_sent(void *tx, uint16_t n) { ((dstar_engine_tx_t *)tx)->sent = (uint8_t)(((dstar_engine_tx_t *)tx)->sent + n); }

static bool t_done(void *tx)
{
	const dstar_engine_tx_t *x = tx;

	return x->t.state == DSTAR_TX_DONE && x->sent == x->n;
}

static bool t_voice(void *tx, const uint8_t *v)
{
	dstar_engine_tx_t *x = tx;

	if (x->has_next || x->ending)
		return false;
	memcpy(x->next, v, DSTAR_VOICE_BYTES);
	x->has_next = true;
	return true;
}

// The frame held, if any, is the last: the end pattern takes its data place (dstar_frame.c)
static void t_end(void *tx, const uint8_t *silence)
{
	(void)silence;
	((dstar_engine_tx_t *)tx)->ending = true;
}

static int8_t t_next(void *eng, uint8_t v[AIR_VOICE_FRAME_MAX])
{
	dstar_engine_t *e = eng;

	if (!e->hooks.tx_voice)
		return -1;
	return e->hooks.tx_voice(v, e->ctx) ? 1 : 0;
}

static const uint8_t *t_silence(void *eng)
{
	(void)eng;
	return dstar_voice_silence;
}

_Static_assert(offsetof(dstar_engine_t, av) == 0, "air_voice_t first: tx_fill reaches the engine from it");
static const air_voice_tx_ops_t tx_ops = {
	offsetof(dstar_engine_t, tx), t_ready, t_syms, t_sent, t_done, t_voice, t_end, t_next, t_silence,
};

bool dstar_engine_begin(dstar_engine_t *e, const hal_air_t *air, const dstar_engine_cfg_t *cfg,
			const dstar_engine_hooks_t *hooks, void *ctx)
{
	dstar_rx_cb_t cb = rx_cb;

	memset(e, 0, sizeof *e);
	e->cfg = *cfg;
	e->hooks = *hooks;
	e->ctx = ctx;
	cb.ctx = e;
	dstar_rx_init(&e->rx, &cb);
	e->tx.t.state = DSTAR_TX_DONE;
	// (the frame buffer is the framer's for modes whose frames it cuts: none here)
	return air_voice_open(&e->av, air, &dstar_air_mode, e, NULL, NULL, 0, &tx_ops);
}

void dstar_engine_end(dstar_engine_t *e)
{
	air_voice_close(&e->av);
}

void dstar_engine_retuned(dstar_engine_t *e)
{
	air_voice_retuned(&e->av);
	dstar_rx_lost(&e->rx);
}

void dstar_engine_set(dstar_engine_t *e, const dstar_engine_cfg_t *cfg)
{
	e->cfg = *cfg;
	air_voice_recheck(&e->av);
}

bool dstar_engine_tx_prepare(dstar_engine_t *e)
{
	if (e->cfg.tx_inhibit || !air_voice_tx_can(&e->av, true))
		return false;
	if (air_voice_tx_begin(&e->av)) {
		memset(&e->tx, 0, sizeof e->tx);
		dstar_tx_init(&e->tx.t, &e->cfg.tx, e->cfg.has_msg ? e->cfg.msg : NULL, DSTAR_TX_PREAMBLE, tx_pull, &e->tx);
	}
	return air_voice_tx_prime(&e->av);
}

bool dstar_engine_tx_go(dstar_engine_t *e)
{
	return air_voice_tx_go(&e->av);
}

void dstar_engine_tx_stop(dstar_engine_t *e)
{
	air_voice_tx_stop(&e->av);
}

void dstar_engine_tx_abort(dstar_engine_t *e)
{
	air_voice_tx_abort(&e->av);
	own_ended(e);
}

air_tx_state_t dstar_engine_tx_state(const dstar_engine_t *e)
{
	return air_voice_tx_state(&e->av);
}

bool dstar_engine_tx_failed(const dstar_engine_t *e)
{
	return air_voice_tx_failed(&e->av);
}

void dstar_engine_tx_clear(dstar_engine_t *e)
{
	air_voice_tx_clear(&e->av);
	own_ended(e);
}

void dstar_engine_view(const dstar_engine_t *e, dstar_engine_view_t *out)
{
	air_voice_view_t v;

	air_voice_view(&e->av, &v, &e->heard, &out->rx, sizeof out->rx);
	out->rx_active = v.rx_active;
	out->rx_played = v.rx_played;
	out->tx = v.tx;
	out->rx_calls = v.rx_calls;
	out->tx_calls = v.tx_calls;
	out->tx_filler = v.tx_filler;
}
