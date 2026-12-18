// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// YSF on a channel, the radio core's side (radio_ysf.h)
#include "config.h"
#if CONFIG_YSF	// the whole file
#include <stddef.h>
#include <string.h>
#include "board.h"
#include "hal_time.h"
#include "radio/radio_ysf.h"
#include "radio/radio_bands.h"
#include "ysf/ysf_engine.h"
#include "ysf/ysf_codeplug.h"
#include "ysf/ysf_id.h"
#include "codeplug/codeplug_modes.h"
#include "dmr/ambe/ambeVoice.h"
#if CONFIG_YSF_VW_MODEM_PCM
#include "radio/radio_p25.h"
#endif
#include "dmr/call/dmr_call.h"
#include "dmr/call/dmr_lc.h"
#include "imbe/imbeVoice.h"
#if !CONFIG_IMBE
// VW's voice path is in every YSF build (features.mk turns CONFIG_IMBE on with YSF where the board has a PCM path or the
// modem's stream): a board with neither builds YSF off
#error "CONFIG_YSF needs CONFIG_IMBE: this board has no PCM path for the full-rate voice"
#endif
#include "position/position.h"
#if CONFIG_APRS_RX
#include "aprs/aprs.h"
#endif

// The voice frame YSF hands on is the one the DMR side's voice path takes and gives (ysf.h)
_Static_assert(YSF_VOICE_BYTES == DMR_AMBE_FRAME_BYTES, "one voice frame size");
_Static_assert(YSF_VW_BYTES == IMBE_BYTES && FEC_IMBE_ERRS(11, 2, 1) == IMBE_ERRS(11, 2, 1), "one full-rate frame and error byte");
_Static_assert(sizeof(imbe_voice_mem_t) <= HAL_VOCODER_LEND_MIN, "VW does not fit the memory the vocoder lends");
_Static_assert(RADIO_YSF_RID_LEN == YSF_RID_LEN && RADIO_YSF_CALL_LEN == YSF_CS_LEN, "one field size");


static radio_ysf_settings_t set;
// Rooms: the command armed for the next transmission, and the node's last reply as published (the provider's task
// writes it, any task reads it: wx_seq odd while it writes). The room list itself stays in the engine's parser
// (ysf_wx_rx_t.out): it goes with the engine, as the page needs the YSF channel anyway
static uint8_t wx_buf[YSF_WX_CMD_MAX], wx_len, wx_cmd = YSF_WX_NONE;
static uint32_t wx_arg;
static uint8_t wx_num;			// the commands' sequence byte, +1 a command (ysf.md 9.2)
// The DG-ID the node's last status gave (YSF_WX_DGID_NONE: none yet): the commands go on it from there on when the
// channel sends DG-ID 0. Written by the provider's task, read by the radio task: one byte
static volatile uint8_t wx_dgid = YSF_WX_DGID_NONE;
static uint16_t wx_first = 1;		// the first entry of the list asked for last: rooms_first once its answer is here
static radio_ysf_wx_t wx_state = { .asked_cmd = YSF_WX_NONE };
static volatile uint8_t wx_seq;
// This radio's RID and where it came from: worked out on the radio task only (init, and again at each begin while
// it is the fallback, which follows the codeplug); other tasks copy it under rid_seq (odd while it is written)
static char rid[RADIO_YSF_RID_LEN + 1];
static bool rid_weak;
static volatile uint8_t rid_seq;
static ysf_engine_t *eng;		// while running
#if CONFIG_YSF_VW_MODEM_PCM
static radio_ysf_vw_mem_t *vw_own;	// while running with VW on the modem's stream: eng is in it
static bool vw_pcm_tx;			// its microphone feeds this transmission
#endif
static radio_ysf_stats_t stats;
static ysf_call_stats_t call_base;	// the call layer's counters already counted (they restart with the engine)
static radio_air_counts_t air_base;	// the same for the engine's and the session's

static void rid_update(void)
{
	hal_chip_t chip;
	char r[RADIO_YSF_RID_LEN + 1];
	bool have = board.system != NULL && board.system->chip != NULL && board.system->chip(&chip) &&
		    ysf_uid_usable(chip.uid);

	if (have) {
		ysf_rid_from_uid(chip.uid, r);
	} else {
		char name[CODEPLUG_NAME_LEN + 1];

		codeplug_radio_name(name);
		ysf_rid_fallback(codeplug_dmr_id(), name, r);
	}
	rid_seq++;
	memcpy(rid, r, sizeof rid);
	rid_weak = !have;
	rid_seq++;
}

