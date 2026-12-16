// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// P25 conventional on a channel, the radio core's side (radio_p25.h)
#include "config.h"
#if CONFIG_P25	// the whole file
#include <stddef.h>
#include <string.h>
#include "board.h"
#include "radio/voice_gain.h"
#include "radio/radio_p25.h"
#include "radio/radio.h"	// RROAM_*
#include "p25/p25_codeplug.h"
#include "codeplug/codeplug_modes.h"
#include "radio/radio_bands.h"
#if CONFIG_IMBE
#include "imbe/imbeVoice.h"
// the call layer packs what a frame's codes corrected as the decoder reads it
_Static_assert(P25_VOICE_ERRS(11, 2, 1) == IMBE_ERRS(11, 2, 1) && P25_VOICE_ERRS(15, 3, 1) != IMBE_ERRS_LOST &&
	       P25_IMBE_BYTES == IMBE_BYTES, "the voice frame or its error byte differ");
_Static_assert(P25_VOICE_FRAMES <= IMBE_VOICE_PRIME_MAX, "one LDU primes the voice path");
#endif
#if CONFIG_NXDN && !defined(HAL_VOCODER_LEND_BYTES)
#include "nxdn/nxdn_engine.h"
#endif
#if CONFIG_YSF && !defined(HAL_VOCODER_LEND_BYTES)
#include "ysf/ysf_engine.h"
#endif
#if CONFIG_P25_TRUNK
#include "hal_time.h"
#include "p25/p25_follow.h"

// Phase 2 voice channels (docs/spec/p25-phase2.md 7.2). A vocoder that lends P25 its memory decodes their voice in
// the first HAL_VOCODER_DECODE_BYTES of it, so what runs then sits above (p25_mem_t)
#if CONFIG_P25_PHASE2 && defined(HAL_VOCODER_LEND_BYTES) && !defined(HAL_VOCODER_DECODE_BYTES)
#error "a lending vocoder says how much of its memory a decode uses (HAL_VOCODER_DECODE_BYTES)"
#endif
#if CONFIG_P25_PHASE2
#define P25_P2_RX	1
#include "p25/p25p2_rx.h"
#include "radio/voice_play.h"

// The receiver on the slot followed, in the voice path's memory (the Phase 1 engine and voice path are stopped). Its
// hooks run in the provider's task and leave the follower's news for the radio task
typedef struct {
	air_session_t session;
	p25p2_rx_t rx;
	uint8_t frame[(P25P2_BURST_SYMS + 3) / 4];
	volatile uint32_t src, dst;
	volatile uint8_t ends;		// calls the channel ended (END_PTT, IDLE, HANGTIME)
	volatile uint8_t why;		// p25p2_why_t
	volatile bool active, enc, unit;
	bool tried, begun;		// voice_play_begin was called, and took the call (provider's task)
	bool known;			// the call says whether it is encrypted: no voice plays before
	uint16_t voice_seen;		// the radio task's
	uint8_t ends_seen;
	bool enc_seen;
	// The Phase 1 engine's set-up, for its start after: its memory is this receiver's and the vocoder's meanwhile
	p25_engine_cfg_t cfg;
	p25_engine_hooks_t hooks;
} p25_p2_t;
#endif

// A trunked channel's follower (docs/spec/p25-trunking.md 7) and what it runs on. The provider's task hands it units
// and calls, the radio task ticks it and carries out its retunes; the two never run it at once (enter_* below)
typedef struct {
	p25_follow_t f;
	p25_follow_cfg_t cfg;
	p25_follow_cc_t cc[P25_CP_CTL_MAX];
	p25_follow_iden_t iden[P25_FOLLOW_IDENS];
	uint16_t groups[CODEPLUG_LIST_LEN];	// the channel's RX group list: followed beside its talk group
	// The last retune the follower asked (its tune hook, from either task): want moves past done until the radio
	// task has carried it out
	volatile uint8_t want, done;
	uint8_t what;
	uint32_t hz, id;
	bool owed;			// the receiver is on the new frequency, the follower not told yet
	volatile uint8_t in_prov, in_radio;	// which task is inside the follower
	// The inbound burst the follower asked last (its send hook, from either task), as want / done above
	volatile uint8_t burst_want, burst_done;
	uint32_t burst_hz;
	uint8_t burst[P25_TSBK_BYTES];
	// PTT and the end of our transmission, for the follower at the radio task's next turn inside it
	bool ptt, talk_end;
	uint8_t ptt_seq, ptt_done;
	// Roaming: the receiver's level and the requests, for the follower at the radio task's next turn inside it
	int16_t level;
	bool level_new, lock;
	uint8_t roam_seq, roam_done, lock_seq, lock_done;
	bool nogo_kept;			// this system's control channels are in nogo_hz
	uint8_t tdma_seen;		// the follower's TDMA refusal count (low byte) last seen
	uint16_t t_tdma;		// ... when it last moved: hal_millis() in 64 ms steps
#if P25_P2_RX
	uint8_t slot;			// the last retune's slot on a two-slot carrier, 0xFF none
#endif
} p25_trunk_t;
_Static_assert(P25_CP_IDEN_MAX == P25_FOLLOW_IDENS, "one identifier plan size");
_Static_assert(RADIO_P25_TRUNK_HUNT == P25_FOLLOW_HUNT && RADIO_P25_TRUNK_CONTROL == P25_FOLLOW_CONTROL &&
	       RADIO_P25_TRUNK_VOICE == P25_FOLLOW_VOICE && RADIO_P25_TRUNK_SEARCH == P25_FOLLOW_SEARCH,
	       "the view's trunking states are the follower's");
#endif
#ifndef P25_P2_RX
#define P25_P2_RX	0
#endif

// What runs while P25 is on: the engine and, with the decoder, the voice path's queue and decoder memory. On a
// trunked channel the follower too, and its set-up as the codeplug gives it, read before the voice path starts
// On a Phase 2 voice channel the slot's receiver takes the engine's and the voice path's place (both stopped), above
// what the vocoder's decoder uses of lent memory; the follower stays above it too
typedef struct {
#if CONFIG_P25_TRUNK
	union {
		struct {
			p25_engine_t eng;
			union {
#if CONFIG_IMBE
				imbe_voice_mem_t voice;
#endif
				p25_trunk_cfg_t load;
			};
		};
#if P25_P2_RX
		struct {
#ifdef HAL_VOCODER_LEND_BYTES
			uint8_t p2_decoder[HAL_VOCODER_DECODE_BYTES];	// the vocoder's, while Phase 2 voice plays
#endif
			p25_p2_t p2;
		};
#endif
	};
	p25_trunk_t trunk;
#else
	p25_engine_t eng;
#if CONFIG_IMBE
	imbe_voice_mem_t voice;
#endif
#endif
#if CONFIG_IMBE && RFOUNDRY_NO_PCM
	int16_t pcm[HAL_DMR_PCM_WORDS];	// the DMR modem's PCM stream's block (modem_pcm)
#endif
} p25_mem_t;
#if P25_P2_RX && defined(HAL_VOCODER_LEND_BYTES)
_Static_assert(offsetof(p25_mem_t, trunk) >= HAL_VOCODER_DECODE_BYTES, "the follower is above the vocoder's decoder");
#endif

#ifdef HAL_VOCODER_LEND_BYTES
// The platform's DMR vocoder lends its memory while P25 runs (hal_vocoder_t.lend): no copy here
_Static_assert(sizeof(p25_mem_t) <= HAL_VOCODER_LEND_BYTES, "P25 does not fit the memory the vocoder lends");
#else
// NXDN and YSF run in this memory while P25 is idle (radio_p25_idle_mem): room for their engines too, which can be
// the larger (a build without the voice decoder or trunking)
static union {
	p25_mem_t p25;
#if CONFIG_NXDN
	nxdn_engine_t nxdn;
#endif
#if CONFIG_YSF
	ysf_engine_t ysf;
#endif
} own_mem __attribute__((aligned(8)));
#endif

