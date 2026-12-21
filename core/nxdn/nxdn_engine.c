// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// NXDN conventional voice on a channel (nxdn_engine.h), on the shared voice engine (air_voice.h)
#include "nxdn_engine.h"
#include "config.h"

#include <stddef.h>
#include <string.h>

_Static_assert(NXDN_EHR_BYTES <= AIR_VOICE_FRAME_MAX, "a voice frame fits air_voice's");

const air_mode_t *nxdn_engine_mode(bool rate9600)
{
	return rate9600 ? &nxdn_air_mode_9600 : &nxdn_air_mode;
}

uint32_t nxdn_engine_fit(const hal_air_t *air, bool rate9600)
{
	return air_session_fit(air, nxdn_engine_mode(rate9600));
}

// ── Receive (provider's task) ──
// The squelch on top of the RAN (TS 1-B 4.1.7): every call, or only the ones to our group, to all or to us. Nothing
// is played before the VCALL is in (the call layer holds the voice too)
static bool wanted(const nxdn_engine_t *e, const nxdn_call_t *c)
{
	if (!c->have_vcall)
		return false;
	if (!e->cfg.rx_gid)
		return true;
	if (c->vcall.call_type == NXDN_CALL_INDIVIDUAL)
		return c->vcall.dst == e->cfg.unit_id;
	return c->vcall.dst == e->cfg.rx_gid || c->vcall.dst == NXDN_ID_ALL;
}

static uint16_t key_for(const nxdn_engine_t *e, uint8_t cipher, uint8_t id)
{
#if CONFIG_NXDN_SCRAMBLER
	if (cipher == NXDN_CIPHER_SCRAMBLE && id < NXDN_KEY_IDS && e->hooks.traffic_key) {
		uint16_t key = e->hooks.traffic_key(e->cfg.system, cipher, id, e->ctx);
		if (key <= NXDN_SCRAMBLE_KEY_MAX)
			return key;
	}
#else
	(void)e;
	(void)cipher;
	(void)id;
#endif
	return 0;
}

#if CONFIG_NXDN_AES
static bool aes_load(const nxdn_engine_t *e, uint8_t id, uint8_t key[AES256_KEY_BYTES])
{
	return id < NXDN_KEY_IDS && e->hooks.aes_key && e->hooks.aes_key(e->cfg.system, id, key, e->ctx);
}

static bool aes_expand(const nxdn_engine_t *e, uint8_t id, aes256_ctx_t *schedule)
{
	uint8_t key[AES256_KEY_BYTES];
	bool loaded = aes_load(e, id, key);

	if (loaded)
		aes256Init(schedule, key);
	else
		aes256Wipe(schedule, sizeof *schedule);
	aes256Wipe(key, sizeof key);
	return loaded;
}

static uint64_t aes_tx_prepare(nxdn_engine_t *e, uint8_t id)
{
	if (!e->hooks.aes_tx_seed || !aes_expand(e, id, &e->tx_aes_key))
		return 0;
	uint64_t seed = e->hooks.aes_tx_seed(e->ctx);

	if (!seed)
		aes256Wipe(&e->tx_aes_key, sizeof e->tx_aes_key);
	return seed;
}
#endif

static void notify(nxdn_engine_t *e, const nxdn_call_t *c, air_voice_event_t ev)
{
	if (ev == AIR_VOICE_START && e->hooks.rx_start)
		e->hooks.rx_start(c, e->ctx);
	else if (ev == AIR_VOICE_UPDATE && e->hooks.rx_update)
		e->hooks.rx_update(c, e->ctx);
	else if (ev == AIR_VOICE_END && e->hooks.rx_end)
		e->hooks.rx_end(e->ctx);
}

