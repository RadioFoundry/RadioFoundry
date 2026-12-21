// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// NXDN conventional on a channel, the radio core's side (radio_nxdn.h)
#include "config.h"
#if CONFIG_NXDN	// the whole file
#include <stddef.h>
#include <string.h>
#include "board.h"
#include "radio/radio_nxdn.h"
#include "radio/radio_bands.h"
#include "nxdn/nxdn_engine.h"
#include "nxdn/nxdn_codeplug.h"
#include "codeplug/codeplug_modes.h"
#include "codeplug/codeplug_tag.h"
#include "dmr/ambe/ambeVoice.h"
#include "dmr/call/dmr_call.h"
#if CONFIG_NXDN_AES
#include "settings/settings.h"
#endif

// The board's NXDN modem; NULL in a build where no board has one (hal_traits.h), so its session isn't built
static inline const hal_nxdn_modem_t *nxdn_modem(void)
{
	return RFOUNDRY_NXDN_MODEM ? board.nxdn : NULL;
}

// The 72-bit voice frame NXDN carries is the one the DMR side's voice path takes and gives (nxdn.md 5): the
// standard's second FEC test frame (7.2.1) is the DMR side's AMBE+2 silence frame
_Static_assert(NXDN_EHR_BYTES == DMR_AMBE_FRAME_BYTES, "one voice frame size");


static const radio_nxdn_settings_t defaults = {
	.rate9600 = true, .rx_ran = NXDN_RAN_ANY, .tx_ran = 1, .rx_gid = 0, .unit_id = 1, .unit_call = false,
	.tx_dst = 1, .emergency = false,
};
static radio_nxdn_settings_t set;
static nxdn_engine_t *eng;		// while running
static radio_nxdn_stats_t stats;
static nxdn_call_stats_t call_base;	// the call layer's counters already counted (they restart with the engine)
static radio_air_counts_t air_base;	// the same for the engine's and the session's
static uint32_t rejects_base;

#if CONFIG_NXDN_AES
enum { NXDN_AES_RESERVED_CALLS = 8 };
static uint64_t aes_next, aes_end, aes_pending;
static uint64_t aes_reservation[NXDN_AES_RESERVED_CALLS];
static uint8_t aes_left;

void radio_nxdn_aes_start(uint64_t saved)
{
	aes_next = aes_end = saved;
	aes_pending = 0;
	aes_left = 0;
}

static uint64_t initial_seed(uint32_t now_ms)
{
	uint8_t key[AES256_KEY_BYTES];
	hal_chip_t chip;

	if (!board.system || !board.system->chip || !board.system->chip(&chip) ||
	    !(chip.uid[0] | chip.uid[1] | chip.uid[2]))
		return 0;
	if (!nxdn_system_aes_key(eng->cfg.system, eng->cfg.tx_key_id, key)) {
		aes256Wipe(key, sizeof key);
		return 0;
	}
	uint8_t block[AES256_BLOCK_BYTES];
	aes256_ctx_t schedule;

	nxdn_aes_write_seed(block, (uint64_t)(chip.uid[0] ^ UINT32_C(0x4e58444e)) << 32 | chip.uid[1]);
	nxdn_aes_write_seed(block + 8, (uint64_t)chip.uid[2] << 32 | now_ms);
	aes256Init(&schedule, key);
	aes256Encrypt(&schedule, block, block);
	uint64_t seed = nxdn_aes_read_seed(block);

	aes256Wipe(&schedule, sizeof schedule);
	aes256Wipe(key, sizeof key);
	aes256Wipe(block, sizeof block);
	return seed;
}

static void persist_seed(uint64_t seed, uint32_t now_ms)
{
	settings_t *st = settings_begin();
	st->nxdn_aes_seed_hi = (uint32_t)(seed >> 32);
	st->nxdn_aes_seed_lo = (uint32_t)seed;
	settings_end(now_ms);
}