void radio_ysf_init(void)
{
	memset(&set, 0, sizeof set);
	eng = NULL;
	rid_update();		// the chip's ID now; a fallback is worked out again at each begin, once the codeplug is read
}

void radio_ysf_settings(radio_ysf_settings_t *out)
{
	*out = set;
}

void radio_ysf_set_settings(const radio_ysf_settings_t *s)
{
	set = *s;
	if (set.tx_dgid > RADIO_YSF_DGID_MAX)
		set.tx_dgid = 0;
	if (set.rx_dgid > RADIO_YSF_DGID_MAX)
		set.rx_dgid = 0;
	if (set.temp_tx_dgid > RADIO_YSF_DGID_MAX || set.temp_rx_dgid > RADIO_YSF_DGID_MAX)
		set.temp_chan = 0;
}

void radio_ysf_channel(uint16_t number)
{
	if (number != set.temp_chan)
		set.temp_chan = 0;
}

uint32_t radio_ysf_fit(void)
{
	return board.air != NULL ? ysf_engine_fit(board.air) : 0;
}

bool radio_ysf_fits(void)
{
	return (radio_ysf_fit() & (AIR_FIT_RX | AIR_FIT_TX)) != 0;
}

bool radio_ysf_take(channel_t *ch)
{
	if (ch->kind != CODEPLUG_KIND_YSF || !radio_ysf_fits() || radio_listen_band(ch->rx_hz))
		return false;
	ch->mode = RADIO_MODE_YSF;
	ch->bw = RADIO_BW_12K5;
	return true;
}

static bool vocoder_lends(void)
{
	return board.vocoder != NULL && board.vocoder->lend != NULL;
}

// VW in memory of our own, on the DMR modem's PCM stream: a vocoder that lends none, and a modem that carries the
// microphone and the speaker (P25's stream, radio_p25_modem_pcm)
static bool vw_on_modem(void)
{
#if CONFIG_YSF_VW_MODEM_PCM
	return !vocoder_lends() && radio_p25_modem_pcm();
#else
	return false;
#endif
}

// The board's vocoder lends VW its memory (hal_vocoder_t.lend), or VW has its own on the modem's stream
bool radio_ysf_vw_can(void)
{
	return vocoder_lends() || vw_on_modem();
}

// ── Who we are on air ──
// The RID: from the MCU's unique ID, the one source that differs from radio to radio by construction. Only a board
// without one falls back to the DMR ID and callsign, which a copied codeplug would share: the view says so
// (RADIO_YSF_RID_WEAK) and the screen that shows the RID marks it. Worked out at first use and, for the fallback, at
// each engine start (it follows a codeplug change); read by any task


void radio_ysf_rid(char out[RADIO_YSF_RID_LEN + 1], bool *weak)
{
	uint8_t s;
	bool w;

	do {
		s = rid_seq;
		memcpy(out, rid, sizeof rid);
		w = rid_weak;
	} while ((s & 1) || s != rid_seq);
	if (weak)
		*weak = w;
}

void radio_ysf_callsign(char out[RADIO_YSF_CALL_LEN + 1])
{
	ysf_radio_t r;

	// Only the one set for YSF: a radio name is a label, and a callsign guessed from it would go on air unasked
	ysf_radio_load(&r);
	memcpy(out, r.callsign, sizeof r.callsign);
}