#if CONFIG_IMBE
#define SILENCE		imbe_silence
#else
// No decoder in the build: the silence frame (pitch code 216) for what the engine sends
static const uint8_t silence_frame[P25_IMBE_BYTES] = { 0xD8 };
#define SILENCE		silence_frame
#endif

static const radio_p25_settings_t defaults = {
	.rx_nac = P25_NAC_DEFAULT, .tx_nac = P25_NAC_DEFAULT, .rx_tgid = 0, .talkaround = RADIO_P25_TA_AUTO,
	.unit_call = false, .tx_dst = 1, .unit_id = 0,
};
static radio_p25_settings_t set;
static p25_mem_t *mem;			// while running

#if CONFIG_IMBE
#define TX_FRAMES	8	// encoded frames held for the engine (160 ms)

// The voice path (imbe/imbeVoice.h) behind the engine's hooks
static void v_start(const p25_call_t *c, void *ctx) { (void)c; (void)ctx; imbeVoiceRxStart(); }
static void v_frame(const uint8_t v[P25_IMBE_BYTES], uint8_t errs, void *ctx) { (void)ctx; imbeVoiceRxFrame(v, errs); }
static void v_end(void *ctx) { (void)ctx; imbeVoiceRxEnd(); }
static bool v_tx(uint8_t v[P25_IMBE_BYTES], void *ctx) { (void)ctx; return imbeVoiceTxNext(v); }
static const p25_engine_hooks_t voice_hooks = { .rx_start = v_start, .rx_voice = v_frame, .rx_end = v_end, .tx_voice = v_tx };
#endif
static radio_p25_stats_t stats;
static p25_call_stats_t call_base;	// the call layer's counters when the engine started (they restart with it)
static air_session_stats_t air_base;
static uint32_t rx_calls_base, tx_calls_base, filler_base;
#if CONFIG_P25_TRUNK
static bool trunk;			// the engine runs a trunked channel
#if CONFIG_P25_TRUNK
// Roaming's threshold and hysteresis from the radio's settings (a system's own threshold goes first)
static int8_t roam_dbm = -105;
static uint8_t roam_hyst = 6;
// Digital monitor (the radio core's hear all latch): every talk group of the system is followed while it is on, as
// DMR's monitor hears every talk group. trunk_all: the codeplug's own follow all, which stays when it ends
static bool trunk_mon, trunk_all;
#endif
static radio_p25_trunk_view_t tview;	// the radio task's copy, for any task
static uint8_t twhy;			// RADIO_TRUNK_WHY_* of the last PTT refused or request failed
static bool ttx;			// the follower's transmit side is on
#if P25_P2_RX
static bool p2_on;			// the Phase 2 receiver runs (mem->p2)
static p25p2_stats_t p2_total;		// its counters, kept between voice channels
#endif
#endif
#if P25_P2_RX
#define P2_ON	p2_on
#else
#define P2_ON	false
#endif

// The Phase 1 engine: NULL while P25 is off or on a Phase 2 voice channel (its memory is the slot's receiver's then)
static p25_engine_t *engine(void)
{
	p25_mem_t *m = mem;

	return m != NULL && !P2_ON ? &m->eng : NULL;
}

// The engine's set-up in force, kept by the slot's receiver while that runs
static const p25_engine_cfg_t *engine_cfg(const p25_mem_t *m)
{
#if P25_P2_RX
	if (p2_on)
		return &m->p2.cfg;
#endif
	return &m->eng.cfg;
}

// Frequencies of systems heard naming a blocked WACN or system ID since power on (RAM only, cleared by
// radio_p25_init): a trunked channel with any of them as a control channel starts with its transmit side blocked
// (P25_FOLLOW_BLOCKED), a conventional channel on one refuses PTT. With the table full, every P25 channel does
#define NOGO_MAX	8u
static uint32_t nogo_hz[NOGO_MAX];
static uint8_t nogo_n;
static bool nogo_full;

static bool nogo_has(uint32_t hz)
{
	for (uint8_t i = 0; i < nogo_n; i++)
		if (nogo_hz[i] == hz)
			return true;
	return false;
}

static void nogo_add(uint32_t hz)
{
	if (hz == 0 || nogo_has(hz))
		return;
	if (nogo_n == NOGO_MAX) {
		nogo_full = true;
		return;
	}
	nogo_hz[nogo_n++] = hz;
}

static uint32_t conv_hz;		// a conventional channel's frequency

// The call layer heard link control naming a blocked system on this conventional channel: its frequency in the table
static void conv_keep(void)
{
	if (mem->eng.rx.stats.sys_no_tx != 0)
		nogo_add(conv_hz);
}

// PTT refused: a build without the voice codec (BOARD_NO_PCM: no microphone samples to encode, so an over would
// carry only silence), a receive-only provider (opened without AIR_FIT_TX), or a conventional channel on a blocked
// system
static bool p25_no_tx(void)
{
	if (mem == NULL)
		return false;
	if (!CONFIG_IMBE || P2_ON)
		return true;	// (a Phase 2 voice channel: received only)
	if ((mem->eng.session.fit & AIR_FIT_TX) == 0)
		return true;
	if (radio_p25_trunked())
		return false;
	conv_keep();
	return nogo_full || nogo_has(conv_hz);
}

#if CONFIG_P25_TRUNK
// The follower blocked this system: its programmed control channels and the one held, for the rest of this power on
static void nogo_keep(p25_trunk_t *t)
{
	for (uint8_t i = 0; i < t->cfg.ncc; i++)
		nogo_add(t->cc[i].hz);
	nogo_add(tview.v.cc_hz);
	t->nogo_kept = true;
}
#endif

#if CONFIG_IMBE && RFOUNDRY_NO_PCM
// A board with no PCM path of its own whose DMR modem carries the microphone and the speaker as PCM
// (hal_dmr_modem_t.pcm_start): the voice path's stream, its block in the memory P25 runs in. DMR is stopped while
// P25 runs, so the modem is free
static bool modem_pcm_start(audio_block_cb_t cb, void *ctx)
{
	return mem != NULL && board.dmr->pcm_start(mem->pcm, cb, ctx);
}

static void modem_pcm_stop(void)
{
	board.dmr->pcm_stop();
}

static const hal_audio_t modem_pcm = { .start = modem_pcm_start, .stop = modem_pcm_stop, .slow_start = true };
static bool modem_pcm_used;
#endif

// A transmission on the modem stream's microphone, from before key-up to after release (hal_dmr_modem_t.pcm_tx)
static void modem_pcm_tx(bool on)
{
#if CONFIG_IMBE && RFOUNDRY_NO_PCM
	if (modem_pcm_used && board.dmr->pcm_tx != NULL)
		board.dmr->pcm_tx(on);
#else
	(void)on;
#endif
}

bool radio_p25_speaker_path(uint8_t p2)
{
#if P25_P2_RX
	if (RADIO_P25_P2_FOLLOW(p2))
		return voice_play_modem();
#endif
	(void)p2;
	return radio_p25_modem_pcm();
}

bool radio_p25_modem_pcm(void)
{
#if CONFIG_IMBE && RFOUNDRY_NO_PCM
	return modem_pcm_used;
#else
	return false;
#endif
}

void radio_p25_init(const hal_audio_t *audio)
{
	set = defaults;
	mem = NULL;
	nogo_n = 0;
	nogo_full = false;
#if CONFIG_IMBE && RFOUNDRY_NO_PCM
	modem_pcm_used = audio == NULL && board.dmr != NULL && board.dmr->pcm_start != NULL && board.dmr->pcm_stop != NULL;
	if (modem_pcm_used)
		audio = &modem_pcm;
#endif
#if CONFIG_IMBE
	imbeVoiceInit(audio);
	imbeVoiceSetSpkGainQ8(radio_voice_gain_q8());
#else
	(void)audio;
#endif
}

