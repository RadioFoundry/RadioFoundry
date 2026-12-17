// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// P25 Phase 2 receive engine (p25p2_rx.h, docs/spec/p25-phase2.md 7): the framer's table for the outbound channel,
// the burst's place in the superframe from the ISCH, and the bursts of one logical channel decoded into a call.
#include "../config.h"
#if CONFIG_P25_PHASE2	// the whole file
#include "p25p2_rx.h"

#include <string.h>

#include "../../hal/hal_radio.h"
#include "../dmr/ambe/ambeFec.h"
#include "p25.h"
#include "p25_tsbk.h"

bool p25p2_call_encrypted(const p25p2_call_t *c)
{
	return (c->have_alg && c->algid != P25_ALGID_CLEAR) || (c->have_svc && (c->svc & P25_SVC_PROTECTED));
}

static void set_why(p25p2_rx_t *rx, p25p2_why_t why)
{
	if (rx->why == why)
		return;
	rx->why = why;
	rx->stats.why[why]++;
	if (rx->sink->why)
		rx->sink->why(why, rx->ctx);
}

static void call_end(p25p2_rx_t *rx, p25p2_why_t why)
{
	if (rx->active) {
		rx->active = false;
		if (rx->sink->end)
			rx->sink->end(why, rx->ctx);
	}
	memset(&rx->call, 0, sizeof rx->call);
	rx->ess_n = 0;
	set_why(rx, why);
}

static void call_start(p25p2_rx_t *rx)
{
	if (rx->active)
		return;
	rx->active = true;
	rx->stats.calls++;
	if (rx->sink->start)
		rx->sink->start(&rx->call, rx->ctx);
}

// What a PDU or the encryption sync says about the call: merged into rx->call, the sink told of a change
static void call_merge(p25p2_rx_t *rx, const p25p2_pdu_info_t *in)
{
	p25p2_call_t c = rx->call;

	if (in->have_src) {
		c.have_src = true;
		c.src = in->src;
	}
	if (in->have_dst) {
		c.have_dst = true;
		c.dst = in->dst;
		c.group = in->group;
	}
	if (in->have_svc) {
		c.have_svc = true;
		c.svc = in->svc;
	}
	if (in->have_alg) {
		c.have_alg = true;
		c.algid = in->algid;
		c.kid = in->kid;
	}
	if (!memcmp(&c, &rx->call, sizeof c))
		return;
	rx->call = c;
	if (rx->active && rx->sink->update)
		rx->sink->update(&rx->call, rx->ctx);
}

// The quality window: a burst of the slot came, readable or not
static void judge(p25p2_rx_t *rx, bool bad)
{
	rx->win_bad = (uint8_t)(rx->win_bad + bad);
	if (++rx->win_n < P25P2_WINDOW)
		return;
	if (rx->win_bad >= P25P2_WINDOW_BAD)
		set_why(rx, P25P2_WHY_WEAK);
	rx->win_n = rx->win_bad = 0;
}

static void each_msg(const uint8_t *m, uint8_t len, void *ctx)
{
	p25p2_rx_t *rx = ctx;

	rx->sink->msg(m, len, rx->ctx);
}

static void signaling(p25p2_rx_t *rx, uint8_t *b, uint8_t pos, int duid)
{
	bool facch = duid == P25P2_DUID_FACCH || duid == P25P2_DUID_FACCH_S;
	bool scrambled = duid == P25P2_DUID_FACCH_S || duid == P25P2_DUID_SACCH_S;
	uint8_t pdu[P25P2_PDU_BYTES];
	p25p2_pdu_info_t in;

	if (scrambled) {
		if (!rx->have_seed) {
			set_why(rx, P25P2_WHY_NO_SEED);
			return;
		}
		p25p2_scramble(b, rx->seed, pos, facch);
	}
	if (p25p2_oemi_decode(b, facch, pdu) < 0) {
		rx->stats.rs_fail++;
		judge(rx, true);
		return;
	}
	if (!p25p2_pdu_crc_ok(pdu, facch)) {
		rx->stats.crc_fail++;
		judge(rx, true);
		return;
	}
	rx->stats.pdus++;
	judge(rx, false);
	p25p2_pdu_parse(pdu, facch, &in, rx->sink->msg ? each_msg : NULL, rx);
	if (in.have_sys) {
		// The channel's own word on the system: it scrambles with this, whatever the grant said
		rx->stats.seeds++;
		rx->seed = p25p2_seed(in.wacn, in.sysid, in.cc);
		rx->have_seed = true;
		if (rx->why == P25P2_WHY_NO_SEED)
			set_why(rx, rx->active ? P25P2_WHY_NONE : P25P2_WHY_IDLE);
	}
	switch (P25P2_OPCODE(pdu)) {
	case P25P2_MAC_PTT:
		if (rx->active && rx->call.have_src && in.src != rx->call.src)
			call_end(rx, P25P2_WHY_NONE);	// another talker without an end between: a new call, the channel kept
		call_merge(rx, &in);
		call_start(rx);
		set_why(rx, p25p2_call_encrypted(&rx->call) ? P25P2_WHY_ENCRYPTED : P25P2_WHY_NONE);
		break;
	case P25P2_MAC_ACTIVE:
		call_merge(rx, &in);
		if (rx->active && p25p2_call_encrypted(&rx->call))
			set_why(rx, P25P2_WHY_ENCRYPTED);
		break;
	case P25P2_MAC_END_PTT:
		call_end(rx, P25P2_WHY_END_PTT);
		break;
	case P25P2_MAC_IDLE:
		call_end(rx, P25P2_WHY_IDLE);
		break;
	case P25P2_MAC_HANGTIME:
		call_end(rx, P25P2_WHY_HANGTIME);
		call_merge(rx, &in);	// the call's identity, for the reply
		break;
	default:
		break;
	}
}