// The engine's configuration for channel ch at number (0: the VFO): a live stored YSF channel's tag gives the
// DG-IDs (or the quick settings' DG-ID for it, for now), else the settings
static void params(const channel_t *ch, uint16_t number, ysf_engine_cfg_t *c)
{
	ysf_chan_t yc;
	bool weak;

	memset(c, 0, sizeof *c);
	c->silence = dmr_ambe_silence;
	c->silence_vw = imbe_silence;
	if (number != 0 && number == set.temp_chan) {
		c->rx_dgid = set.temp_rx_dgid;
		c->tx.dgid = set.temp_tx_dgid;
		c->tx.vw = set.temp_tx_vw;
	} else if (number != 0 && ysf_chan_load(number, ch, &yc)) {
		c->rx_dgid = yc.rx_dgid;
		c->tx.dgid = yc.tx_dgid;
		c->tx.vw = yc.tx_vw;
	} else {
		c->rx_dgid = set.rx_dgid;
		c->tx.dgid = set.tx_dgid;
		c->tx.vw = set.tx_vw;
	}
	if (!radio_ysf_vw_can())
		c->tx.vw = false;
	c->tx.mr = YSF_MR_DIRECT;
	radio_ysf_callsign(c->tx.callsign);
	radio_ysf_rid(c->tx.radio_id, &weak);
	c->tx_inhibit = c->tx.callsign[0] == '\0';
}

// ── Voice ──
// DN's frames go to and from the DMR side's voice path (ambeVoice.h), as radio_nxdn.c's, VW's to and from the full-rate
// one (imbeVoice.h). Each wants the one PCM stream, and the full-rate one runs in the DMR vocoder's memory, so one is on
// at a time: the radio task hands the stream over (path_set), for a call when its header says which it is (its voice
// comes a frame, 100 ms, later), or at PTT. The provider's task feeds only the path that is on
enum { PATH_NONE, PATH_DN, PATH_VW };
static volatile uint8_t path;		// radio task writes: the path on
static volatile uint8_t path_want;	// provider's task writes: the call being played wants it; PATH_NONE: no call
static volatile bool path_feeding;	// the provider's task is inside the path
static uint8_t fed;			// provider's task: the path this call was begun on
static uint32_t path_waits;		// provider's task
#define PATH_PTT_MS	200u		// PTT: far longer than the provider's task is ever in a path. Only a stuck one gets there
#define VW_PRIME	YSF_VCH_PER_FRAME	// a frame's voice is queued before a call plays

static void *vw_mem(void)
{
	size_t len = 0;
	void *m = vocoder_lends() ? board.vocoder->lend(&len) : NULL;

#if CONFIG_YSF_VW_MODEM_PCM
	if (m == NULL && vw_own != NULL) {
		m = &vw_own->vw;
		len = sizeof vw_own->vw;
	}
#endif

	return m != NULL && len >= sizeof(imbe_voice_mem_t) && ((uintptr_t)m & 7u) == 0 ? m : NULL;
}

// Radio task. What is received is kept out from here on; the provider's task may still be inside a path: up to wait_ms
// for it to be out. False: it isn't (the next tick), or this board can't
static bool path_set(uint8_t to, uint8_t wait_ms)
{
	uint8_t was = path;
	void *m = NULL;

	if (was == to)
		return true;
	path = PATH_NONE;
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	while (path_feeding) {
		if (wait_ms-- == 0) {
			path = was;
			return false;
		}
		hal_delay_ms(1);
	}
	if (was == PATH_VW) {
		imbeVoiceEnd();
#if CONFIG_YSF_VW_MODEM_PCM
		radio_p25_modem_pcm_lend(NULL);	// the stream stopped: its block goes back with the engine
#endif
	} else if (was == PATH_DN)
		radio_air_voice_close();
	if (to == PATH_VW) {
		m = vw_mem();		// after the stop: the vocoder is idle, and rebuilds its state at its next call
		if (m == NULL) {
			radio_air_voice_open();
			path = PATH_DN;
			return false;
		}
#if CONFIG_YSF_VW_MODEM_PCM
		if (vw_own != NULL)
			radio_p25_modem_pcm_lend(vw_own->pcm);	// before the start, which opens the stream on it
#endif
		imbeVoiceBegin(m, VW_PRIME, IMBE_VOICE_TX_QUEUE);
		imbeVoiceStart();
	} else if (to == PATH_DN) {
		radio_air_voice_open();
	}
	if (was != PATH_NONE && to != PATH_NONE)
		stats.voice_switches++;
	path = to;
	return true;
}

// Provider's task: the call's next step goes to path p, begun there if it isn't. False: p isn't on
static bool feed_enter(uint8_t p)
{
	path_feeding = true;
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	if (path != p) {
		path_feeding = false;
		fed = PATH_NONE;
		return false;
	}
	if (fed != p) {
		fed = p;
		if (p == PATH_VW)
			imbeVoiceRxStart();
		else
			radio_air_voice_rx_start();
	}
	return true;
}