void radio_nxdn_aes_poll(uint32_t now_ms)
{
	uint64_t stored = (uint64_t)SETTINGS_FIELD(nxdn_aes_seed_hi) << 32 | SETTINGS_FIELD(nxdn_aes_seed_lo);

	if (aes_pending) {
		if (stored != aes_pending)
			persist_seed(aes_pending, now_ms);
		else if (settings_nxdn_aes_seed_is_saved(aes_pending)) {
			aes_end = aes_pending;
			aes_pending = 0;
			aes_left = NXDN_AES_RESERVED_CALLS;
		}
		return;
	}
	if (aes_end && stored != aes_end) {
		persist_seed(aes_end, now_ms);
		return;
	}
	if (aes_left || !eng || eng->cfg.tx_cipher != NXDN_CIPHER_AES || eng->cfg.tx_inhibit)
		return;
	if (!aes_next)
		aes_next = initial_seed(now_ms);
	if (!aes_next)
		return;
	uint64_t seed = aes_next;

	// Reserve whole calls up front. After a power cut skip the entire saved reservation.
	for (unsigned call = NXDN_AES_RESERVED_CALLS; call > 0; call--) {
		aes_reservation[call - 1] = seed;
		seed = aes_iv64_next_reservation(seed);
	}
	aes_next = aes_pending = seed;
	persist_seed(seed, now_ms);
}

static uint64_t v_aes_seed(void *ctx)
{
	(void)ctx;
	return aes_left && settings_nxdn_aes_seed_is_saved(aes_end) ? aes_reservation[--aes_left] : 0;
}

static bool v_aes_key(uint8_t system, uint8_t id, uint8_t key[AES256_KEY_BYTES], void *ctx)
{
	(void)ctx;
	return nxdn_system_aes_key(system, id, key);
}
#endif


void radio_nxdn_init(void)
{
	set = defaults;
	eng = NULL;
}

void radio_nxdn_settings(radio_nxdn_settings_t *out)
{
	*out = set;
}

void radio_nxdn_set_settings(const radio_nxdn_settings_t *s)
{
	set = *s;
	if (set.rx_ran > RADIO_NXDN_RAN_MAX)
		set.rx_ran = NXDN_RAN_ANY;
	if (set.tx_ran > RADIO_NXDN_RAN_MAX)
		set.tx_ran = 1;
	if (set.unit_id == 0 || set.unit_id > RADIO_NXDN_UNIT_MAX)
		set.unit_id = defaults.unit_id;
}

uint32_t radio_nxdn_fit(bool rate9600)
{
	if (nxdn_modem() != NULL)
		return AIR_FIT_RX | AIR_FIT_TX;	// a modem that runs NXDN itself: both rates
	return board.air != NULL ? nxdn_engine_fit(board.air, rate9600) : 0;
}

bool radio_nxdn_fits(void)
{
	return ((radio_nxdn_fit(false) | radio_nxdn_fit(true)) & (AIR_FIT_RX | AIR_FIT_TX)) != 0;
}

bool radio_nxdn_take(channel_t *ch)
{
	if (ch->kind != CODEPLUG_KIND_NXDN || !radio_nxdn_fits() || radio_listen_band(ch->rx_hz))
		return false;
	ch->mode = RADIO_MODE_NXDN;
	ch->bw = RADIO_BW_12K5;
	return true;
}

bool radio_nxdn_receives(const channel_t *ch, uint16_t number)
{
	uint32_t slow = radio_nxdn_fit(false) & AIR_FIT_RX, fast = radio_nxdn_fit(true) & AIR_FIT_RX;
	nxdn_conv_cfg_t cc;

	if (slow == fast)
		return slow != 0;	// the rate doesn't matter: no channel record to read
	return (number != 0 && nxdn_conv_load(number, ch, &cc) ? cc.conv.rate9600 : set.rate9600) ? fast != 0 : slow != 0;
}