// The encryption sync, read once the 2V burst brings its parity behind four 4V bursts
static void ess_done(p25p2_rx_t *rx)
{
	uint8_t cw[P25P2_ESS_HEX + P25P2_ESS_PAR];
	p25p2_pdu_info_t in;

	memcpy(cw, rx->ess, sizeof cw);
	if (p25p2_ess_decode(cw) < 0) {
		rx->stats.ess_fail++;
		return;
	}
	rx->stats.ess++;
	memset(&in, 0, sizeof in);
	in.have_alg = true;
	in.algid = (uint8_t)(cw[0] << 2 | cw[1] >> 4);	// ALGID 8, KID 16 bits, then the MI
	in.kid = (uint16_t)((cw[1] & 15) << 12 | cw[2] << 6 | cw[3]);
	call_merge(rx, &in);
}

static void voice(p25p2_rx_t *rx, uint8_t *b, uint8_t pos, int duid)
{
	bool four = duid == P25P2_DUID_4V;
	uint8_t nbad = 0;

	if (!rx->have_seed) {
		set_why(rx, P25P2_WHY_NO_SEED);
		return;
	}
	p25p2_scramble(b, rx->seed, pos, false);
	if (four) {
		if (rx->ess_n < 4)
			p25p2_ess_b_get(b, rx->ess + P25P2_ESS_B_HEX * rx->ess_n);
		rx->ess_n++;
	} else {
		if (rx->ess_n == 4) {
			p25p2_ess_a_get(b, rx->ess + P25P2_ESS_HEX);
			ess_done(rx);
		}
		rx->ess_n = 0;
	}
	call_start(rx);
	for (uint8_t n = 0; n < (four ? 4 : 2); n++) {
		uint8_t frame[P25P2_VOICE_BYTES], bits[AMBE_PARAM_BITS];
		ambe_fec_result_t res;

		p25p2_voice_get(b, n, frame);
		ambeFecDecode(frame, bits, &res);
		rx->stats.voice++;
		rx->stats.voice_bits = (uint16_t)(rx->stats.voice_bits + (res.c0_failed ? 0 : res.errors));
		if (res.c0_failed) {
			rx->stats.voice_bad++;
			nbad++;
		}
		if (!p25p2_call_encrypted(&rx->call) && rx->sink->voice)
			rx->sink->voice(frame, res.errors, rx->ctx);
	}
	judge(rx, 2 * nbad >= (four ? 4 : 2));
	if (p25p2_call_encrypted(&rx->call))
		set_why(rx, P25P2_WHY_ENCRYPTED);
	else if (2 * nbad < (four ? 4 : 2))
		set_why(rx, P25P2_WHY_NONE);
}

// A burst at its place in the superframe
static void burst(p25p2_rx_t *rx, const uint8_t *air, uint8_t pos)
{
	uint8_t b[P25P2_BURST_BYTES];
	int duid;

	if (p25p2_lch_of(pos) != rx->slot)
		return;
	rx->stats.bursts++;
	memcpy(b, air, sizeof b);
	duid = p25p2_duid_get(b);
	switch (duid) {
	case P25P2_DUID_4V:
	case P25P2_DUID_2V:
		voice(rx, b, pos, duid);
		break;
	case P25P2_DUID_FACCH:
	case P25P2_DUID_FACCH_S:
	case P25P2_DUID_SACCH:
	case P25P2_DUID_SACCH_S:
		signaling(rx, b, pos, duid);
		break;
	default:
		rx->stats.duid_bad++;
		judge(rx, true);
		break;
	}
}