static void feed_leave(void)
{
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	path_feeding = false;
}

static void feed_end(void)
{
	uint8_t p = fed;

	if (p != PATH_NONE && feed_enter(p)) {
		if (p == PATH_VW)
			imbeVoiceRxEnd();
		else
			radio_air_voice_rx_end();
		feed_leave();
	}
	fed = PATH_NONE;
}

static void v_kind(const ysf_call_t *c, bool start)
{
	uint8_t p = c->dt == YSF_DT_VW ? PATH_VW : PATH_DN;

	if (!start && p == path_want)
		return;
	feed_end();		// a call that changed its kind, or whose end was not heard
	path_want = p;
	if (feed_enter(p))
		feed_leave();
}

static void v_start(const ysf_call_t *c, void *ctx) { (void)ctx; v_kind(c, true); }
static void v_update(const ysf_call_t *c, void *ctx) { (void)ctx; v_kind(c, false); }

static void v_voice(const uint8_t v[YSF_VOICE_BYTES], void *ctx)
{
	(void)ctx;
	if (!feed_enter(PATH_DN)) {
		path_waits++;
		return;
	}
	radio_air_voice_rx_frame(v);
	feed_leave();
}

static void v_vw(const uint8_t v[YSF_VW_BYTES], uint8_t errs, void *ctx)
{
	(void)ctx;
	if (!feed_enter(PATH_VW)) {
		path_waits++;
		return;
	}
	imbeVoiceRxFrame(v, errs);
	feed_leave();
}

static void v_end(void *ctx)
{
	(void)ctx;
	path_want = PATH_NONE;
	feed_end();
}

// (the path doesn't change while we transmit: path_poll)
static bool v_tx(uint8_t *v, void *ctx)
{
	(void)ctx;
	return path == PATH_VW ? imbeVoiceTxNext(v) : radio_air_voice_tx_next(v);
}

static void voice_tx(bool on)
{
	if (path == PATH_VW) {
		imbeVoiceTx(on);
		// A room command's modem encoder runs whatever the path (ysf_tx_prepare)
		if (!on && radio_air_voice_modem())
			radio_air_voice_tx(false);
	} else {
		radio_air_voice_tx(on);
	}
}

// Radio task, every tick: the stream to the path the call heard wants. Never while we transmit
static void path_poll(void)
{
	uint8_t w = path_want;

	if (w != PATH_NONE && w != path && ysf_engine_tx_state(eng) == AIR_TX_IDLE)
		(void)path_set(w, 0);
	if (path == PATH_VW)
		imbeVoicePoll();	// a stream that did not start is started again
}

// A node's reply: published for the screens. A list keeps the page asked for as its first entry
static void v_wx(const ysf_wx_t *w, void *ctx)
{
	(void)ctx;
	wx_seq++;
	if (w->kind == YSF_WX_ALL) {
		// Whole: shown from here on, and kept until another is asked for
		wx_state.rooms_first = wx_first;
		eng->rx.wx.list_torn = false;
		eng->rx.wx.list_keep = true;
		// A search's result by what was asked: nodes mark it differently ([5] or [22] of the reply)
		wx_state.search = wx_state.asked_cmd == YSF_WX_SEARCH;
		wx_state.rooms = w->rooms;
		wx_state.rooms_total = w->rooms_total;
		// A page past the node's count holds only what the count leaves (a node may pad the page)
		if (w->rooms_total >= wx_state.rooms_first &&
		    wx_state.rooms > w->rooms_total - wx_state.rooms_first + 1u)
			wx_state.rooms = (uint8_t)(w->rooms_total - wx_state.rooms_first + 1u);
	}
	// The parser keeps the node and room of the last replies, and drops them when another node answers
	wx_state.connected = w->connected;
	memcpy(wx_state.node_name, w->node_name, sizeof wx_state.node_name);
	memcpy(wx_state.room_id, w->room_id, sizeof wx_state.room_id);
	memcpy(wx_state.room_name, w->room_name, sizeof wx_state.room_name);
	memcpy(wx_state.node_call, w->node_call, sizeof wx_state.node_call);
	wx_state.kind = w->kind;
	// A status says the node's DG-ID; a list from another node drops the one kept
	if (w->kind == YSF_WX_DX || w->node_dgid == YSF_WX_DGID_NONE)
		wx_dgid = w->node_dgid;
	wx_state.serial++;
	wx_seq++;
}

