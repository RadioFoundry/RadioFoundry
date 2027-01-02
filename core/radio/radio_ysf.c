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
#include "dmr/call/dmr_call.h"
#include "dmr/call/dmr_lc.h"
#if CONFIG_YSF_GM
#include "dmr/dmrDataService.h"
#endif
#include "imbe/imbeVoice.h"
#include "radio/radio_imbe.h"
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
// Short DT 1 data transmissions (Rooms commands; GM text messages, automatic ACKs and GM beacon replies with CONFIG_YSF_GM)
enum {
	DTX_NONE = 0,
	DTX_WX,
#if CONFIG_YSF_GM
	DTX_SMS,
	DTX_AUTO,
#endif
};
static uint8_t data_tx_buf[YSF_DATA_MAX], data_tx_len, data_tx_kind, active_dtx;
static uint8_t wx_cmd = YSF_WX_NONE;
static uint32_t wx_arg;
static uint16_t wx_first = 1;		// the first entry of the list asked for last: rooms_first once its answer is here
static radio_ysf_wx_t wx_state = { .asked_cmd = YSF_WX_NONE };
static volatile uint8_t wx_seq;

#if CONFIG_YSF_GM
static bool auto_is_ack;
static bool gm_beacon_reply;		// opt-in (off by default): reply to GM 0x47/0x63 presence beacons

// Group Monitor peers, SMS inbox and delivery state (guarded by ysf_lock when set)
static void (*ysf_lock)(void);
static void (*ysf_unlock)(void);
#define YLOCK()		do { if (ysf_lock) ysf_lock(); } while (0)
#define YUNLOCK()	do { if (ysf_unlock) ysf_unlock(); } while (0)

enum { SMS_IDLE = 0, SMS_ARMED, SMS_ON_AIR, SMS_WAIT_ACK };
#define SMS_ACK_WAIT_MS		3500u
#define AUTO_ACK_DELAY_MS	65u
#define AUTO_BCN_DELAY_MS	90u
#define AUTO_EXPIRE_MS		2500u
#define AUTO_BCN_MIN_GAP_MS	12000u
#define DUP_SMS_WINDOW_MS	5000u

static radio_ysf_peer_t peers[RADIO_YSF_PEER_MAX];
static uint8_t npeers;
static radio_ysf_msg_ev_t last_msg_ev;
static uint8_t gm_tx_seq;
static uint32_t gm_msg_num;

static uint8_t sms_tx_state;
static bool sms_tx_bcast;
static char sms_tx_id[YSF_GM_MSG_ID_LEN + 1];
static char sms_tx_peer[RADIO_YSF_CALL_LEN + 1];
static uint32_t sms_ack_deadline;

static bool auto_ack_due;
static uint32_t auto_ack_at, auto_ack_queued_ms;
static char auto_ack_id[YSF_GM_MSG_ID_LEN + 1];
static char auto_ack_rid[RADIO_YSF_RID_LEN + 1];
static char auto_ack_call[RADIO_YSF_CALL_LEN + 1];

static bool auto_bcn_due;
static uint32_t auto_bcn_at, auto_bcn_queued_ms, last_bcn_tx_ms;

static char dup_rx_id[YSF_GM_MSG_ID_LEN + 1];
static char dup_rx_rid[RADIO_YSF_RID_LEN + 1];
static uint32_t dup_rx_ms;
#endif	// CONFIG_YSF_GM

// This radio's RID and where it came from: worked out on the radio task only (init, and again at each begin while
// it is the fallback, which follows the codeplug); other tasks copy it under rid_seq (odd while it is written)
static char rid[RADIO_YSF_RID_LEN + 1];
static bool rid_weak;
static volatile uint8_t rid_seq;
static ysf_engine_t *eng;		// while running
static radio_ysf_stats_t stats;
static ysf_call_stats_t call_base;	// the call layer's counters already counted (they restart with the engine)
static radio_air_counts_t air_base;	// the same for the engine's and the session's

#if CONFIG_YSF_GM
void radio_ysf_set_lock(void (*lock_fn)(void), void (*unlock_fn)(void))
{
	ysf_lock = lock_fn;
	ysf_unlock = unlock_fn;
}

void radio_ysf_set_beacon_reply(bool on)
{
	YLOCK();
	gm_beacon_reply = on;
	if (!on)
		auto_bcn_due = false;
	YUNLOCK();
}

bool radio_ysf_beacon_reply(void)
{
	bool on;

	YLOCK();
	on = gm_beacon_reply;
	YUNLOCK();
	return on;
}

