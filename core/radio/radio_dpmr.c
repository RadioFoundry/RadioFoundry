// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// dPMR peer to peer voice on a channel, the radio core's side (radio_dpmr.h)
#include "config.h"
#if CONFIG_DPMR	// the whole file
#include <stddef.h>
#include <string.h>
#include "board.h"
#include "radio/radio_dpmr.h"
#include "radio/radio_bands.h"
#include "dpmr/dpmr_engine.h"
#include "codeplug/codeplug_modes.h"
#include "dmr/ambe/ambeVoice.h"
#include "dmr/call/dmr_call.h"

// The 72-bit voice frame dPMR carries is taken to be the one the DMR side's voice path takes and gives (dpmr.md 5,
// 9: TS 102 490 names no vocoder)
_Static_assert(DPMR_VOICE_BYTES == DMR_AMBE_FRAME_BYTES, "one voice frame size");

static const radio_dpmr_settings_t defaults = { .csf = false, .cc_set = false, .cc = 0, .open = false, .cid = 1 };
static radio_dpmr_settings_t set;
static dpmr_engine_t *eng;		// while running
static bool eng_cc_auto;		// its channel code follows the frequency
static radio_dpmr_stats_t stats;
static dpmr_call_stats_t call_base;	// the call layer's counters already counted (they restart with the engine)
static radio_air_counts_t air_base;	// the same for the engine's and the session's

void radio_dpmr_init(void)
{
	set = defaults;
	eng = NULL;
}

void radio_dpmr_settings(radio_dpmr_settings_t *out)
{
	*out = set;
}

void radio_dpmr_set_settings(const radio_dpmr_settings_t *s)
{
	set = *s;
	if (set.cc > RADIO_DPMR_CC_MAX)
		set.cc_set = false;
	if (!set.cc_set)
		set.cc = 0;
	if (set.cid == 0)
		set.cid = defaults.cid;
	set.called &= DPMR_CP_ID_MAX;
	set.own &= DPMR_CP_ID_MAX;
}

uint32_t radio_dpmr_fit(void)
{
	return board.air != NULL ? dpmr_engine_fit(board.air) : 0;
}

bool radio_dpmr_fits(void)
{
	return (radio_dpmr_fit() & (AIR_FIT_RX | AIR_FIT_TX)) != 0;
}

bool radio_dpmr_take(channel_t *ch)
{
	if (ch->kind != CODEPLUG_KIND_DPMR || !radio_dpmr_fits() || radio_listen_band(ch->rx_hz))
		return false;
	ch->mode = RADIO_MODE_DPMR;
	ch->bw = RADIO_BW_12K5;
	return true;
}

// The engine's configuration for channel ch at number (0: the VFO): the one place dPMR parameters come from. A live
// stored dPMR channel's tag gives them (docs/spec/dpmr-codeplug.md 2), else the settings
static void params(const channel_t *ch, uint16_t number, dpmr_engine_cfg_t *c, bool *cc_auto)
{
	dpmr_chan_t dc;
	dpmr_chan_air_t a;

	if (number == 0 || !dpmr_chan_load(number, ch, &dc))
		dc = set;
	dpmr_chan_air(&dc, ch->tx_hz, dpmr_own_load(), &a);
	memset(c, 0, sizeof(*c));
	c->silence = dmr_ambe_silence;
	c->cc = a.cc;
	c->csf = dc.csf;
	c->open = dc.open;
	c->own = a.own;
	c->called = a.called;
	*cc_auto = !dc.cc_set;
}

// ── Voice: the DMR side's voice path (radio_air_voice.c: voice_play.h on receive, the MCU's or the modem's encoder on
// transmit). The hooks run in the provider's task, the only one feeding that path while dPMR runs (the DMR stack is
// stopped); the audio stream is started and stopped by the radio task (begin, end) ──
static void v_start(const dpmr_call_t *c, void *ctx)
{
	(void)c;
	(void)ctx;
	if (!radio_air_voice_rx_start())
		stats.modem_refused++;
}