static void rx_fields(nxdn_engine_t *e, const nxdn_call_t *c, bool start)
{
	if (start || c->vcall.cipher != e->heard.vcall.cipher || c->vcall.key_id != e->heard.vcall.key_id) {
		e->rx.scramble_key = key_for(e, c->vcall.cipher, c->vcall.key_id);
#if CONFIG_NXDN_AES
		if (c->vcall.cipher == NXDN_CIPHER_AES)
			e->rx.aes_have_key = aes_expand(e, c->vcall.key_id, &e->rx.aes_key);
#endif
	}
	// A field that came in late may say the call is not for us after all, or that it turned encrypted. A modem plays
	// what it receives as it is: a scrambled call is never played there
	bool play = wanted(e, c) && !c->iv &&
		    (c->vcall.cipher == NXDN_CIPHER_NONE || (e->modem == NULL && e->rx.scramble_key));
#if CONFIG_NXDN_AES
	if (c->vcall.cipher == NXDN_CIPHER_AES)
		play = e->modem == NULL && wanted(e, c) && c->aes_ready && e->rx.aes_have_key;
#endif
	air_voice_event_t ev = air_voice_rx_fields(&e->av, c, start, play, &e->heard, sizeof e->heard);

	if (e->modem != NULL && e->modem->play != NULL && (ev == AIR_VOICE_START || ev == AIR_VOICE_END))
		e->modem->play(ev == AIR_VOICE_START);
	notify(e, c, ev);
}

static void on_start(const nxdn_call_t *c, void *ctx)
{
	rx_fields(ctx, c, true);
}

static void on_update(const nxdn_call_t *c, void *ctx)
{
	rx_fields(ctx, c, false);
}

static void on_voice(const uint8_t ehr[NXDN_EHR_BYTES], void *ctx)
{
	nxdn_engine_t *e = ctx;

	// The squelch settings changed inside this call: it is judged again with the fields it has
	if (air_voice_recheck_due(&e->av))
		rx_fields(e, &e->rx.call, false);
	if (air_voice_rx_voice(&e->av) && e->hooks.rx_voice)
		e->hooks.rx_voice(ehr, e->ctx);
}

static void on_end(void *ctx)
{
	nxdn_engine_t *e = ctx;

	air_voice_event_t ev = air_voice_rx_end(&e->av);

	if (ev == AIR_VOICE_END && e->modem != NULL && e->modem->play != NULL)
		e->modem->play(false);
	notify(e, NULL, ev);
}

static const nxdn_call_sink_t sink = { on_start, on_update, on_voice, on_end };

// ── Transmit: the call layer behind air_voice's tx_fill ──
static uint16_t t_ready(void *t, uint16_t *first) { return nxdn_call_tx_ready(t, first); }
static const uint8_t *t_syms(void *t) { return nxdn_call_tx_syms(t); }
static void t_sent(void *t, uint16_t n) { nxdn_call_tx_sent(t, n); }
static bool t_done(void *t) { return nxdn_call_tx_done(t); }
static bool t_voice(void *t, const uint8_t *v) { return nxdn_call_tx_voice(t, v); }
static void t_end(void *t, const uint8_t *silence) { nxdn_call_tx_end(t, silence); }

// The encoder's next frame through the hook, and the silence frame from the configuration
static int8_t t_next(void *eng, uint8_t v[AIR_VOICE_FRAME_MAX])
{
	nxdn_engine_t *e = eng;

	if (!e->hooks.tx_voice)
		return -1;
	return e->hooks.tx_voice(v, e->ctx) ? 1 : 0;
}
static const uint8_t *t_silence(void *eng) { return ((nxdn_engine_t *)eng)->cfg.silence; }

_Static_assert(offsetof(nxdn_engine_t, av) == 0, "air_voice_t first: tx_fill reaches the engine from it");
static const air_voice_tx_ops_t tx_ops = {
	offsetof(nxdn_engine_t, tx), t_ready, t_syms, t_sent, t_done, t_voice, t_end, t_next, t_silence,
};

bool nxdn_engine_begin(nxdn_engine_t *e, const hal_air_t *air, const nxdn_engine_cfg_t *cfg,
		       const nxdn_engine_hooks_t *hooks, void *ctx)
{
	memset(e, 0, sizeof *e);
	e->cfg = *cfg;
	e->hooks = *hooks;
	e->ctx = ctx;
	nxdn_call_rx_init(&e->rx, cfg->rx_ran, &sink, e);
	if (!air_voice_open(&e->av, air, nxdn_engine_mode(cfg->rate9600), &e->rx.rx, e->frame, e->soft,
			    NXDN_FRAME_SYMS, &tx_ops))
		return false;
	air_framer_prior(&e->av.session.fr, e->prior);
	return true;
}