static const ysf_engine_hooks_t voice_hooks = { v_start, v_update, v_voice, v_vw, v_end, v_tx, v_wx };
// A board whose vocoder lends no memory: VW calls show, and don't play
static const ysf_engine_hooks_t dn_hooks = { v_start, v_update, v_voice, NULL, v_end, v_tx, v_wx };

bool radio_ysf_wx_arm(uint8_t cmd, uint32_t arg, const char *text)
{
	wx_len = ysf_wx_command(cmd, wx_num, arg, text, wx_buf);
	wx_cmd = wx_len ? cmd : YSF_WX_NONE;
	if (wx_len)
		wx_num = (uint8_t)(wx_num >= YSF_WX_SEQ_MAX ? 0 : wx_num + 1);
	wx_arg = arg;
	return wx_len != 0;
}

void radio_ysf_wx_disarm(void)
{
	wx_cmd = YSF_WX_NONE;
}

void radio_ysf_wx(radio_ysf_wx_t *out)
{
	uint8_t s;

	do {
		const ysf_engine_t *e = eng;

		s = wx_seq;
		*out = wx_state;
		if (e != NULL && e->rx.wx.list_torn)
			out->rooms = 0;		// a list is coming in over the one held
	} while ((s & 1) || s != wx_seq);
}

bool radio_ysf_wx_room(uint8_t i, ysf_wx_room_t *out)
{
	uint8_t s;
	bool ok;

	do {
		const ysf_engine_t *e = eng;

		s = wx_seq;
		ok = e != NULL && i < wx_state.rooms;
		if (ok)
			*out = e->rx.wx.out.room[i];
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
		if (ok && e->rx.wx.list_torn)
			ok = false;
	} while ((s & 1) || s != wx_seq);
	return ok;
}

// The parser's bytes as they come in (the provider's task appends them): read again until pos and end held still
// across the copy, so the length, the bytes and the end marker are of one moment. A few tries, then the last one
uint16_t radio_ysf_wx_raw(uint8_t out[YSF_WX_HDR], uint16_t *end)
{
	const ysf_engine_t *e = eng;
	uint16_t pos = 0;

	*end = 0;
	if (e == NULL)
		return 0;
	for (int tries = 0; tries < 4; tries++) {
		pos = __atomic_load_n(&e->rx.wx.pos, __ATOMIC_ACQUIRE);
		*end = __atomic_load_n(&e->rx.wx.end, __ATOMIC_ACQUIRE);
		memcpy(out, e->rx.wx.hdr, pos < YSF_WX_HDR ? pos : YSF_WX_HDR);
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		if (__atomic_load_n(&e->rx.wx.pos, __ATOMIC_RELAXED) == pos &&
		    __atomic_load_n(&e->rx.wx.end, __ATOMIC_RELAXED) == *end)
			break;
	}
	return pos;
}

bool radio_ysf_speaker_path(void)
{
#if CONFIG_YSF_VW_MODEM_PCM
	if (vw_own != NULL && path == PATH_VW)
		return true;
#endif
	return radio_air_voice_modem();
}

// VW plays and is sent: memory lent, or ours on the modem's stream (vw_own, held while running)
static bool vw_ready(void)
{
#if CONFIG_YSF_VW_MODEM_PCM
	if (vw_on_modem())
		return vw_own != NULL;
#endif
	return vocoder_lends();
}

static void vw_forget(void)
{
#if CONFIG_YSF_VW_MODEM_PCM
	vw_own = NULL;
	vw_pcm_tx = false;
#endif
}