static void v_voice(const uint8_t v[DPMR_VOICE_BYTES], void *ctx)
{
	(void)ctx;
	if (radio_air_voice_rx_frame(v))
		stats.modem_frames++;
}

static void v_end(void *ctx)
{
	(void)ctx;
	radio_air_voice_rx_end();
}

static bool v_tx(uint8_t v[DPMR_VOICE_BYTES], void *ctx)
{
	(void)ctx;
	if (!radio_air_voice_tx_next(v))
		return false;
	if (radio_air_voice_modem())
		stats.modem_tx_frames++;
	return true;
}

static const dpmr_engine_hooks_t voice_hooks = { v_start, NULL, v_voice, v_end, v_tx };

bool radio_dpmr_begin(const channel_t *ch, uint16_t number)
{
	dpmr_engine_cfg_t cfg;
	bool cc_auto;

	radio_dpmr_end();
	stats.begins++;
	params(ch, number, &cfg, &cc_auto);
	eng = board.air != NULL && dpmr_engine_fit(board.air) != 0 ? radio_air_engine_get(sizeof(dpmr_engine_t)) : NULL;
	if (eng != NULL) {
		radio_air_voice_open();	// before the engine: its first call may come at once
		if (!dpmr_engine_begin(eng, board.air, &cfg, &voice_hooks, NULL)) {
			radio_air_voice_close();
			eng = NULL;
		}
	}
	if (eng == NULL) {
		stats.begin_fails++;
		return false;
	}
	eng_cc_auto = cc_auto;
	memset(&call_base, 0, sizeof(call_base));
	memset(&air_base, 0, sizeof(air_base));
	return true;
}

void radio_dpmr_end(void)
{
	if (eng == NULL)
		return;
	dpmr_engine_end(eng);	// the provider closed: no hook runs after this
	radio_air_voice_close();
	eng = NULL;
}

bool radio_dpmr_running(void)
{
	return eng != NULL;
}

void radio_dpmr_retuned(void)
{
	if (eng != NULL)
		dpmr_engine_retuned(eng);
}

void radio_dpmr_apply(const channel_t *ch, uint16_t number)
{
	dpmr_engine_cfg_t cfg;
	bool cc_auto;

	if (eng == NULL || dpmr_engine_tx_state(eng) != AIR_TX_IDLE)
		return;
	params(ch, number, &cfg, &cc_auto);
	dpmr_engine_set(eng, &cfg);
	eng_cc_auto = cc_auto;
}

// The engine's counters into ours; they restart with each engine, so ours add what moved since the last look
static void count(const dpmr_engine_view_t *ev)
{
	const dpmr_call_stats_t *c = &eng->rx.stats;

	radio_air_count(&stats.air, &air_base, ev->rx_calls, ev->tx_calls, ev->tx_filler, &eng->av.session.stats);
	stats.calls += c->calls - call_base.calls;
	stats.frames += c->frames - call_base.frames;
	stats.hi_fail += c->hi_fail - call_base.hi_fail;
	stats.cch_fail += c->cch_fail - call_base.cch_fail;
	stats.cc_rejects += c->cc_rejects - call_base.cc_rejects;
	stats.voice += c->voice - call_base.voice;
	stats.voice_held += c->voice_held - call_base.voice_held;
	stats.fec_bits += c->fec_bits - call_base.fec_bits;
	stats.ends += c->ends - call_base.ends;
	call_base = *c;
}

// The engine's configuration as settings, nothing left to a default
static void cfg_settings(const dpmr_engine_cfg_t *c, radio_dpmr_settings_t *out)
{
	out->csf = c->csf;
	out->cc_set = !eng_cc_auto;
	out->cc = c->cc;
	out->open = c->open;
	out->cid = c->csf ? 1u : DPMR_ISF_CID(c->called);
	out->called = c->called;
	out->own = c->own;
}