static void emit_msg_ev_locked(uint8_t kind, const char *peer)
{
	last_msg_ev.kind = kind;
	memset(last_msg_ev.peer, 0, sizeof last_msg_ev.peer);
	if (peer != NULL)
		strncpy(last_msg_ev.peer, peer, RADIO_YSF_CALL_LEN);
	last_msg_ev.serial++;
}

static void peer_learn(const char *src_call, const char *src_rid, bool has_pos, int32_t lat, int32_t lon,
		       int16_t alt_m, uint32_t now_ms)
{
	char me_rid[RADIO_YSF_RID_LEN + 1];
	radio_ysf_peer_t prev;

	if (src_call == NULL || src_call[0] == '\0' || src_rid == NULL || src_rid[0] == '\0')
		return;
	radio_ysf_rid(me_rid, NULL);
	if (strcmp(src_rid, me_rid) == 0)
		return;
	memset(&prev, 0, sizeof prev);
	YLOCK();
	int found = -1;
	for (uint8_t i = 0; i < npeers; i++) {
		if (strcmp(peers[i].rid, src_rid) == 0) {
			found = (int)i;
			prev = peers[i];
			break;
		}
	}
	if (found > 0) {
		memmove(&peers[1], &peers[0], (size_t)found * sizeof peers[0]);
	} else if (found < 0) {
		uint8_t move = npeers < RADIO_YSF_PEER_MAX ? npeers : (uint8_t)(RADIO_YSF_PEER_MAX - 1u);

		if (move > 0)
			memmove(&peers[1], &peers[0], move * sizeof peers[0]);
		if (npeers < RADIO_YSF_PEER_MAX)
			npeers++;
	}
	memset(&peers[0], 0, sizeof peers[0]);
	strncpy(peers[0].call, src_call, RADIO_YSF_CALL_LEN);
	strncpy(peers[0].rid, src_rid, RADIO_YSF_RID_LEN);
	peers[0].ms = now_ms;
	if (has_pos) {
		peers[0].has_pos = true;
		peers[0].lat = lat;
		peers[0].lon = lon;
		peers[0].alt_m = alt_m;
	} else if (prev.has_pos) {
		peers[0].has_pos = true;
		peers[0].lat = prev.lat;
		peers[0].lon = prev.lon;
		peers[0].alt_m = prev.alt_m;
	}
	YUNLOCK();
}
#endif	// CONFIG_YSF_GM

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
	data_tx_kind = active_dtx = DTX_NONE;
	data_tx_len = 0;
	wx_cmd = YSF_WX_NONE;
#if CONFIG_YSF_GM
	YLOCK();
	npeers = 0;
	memset(&last_msg_ev, 0, sizeof last_msg_ev);
	sms_tx_state = SMS_IDLE;
	auto_ack_due = false;
	auto_bcn_due = false;
	last_bcn_tx_ms = 0;
	dup_rx_id[0] = '\0';
	YUNLOCK();
#endif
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