// The engine's configuration for channel ch at number (0: the VFO): the one place NXDN parameters come from. A live
// stored NXDN channel's tag and record give them (docs/spec/nxdn-codeplug.md 2), else the settings
static void params(const channel_t *ch, uint16_t number, nxdn_engine_cfg_t *c)
{
	nxdn_conv_cfg_t cc;

	memset(c, 0, sizeof(*c));
	c->silence = dmr_ambe_silence;
#if CONFIG_NXDN_SCRAMBLER || CONFIG_NXDN_AES
	c->system = CODEPLUG_SYSTEM_NONE;
#endif
	if (number != 0 && nxdn_conv_load(number, ch, &cc)) {
		// Selective: the channel's group, all and unit calls to us; a channel that calls a unit or all keeps the
		// last two
		c->rate9600 = cc.conv.rate9600;
		c->rx_ran = cc.conv.rx_ran;
		c->tx_ran = cc.conv.tx_ran;
		if (cc.conv.squelch == NXDN_SQUELCH_SELECTIVE)
			c->rx_gid = cc.target_unit ? (uint16_t)NXDN_ID_ALL : cc.target;
		c->unit_id = cc.unit_id;
		c->tx_call_type = cc.target_unit ? NXDN_CALL_INDIVIDUAL : NXDN_CALL_GROUP;
		c->tx_dst = cc.target;
		c->tx_cipher = cc.tx_cipher;
		c->tx_key_id = cc.tx_key_id;
		if (ch->system != CODEPLUG_SYSTEM_NONE || c->tx_cipher != NXDN_CIPHER_NONE) {
			uint16_t own_id;
#if CONFIG_NXDN_SCRAMBLER || CONFIG_NXDN_AES
			c->system = ch->system;
#endif
			c->tx_inhibit = !nxdn_system_load(ch->system, &own_id);
			if (own_id && (ch->dmr_id == 0 || ch->dmr_id > NXDN_CP_UNIT_MAX))
				c->unit_id = own_id;
		}
		return;
	}
	c->rate9600 = set.rate9600;
	c->rx_ran = set.rx_ran;
	c->tx_ran = set.tx_ran;
	c->rx_gid = set.rx_gid;
	c->unit_id = set.unit_id;
	c->tx_call_type = set.unit_call ? NXDN_CALL_INDIVIDUAL : NXDN_CALL_GROUP;
	c->tx_dst = set.tx_dst;
	c->emergency = set.emergency;
}

// ── Voice: the DMR side's voice path (radio_air_voice.c: voice_play.h on receive, the MCU's or the modem's encoder on
// transmit). The hooks run in
// the provider's task, which is the only one feeding that path while NXDN runs (the DMR stack is stopped); the
// audio stream is started and stopped by the radio task (begin, end) ──
bool radio_nxdn_modem_voice(void)
{
	// A modem that runs NXDN itself (board.nxdn) plays the voice on the board's speaker path too
	return radio_air_voice_modem() || (nxdn_modem() != NULL && board_modem_voice());
}

static void v_start(const nxdn_call_t *c, void *ctx)
{
	(void)c;
	(void)ctx;
	if (!radio_air_voice_rx_start())
		stats.modem_refused++;
}

static void v_voice(const uint8_t ehr[NXDN_EHR_BYTES], void *ctx)
{
	(void)ctx;
	if (radio_air_voice_rx_frame(ehr))
		stats.modem_frames++;
}

static void v_end(void *ctx)
{
	(void)ctx;
	radio_air_voice_rx_end();
}

static bool v_tx(uint8_t ehr[NXDN_EHR_BYTES], void *ctx)
{
	(void)ctx;
	if (!radio_air_voice_tx_next(ehr))
		return false;
	if (radio_air_voice_modem())
		stats.modem_tx_frames++;
	return true;
}

#if CONFIG_NXDN_SCRAMBLER
static uint16_t v_key(uint8_t system, uint8_t cipher, uint8_t id, void *ctx)
{
	(void)ctx;
	return nxdn_system_key(system, cipher, id);
}
#endif

static const nxdn_engine_hooks_t voice_hooks = {
	.rx_start = v_start, .rx_voice = v_voice, .rx_end = v_end, .tx_voice = v_tx,
#if CONFIG_NXDN_SCRAMBLER
	.traffic_key = v_key,
#endif
#if CONFIG_NXDN_AES
	.aes_key = v_aes_key, .aes_tx_seed = v_aes_seed,
#endif
};

// A modem that runs NXDN itself (board.nxdn) plays and encodes the voice: no hook moves it, and with no descrambler
// it needs no key
static const nxdn_engine_hooks_t modem_hooks;

// The voice encoder for a transmission, except on such a modem
static bool voice_tx(bool on)
{
	return nxdn_modem() != NULL || radio_air_voice_tx(on);
}

// On the air interface: the voice through the DMR side's path
static bool begin_air(const nxdn_engine_cfg_t *cfg)
{
	if (board.air == NULL || nxdn_engine_fit(board.air, cfg->rate9600) == 0)
		return false;
	radio_air_voice_open();	// before the engine: its first call may come at once
	if (nxdn_engine_begin(eng, board.air, cfg, &voice_hooks, NULL))
		return true;
	radio_air_voice_close();
	return false;
}