void radio_p25_settings(radio_p25_settings_t *out)
{
	*out = set;
}

void radio_p25_set_settings(const radio_p25_settings_t *s)
{
	set = *s;
	set.rx_nac &= 0xFFFu;
	set.tx_nac &= 0xFFFu;
	set.unit_id &= 0xFFFFFFu;
	set.tx_dst &= set.unit_call ? 0xFFFFFFu : 0xFFFFu;
	if (set.talkaround > RADIO_P25_TA_OFF)
		set.talkaround = RADIO_P25_TA_AUTO;
}

// What PTT calls: talk group or unit dst
static void talk_lc(p25_lc_t *lc, bool unit, uint32_t dst)
{
	lc->lcf = unit ? P25_LCF_UNIT : P25_LCF_GROUP;
	if (unit)
		lc->dst = dst & 0xFFFFFFu;
	else
		lc->tgid = (uint16_t)dst;
}

void radio_p25_params(const channel_t *ch, uint16_t number, uint32_t own_id, p25_engine_cfg_t *cfg)
{
	p25_conv_cfg_t cc;

	memset(cfg, 0, sizeof(*cfg));
	cfg->silence = SILENCE;
	if (number != 0 && p25_conv_load(number, ch, &cc)) {
		// A stored P25 channel (docs/spec/p25-codeplug.md 2). Selective: its talk group, everyone and unit calls to
		// us; a channel that calls a unit or everyone keeps only the last two
		cfg->rx_nac = cc.conv.rx_nac;
		cfg->tx_nac = cc.conv.tx_nac;
		if (cc.conv.squelch == P25_SQUELCH_SELECTIVE)
			cfg->rx_tgid = cc.target_unit ? (uint16_t)P25_TGID_EVERYONE : (uint16_t)cc.target;
		cfg->unit_id = (set.unit_id != 0 ? set.unit_id : cc.unit_id) & 0xFFFFFFu;
		talk_lc(&cfg->tx_lc, cc.target_unit, cc.target);
		cfg->talkaround = cc.talkaround;
		return;
	}
	cfg->rx_nac = set.rx_nac;
	cfg->tx_nac = set.tx_nac;
	cfg->rx_tgid = set.rx_tgid;
	cfg->unit_id = (set.unit_id != 0 ? set.unit_id : p25_radio_unit_id(own_id)) & 0xFFFFFFu;
	talk_lc(&cfg->tx_lc, set.unit_call, set.tx_dst);
	cfg->talkaround = set.talkaround == RADIO_P25_TA_ON ||
			  (set.talkaround == RADIO_P25_TA_AUTO && (ch->tx_hz == ch->rx_hz || ch->tx_hz == 0));
}

// The engine's configuration as settings: what the screen, the view and the debug link show
static void cfg_settings(const p25_engine_cfg_t *c, radio_p25_settings_t *out)
{
	out->rx_nac = c->rx_nac;
	out->tx_nac = c->tx_nac;
	out->rx_tgid = c->rx_tgid;
	out->talkaround = c->talkaround ? RADIO_P25_TA_ON : RADIO_P25_TA_OFF;
	out->unit_call = c->tx_lc.lcf == P25_LCF_UNIT;
	out->tx_dst = out->unit_call ? c->tx_lc.dst : c->tx_lc.tgid;
	out->unit_id = c->unit_id;
}

bool radio_p25_in_force(radio_p25_settings_t *out)
{
	p25_mem_t *m = mem;

	if (m == NULL)
		return false;
	cfg_settings(engine_cfg(m), out);
	return true;
}

bool radio_p25_fits(void)
{
	return board.air != NULL && (p25_engine_fit(board.air) & AIR_FIT_RX) != 0;
}

bool radio_p25_take(channel_t *ch)
{
	bool kind = ch->kind == CODEPLUG_KIND_P25;
#if CONFIG_P25_TRUNK
	kind = kind || ch->kind == CODEPLUG_KIND_P25_TRUNK;
#endif
	if (!kind || !radio_p25_fits() || radio_listen_band(ch->rx_hz))
		return false;
	ch->mode = RADIO_MODE_P25;
	ch->bw = RADIO_BW_12K5;
	return true;
}

static p25_mem_t *mem_get(void)
{
#ifdef HAL_VOCODER_LEND_BYTES
	size_t len = 0;
	void *m = board.vocoder != NULL && board.vocoder->lend != NULL ? board.vocoder->lend(&len) : NULL;
	if (m == NULL || len < sizeof(p25_mem_t) || ((uintptr_t)m & 7u) != 0) {
		return NULL;
	}
	stats.mem_lent++;
	return m;
#else
	return &own_mem.p25;
#endif
}

#if CONFIG_P25_TRUNK
// One task at a time inside the follower, without a lock: each says it is in, then looks for the other. The task that
// finds the other in leaves again: the provider's drops that unit (the follower takes the next), the radio task's tick
// waits for its next. On one core, whichever runs second sees the other's flag
static bool enter(volatile uint8_t *mine, const volatile uint8_t *other)
{
	*mine = 1;
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	if (*other) {
		*mine = 0;
		return false;
	}
	return true;
}

static void leave(volatile uint8_t *mine)
{
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	*mine = 0;
}

// Engine hooks (provider's task): every unit and every call's fields to the follower
static void trunk_unit(const p25_rx_unit_t *u, void *ctx)
{
	p25_mem_t *m = mem;

	(void)ctx;
	if (m == NULL || !enter(&m->trunk.in_prov, &m->trunk.in_radio)) {
		stats.trunk_skips++;
		return;
	}
	p25_follow_unit(&m->trunk.f, u, hal_millis());
	leave(&m->trunk.in_prov);
}

static void trunk_call(const p25_call_t *c, void *ctx)
{
	p25_mem_t *m = mem;

	(void)ctx;
	if (m == NULL || !enter(&m->trunk.in_prov, &m->trunk.in_radio)) {
		stats.trunk_skips++;
		return;
	}
	p25_follow_call(&m->trunk.f, c, hal_millis());
	leave(&m->trunk.in_prov);
}

// The follower's tune hook (inside it, from either task): the request for the radio task, the frequency first
static void trunk_tune(uint32_t hz, uint8_t what, uint32_t id, void *ctx)
{
	p25_trunk_t *t = ctx;

	t->hz = hz;
	t->what = what;
	t->id = id;
#if P25_P2_RX
	t->slot = t->f.view.slot;	// set before the hook (p25_follow.h)
#endif
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	t->want++;
}

// The follower's send hook (inside it, from either task): the burst for the radio task, the block first. A burst not
// yet sent is replaced (the follower sends one block at a time)
static bool trunk_send(uint32_t hz, const uint8_t blk[P25_TSBK_BYTES], void *ctx)
{
	p25_trunk_t *t = ctx;

	memcpy(t->burst, blk, P25_TSBK_BYTES);
	t->burst_hz = hz;
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	t->burst_want++;
	return true;
}

static const p25_follow_hooks_t follow_hooks = { trunk_tune, NULL, trunk_send };	// no fallback yet (p25-trunking.md 7)