bool radio_ysf_begin(const channel_t *ch, uint16_t number)
{
	ysf_engine_cfg_t cfg;

	radio_ysf_end();
	stats.begins++;
	if (rid_weak)
		rid_update();	// the fallback follows the codeplug
	params(ch, number, &cfg);
	wx_dgid = YSF_WX_DGID_NONE;	// another channel: another node, maybe
#if CONFIG_YSF_VW_MODEM_PCM
	vw_own = vw_on_modem() ? radio_air_engine_get(sizeof(radio_ysf_vw_mem_t)) : NULL;
	eng = vw_own != NULL ? &vw_own->eng : radio_air_engine_get(sizeof(ysf_engine_t));
#else
	eng = radio_air_engine_get(sizeof(ysf_engine_t));
#endif
	if (eng == NULL || board.air == NULL || ysf_engine_fit(board.air) == 0) {
		eng = NULL;
		vw_forget();
		stats.begin_fails++;
		return false;
	}
	path_want = fed = PATH_NONE;
	path_feeding = false;
	(void)path_set(PATH_DN, 0);
	if (!ysf_engine_begin(eng, board.air, &cfg, vw_ready() ? &voice_hooks : &dn_hooks, NULL)) {
		(void)path_set(PATH_NONE, 0);
		eng = NULL;
		vw_forget();
		stats.begin_fails++;
		return false;
	}
	memset(&call_base, 0, sizeof call_base);
	memset(&air_base, 0, sizeof air_base);
	return true;
}

void radio_ysf_end(void)
{
	if (eng == NULL)
		return;
	wx_seq++;
	wx_state.rooms = 0;	// the list lived in the engine
	wx_seq++;
	ysf_engine_end(eng);	// the provider calls nothing after its close
	path_feeding = false;
	(void)path_set(PATH_NONE, 0);
	eng = NULL;
	vw_forget();
}

bool radio_ysf_running(void)
{
	return eng != NULL;
}

void radio_ysf_retuned(void)
{
	if (eng != NULL)
		ysf_engine_retuned(eng);
}

void radio_ysf_apply(const channel_t *ch, uint16_t number)
{
	ysf_engine_cfg_t cfg;

	if (eng == NULL || ysf_engine_tx_state(eng) != AIR_TX_IDLE)
		return;
	params(ch, number, &cfg);
	ysf_engine_set(eng, &cfg);
}

static void count(const ysf_engine_view_t *ev)
{
	const ysf_call_stats_t *c = &eng->rx.stats;

	radio_air_count(&stats.air, &air_base, ev->rx_calls, ev->tx_calls, ev->tx_filler, &eng->av.session.stats);
	stats.frames += c->frames - call_base.frames;
	stats.fich_fail += c->fich_fail - call_base.fich_fail;
	stats.csd_fail += c->csd_fail - call_base.csd_fail;
	stats.dch_fail += c->dch_fail - call_base.dch_fail;
	stats.voice += c->voice - call_base.voice;
	stats.voice_held += c->voice_held - call_base.voice_held;
	stats.fec_bits += c->fec_bits - call_base.fec_bits;
	stats.vch_fixed += c->vch_fixed - call_base.vch_fixed;
	stats.vw += c->vw - call_base.vw;
	stats.vw_bits += c->vw_bits - call_base.vw_bits;
	stats.vd1 += c->vd1 - call_base.vd1;
	stats.vd1_bits += c->vd1_bits - call_base.vd1_bits;
	stats.vd1_bad += c->vd1_bad - call_base.vd1_bad;
	call_base = *c;
}

// ── Position (DN) ──
// Ours, from the position service (the ambiguity setting applied), for the caller's distance and for what goes out
// (send: the setting). Read again every OWN_POS_MS: a fix that comes in during a call shows its distance
#define OWN_POS_MS	500u
static struct {
	uint32_t ms;
	bool read, have, send;
	int32_t lat, lon;
} own;

static void own_read(void)
{
	position_cfg_t c;
	uint32_t err_m;
	bool dmr;

	own.ms = hal_millis();
	own.read = true;
	own.have = position_now(&own.lat, &own.lon, &err_m, &dmr, own.ms);
	position_get_cfg(&c);
	own.send = c.ysf_gps;
}

static bool own_goes_out(bool vw)
{
	if (!own.read || hal_millis() - own.ms >= OWN_POS_MS)
		own_read();
	return own.have && own.send && !vw;
}