bool radio_nxdn_begin(const channel_t *ch, uint16_t number)
{
	nxdn_engine_cfg_t cfg;

	radio_nxdn_end();
	stats.begins++;
	params(ch, number, &cfg);
	eng = radio_air_engine_get(sizeof(nxdn_engine_t));
	if (eng == NULL ||
	    !(nxdn_modem() != NULL ? nxdn_engine_begin_modem(eng, nxdn_modem(), &cfg, &modem_hooks, NULL) : begin_air(&cfg))) {
		eng = NULL;
		stats.begin_fails++;
		return false;
	}
	memset(&call_base, 0, sizeof(call_base));
	memset(&air_base, 0, sizeof(air_base));
	rejects_base = 0;
	return true;
}

void radio_nxdn_end(void)
{
	if (eng == NULL)
		return;
	nxdn_engine_end(eng);	// the provider closed: no hook runs after this
	if (eng->modem == NULL)
		radio_air_voice_close();
	eng = NULL;
}

bool radio_nxdn_running(void)
{
	return eng != NULL;
}

bool radio_nxdn_ready(void)
{
	return eng != NULL && (nxdn_modem() == NULL || nxdn_modem()->ready == NULL || nxdn_modem()->ready());
}

void radio_nxdn_retuned(void)
{
	if (eng != NULL)
		nxdn_engine_retuned(eng);
}

void radio_nxdn_apply(const channel_t *ch, uint16_t number)
{
	nxdn_engine_cfg_t cfg;

	if (eng == NULL || nxdn_engine_tx_state(eng) != AIR_TX_IDLE)
		return;
	params(ch, number, &cfg);
	if (cfg.rate9600 != eng->cfg.rate9600) {
		radio_nxdn_begin(ch, number);	// the mode is the session's: a new rate is a new session
		return;
	}
#if CONFIG_NXDN_AES
	if (cfg.system != eng->cfg.system) {
		radio_nxdn_begin(ch, number);
		return;
	}
#endif
	nxdn_engine_set(eng, &cfg);
}

// The engine's counters into ours; they restart with each engine, so ours add what moved since the last look
static void count(const nxdn_engine_view_t *ev)
{
	const nxdn_call_stats_t *c = &eng->rx.stats;

	radio_air_count(&stats.air, &air_base, ev->rx_calls, ev->tx_calls, ev->tx_filler, &eng->av.session.stats);
	stats.frames += c->frames - call_base.frames;
	stats.lich_fail += c->lich_fail - call_base.lich_fail;
	stats.sacch_fail += c->sacch_fail - call_base.sacch_fail;
	stats.facch_fail += c->facch_fail - call_base.facch_fail;
	stats.voice += c->voice - call_base.voice;
	stats.voice_held += c->voice_held - call_base.voice_held;
	stats.fec_bits += c->fec_bits - call_base.fec_bits;
	call_base = *c;
	stats.ran_rejects += eng->rx.rx.ran_rejects - rejects_base;
	rejects_base = eng->rx.rx.ran_rejects;
}

// The engine's configuration as settings: what the screen, the view and the debug link show
static void cfg_settings(const nxdn_engine_cfg_t *c, radio_nxdn_settings_t *out)
{
	out->rate9600 = c->rate9600;
	out->rx_ran = c->rx_ran;
	out->tx_ran = c->tx_ran;
	out->rx_gid = c->rx_gid;
	out->unit_id = c->unit_id;
	out->unit_call = c->tx_call_type == NXDN_CALL_INDIVIDUAL;
	out->tx_dst = c->tx_dst;
	out->emergency = c->emergency;
}

bool radio_nxdn_in_force(radio_nxdn_settings_t *out)
{
	nxdn_engine_t *e = eng;

	if (e == NULL)
		return false;
	cfg_settings(&e->cfg, out);
	return true;
}