// The follower's configuration from the codeplug's (p25-trunking.md 6), and the engine's: the system's NAC, our unit
// ID, trunking signaling on, what PTT calls. tx: the channel allows transmitting (its tag); the system's listen only
// and a missing unit ID or talk group keep the transmit side off. bad_crc: the channel's Accept invalid CRC
static void trunk_params(p25_trunk_t *t, const p25_trunk_cfg_t *l, bool tx, bool bad_crc, p25_engine_cfg_t *cfg)
{
	p25_follow_cfg_t *c = &t->cfg;

	memset(c, 0, sizeof(*c));
	c->wacn = l->sys.wacn;		// the codeplug's "any" values are the follower's
	c->sysid = l->sys.sysid;
	c->nac = l->sys.cc_nac;
	if (l->sys.options & P25_TSYS_SKIP_ENC)
		c->flags |= P25_FOLLOW_SKIP_ENC;
	if (l->sys.options & P25_TSYS_PLAN_ONLY)
		c->flags |= P25_FOLLOW_PLAN_ONLY;
	trunk_all = l->follow_all;
	if (trunk_all || trunk_mon)
		c->flags |= P25_FOLLOW_ALL_GROUPS;
	if (bad_crc)
		c->flags |= P25_FOLLOW_BAD_CRC;
	c->unit_id = (set.unit_id != 0 ? set.unit_id : l->unit_id) & 0xFFFFFFu;
	c->talk_group = l->talk_group;
	if (tx && !l->listen_only && c->unit_id != 0 && c->talk_group != 0)
		c->flags |= P25_FOLLOW_TX;
	if (l->sys.options & P25_TSYS_NO_REG)
		c->flags |= P25_FOLLOW_NO_REG;
	c->ncc = l->ctl_count;
	for (uint8_t i = 0; i < l->ctl_count; i++)
		t->cc[i] = (p25_follow_cc_t){ .hz = l->ctl[i].rx_hz, .tx_hz = l->ctl[i].tx_hz, .chan = l->ctl[i].chan,
					      .site = l->ctl_site[i] };
	c->cc = t->cc;
	c->iden_set = l->iden_set;
	for (uint8_t i = 0; i < P25_FOLLOW_IDENS; i++)
		t->iden[i] = (p25_follow_iden_t){ .base_hz = l->iden[i].base_hz, .spacing_hz = l->iden[i].spacing_hz,
						  .tx_off_hz = l->iden[i].tx_offset_hz, .slots = l->iden[i].slots,
						  .tdma = l->iden[i].type == P25_IDEN_TDMA };
	c->iden = t->iden;
	c->hold_ms = (uint32_t)l->sys.hold_s * 1000u;	// 0: no hold
	// The channel's RX group list beside its talk group; roaming below the system's threshold, else the radio's
	c->ngroups = l->ngroups;
	memcpy(t->groups, l->groups, sizeof(t->groups));
	c->groups = t->groups;
	c->roam_dbm = l->sys.roam_dbm < 0 ? l->sys.roam_dbm : roam_dbm;	// 0 (or above): the radio's
	c->roam_hyst_db = roam_hyst;
	t->lock = false;
	t->level_new = false;
	t->roam_done = t->roam_seq;
	t->lock_done = t->lock_seq;
	c->phase2 = radio_p25_p2_able() == RADIO_P25_P2_NONE;
	t->nogo_kept = false;
	t->tdma_seen = 0;	// the follower's counts start again
	t->t_tdma = (uint16_t)((hal_millis() >> 6) - 0x8000u);	// no Phase 2 call skipped yet
	if (nogo_full)
		c->flags |= P25_FOLLOW_BLOCKED;
	for (uint8_t i = 0; i < c->ncc; i++)
		if (nogo_has(t->cc[i].hz))
			c->flags |= P25_FOLLOW_BLOCKED;

	memset(cfg, 0, sizeof(*cfg));
	cfg->silence = SILENCE;
	cfg->rx_nac = cfg->tx_nac = l->sys.cc_nac;
	cfg->unit_id = c->unit_id;
	talk_lc(&cfg->tx_lc, false, l->talk_group);
	cfg->trunk = true;
}

// A skipped Phase 2 call stays on the screen this long after its last grant, in t_tdma's 64 ms steps
#define RADIO_P25_PHASE2_STEPS	((3000 + 63) / 64)

uint8_t radio_p25_p2_able(void)
{
#if !CONFIG_P25_PHASE2
	return RADIO_P25_P2_NOT_BUILT;
#elif !P25_P2_RX
	return RADIO_P25_P2_MODEL;
#else
	if (board.air == NULL || (air_session_fit(board.air, &p25p2_air_mode) & AIR_FIT_RX) == 0)
		return RADIO_P25_P2_MODEL;
	return voice_play_can() ? RADIO_P25_P2_NONE : RADIO_P25_P2_NO_CODEC;
#endif
}

static void count(const p25_engine_view_t *ev);

#if P25_P2_RX
// ── The Phase 2 receiver's hooks (provider's task): the call's fields, its voice to the DMR side's voice path ──
static void p2_fields(p25_p2_t *p, const p25p2_call_t *c)
{
	p->src = c->have_src ? c->src : 0;
	p->dst = c->have_dst ? c->dst : 0;
	p->unit = c->have_dst && !c->group;
	p->enc = p25p2_call_encrypted(c);
	p->known = c->have_alg || c->have_svc;
}

static void p2_play(p25_p2_t *p)
{
	if (!p->tried && p->known && !p->enc) {
		p->tried = true;
		p->begun = voice_play_begin();
	}
}

static void p2_start(const p25p2_call_t *c, void *ctx)
{
	p25_p2_t *p = ctx;

	p2_fields(p, c);
	p2_play(p);
	p->active = true;
}

static void p2_update(const p25p2_call_t *c, void *ctx)
{
	p2_fields(ctx, c);
}

static void p2_voice(const uint8_t frame[P25P2_VOICE_BYTES], uint8_t errs, void *ctx)
{
	p25_p2_t *p = ctx;

	(void)errs;	// the voice path's FEC judges the frame again
	p2_play(p);
	if (p->begun)
		voice_play_frame(frame);
}

static void p2_end(p25p2_why_t why, void *ctx)
{
	p25_p2_t *p = ctx;

	if (p->begun)
		voice_play_end();
	p->tried = p->begun = false;
	p->active = false;
	// Only the channel's own word ends the follow: a lost signal is the voice-lost timer's to judge, and a new talker
	// (P25P2_WHY_NONE) holds the channel
	if (why == P25P2_WHY_END_PTT || why == P25P2_WHY_IDLE || why == P25P2_WHY_HANGTIME)
		p->ends++;
}

static void p2_why(p25p2_why_t why, void *ctx)
{
	((p25_p2_t *)ctx)->why = (uint8_t)why;
}

static const p25p2_sink_t p2_sink = { p2_start, p2_update, p2_voice, p2_end, p2_why, NULL };
static const air_session_ops_t p2_ops = { NULL, NULL };	// receive only

// Radio task: the Phase 1 engine and voice path stop for a Phase 2 voice channel (stopped already when coming from
// another: from_p2), the slot's receiver opens there with the system's identity (its scrambler's seed) as the control
// channel gave it. cfg: the engine's set-up, kept for its start after
static void p2_open(p25_mem_t *m, uint8_t slot, const p25_engine_cfg_t *cfg, bool from_p2)
{
	p25_p2_t *p = &m->p2;
	p25_engine_hooks_t hooks;
	const p25_follow_view_t *v = &tview.v;
	p25p2_sys_t sys = { v->wacn, v->sysid, v->nac };
	bool known = v->wacn <= 0xFFFFFu && v->sysid <= 0xFFFu && v->nac != 0 && v->nac != P25_NAC_ANY;

	if (from_p2) {
		hooks = p->hooks;
	} else {
		p25_engine_view_t ev;

		p25_engine_end(&m->eng);
		p25_engine_view(&m->eng, &ev);
		count(&ev);
		hooks = m->eng.hooks;
#if CONFIG_IMBE
		imbeVoiceEnd();
#endif
	}
	memset(p, 0, sizeof *p);	// (over the engine)
	p->cfg = *cfg;
	p->hooks = hooks;
	p25p2_rx_init(&p->rx, &p2_sink, p);
	p->rx.stats = p2_total;
	p->voice_seen = p2_total.voice;
	p25p2_rx_open(&p->rx, slot, known ? &sys : NULL);
	p->why = P25P2_WHY_NO_SIGNAL;
	voice_play_open();
	p2_on = true;
	if (!air_session_open(&p->session, board.air, &p25p2_air_mode, &p->rx, p->frame, NULL, P25P2_BURST_SYMS, &p2_ops,
			      p))
		stats.begin_fails++;	// nothing heard: the follower's voice-lost timer brings it back
}