// was: the view before. The distance follows both positions during the call and stands still after it
static void pos_view(const ysf_call_t *c, bool active, const radio_ysf_view_t *was, radio_ysf_view_t *n)
{
	n->tx_gps = own_goes_out(n->tx_vw);
	n->gps_valid = c->has_pos;
	if (!c->has_pos)
		return;
	n->gps_lat = c->lat;
	n->gps_lon = c->lon;
	if (!active) {
		n->gps_range = was->gps_range;
		n->gps_dist_m = was->gps_dist_m;
		n->gps_bearing = was->gps_bearing;
		return;
	}
	if (!own.have || !(n->flags & RADIO_YSF_PLAYED))
		return;
	n->gps_range = true;
	dmr_gps_range(own.lat, own.lon, c->lat, c->lon, &n->gps_dist_m, &n->gps_bearing);
}

bool radio_ysf_poll(radio_ysf_view_t *v)
{
	ysf_engine_view_t ev;
	radio_ysf_view_t n;
	bool weak;
	char me[RADIO_YSF_RID_LEN + 1];

	if (eng == NULL) {
		n = *v;		// the last call heard stays
		n.flags = 0;
		n.tx = AIR_TX_IDLE;
		n.rx_dgid = set.rx_dgid;
		n.tx_dgid = set.tx_dgid;
		n.tx_vw = set.tx_vw && radio_ysf_vw_can();
		n.tx_gps = own_goes_out(n.tx_vw);
	} else {
		path_poll();
		ysf_engine_view(eng, &ev);
		count(&ev);
		memset(&n, 0, sizeof n);
		n.flags = RADIO_YSF_ON;
		if (ev.rx_active) {
			n.flags |= RADIO_YSF_RX;
			if (ev.rx_played)
				n.flags |= RADIO_YSF_PLAYED;
			if (ev.rx.late)
				n.flags |= RADIO_YSF_LATE;
			if (!ysf_dt_dn(ev.rx.dt) && !(ev.rx.dt == YSF_DT_VW && radio_ysf_vw_can()))
				n.flags |= RADIO_YSF_NOT_DN;
			if (ev.rx.dt == YSF_DT_DATA)
				n.flags |= RADIO_YSF_DATA;
		}
		if (eng->cfg.tx_inhibit)
			n.flags |= RADIO_YSF_NO_CALL;
		n.tx = ev.tx;
		n.dgid = ev.rx.dgid;
		n.rx_dgid = eng->cfg.rx_dgid;
		n.tx_dgid = eng->cfg.tx.dgid;
		n.tx_vw = eng->cfg.tx.vw;
		n.rx_vw = ev.rx.dt == YSF_DT_VW;
		memcpy(n.src, ev.rx.src, sizeof n.src);
		memcpy(n.src_rid, ev.rx.src_id, sizeof n.src_rid);
		pos_view(&ev.rx, ev.rx_active, v, &n);
	}
	radio_ysf_rid(me, &weak);
	// Another of the owner's radios has the same callsign and another radio ID: not our own call
	if (eng != NULL)
		n.own = n.src[0] && strcmp(n.src, eng->cfg.tx.callsign) == 0 && (!n.src_rid[0] || strcmp(n.src_rid, me) == 0);
	if (weak)
		n.flags |= RADIO_YSF_RID_WEAK;
	n.fit = (uint16_t)radio_ysf_fit();
	bool changed = memcmp(&n, v, sizeof n) != 0;
#if CONFIG_APRS_RX
	// A caller's position into the APRS station list, as DMR's; not our own call coming back
	if (changed && (n.flags & RADIO_YSF_RX) && n.gps_valid && n.src[0] && eng != NULL && !n.own)
		aprs_ysf_heard(n.src, n.gps_lat, n.gps_lon, hal_millis());
#endif
	*v = n;
	return changed;
}

static bool ysf_no_tx(void)
{
	return eng != NULL && (eng->av.session.fit & AIR_FIT_TX) == 0;
}