// What the screen shows of the parameters: the RANs, the rate and what PTT calls. Those in force while the engine runs
// (a stored channel's own), else the settings
static void settings_view(radio_nxdn_view_t *n)
{
	radio_nxdn_settings_t s = set;

	if (eng != NULL)
		cfg_settings(&eng->cfg, &s);
#if CONFIG_NXDN_AES
	n->aes_tx = eng != NULL && eng->cfg.tx_cipher == NXDN_CIPHER_AES;
#endif
	n->rx_ran = s.rx_ran;
	n->tx_ran = s.tx_ran;
	n->talk = s.tx_dst;
	n->fit = (uint16_t)radio_nxdn_fit(s.rate9600);
	if (s.unit_call)
		n->flags |= RADIO_NXDN_TALK_UNIT;
	if (s.rate9600)
		n->flags |= RADIO_NXDN_9600;
}

bool radio_nxdn_poll(radio_nxdn_view_t *v)
{
	nxdn_engine_view_t ev;
	radio_nxdn_view_t n;

	if (eng == NULL) {
		n = *v;		// the last call heard stays
		n.flags = 0;
		n.tx = AIR_TX_IDLE;
	} else {
		nxdn_engine_view(eng, &ev);
		count(&ev);
		memset(&n, 0, sizeof(n));
		n.flags = RADIO_NXDN_ON;
		if (ev.rx_active) {
			n.flags |= RADIO_NXDN_RX;
			if (ev.rx_played)
				n.flags |= RADIO_NXDN_PLAYED;
		}
		if (ev.rx.iv || (ev.rx.have_vcall && ev.rx.vcall.cipher != NXDN_CIPHER_NONE))
			n.flags |= RADIO_NXDN_ENC;
		if (ev.rx.late)
			n.flags |= RADIO_NXDN_LATE;
		if (ev.rx.have_vcall && ev.rx.vcall.call_type == NXDN_CALL_INDIVIDUAL)
			n.flags |= RADIO_NXDN_UNIT;
		n.tx = ev.tx;
		n.ran = ev.rx.ran;
		n.src = ev.rx.have_vcall ? ev.rx.vcall.src : 0;
		n.dst = ev.rx.have_vcall ? ev.rx.vcall.dst : 0;
		n.emergency = ev.rx_active && ev.rx.have_vcall && (ev.rx.vcall.cc_opt & NXDN_CC_EMERGENCY) != 0;
	}
	settings_view(&n);
	bool changed = memcmp(&n, v, sizeof(n)) != 0;
	*v = n;
	return changed;
}

static bool nxdn_no_tx(void)
{
	return eng != NULL && eng->modem == NULL && (eng->av.session.fit & AIR_FIT_TX) == 0;
}

static bool nxdn_tx_prepare(void)
{
	if (eng == NULL || !nxdn_engine_tx_prepare(eng))
		return false;
	if (!voice_tx(true))
		stats.modem_refused++;
	return true;
}

static bool nxdn_tx_go(void)
{
	return eng != NULL && nxdn_engine_tx_go(eng);
}

// The engine fills the frame on air with silence and asks for no more voice. The modem's encoder ends at tx_clear,
// with the transmitter off: ending it may restore codec outputs that share the modulator with the samples still
// queued (on one radio that corrupted the last two frames before the release at 9600 bit/s)
static void nxdn_tx_stop(void)
{
	if (eng != NULL) {
		if (!radio_air_voice_modem())
			voice_tx(false);	// the engine fills the frame on air with silence
		nxdn_engine_tx_stop(eng);
	}
}

static void nxdn_tx_abort(void)
{
	if (eng != NULL) {
		voice_tx(false);
		nxdn_engine_tx_abort(eng);
	}
}

static uint8_t nxdn_tx_state(void)
{
	return eng != NULL ? (uint8_t)nxdn_engine_tx_state(eng) : (uint8_t)AIR_TX_IDLE;
}

static void nxdn_tx_clear(void)
{
	if (eng != NULL) {
		voice_tx(false);
		nxdn_engine_tx_clear(eng);
	}
}

static bool nxdn_tx_failed(void)
{
	return eng != NULL && nxdn_engine_tx_failed(eng);
}

const radio_air_ops_t radio_nxdn_air = {
	radio_nxdn_running, nxdn_no_tx, nxdn_tx_prepare, nxdn_tx_go, nxdn_tx_stop, nxdn_tx_abort, nxdn_tx_state,
	nxdn_tx_clear, nxdn_tx_failed,
};

void radio_nxdn_stats(radio_nxdn_stats_t *out)
{
	*out = stats;
}

void radio_nxdn_reset_stats(void)
{
	memset(&stats, 0, sizeof(stats));
}

#endif	// CONFIG_NXDN