// The receiver closes (no hook after), its counts go to ours
static void p2_close(p25_mem_t *m)
{
	p25_p2_t *p = &m->p2;

	air_session_close(&p->session);
	p25p2_rx_close(&p->rx);
	stats.rx_calls += (uint16_t)(p->rx.stats.calls - p2_total.calls);
	stats.voice += (uint16_t)(p->rx.stats.voice - p2_total.voice);
	stats.voice_bad += (uint16_t)(p->rx.stats.voice_bad - p2_total.voice_bad);
	p2_total = p->rx.stats;
	voice_play_close();
#ifdef HAL_VOCODER_LEND_BYTES
	size_t len;
	(void)board.vocoder->lend(&len);	// its decoder's state is P25's again: the vocoder builds it anew after
#endif
	p2_on = false;
}

// After it, off a Phase 2 channel: the Phase 1 voice path and engine start again as they were (cfg: with the new
// squelch)
static void p1_again(p25_mem_t *m, const p25_engine_cfg_t *cfg)
{
	p25_engine_hooks_t h = m->p2.hooks;	// (before the voice path's memory covers it)
	p25_engine_cfg_t c = *cfg;

#if CONFIG_IMBE
	imbeVoiceBegin(&m->voice, P25_VOICE_FRAMES, TX_FRAMES);
#endif
	if (!p25_engine_begin(&m->eng, board.air, &c, &h, NULL))
		stats.begin_fails++;
	memset(&call_base, 0, sizeof(call_base));
	memset(&air_base, 0, sizeof(air_base));
	rx_calls_base = tx_calls_base = filler_base = 0;
}

// Radio task, inside the follower: what the slot's receiver heard since the last look
static void p2_follow(p25_mem_t *m, uint32_t now)
{
	p25_p2_t *p = &m->p2;
	p25_follow_t *f = &m->trunk.f;
	uint16_t voice = *(volatile uint16_t *)&p->rx.stats.voice;	// every frame heard, encrypted ones too
	uint8_t ends = p->ends;

	if (voice != p->voice_seen) {
		p->voice_seen = voice;
		p25_follow_slot(f, P25_FOLLOW_SLOT_VOICE, p->src, now);
	}
	if (p->enc && !p->enc_seen) {
		p->enc_seen = true;
		p25_follow_slot(f, P25_FOLLOW_SLOT_ENC, 0, now);
	}
	if (ends != p->ends_seen) {
		p->ends_seen = ends;
		p25_follow_slot(f, P25_FOLLOW_SLOT_END, 0, now);
	}
}

// What keeps the slot silent, for the view
static uint8_t p2_reason(const p25_p2_t *p)
{
	if (p->enc || p->why == P25P2_WHY_ENCRYPTED)
		return RADIO_P25_P2_ENCRYPTED;
	if (p->why == P25P2_WHY_WEAK)
		return RADIO_P25_P2_WEAK;
	if (p->why == P25P2_WHY_NO_SEED)
		return RADIO_P25_P2_NO_SEED;
	return RADIO_P25_P2_FOLLOWING;
}
#endif

uint8_t radio_p25_p2_why(void)
{
	uint8_t why = radio_p25_p2_able();
#if P25_P2_RX
	p25_mem_t *m = mem;

	if (why == RADIO_P25_P2_NONE && p2_on && m != NULL)
		why = p2_reason(&m->p2);
#endif
	return why;
}

#if CONFIG_P25_PHASE2
const p25p2_stats_t *radio_p25_p2_stats(void)
{
#if P25_P2_RX
	p25_mem_t *m = mem;

	return p2_on && m != NULL ? &m->p2.rx.stats : &p2_total;
#else
	return NULL;
#endif
}
#endif

// Radio task: a retune the follower asked is carried out (the receiver, the engine's squelch for a group call, the
// engine told), then the follower is told and ticked. From begin and every tick
static void trunk_service(p25_mem_t *m)
{
	static const subtone_t no_tone = { TONE_NONE, 0 };
	p25_trunk_t *t = &m->trunk;
	uint32_t now = hal_millis();

#if P25_P2_RX
	// An engine that failed to reopen after a Phase 2 call tries again, or the control channel stays unheard
	if (!p2_on && !air_session_is_open(&m->eng.session)) {
		p25_engine_cfg_t c = m->eng.cfg;
		p25_engine_hooks_t h = m->eng.hooks;

		if (p25_engine_begin(&m->eng, board.air, &c, &h, NULL))
			p25_engine_retuned(&m->eng);
	}
#endif
	if (t->done != t->want) {
		uint8_t want = t->want;

		__atomic_signal_fence(__ATOMIC_SEQ_CST);
		uint32_t hz = t->hz;
		p25_engine_cfg_t c = *engine_cfg(m);

		c.rx_tgid = t->what == P25_FOLLOW_TUNE_GROUP || t->what == P25_FOLLOW_TUNE_TALK ? (uint16_t)t->id : 0u;
#if P25_P2_RX
		// A call on a two-slot carrier: its slot's receiver instead of the Phase 1 engine, opened after the tune
		uint8_t slot = t->what == P25_FOLLOW_TUNE_GROUP || t->what == P25_FOLLOW_TUNE_UNIT ? t->slot : 0xFF;
		bool was_p2 = p2_on;

		if (was_p2)
			p2_close(m);
#endif
		t->done = want;
		// A frequency the radio can't receive stays untuned: the follower hears nothing there and moves on
		if (hz != 0 && board_in_band(hz, false) && !radio_listen_band(hz)) {
			board.radio->rx(hz, RADIO_BW_12K5, &no_tone);
		} else {
			stats.trunk_untuned++;
		}
		stats.trunk_retunes++;
#if P25_P2_RX
		if (slot != 0xFF) {
			p2_open(m, slot, &c, was_p2);
		} else if (was_p2) {
			p1_again(m, &c);
		} else
#endif
		{
			p25_engine_set(&m->eng, &c);
			p25_engine_retuned(&m->eng);
		}
		t->owed = true;
	}
	if (!enter(&t->in_radio, &t->in_prov))
		return;
	if (t->owed) {
		t->owed = false;
		p25_follow_retuned(&t->f, now);
	}
	if (t->talk_end) {
		t->talk_end = false;
		p25_follow_talk_end(&t->f, now);
	}
	if (t->ptt_done != t->ptt_seq) {
		t->ptt_done = t->ptt_seq;
		p25_follow_ptt(&t->f, t->ptt, now);
	}
	if (t->level_new) {
		t->level_new = false;
		p25_follow_signal(&t->f, t->level, now);
	}
	if (t->lock_done != t->lock_seq) {
		t->lock_done = t->lock_seq;
		p25_follow_lock(&t->f, t->lock);
	}
	if (t->roam_done != t->roam_seq) {
		t->roam_done = t->roam_seq;
		p25_follow_roam_now(&t->f, now);
	}
#if P25_P2_RX
	if (p2_on)
		p2_follow(m, now);
#endif
	p25_follow_tick(&t->f, now);
	leave(&t->in_radio);
	// The copy other tasks read (radio_p25_trunk_view); the provider's task may be writing the follower's view, which
	// p25_follow_view waits out
	tview.seq++;
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	p25_follow_view(&t->f, &tview.v);
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	tview.seq++;
	if ((uint8_t)tview.v.tdma != t->tdma_seen) {
		t->tdma_seen = (uint8_t)tview.v.tdma;
		t->t_tdma = (uint16_t)(now >> 6);
	} else if ((uint16_t)((now >> 6) - t->t_tdma) >= RADIO_P25_PHASE2_STEPS) {
		// Expired: held half the range back, so the 16-bit stamp never wraps round to look recent (every 70 min)
		t->t_tdma = (uint16_t)((now >> 6) - 0x8000u);
	}
	if (tview.v.reg == P25_REG_BLOCKED && !t->nogo_kept)
		nogo_keep(t);
}