static void rx_frame(const air_frame_t *f, void *ctx)
{
	p25p2_rx_t *rx = ctx;

	if (!rx->open || f->nsyms != P25P2_BURST_SYMS)
		return;
	// The ISCH across the last burst and this one: an I-ISCH places this burst in the superframe
	if (rx->have_prev) {
		uint16_t info;
		uint8_t errs;
		int k = p25p2_isch_decode(p25p2_isch_get(rx->prev, f->hard), &info, &errs);
		int at = k == P25P2_ISCH_INFO ? p25p2_isch_pos(info) : -1;

		if (k == P25P2_ISCH_INFO)
			rx->stats.isch++;
		else if (k == P25P2_ISCH_NONE)
			rx->stats.isch_bad++;
		if (at >= 0) {
			if (rx->prev_pending)
				burst(rx, rx->prev, (uint8_t)((at + P25P2_SF_BURSTS - 1) % P25P2_SF_BURSTS));
			else if (rx->pos >= 0 && rx->pos != at)
				rx->stats.slips++;
			rx->pos = (int8_t)at;
		}
	}
	rx->prev_pending = rx->pos < 0;
	if (rx->pos >= 0) {
		burst(rx, f->hard, (uint8_t)rx->pos);
		rx->pos = (int8_t)((rx->pos + 1) % P25P2_SF_BURSTS);
	}
	memcpy(rx->prev, f->hard, P25P2_BURST_BYTES);
	rx->have_prev = true;
}

static void rx_lost(void *ctx)
{
	p25p2_rx_t *rx = ctx;

	rx->pos = -1;
	rx->have_prev = rx->prev_pending = false;
	if (!rx->open)
		return;
	rx->stats.lost++;
	rx->win_n = rx->win_bad = 0;
	call_end(rx, P25P2_WHY_NO_SIGNAL);
}

const air_mode_t p25p2_air_mode = {
	.name = "P25 Phase 2",
	.profile = {
		.id = AIR_PROFILE_P25P2,
		.sym_rate = P25P2_SYM_RATE,
		.levels = 4,
		.shape = AIR_SHAPE_HDQPSK,	// BBAB 4.2: pi/4 steps, raised cosine IQ filter, roll-off 1
		.shape_param = 100,
		.dev_outer_hz = 2250,		// a 3 pi/4 step in a 1/6000 s symbol
		// The outbound channel never stops, whatever its slots carry: received as a continuous stream
		.timing = AIR_TIMING_CONTINUOUS,
		.bw = RADIO_BW_12K5,
		.sync_any_syms = 3 * P25P2_BURST_SYMS,	// S-ISCHs are at most three bursts apart
		.nsyncs = 2,
		.sync = {
			{
				.id = 0,
				.nsyms = 20,
				.max_errs = 2,
				.frame_at = P25P2_ISCH_SYMS,	// it ends 10 symbols into the burst
				.syms = { 0x57, 0x5D, 0x57, 0xF7, 0xFF },
			},
			{
				.id = 1,
				.nsyms = 20,
				.max_errs = 2,
				.frame_at = P25P2_ISCH_SYMS,
				.syms = { 0xFF, 0xDF, 0xD5, 0x75, 0xD5 },
			},
		},
	},
	.frame_syms = P25P2_BURST_SYMS,
	// Up to two bursts in a row open without an S-ISCH; four more missed is the signal gone (180 ms)
	.lost_frames = 6,
	.rx_frame = rx_frame,
	.rx_lost = rx_lost,
};

void p25p2_rx_init(p25p2_rx_t *rx, const p25p2_sink_t *sink, void *ctx)
{
	memset(rx, 0, sizeof *rx);
	rx->sink = sink;
	rx->ctx = ctx;
	rx->pos = -1;
}

void p25p2_rx_open(p25p2_rx_t *rx, uint8_t slot, const p25p2_sys_t *sys)
{
	const p25p2_sink_t *sink = rx->sink;
	void *ctx = rx->ctx;
	p25p2_stats_t st = rx->stats;

	p25p2_rx_init(rx, sink, ctx);
	rx->stats = st;
	rx->open = true;
	rx->slot = slot & 1;
	if (sys) {
		rx->seed = p25p2_seed(sys->wacn, sys->sysid, sys->nac);
		rx->have_seed = true;
	}
	rx->why = P25P2_WHY_NO_SIGNAL;
	rx->stats.why[P25P2_WHY_NO_SIGNAL]++;
}

void p25p2_rx_close(p25p2_rx_t *rx)
{
	rx->open = false;
	rx->active = false;
}

#endif
