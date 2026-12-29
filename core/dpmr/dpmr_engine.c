// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// dPMR peer to peer voice on a channel (dpmr_engine.h), on the shared voice engine (air_voice.h)
#include "dpmr_engine.h"
#include "config.h"

#include <stddef.h>
#include <string.h>

_Static_assert(DPMR_VOICE_BYTES <= AIR_VOICE_FRAME_MAX, "a voice frame fits air_voice's");

uint32_t dpmr_engine_fit(const hal_air_t *air)
{
	return air_session_fit(air, &dpmr_air_mode);
}

// ── Receive (provider's task) ──
bool dpmr_engine_wanted(const dpmr_engine_cfg_t *cfg, uint32_t called)
{
	if (cfg->open || called == cfg->called)
		return true;
	// Initial addressing (8.1.1.1): all call besides our Common ID. Configured: us, and every station
	if (!cfg->csf)
		return called == DPMR_ISF_ID(DPMR_CID_ALL);
	return called == cfg->own || (called >= DPMR_ID_ALL_FIRST && called <= DPMR_ID_ALL);
}

static void notify(dpmr_engine_t *e, const dpmr_call_t *c, air_voice_event_t ev)
{
	if (ev == AIR_VOICE_START && e->hooks.rx_start)
		e->hooks.rx_start(c, e->ctx);
	else if (ev == AIR_VOICE_UPDATE && e->hooks.rx_update)
		e->hooks.rx_update(c, e->ctx);
	else if (ev == AIR_VOICE_END && e->hooks.rx_end)
		e->hooks.rx_end(e->ctx);
}

// Nothing is played before the addresses are in (the call layer holds the voice too); an address that came late may
// say the call is not for us after all
static void rx_fields(dpmr_engine_t *e, const dpmr_call_t *c, bool start)
{
	bool play = c->have_ids && dpmr_engine_wanted(&e->cfg, c->called);

	notify(e, c, air_voice_rx_fields(&e->av, c, start, play, &e->heard, sizeof e->heard));
}

static void on_start(const dpmr_call_t *c, void *ctx)
{
	rx_fields(ctx, c, true);
}

static void on_update(const dpmr_call_t *c, void *ctx)
{
	rx_fields(ctx, c, false);
}

static void on_voice(const uint8_t v[DPMR_VOICE_BYTES], void *ctx)
{
	dpmr_engine_t *e = ctx;

	// The squelch settings changed inside this call: it is judged again with the fields it has
	if (air_voice_recheck_due(&e->av))
		rx_fields(e, &e->rx.call, false);
	if (air_voice_rx_voice(&e->av) && e->hooks.rx_voice)
		e->hooks.rx_voice(v, e->ctx);
}

static void on_end(void *ctx)
{
	dpmr_engine_t *e = ctx;

	notify(e, NULL, air_voice_rx_end(&e->av));
}

static const dpmr_call_sink_t sink = { on_start, on_update, on_voice, on_end };

// ── Transmit: the call layer behind air_voice's tx_fill ──
static uint16_t t_ready(void *t, uint16_t *first) { return dpmr_call_tx_ready(t, first); }
static const uint8_t *t_syms(void *t) { return dpmr_call_tx_syms(t); }
static void t_sent(void *t, uint16_t n) { dpmr_call_tx_sent(t, n); }
static bool t_done(void *t) { return dpmr_call_tx_done(t); }
static bool t_voice(void *t, const uint8_t *v) { return dpmr_call_tx_voice(t, v); }
static void t_end(void *t, const uint8_t *silence) { dpmr_call_tx_end(t, silence); }

// The encoder's next frame through the hook, and the silence frame from the configuration
static int8_t t_next(void *eng, uint8_t v[AIR_VOICE_FRAME_MAX])
{
	dpmr_engine_t *e = eng;

	if (!e->hooks.tx_voice)
		return -1;
	return e->hooks.tx_voice(v, e->ctx) ? 1 : 0;
}
static const uint8_t *t_silence(void *eng) { return ((dpmr_engine_t *)eng)->cfg.silence; }

_Static_assert(offsetof(dpmr_engine_t, av) == 0, "air_voice_t first: tx_fill reaches the engine from it");
static const air_voice_tx_ops_t tx_ops = {
	offsetof(dpmr_engine_t, tx), t_ready, t_syms, t_sent, t_done, t_voice, t_end, t_next, t_silence,
};

bool dpmr_engine_begin(dpmr_engine_t *e, const hal_air_t *air, const dpmr_engine_cfg_t *cfg,
		       const dpmr_engine_hooks_t *hooks, void *ctx)
{
	memset(e, 0, sizeof *e);
	e->cfg = *cfg;
	e->hooks = *hooks;
	e->ctx = ctx;
	dpmr_call_rx_init(&e->rx, cfg->cc, &sink, e);
	// No soft values: the fields' Hamming code is decoded from hard bits
	return air_voice_open(&e->av, air, &dpmr_air_mode, &e->rx.rx, e->frame, NULL, DPMR_FRAME_SYMS, &tx_ops);
}

void dpmr_engine_end(dpmr_engine_t *e)
{
	air_voice_close(&e->av);
}

void dpmr_engine_retuned(dpmr_engine_t *e)
{
	air_voice_retuned(&e->av);
}

void dpmr_engine_set(dpmr_engine_t *e, const dpmr_engine_cfg_t *cfg)
{
	e->cfg = *cfg;
	e->rx.cc = (uint8_t)(cfg->cc % DPMR_CC_COUNT);
	air_voice_recheck(&e->av);
}

bool dpmr_engine_tx_prepare(dpmr_engine_t *e)
{
	const dpmr_engine_cfg_t *cfg = &e->cfg;

	if (cfg->tx_inhibit || !air_voice_tx_can(&e->av, true))
		return false;
	// "Generally" peer to peer (9.1): the broadcast format is not sent
	if (air_voice_tx_begin(&e->av))
		dpmr_call_tx_begin(&e->tx, cfg->cc, cfg->called, cfg->own, DPMR_FMT_P2P);
	return air_voice_tx_prime(&e->av);
}

bool dpmr_engine_tx_go(dpmr_engine_t *e)
{
	return air_voice_tx_go(&e->av);
}

void dpmr_engine_tx_stop(dpmr_engine_t *e)
{
	air_voice_tx_stop(&e->av);
}

void dpmr_engine_tx_abort(dpmr_engine_t *e)
{
	air_voice_tx_abort(&e->av);
}

air_tx_state_t dpmr_engine_tx_state(const dpmr_engine_t *e)
{
	return air_voice_tx_state(&e->av);
}

bool dpmr_engine_tx_failed(const dpmr_engine_t *e)
{
	return air_voice_tx_failed(&e->av);
}

void dpmr_engine_tx_clear(dpmr_engine_t *e)
{
	air_voice_tx_clear(&e->av);
}

void dpmr_engine_view(const dpmr_engine_t *e, dpmr_engine_view_t *out)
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