void radio_p25_trunk_view(radio_p25_trunk_view_t *out)
{
	uint8_t seq;

	do {
		seq = tview.seq;
		__atomic_signal_fence(__ATOMIC_SEQ_CST);
		out->v = tview.v;
		__atomic_signal_fence(__ATOMIC_SEQ_CST);
	} while ((seq & 1u) || seq != tview.seq);
	out->seq = seq;
	out->on = trunk;
	out->retunes = stats.trunk_retunes;
	out->untuned = stats.trunk_untuned;
	out->skips = stats.trunk_skips;
	out->tx = trunk && ttx;
	out->bursts = stats.trunk_bursts;
	out->burst_refused = stats.trunk_burst_refused;
}

bool radio_p25_trunk_tx(void)
{
	return radio_p25_trunked() && ttx;
}

uint8_t radio_p25_trunk_ptt(bool down)
{
	// By P25_TALK_*
	static const uint8_t WHY[] = { RADIO_TRUNK_WHY_NONE, RADIO_TRUNK_WHY_OFF, RADIO_TRUNK_WHY_NO_CC, RADIO_TRUNK_WHY_NOT_REG,
				       RADIO_TRUNK_WHY_BLOCKED };
	p25_trunk_t *t;
	uint8_t why = RADIO_TRUNK_WHY_OFF;

	if (!radio_p25_trunked())
		return why;
	t = &mem->trunk;
	if (down) {
		why = WHY[p25_follow_can_talk(&tview.v, t->cfg.flags)];
		twhy = why;
		if (why != RADIO_TRUNK_WHY_NONE)
			return why;
	}
	// The follower takes it at the radio task's next turn inside it (trunk_service)
	t->ptt = down;
	t->ptt_seq++;
	return RADIO_TRUNK_WHY_NONE;
}

uint8_t radio_p25_trunk_talk(uint32_t *hz)
{
	p25_trunk_t *t;

	if (!radio_p25_trunked())
		return RADIO_P25T_FAIL;
	t = &mem->trunk;
	if (t->ptt_done != t->ptt_seq)
		return RADIO_P25T_WAIT;		// PTT not yet with the follower
	switch (tview.v.req) {
	case P25_REQ_WAIT:
	case P25_REQ_QUEUED:
		return RADIO_P25T_WAIT;
	case P25_REQ_TALK:
		if (t->done != t->want || t->owed)
			return RADIO_P25T_WAIT;	// the receiver not yet on the voice channel
		*hz = tview.v.talk_hz;
		return RADIO_P25T_GO;
	case P25_REQ_DENIED:
		twhy = RADIO_TRUNK_WHY_DENIED;
		break;
	case P25_REQ_NO_CHAN:
		twhy = RADIO_TRUNK_WHY_NO_CHAN;
		break;
	case P25_REQ_TIMEOUT:
		twhy = RADIO_TRUNK_WHY_NO_ANSWER;
		break;
	default:
		// Not taken (the follower lost the control channel or the registration meanwhile, or blocked the system)
		twhy = tview.v.reg == P25_REG_BLOCKED ? RADIO_TRUNK_WHY_BLOCKED :
		       tview.v.state == P25_FOLLOW_HUNT ? RADIO_TRUNK_WHY_NO_CC : RADIO_TRUNK_WHY_NOT_REG;
		break;
	}
	return RADIO_P25T_FAIL;
}

void radio_p25_trunk_talk_end(void)
{
	if (radio_p25_trunked())
		mem->trunk.talk_end = true;
}

uint32_t radio_p25_trunk_burst_hz(void)
{
	p25_trunk_t *t;

	if (!radio_p25_trunked())
		return 0;
	t = &mem->trunk;
	return t->burst_done != t->burst_want ? t->burst_hz : 0;
}

// The NAC we send: the system's, or the one the control channel was heard on where the system's is any
static void trunk_tx_nac(p25_mem_t *m)
{
	if (m->eng.cfg.tx_nac == P25_NAC_ANY && tview.v.nac != 0 && tview.v.nac != P25_NAC_ANY) {
		p25_engine_cfg_t c = m->eng.cfg;

		c.tx_nac = tview.v.nac;
		p25_engine_set(&m->eng, &c);
	}
}

bool radio_p25_trunk_burst_start(void)
{
	p25_trunk_t *t;
	uint8_t want;

	if (!radio_p25_trunked())
		return false;
	t = &mem->trunk;
#if P25_P2_RX
	if (p2_on) {
		radio_p25_trunk_burst_drop();	// the Phase 1 engine is off on a Phase 2 voice channel
		return false;
	}
#endif
	want = t->burst_want;
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	trunk_tx_nac(mem);
	bool ok = p25_engine_tx_burst(&mem->eng, t->burst);
	t->burst_done = want;
	if (ok)
		stats.trunk_bursts++;
	else
		stats.trunk_burst_refused++;
	return ok;
}

void radio_p25_trunk_burst_drop(void)
{
	if (radio_p25_trunked()) {
		mem->trunk.burst_done = mem->trunk.burst_want;
		stats.trunk_burst_refused++;
	}
}
#endif

// radio_p25_begin's set-up up to a running engine. noinline: its locals (the engine's configuration and hooks) and
// what LTO folds into it (the codeplug load, the follower's set-up) are gone from the stack before radio_p25_begin
// carries out the follower's first tune, which goes down the deep RF retune path; the same reason mbe2400.c keeps
// quantize() out of its caller
static bool __attribute__((noinline)) engine_begin(const channel_t *ch, uint16_t number, uint32_t own_id)
{
	p25_engine_cfg_t cfg;
	static const p25_engine_hooks_t no_voice;
	const p25_engine_hooks_t *hooks = &no_voice;

	radio_p25_end();
	stats.begins++;
	mem = mem_get();
	if (mem == NULL || board.air == NULL || p25_engine_fit(board.air) == 0) {
		mem = NULL;
		stats.begin_fails++;
		return false;
	}
#if CONFIG_P25_TRUNK
	p25_engine_hooks_t th;

	trunk = ch->kind == CODEPLUG_KIND_P25_TRUNK;
	if (trunk) {
		// The codeplug's set-up goes where the voice path's memory will be: read and turned into the follower's
		// before that starts
		if (!p25_trunk_load(number, ch, &mem->load)) {
			trunk = false;
			mem = NULL;
			stats.begin_fails++;
			return false;
		}
		// A receive-only provider, or no voice codec: listen only (no registration, no voice requests)
		trunk_params(&mem->trunk, &mem->load,
			     CONFIG_IMBE && !ch->rx_only && (p25_engine_fit(board.air) & AIR_FIT_TX) != 0,
			     ch->accept_bad_crc, &cfg);
		ttx = (mem->trunk.cfg.flags & P25_FOLLOW_TX) != 0;
	} else
#endif
		radio_p25_params(ch, number, own_id, &cfg);
#if CONFIG_IMBE
	imbeVoiceBegin(&mem->voice, P25_VOICE_FRAMES, TX_FRAMES);	// a call plays once a whole LDU is queued
	hooks = &voice_hooks;
#endif
	conv_hz = ch->rx_hz;
#if CONFIG_P25_TRUNK
	if (trunk) {
		p25_trunk_t *t = &mem->trunk;

		th = *hooks;
		th.rx_unit = trunk_unit;
		th.rx_call = trunk_call;
		hooks = &th;
		t->want = t->done = 0;
		t->burst_want = t->burst_done = 0;
		t->ptt = t->talk_end = false;
		t->ptt_seq = t->ptt_done = 0;
		twhy = RADIO_TRUNK_WHY_NONE;
		t->owed = false;
		t->in_prov = t->in_radio = 0;
#if P25_P2_RX
		t->slot = 0xFF;
		p2_on = false;
#endif
		memset(&tview, 0, sizeof(tview));
		// Before the engine: its first unit may come at once. Its first tune is carried out below
		p25_follow_begin(&t->f, &t->cfg, &follow_hooks, t, hal_millis());
	}
#endif
	if (!p25_engine_begin(&mem->eng, board.air, &cfg, hooks, NULL)) {
#if CONFIG_P25_TRUNK
		if (trunk)
			p25_follow_end(&mem->trunk.f);
		trunk = false;
#endif
#if CONFIG_IMBE
		imbeVoiceEnd();
#endif
		mem = NULL;
		stats.begin_fails++;
		return false;
	}
	return true;
}