// ── On a modem (the driver's task) ──
_Static_assert(NXDN_MODEM_MSG_BYTES == NXDN_FACCH1_BYTES, "a modem's message is a FACCH1's");

static void m_frame(const nxdn_modem_frame_t *f, void *ctx)
{
	nxdn_engine_t *e = ctx;

	// The squelch settings changed: the call in hand is judged again with the fields it has
	if (air_voice_recheck_due(&e->av) && e->rx.active)
		rx_fields(e, &e->rx.call, false);
	nxdn_call_rx_decoded(&e->rx, f->lich, f->ran, f->rssi_dbm, (const uint8_t (*)[NXDN_FACCH1_BYTES])f->msg, f->sacch,
			     f->nmsg > NXDN_MODEM_MSGS ? NXDN_MODEM_MSGS : f->nmsg, f->fails);
}

static void m_lost(void *ctx)
{
	nxdn_call_rx_lost(&((nxdn_engine_t *)ctx)->rx);
}

static const nxdn_modem_events_t modem_events = { m_frame, m_lost };

bool nxdn_engine_begin_modem(nxdn_engine_t *e, const hal_nxdn_modem_t *modem, const nxdn_engine_cfg_t *cfg,
			     const nxdn_engine_hooks_t *hooks, void *ctx)
{
	memset(e, 0, sizeof *e);
	e->modem = modem;
	e->cfg = *cfg;
	e->hooks = *hooks;
	e->ctx = ctx;
	nxdn_call_rx_init(&e->rx, cfg->rx_ran, &sink, e);
	if (!modem->begin(cfg->rate9600, &modem_events, e)) {
		e->modem = NULL;
		return false;
	}
	return true;
}

void nxdn_engine_end(nxdn_engine_t *e)
{
	if (e->modem != NULL) {
		e->modem->end();
		return;
	}
	air_voice_close(&e->av);
#if CONFIG_NXDN_AES
	nxdn_call_rx_clear_aes(&e->rx);
	aes256Wipe(&e->tx, sizeof e->tx);
	aes256Wipe(&e->tx_aes_key, sizeof e->tx_aes_key);
#endif
}

void nxdn_engine_retuned(nxdn_engine_t *e)
{
	if (e->modem != NULL) {
		nxdn_call_rx_lost(&e->rx);	// (the modem's receiver follows the tuning itself)
		return;
	}
	air_voice_retuned(&e->av);
#if CONFIG_NXDN_AES
	e->rx.rx.lost(e->rx.rx.ctx);
#endif
}

void nxdn_engine_set(nxdn_engine_t *e, const nxdn_engine_cfg_t *cfg)
{
	bool rate = e->cfg.rate9600;

	e->cfg = *cfg;
	e->cfg.rate9600 = rate;		// the mode is the session's: a new rate is a new session
	e->rx.rx.ran = cfg->rx_ran;
	e->rx.scramble_key = key_for(e, e->rx.call.vcall.cipher, e->rx.call.vcall.key_id);
	air_voice_recheck(&e->av);
}