// The board's vocoder lends VW its memory (hal_vocoder_t.lend)
bool radio_ysf_vw_can(void)
{
	return (RADIO_AIR_VW_OWN && radio_air_voice_modem()) || (board.vocoder != NULL && board.vocoder->lend != NULL);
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

// Channel ch at number (0: the VFO): a live stored YSF channel's tag gives the DG-IDs and DN / VW (or the quick
// settings' for it, for now), else the settings
static void chan_params(const channel_t *ch, uint16_t number, uint8_t *rx_dgid, uint8_t *tx_dgid, bool *tx_vw)
{
	ysf_chan_t yc;

	if (number != 0 && number == set.temp_chan) {
		*rx_dgid = set.temp_rx_dgid;
		*tx_dgid = set.temp_tx_dgid;
		*tx_vw = set.temp_tx_vw;
	} else if (number != 0 && ysf_chan_load(number, ch, &yc)) {
		*rx_dgid = yc.rx_dgid;
		*tx_dgid = yc.tx_dgid;
		*tx_vw = yc.tx_vw;
	} else {
		*rx_dgid = set.rx_dgid;
		*tx_dgid = set.tx_dgid;
		*tx_vw = set.tx_vw;
	}
}

void radio_ysf_vfo_copy(const channel_t *ch, uint16_t number)
{
	chan_params(ch, number, &set.rx_dgid, &set.tx_dgid, &set.tx_vw);
}

// The engine's configuration for channel ch at number (0: the VFO)
static void params(const channel_t *ch, uint16_t number, ysf_engine_cfg_t *c)
{
	bool weak;

	memset(c, 0, sizeof *c);
	c->silence = dmr_ambe_silence;
	c->silence_vw = imbe_silence;
	chan_params(ch, number, &c->rx_dgid, &c->tx.dgid, &c->tx.vw);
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
	void *m = board.vocoder != NULL && board.vocoder->lend != NULL ? board.vocoder->lend(&len) : NULL;
#if RADIO_AIR_VW_OWN
	if (m == NULL && radio_air_voice_modem()) {
		radio_air_vw_mem_t *b = radio_air_engine_get(sizeof(radio_air_vw_mem_t));

		if (b == NULL)
			return NULL;
#if RFOUNDRY_NO_PCM
		radio_imbe_pcm_block(b->pcm);
#endif
		return &b->voice;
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
	if (was == PATH_VW)
		imbeVoiceEnd();
	else if (was == PATH_DN)
		radio_air_voice_close();
	if (to == PATH_VW) {
		m = vw_mem();		// after the stop: the vocoder is idle, and rebuilds its state at its next call
		if (m == NULL) {
			radio_air_voice_open();
			path = PATH_DN;
			return false;
		}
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

static void v_start(const ysf_call_t *c, void *ctx)
{
	(void)ctx;
#if CONFIG_YSF_GM
	peer_learn(c->src, c->src_id, c->has_pos, c->lat, c->lon, 0, hal_millis());
#endif
	v_kind(c, true);
}

static void v_update(const ysf_call_t *c, void *ctx)
{
	(void)ctx;
#if CONFIG_YSF_GM
	peer_learn(c->src, c->src_id, c->has_pos, c->lat, c->lon, 0, hal_millis());
#endif
	v_kind(c, false);
}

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

// VW's transmission is on the modem stream's microphone (radio_imbe.h), from before key-up to after tx_off
static bool vw_mic;

static void vw_mic_set(bool on)
{
	if (vw_mic != on) {
		vw_mic = on;
		radio_imbe_pcm_tx(on);
	}
}

static bool voice_tx(bool on)
{
	if (path == PATH_VW) {
		bool ok = radio_imbe_tx(on, 0);
		// A room command's modem encoder runs whatever the path (ysf_tx_prepare)
		if (!on && radio_air_voice_modem())
			radio_air_voice_tx(false);
		return ok;
	}
	return radio_air_voice_tx(on);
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
	wx_state.serial++;
	wx_seq++;
}

#if CONFIG_YSF_GM
static void v_gm(const ysf_gm_t *g, const ysf_call_t *c, void *ctx)
{
	uint32_t now = hal_millis();
	char me_rid[RADIO_YSF_RID_LEN + 1], me_call[RADIO_YSF_CALL_LEN + 1];

	(void)ctx;
	peer_learn(c->src, c->src_id, c->has_pos, c->lat, c->lon, 0, now);
	radio_ysf_rid(me_rid, NULL);
	if (c->src_id[0] != '\0' && strcmp(c->src_id, me_rid) == 0)
		return;		// ignore our own echo
	radio_ysf_callsign(me_call);

	YLOCK();
	if (g->kind == YSF_GM_BEACON) {
		if (gm_beacon_reply && !auto_ack_due &&
		    (last_bcn_tx_ms == 0 || (uint32_t)(now - last_bcn_tx_ms) >= AUTO_BCN_MIN_GAP_MS)) {
			auto_bcn_due = true;
			auto_bcn_at = 0;
			auto_bcn_queued_ms = now;
		}
	} else if (g->kind == YSF_GM_ACK) {
		stats.ack_rx++;
		if ((sms_tx_state == SMS_ON_AIR || sms_tx_state == SMS_WAIT_ACK) &&
		    strcmp(g->msg_id, sms_tx_id) == 0 &&
		    (g->dst_rid[0] == '\0' || strcmp(g->dst_rid, me_rid) == 0)) {
			sms_tx_state = SMS_IDLE;
			emit_msg_ev_locked(RADIO_YSF_MSG_EV_DELIVERED, sms_tx_peer);
		}
	} else if (g->kind == YSF_GM_SMS) {
		bool for_us = g->broadcast ||
			      (g->dst_rid[0] != '\0' && strcmp(g->dst_rid, me_rid) == 0) ||
			      (g->dst_rid[0] == '\0' && me_call[0] != '\0' && strcmp(g->dst_call, me_call) == 0);

		if (for_us) {
			bool dup = dup_rx_id[0] != '\0' && strcmp(dup_rx_id, g->msg_id) == 0 &&
				   strcmp(dup_rx_rid, c->src_id) == 0 && (uint32_t)(now - dup_rx_ms) < DUP_SMS_WINDOW_MS;

			if (!dup) {
				const char *from = c->src[0] ? c->src : "YSF";

				strncpy(dup_rx_id, g->msg_id, YSF_GM_MSG_ID_LEN);
				dup_rx_id[YSF_GM_MSG_ID_LEN] = '\0';
				strncpy(dup_rx_rid, c->src_id, RADIO_YSF_RID_LEN);
				dup_rx_rid[RADIO_YSF_RID_LEN] = '\0';
				dup_rx_ms = now;
				stats.sms_rx++;
				YUNLOCK();
				dmrDataServiceInboxAddYsf(from, c->src_id, g->broadcast, g->text);
				YLOCK();
			}
			if (!g->broadcast && c->src[0] != '\0') {
				auto_ack_due = true;
				auto_ack_at = 0;
				auto_ack_queued_ms = now;
				auto_bcn_due = false;
				strncpy(auto_ack_id, g->msg_id, YSF_GM_MSG_ID_LEN);
				auto_ack_id[YSF_GM_MSG_ID_LEN] = '\0';
				strncpy(auto_ack_rid, c->src_id, RADIO_YSF_RID_LEN);
				auto_ack_rid[RADIO_YSF_RID_LEN] = '\0';
				strncpy(auto_ack_call, c->src, RADIO_YSF_CALL_LEN);
				auto_ack_call[RADIO_YSF_CALL_LEN] = '\0';
			}
		}
	}
	YUNLOCK();
}

static const ysf_engine_hooks_t voice_hooks = { v_start, v_update, v_voice, v_vw, v_end, v_tx, v_wx, v_gm };
// A board whose vocoder lends no memory: VW calls show, and don't play
static const ysf_engine_hooks_t dn_hooks = { v_start, v_update, v_voice, NULL, v_end, v_tx, v_wx, v_gm };
#else
static const ysf_engine_hooks_t voice_hooks = { v_start, v_update, v_voice, v_vw, v_end, v_tx, v_wx, NULL };
// A board whose vocoder lends no memory: VW calls show, and don't play
static const ysf_engine_hooks_t dn_hooks = { v_start, v_update, v_voice, NULL, v_end, v_tx, v_wx, NULL };
#endif	// CONFIG_YSF_GM

bool radio_ysf_wx_arm(uint8_t cmd, uint32_t arg, const char *text)
{
	data_tx_len = ysf_wx_command(cmd, arg, text, data_tx_buf);
	wx_cmd = data_tx_len ? cmd : YSF_WX_NONE;
	data_tx_kind = data_tx_len ? DTX_WX : DTX_NONE;
	wx_arg = arg;
	return data_tx_len != 0;
}

#if CONFIG_YSF_GM
bool radio_ysf_sms_arm(const char *dst_rid, const char *dst_call, const char *text)
{
	bool bcast = dst_call == NULL || dst_call[0] == '\0' || dst_call[0] == '*';

	if (text == NULL || text[0] == '\0')
		return false;
	YLOCK();
	gm_msg_num = (gm_msg_num % 99999u) + 1u;
	data_tx_len = ysf_gm_sms(++gm_tx_seq, gm_msg_num, dst_rid, dst_call, text, data_tx_buf);
	wx_cmd = YSF_WX_NONE;
	data_tx_kind = DTX_SMS;
	sms_tx_bcast = bcast;
	memcpy(sms_tx_id, data_tx_buf + 5, YSF_GM_MSG_ID_LEN);
	sms_tx_id[YSF_GM_MSG_ID_LEN] = '\0';
	memset(sms_tx_peer, 0, sizeof sms_tx_peer);
	strncpy(sms_tx_peer, bcast ? "All" : dst_call, RADIO_YSF_CALL_LEN);
	sms_tx_state = SMS_ARMED;
	YUNLOCK();
	return true;
}

bool radio_ysf_auto_tx_arm(uint32_t now_ms)
{
	bool armed = false;

	if (data_tx_kind != DTX_NONE)
		return false;
	YLOCK();
	if (auto_ack_due && (uint32_t)(now_ms - auto_ack_queued_ms) > AUTO_EXPIRE_MS)
		auto_ack_due = false;
	if (!gm_beacon_reply || (auto_bcn_due && (uint32_t)(now_ms - auto_bcn_queued_ms) > AUTO_EXPIRE_MS))
		auto_bcn_due = false;
	if (auto_ack_due) {
		if (auto_ack_at == 0) {
			auto_ack_at = (now_ms + AUTO_ACK_DELAY_MS) | 1u;
		} else if ((int32_t)(now_ms - auto_ack_at) >= 0) {
			auto_ack_due = false;
			data_tx_len = ysf_gm_ack(++gm_tx_seq, auto_ack_id, auto_ack_rid, auto_ack_call, data_tx_buf);
			wx_cmd = YSF_WX_NONE;
			data_tx_kind = DTX_AUTO;
			auto_is_ack = true;
			armed = true;
		}
	} else if (auto_bcn_due) {
		if (auto_bcn_at == 0) {
			auto_bcn_at = (now_ms + AUTO_BCN_DELAY_MS) | 1u;
		} else if ((int32_t)(now_ms - auto_bcn_at) >= 0) {
			auto_bcn_due = false;
			last_bcn_tx_ms = now_ms != 0 ? now_ms : 1u;
			data_tx_len = ysf_gm_beacon(++gm_tx_seq, data_tx_buf);
			wx_cmd = YSF_WX_NONE;
			data_tx_kind = DTX_AUTO;
			auto_is_ack = false;
			armed = true;
		}
	}
	YUNLOCK();
	return armed;
}
#endif	// CONFIG_YSF_GM

void radio_ysf_wx_disarm(void)
{
#if CONFIG_YSF_GM
	YLOCK();
	if (data_tx_kind == DTX_SMS && sms_tx_state == SMS_ARMED)
		sms_tx_state = SMS_IDLE;
	data_tx_kind = DTX_NONE;
	wx_cmd = YSF_WX_NONE;
	YUNLOCK();
#else
	data_tx_kind = DTX_NONE;
	wx_cmd = YSF_WX_NONE;
#endif
}

#if CONFIG_YSF_GM
uint8_t radio_ysf_peer_count(void)
{
	YLOCK();
	uint8_t n = npeers;
	YUNLOCK();
	return n;
}

bool radio_ysf_peer_get(uint8_t i, radio_ysf_peer_t *out)
{
	bool ok;

	YLOCK();
	ok = i < npeers;
	if (ok && out != NULL)
		*out = peers[i];
	YUNLOCK();
	return ok;
}

bool radio_ysf_peer_find(const char *call, radio_ysf_peer_t *out)
{
	bool ok = false;

	if (call == NULL || call[0] == '\0')
		return false;
	YLOCK();
	for (uint8_t i = 0; i < npeers; i++) {
		if (strcmp(peers[i].call, call) == 0) {
			if (out != NULL)
				*out = peers[i];
			ok = true;
			break;
		}
	}
	YUNLOCK();
	return ok;
}

bool radio_ysf_peer_range(const radio_ysf_peer_t *p, uint32_t *dist_m, uint16_t *bearing)
{
	int32_t lat, lon;
	uint32_t err_m;
	bool dmr;

	if (p == NULL || !p->has_pos || !position_now(&lat, &lon, &err_m, &dmr, hal_millis()))
		return false;
	dmr_gps_range(lat, lon, p->lat, p->lon, dist_m, bearing);
	return true;
}

void radio_ysf_msg_last_event(radio_ysf_msg_ev_t *out)
{
	YLOCK();
	*out = last_msg_ev;
	YUNLOCK();
}
#endif	// CONFIG_YSF_GM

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

bool radio_ysf_begin(const channel_t *ch, uint16_t number)
{
	ysf_engine_cfg_t cfg;

	radio_ysf_end();
	stats.begins++;
	if (rid_weak)
		rid_update();	// the fallback follows the codeplug
	params(ch, number, &cfg);
	eng = radio_air_engine_get(sizeof(ysf_engine_t));
	if (eng == NULL || board.air == NULL || ysf_engine_fit(board.air) == 0) {
		eng = NULL;
		stats.begin_fails++;
		return false;
	}
	path_want = fed = PATH_NONE;
	path_feeding = false;
	(void)path_set(PATH_DN, 0);
	if (!ysf_engine_begin(eng, board.air, &cfg, radio_ysf_vw_can() ? &voice_hooks : &dn_hooks, NULL)) {
		(void)path_set(PATH_NONE, 0);
		eng = NULL;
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
	vw_mic_set(false);
	path_feeding = false;
	(void)path_set(PATH_NONE, 0);
	eng = NULL;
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
#if CONFIG_YSF_GM
	stats.gm_packets += c->gm_packets - call_base.gm_packets;
#endif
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
#if CONFIG_YSF_GM
	YLOCK();
	if (sms_tx_state == SMS_WAIT_ACK && (int32_t)(hal_millis() - sms_ack_deadline) >= 0) {
		sms_tx_state = SMS_IDLE;
		emit_msg_ev_locked(RADIO_YSF_MSG_EV_NO_ANSWER, sms_tx_peer);
	}
	YUNLOCK();
#endif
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
	if (data_tx_kind != DTX_NONE) {
		uint8_t kind = data_tx_kind, cmd = wx_cmd;

		data_tx_kind = DTX_NONE;
		wx_cmd = YSF_WX_NONE;
		// A baseband that carries the voice may take a soft modem's samples only while its encoder runs (its record
		// path): started for a short data transmission too, its frames never read. tx_clear and tx_abort end it. It can't
		// run beside the PCM stream, which a VW call leaves open
		if (radio_air_voice_modem() && (!path_set(PATH_DN, PATH_PTT_MS) || !radio_air_voice_tx(true))) {
#if CONFIG_YSF_GM
			if (kind == DTX_SMS) {
				YLOCK();
				sms_tx_state = SMS_IDLE;
				YUNLOCK();
			}
#endif
			return false;
		}
		if (!ysf_engine_tx_prepare_data(eng, data_tx_buf, data_tx_len)) {
			if (radio_air_voice_modem())
				radio_air_voice_tx(false);
#if CONFIG_YSF_GM
			if (kind == DTX_SMS) {
				YLOCK();
				sms_tx_state = SMS_IDLE;
				YUNLOCK();
			}
#endif
			return false;
		}
		active_dtx = kind;
		if (kind == DTX_WX) {
			wx_seq++;
			wx_state.asked++;
			wx_state.asked_cmd = cmd;
			if (cmd == YSF_WX_ALL || cmd == YSF_WX_SEARCH) {
				wx_first = (uint16_t)(wx_arg >= 1 && wx_arg <= 999 ? wx_arg : 1);
				eng->rx.wx.list_keep = false;
			}
			wx_seq++;
#if CONFIG_YSF_GM
		} else if (kind == DTX_SMS) {
			stats.sms_tx++;
			YLOCK();
			if (sms_tx_state == SMS_ARMED)
				sms_tx_state = SMS_ON_AIR;
			YUNLOCK();
		} else if (kind == DTX_AUTO && auto_is_ack) {
			stats.ack_tx++;
#endif
		}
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
	if (!voice_tx(true))
		return false;
	if (!ysf_engine_tx_prepare(eng)) {
		voice_tx(false);
		return false;
	}
	if (path == PATH_VW)
		vw_mic_set(true);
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
#if CONFIG_YSF_GM
	if (active_dtx == DTX_SMS) {
		YLOCK();
		sms_tx_state = SMS_IDLE;
		YUNLOCK();
	}
#endif
	active_dtx = DTX_NONE;
}

static uint8_t ysf_tx_state(void)
{
	return eng != NULL ? (uint8_t)ysf_engine_tx_state(eng) : (uint8_t)AIR_TX_IDLE;
}

static void ysf_tx_clear(void)
{
#if CONFIG_YSF_GM
	bool failed = eng != NULL && ysf_engine_tx_failed(eng);
#endif

	if (eng != NULL) {
		voice_tx(false);
		ysf_engine_tx_clear(eng);
		vw_mic_set(false);	// the engine is off the air: the board's tx_off has run
	}
#if CONFIG_YSF_GM
	if (active_dtx == DTX_SMS) {
		YLOCK();
		if (sms_tx_state == SMS_ON_AIR) {
			if (failed) {
				sms_tx_state = SMS_IDLE;
				emit_msg_ev_locked(RADIO_YSF_MSG_EV_NO_ANSWER, sms_tx_peer);
			} else if (sms_tx_bcast) {
				sms_tx_state = SMS_IDLE;
				emit_msg_ev_locked(RADIO_YSF_MSG_EV_SENT_ALL, sms_tx_peer);
			} else {
				sms_tx_state = SMS_WAIT_ACK;
				sms_ack_deadline = hal_millis() + SMS_ACK_WAIT_MS;
			}
		}
		YUNLOCK();
	}
#endif
	active_dtx = DTX_NONE;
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