bool radio_p25_begin(const channel_t *ch, uint16_t number, uint32_t own_id)
{
	if (!engine_begin(ch, number, own_id))
		return false;
#if CONFIG_P25_TRUNK
	if (trunk)
		trunk_service(mem);
#endif
	memset(&call_base, 0, sizeof(call_base));
	memset(&air_base, 0, sizeof(air_base));
	rx_calls_base = tx_calls_base = filler_base = 0;
	return true;
}

// The engine's counters into ours; they restart with each engine, so ours add what moved since the last look
static void count(const p25_engine_view_t *ev)
{
	const p25_call_stats_t *c = &mem->eng.rx.stats;
	const air_session_stats_t *a = &mem->eng.session.stats;

	stats.rx_calls += ev->rx_calls - rx_calls_base;
	stats.tx_calls += ev->tx_calls - tx_calls_base;
	stats.tx_filler += ev->tx_filler - filler_base;
	rx_calls_base = ev->rx_calls;
	tx_calls_base = ev->tx_calls;
	filler_base = ev->tx_filler;

	stats.units += c->units - call_base.units;
	stats.voice += c->voice - call_base.voice;
	stats.voice_bad += c->voice_bad - call_base.voice_bad;
	stats.voice_bits += c->voice_bits - call_base.voice_bits;
	stats.lc_fail += c->lc_fail - call_base.lc_fail;
	stats.es_fail += c->es_fail - call_base.es_fail;
	stats.rx_chunks += a->rx_chunks - air_base.rx_chunks;
	stats.tx_underruns += a->tx_underruns - air_base.tx_underruns;
	stats.tx_syms += a->tx_syms - air_base.tx_syms;
	stats.tx_failed += a->tx_failed - air_base.tx_failed;
	call_base = *c;
	air_base = *a;
}

void radio_p25_end(void)
{
	p25_engine_view_t ev;

	if (mem == NULL) {
		return;
	}
#if P25_P2_RX
	if (p2_on) {
		p2_close(mem);	// (the engine stopped, and was counted, when the receiver opened)
	} else
#endif
	{
		p25_engine_end(&mem->eng);	// the provider calls nothing after its close
		p25_engine_view(&mem->eng, &ev);
		count(&ev);
	}
	if (!radio_p25_trunked())
		conv_keep();
#if CONFIG_P25_TRUNK
	if (trunk) {
		p25_follow_end(&mem->trunk.f);
		trunk = false;
		tview.seq++;
		tview.v.state = P25_FOLLOW_OFF;
		tview.seq++;
	}
#endif
#if CONFIG_IMBE
	imbeVoiceEnd();
#endif
	mem = NULL;			// the memory goes back (a lending vocoder rebuilds its state at its next call)
}

bool radio_p25_running(void)
{
	return mem != NULL;
}

void radio_p25_retuned(void)
{
	if (mem != NULL) {
#if P25_P2_RX
		if (p2_on) {
			air_session_retuned(&mem->p2.session);
			return;
		}
#endif
		p25_engine_retuned(&mem->eng);
	}
}

void radio_p25_apply(const channel_t *ch, uint16_t number, uint32_t own_id)
{
	p25_engine_cfg_t cfg;

	p25_engine_t *e = engine();

	if (e == NULL || radio_p25_trunked() || p25_engine_tx_state(e) != AIR_TX_IDLE) {
		return;		// (a trunked channel's parameters are its system's, and the follower sets the squelch)
	}
	radio_p25_params(ch, number, own_id, &cfg);
	p25_engine_set(e, &cfg);
}

// What the screen shows of the parameters: the NAC heard and what PTT calls. Those in force while the engine runs (a
// stored channel's own), else the settings
static void settings_view(radio_p25_view_t *n)
{
	radio_p25_settings_t s = set;

	if (mem != NULL)
		cfg_settings(engine_cfg(mem), &s);
	n->rx_nac = s.rx_nac;
	n->talk = s.tx_dst;
	if (s.unit_call)
		n->flags |= RADIO_P25_TALK_UNIT;
}