bool nxdn_engine_tx_prepare(nxdn_engine_t *e)
{
	const nxdn_engine_cfg_t *cfg = &e->cfg;
	uint8_t cipher = cfg->tx_cipher;
	uint8_t id = cfg->tx_key_id;

	if (cfg->tx_inhibit)
		return false;
	if (e->modem != NULL) {
		// The modem's voice is its own: no cipher
		if (cipher != NXDN_CIPHER_NONE)
			return false;
		if (e->modem->tx_state() != AIR_TX_IDLE)
			return e->modem->tx_state() == AIR_TX_PRIMING;
		nxdn_vcall_t v = {
			.msg = NXDN_MSG_VCALL,
			.cc_opt = cfg->emergency ? NXDN_CC_EMERGENCY : 0,
			.call_type = cfg->tx_call_type,
			.voice_opt = cfg->rate9600 ? NXDN_VOICE_9600_EHR : NXDN_VOICE_4800_EHR,
			.src = cfg->unit_id,
			.dst = cfg->tx_dst,
		};
		uint8_t call[NXDN_FACCH1_BYTES], rel[NXDN_FACCH1_BYTES];

		nxdn_vcall_build(&v, call, NXDN_FACCH1_BYTES);
		v.msg = NXDN_MSG_TX_REL;
		nxdn_vcall_build(&v, rel, NXDN_FACCH1_BYTES);
		return e->modem->tx_begin(call, rel, cfg->tx_ran);
	}
	uint16_t key = key_for(e, cipher, id);
	if (cipher != NXDN_CIPHER_NONE && !(CONFIG_NXDN_AES && cipher == NXDN_CIPHER_AES) && !key)
		return false;
	if (!air_voice_tx_can(&e->av, true))
		return false;
	if (air_voice_tx_begin(&e->av)) {
#if CONFIG_NXDN_AES
		uint64_t seed = cipher == NXDN_CIPHER_AES ? aes_tx_prepare(e, id) : 0;

		if (cipher == NXDN_CIPHER_AES && !seed)
			return false;
#endif
		nxdn_vcall_t v = {
			.msg = NXDN_MSG_VCALL,
			.cc_opt = cfg->emergency ? NXDN_CC_EMERGENCY : 0,
			.call_type = cfg->tx_call_type,
			.voice_opt = cfg->rate9600 ? NXDN_VOICE_9600_EHR : NXDN_VOICE_4800_EHR,
			.src = cfg->unit_id,
			.dst = cfg->tx_dst,
			.cipher = cipher,
			.key_id = cipher == NXDN_CIPHER_NONE ? 0 : id,
		};

		// A subscriber unit sends inbound, direct or through a repeater (table 5.2-2)
#if CONFIG_NXDN_AES
		if (cipher == NXDN_CIPHER_AES) {
			if (!nxdn_call_tx_begin_aes(&e->tx, &v, cfg->tx_ran, NXDN_DIR_INBOUND, cfg->rate9600,
						    &e->tx_aes_key, seed))
				return false;
		} else
#endif
		{
			nxdn_call_tx_begin(&e->tx, &v, cfg->tx_ran, NXDN_DIR_INBOUND, cfg->rate9600);
			e->tx.scramble_key = key;
		}
	}
	return air_voice_tx_prime(&e->av);
}

bool nxdn_engine_tx_go(nxdn_engine_t *e)
{
	if (e->modem == NULL)
		return air_voice_tx_go(&e->av);
	if (!e->modem->tx_go())
		return false;
	e->av.view.tx_calls++;
	return true;
}

void nxdn_engine_tx_stop(nxdn_engine_t *e)
{
	if (e->modem != NULL) {
		e->modem->tx_end();
		return;
	}
	air_voice_tx_stop(&e->av);
}

void nxdn_engine_tx_abort(nxdn_engine_t *e)
{
	if (e->modem != NULL) {
		e->modem->tx_abort();
		return;
	}
	air_voice_tx_abort(&e->av);
}

air_tx_state_t nxdn_engine_tx_state(const nxdn_engine_t *e)
{
	if (e->modem != NULL)
		return (air_tx_state_t)e->modem->tx_state();
	return air_voice_tx_state(&e->av);
}

bool nxdn_engine_tx_failed(const nxdn_engine_t *e)
{
	return air_voice_tx_failed(&e->av);
}

void nxdn_engine_tx_clear(nxdn_engine_t *e)
{
	if (e->modem != NULL) {
		e->modem->tx_clear();
		return;
	}
	air_voice_tx_clear(&e->av);
#if CONFIG_NXDN_AES
	if (air_voice_tx_state(&e->av) == AIR_TX_IDLE) {
		aes256Wipe(&e->tx, sizeof e->tx);
		aes256Wipe(&e->tx_aes_key, sizeof e->tx_aes_key);
	}
#endif
}

void nxdn_engine_view(const nxdn_engine_t *e, nxdn_engine_view_t *out)
{
	air_voice_view_t v;

	air_voice_view(&e->av, &v, &e->heard, &out->rx, sizeof out->rx);
	out->rx_active = v.rx_active;
	out->rx_played = v.rx_played;
	out->tx = e->modem != NULL ? (uint8_t)e->modem->tx_state() : v.tx;
	out->rx_calls = v.rx_calls;
	out->tx_calls = v.tx_calls;
	out->tx_filler = v.tx_filler;
}