static bool ysf_tx_prepare(void)
{
	if (eng == NULL)
		return false;
	if (wx_cmd != YSF_WX_NONE) {
		// A room command armed: this transmission is it, and ends by itself
		uint8_t cmd = wx_cmd;
		// On a channel with a DG-ID, every command on it. With 0: on the node's DG-ID once its status said one, else
		// the status on 127 and the others on 0 (ysf.md 9.2)
		uint8_t dgid = eng->cfg.tx.dgid;

		if (dgid == 0)
			dgid = wx_dgid != YSF_WX_DGID_NONE ? wx_dgid : cmd == YSF_WX_DX ? YSF_WX_DX_DGID : 0;

		wx_cmd = YSF_WX_NONE;
#if CONFIG_YSF_VW_MODEM_PCM
		// VW on the modem's stream: the modem records only with the stream stopped (modem-sct.md 7.3), so DN's path
		// first; a VW call heard takes the stream back
		if (vw_own != NULL && path == PATH_VW && !path_set(PATH_DN, PATH_PTT_MS))
			return false;
#endif
		// A baseband that carries the voice may take a soft modem's samples only while its encoder runs (its record
		// path): started for a room command too, its frames never read. tx_clear and tx_abort end it
		if (radio_air_voice_modem() && !radio_air_voice_tx(true))
			return false;
		if (!ysf_engine_tx_prepare_data(eng, dgid, wx_buf, wx_len)) {
			if (radio_air_voice_modem())
				radio_air_voice_tx(false);
			return false;
		}
		wx_seq++;
		wx_state.asked++;
		wx_state.asked_cmd = cmd;
		// The list held stays as it is until the answer is here: unanswered, asking again asks for the same page
		if (cmd == YSF_WX_ALL || cmd == YSF_WX_SEARCH) {
			wx_first = (uint16_t)(wx_arg >= 1 && wx_arg <= 999 ? wx_arg : 1);
			eng->rx.wx.list_keep = false;
		}
		wx_seq++;
		return true;
	}
	// The encoder's path first: the engine asks for its first frame once the header is queued. What is set is sent,
	// whatever is being received, which gives way
	if (!path_set(eng->cfg.tx.vw ? PATH_VW : PATH_DN, PATH_PTT_MS))
		return false;
	// Our position as it is at PTT (the configuration holds still while transmitting; params() clears it)
	own_read();
	eng->cfg.tx.has_pos = own.have && own.send && !eng->cfg.tx.vw;
	eng->cfg.tx.lat = own.lat;
	eng->cfg.tx.lon = own.lon;
	if (!ysf_engine_tx_prepare(eng))
		return false;
	voice_tx(true);
#if CONFIG_YSF_VW_MODEM_PCM
	if (vw_own != NULL && path == PATH_VW) {
		vw_pcm_tx = true;
		radio_p25_modem_pcm_tx(true);
	}
#endif
	return true;
}

static bool ysf_tx_go(void)
{
	return eng != NULL && ysf_engine_tx_go(eng);
}

// The engine fills the frame on air with silence and asks for no more voice. DN on a modem that carries the voice: its
// encoder ends at tx_clear, with the transmitter off (radio_air.h). VW's encoder is the MCU's, whatever the board: it ends
// here
static void ysf_tx_stop(void)
{
	if (eng != NULL) {
		if (path == PATH_VW || !radio_air_voice_modem())
			voice_tx(false);
		ysf_engine_tx_stop(eng);
	}
}

static void ysf_tx_abort(void)
{
	if (eng != NULL) {
		voice_tx(false);
		ysf_engine_tx_abort(eng);
	}
}

static uint8_t ysf_tx_state(void)
{
	return eng != NULL ? (uint8_t)ysf_engine_tx_state(eng) : (uint8_t)AIR_TX_IDLE;
}

static void ysf_tx_clear(void)
{
	if (eng != NULL) {
		voice_tx(false);
		ysf_engine_tx_clear(eng);
#if CONFIG_YSF_VW_MODEM_PCM
		if (vw_pcm_tx) {
			vw_pcm_tx = false;
			radio_p25_modem_pcm_tx(false);	// the engine is off the air: the board's tx_off has run
		}
#endif
	}
}

static bool ysf_tx_failed(void)
{
	return eng != NULL && ysf_engine_tx_failed(eng);
}

const radio_air_ops_t radio_ysf_air = {
	radio_ysf_running, ysf_no_tx, ysf_tx_prepare, ysf_tx_go, ysf_tx_stop, ysf_tx_abort, ysf_tx_state, ysf_tx_clear,
	ysf_tx_failed,
};

void radio_ysf_stats(radio_ysf_stats_t *out)
{
	*out = stats;
	out->voice_waits = path_waits;
}

void radio_ysf_reset_stats(void)
{
	memset(&stats, 0, sizeof stats);
	path_waits = 0;
}

#endif	// CONFIG_YSF