bool radio_p25_poll(radio_p25_view_t *v)
{
	p25_engine_view_t ev;
	radio_p25_view_t n;

	if (mem == NULL) {
		n = *v;		// the last call heard stays
		n.flags = 0;
		n.tx = AIR_TX_IDLE;
		n.trunk = RADIO_P25_TRUNK_OFF;
		n.p2 = RADIO_P25_P2_NONE;
		n.rfss = n.site = 0xFF;
		settings_view(&n);
		bool changed = memcmp(&n, v, sizeof(n)) != 0;
		*v = n;
		return changed;
	}
#if CONFIG_P25_TRUNK
	if (trunk)
		trunk_service(mem);
#endif
#if CONFIG_IMBE
	imbeVoicePoll();
#endif
	memset(&ev, 0, sizeof(ev));
	ev.tx = AIR_TX_IDLE;
	if (!P2_ON) {
		p25_engine_view(&mem->eng, &ev);
		count(&ev);
	}
	memset(&n, 0, sizeof(n));
	n.flags = RADIO_P25_ON;
	n.rfss = n.site = 0xFF;
	n.tx = ev.tx;
#if P25_P2_RX
	if (p2_on) {
		// The slot's call as its receiver has it, on the control channel's NAC
		const p25_p2_t *p = &mem->p2;

		if (p->active) {
			n.flags |= RADIO_P25_RX;
			if (p->begun && !p->enc)
				n.flags |= RADIO_P25_PLAYED;
		}
		if (p->enc)
			n.flags |= RADIO_P25_ENC;
		if (p->unit)
			n.flags |= RADIO_P25_UNIT;
		n.nac = tview.v.nac;
		// A field the slot hasn't given yet (abbreviated messages come late): the grant's
		n.src = p->src != 0 ? p->src : tview.v.src;
		n.dst = p->dst != 0 ? p->dst : tview.v.unit_call ? tview.v.dst : tview.v.tg;
		if (p->dst == 0 && tview.v.unit_call)
			n.flags |= RADIO_P25_UNIT;
		n.p2 = p2_reason(p);
	} else
#endif
	{
		if (ev.rx_active) {
			n.flags |= RADIO_P25_RX;
			if (ev.rx_played)
				n.flags |= RADIO_P25_PLAYED;
		}
		if (ev.rx.have_alg && ev.rx.algid != P25_ALGID_CLEAR)
			n.flags |= RADIO_P25_ENC;
		if (ev.rx.late)
			n.flags |= RADIO_P25_LATE;
		bool unit = ev.rx.have_lc && ev.rx.lc.lcf == P25_LCF_UNIT;
		if (unit)
			n.flags |= RADIO_P25_UNIT;
		n.nac = ev.rx.nac;
		n.src = ev.rx.have_lc ? ev.rx.lc.src : 0;
		n.dst = unit ? ev.rx.lc.dst : ev.rx.lc.tgid;
	}
#if CONFIG_P25_TRUNK
	if (trunk) {
		n.trunk = tview.v.state;
		if (ttx)
			n.flags |= RADIO_P25_TRUNK_TX;
		n.treg = tview.v.reg;
		n.treq = tview.v.req;
		// The site is the one heard on the control channel held: none while hunting, kept on a voice channel
		if (n.trunk != RADIO_P25_TRUNK_HUNT) {
			n.rfss = tview.v.rfss;
			n.site = tview.v.site;
		}
		n.troam = (uint8_t)((tview.v.roam_locked ? RADIO_P25_ROAM_LOCKED : 0) |
				    (tview.v.roam_weak ? RADIO_P25_ROAM_WEAK : 0) |
				    (mem->trunk.cfg.ncc + tview.v.learned >= 2 ? RADIO_P25_ROAM_SITES : 0));
		n.troam_dbm = tview.v.roam_dbm;
		n.twhy = twhy;
		// Grants and updates of a Phase 2 call repeat while it lasts: the notice stays that long, then a moment. Not
		// the view's last refusal: another wanted call refused for another reason would make the notice flicker
		if (n.trunk == RADIO_P25_TRUNK_CONTROL &&
		    (uint16_t)((hal_millis() >> 6) - mem->trunk.t_tdma) < RADIO_P25_PHASE2_STEPS) {
			uint8_t why = radio_p25_p2_able();	// asked again, not kept: no RAM for it

			n.p2 = why != RADIO_P25_P2_NONE ? why : RADIO_P25_P2_NOT_BUILT;
		}
		// On the voice channel before the call's fields are in: the grant's
		if (n.trunk == RADIO_P25_TRUNK_VOICE && (n.flags & RADIO_P25_RX) == 0) {
			n.dst = tview.v.unit_call ? tview.v.dst : tview.v.tg;
			if (tview.v.unit_call)
				n.flags |= RADIO_P25_UNIT;
		}
	}
#endif
	settings_view(&n);
	bool changed = memcmp(&n, v, sizeof(n)) != 0;
	*v = n;
	return changed;
}

// The voice path encodes the mic from the header on, so the first voice frames are ready when the engine asks
static void voice_tx(bool on)
{
#if CONFIG_IMBE
	imbeVoiceTx(on);
#else
	(void)on;
#endif
}

void radio_p25_roam_cfg(int8_t dbm, uint8_t hyst_db)
{
#if CONFIG_P25_TRUNK
	roam_dbm = dbm < 0 ? dbm : -105;
	roam_hyst = hyst_db;
#else
	(void)dbm;
	(void)hyst_db;
#endif
}

void radio_p25_level(int16_t dbm)
{
#if CONFIG_P25_TRUNK
	if (mem == NULL || !trunk)
		return;
	mem->trunk.level = dbm;
	mem->trunk.level_new = true;
#else
	(void)dbm;
#endif
}

bool radio_p25_trunk_roam(uint8_t cmd)
{
#if CONFIG_P25_TRUNK
	if (mem == NULL || !trunk)
		return false;
	p25_trunk_t *t = &mem->trunk;
	switch (cmd) {
	case RROAM_NOW: {
		// What the follower will take: on a control channel with another site, nothing in hand (the view's copy)
		bool can = tview.v.state == P25_FOLLOW_CONTROL && (t->cfg.ncc + tview.v.learned) >= 2 &&
			   tview.v.req != P25_REQ_WAIT && tview.v.req != P25_REQ_QUEUED && tview.v.req != P25_REQ_TALK;
		if (can) {
			t->lock = false;	// roam now ends a lock (the follower's too)
			t->roam_seq++;
		}
		return can;
	}
	case RROAM_LOCK:
	case RROAM_UNLOCK:
	case RROAM_LOCK_TOGGLE:
		t->lock = cmd == RROAM_LOCK || (cmd == RROAM_LOCK_TOGGLE && !t->lock);
		t->lock_seq++;
		return true;
	default:
		return false;
	}
#else
	(void)cmd;
	return false;
#endif
}

void radio_p25_trunk_monitor(bool on)
{
#if CONFIG_P25_TRUNK
	trunk_mon = on;
	if (mem == NULL || !trunk)
		return;
	// The follower reads the flags at each grant: a call already followed plays to its end. One byte, so a read from
	// the other task sees the old flags or the new
	uint8_t flags = mem->trunk.cfg.flags;
	if (trunk_all || on)
		flags |= P25_FOLLOW_ALL_GROUPS;
	else
		flags &= (uint8_t)~P25_FOLLOW_ALL_GROUPS;
	__atomic_store_n(&mem->trunk.cfg.flags, flags, __ATOMIC_RELAXED);
#else
	(void)on;
#endif
}

bool radio_p25_trunked(void)
{
#if CONFIG_P25_TRUNK
	return mem != NULL && trunk;
#else
	return false;
#endif
}

bool radio_p25_tx_prepare(void)
{
	if (engine() == NULL) {
		return false;
	}
#if CONFIG_P25_TRUNK
	// On a trunked channel only on the voice channel granted to us
	if (trunk) {
		if (tview.v.req != P25_REQ_TALK || tview.v.reg == P25_REG_BLOCKED) {
			return false;
		}
		trunk_tx_nac(mem);
	}
#endif
	if (!p25_engine_tx_prepare(&mem->eng)) {
		return false;
	}
	voice_tx(true);
	modem_pcm_tx(true);
	return true;
}

bool radio_p25_tx_go(void)
{
	p25_engine_t *e = engine();

	return e != NULL && p25_engine_tx_go(e);
}

void radio_p25_tx_stop(void)
{
	p25_engine_t *e = engine();

	if (e != NULL) {
		voice_tx(false);	// the engine fills the LDU on air with silence
		p25_engine_tx_stop(e);
	}
}

void radio_p25_tx_abort(void)
{
	p25_engine_t *e = engine();

	if (e != NULL) {
		voice_tx(false);
		p25_engine_tx_abort(e);
	}
}

uint8_t radio_p25_tx_state(void)
{
	p25_engine_t *e = engine();

	return e != NULL ? (uint8_t)p25_engine_tx_state(e) : (uint8_t)AIR_TX_IDLE;
}

void radio_p25_tx_clear(void)
{
	p25_engine_t *e = engine();

	if (e != NULL) {
		voice_tx(false);
		p25_engine_tx_clear(e);
		modem_pcm_tx(false);	// the engine is off the air: the board's tx_off has run
	}
}

static bool p25_tx_failed(void)
{
	p25_engine_t *e = engine();

	return e != NULL && p25_engine_tx_failed(e);
}

const radio_air_ops_t radio_p25_air = {
	radio_p25_running, p25_no_tx, radio_p25_tx_prepare, radio_p25_tx_go, radio_p25_tx_stop, radio_p25_tx_abort,
	radio_p25_tx_state, radio_p25_tx_clear, p25_tx_failed,
};

#ifndef HAL_VOCODER_LEND_BYTES
void *radio_p25_idle_mem(size_t *len)
{
	*len = sizeof(own_mem);
	return mem == NULL ? &own_mem : NULL;
}
#endif

void radio_p25_stats(radio_p25_stats_t *out)
{
	*out = stats;
}

void radio_p25_reset_stats(void)
{
	memset(&stats, 0, sizeof(stats));
}

#endif	// CONFIG_P25