bool radio_dpmr_in_force(radio_dpmr_settings_t *out)
{
	dpmr_engine_t *e = eng;

	if (e == NULL)
		return false;
	cfg_settings(&e->cfg, out);
	return true;
}

bool radio_dpmr_poll(radio_dpmr_view_t *v)
{
	dpmr_engine_view_t ev;
	radio_dpmr_view_t n;

	if (eng == NULL) {
		n = *v;		// the last call heard stays
		n.flags = 0;
		n.tx = AIR_TX_IDLE;
	} else {
		dpmr_engine_view(eng, &ev);
		count(&ev);
		memset(&n, 0, sizeof(n));
		n.flags = RADIO_DPMR_ON;
		if (ev.rx_active) {
			n.flags |= RADIO_DPMR_RX;
			if (ev.rx_played)
				n.flags |= RADIO_DPMR_PLAYED;
		}
		if (ev.rx.late)
			n.flags |= RADIO_DPMR_LATE;
		if (ev.rx.have_ids)
			n.flags |= RADIO_DPMR_IDS;
		n.tx = ev.tx;
		n.mode = ev.rx.mode;
		n.src = ev.rx.have_ids ? ev.rx.own : 0;
		n.dst = ev.rx.have_ids ? ev.rx.called : 0;
		// What is in force
		n.cc = eng->cfg.cc;
		n.talk = eng->cfg.called;
		n.own = eng->cfg.own;
		if (eng->cfg.csf)
			n.flags |= RADIO_DPMR_CSF;
		if (eng->cfg.open)
			n.flags |= RADIO_DPMR_OPEN;
		if (eng_cc_auto)
			n.flags |= RADIO_DPMR_CC_AUTO;
	}
	n.fit = (uint16_t)radio_dpmr_fit();
	bool changed = memcmp(&n, v, sizeof(n)) != 0;
	*v = n;
	return changed;
}

static bool dpmr_no_tx(void)
{
	return eng != NULL && (eng->av.session.fit & AIR_FIT_TX) == 0;
}

static bool dpmr_tx_prepare(void)
{
	if (eng == NULL || !dpmr_engine_tx_prepare(eng))
		return false;
	if (!radio_air_voice_tx(true))
		stats.modem_refused++;
	return true;
}

static bool dpmr_tx_go(void)
{
	return eng != NULL && dpmr_engine_tx_go(eng);
}

// The engine fills the superframe on air with silence and asks for no more voice. The modem's encoder ends at
// tx_clear, with the transmitter off (radio_air.h)
static void dpmr_tx_stop(void)
{
	if (eng != NULL) {
		if (!radio_air_voice_modem())
			radio_air_voice_tx(false);
		dpmr_engine_tx_stop(eng);
	}
}

static void dpmr_tx_abort(void)
{
	if (eng != NULL) {
		radio_air_voice_tx(false);
		dpmr_engine_tx_abort(eng);
	}
}

static uint8_t dpmr_tx_state(void)
{
	return eng != NULL ? (uint8_t)dpmr_engine_tx_state(eng) : (uint8_t)AIR_TX_IDLE;
}

static void dpmr_tx_clear(void)
{
	if (eng != NULL) {
		radio_air_voice_tx(false);
		dpmr_engine_tx_clear(eng);
	}
}

static bool dpmr_tx_failed(void)
{
	return eng != NULL && dpmr_engine_tx_failed(eng);
}

const radio_air_ops_t radio_dpmr_air = {
	radio_dpmr_running, dpmr_no_tx, dpmr_tx_prepare, dpmr_tx_go, dpmr_tx_stop, dpmr_tx_abort, dpmr_tx_state,
	dpmr_tx_clear, dpmr_tx_failed,
};

void radio_dpmr_stats(radio_dpmr_stats_t *out)
{
	*out = stats;
}

void radio_dpmr_reset_stats(void)
{
	memset(&stats, 0, sizeof(stats));
}

#endif	// CONFIG_DPMR
