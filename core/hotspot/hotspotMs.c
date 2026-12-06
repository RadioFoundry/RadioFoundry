// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Hotspot MS mode: a mobile station on a repeater, both timeslots. Host frames are queued while the repeater is
// asleep or the modem is out of sync; a recent BS-synced burst lets the modem's MS outbound path (hal_dmr_modem_t.ms_*)
// key them. Without one, BS_Dwn_Act wakes the repeater first. A modem without the MS path does not support the mode.
#include "config.h"
#if CONFIG_HOTSPOT_MS	// the whole file

#include <string.h>
#include "hotspot/hotspotMs.h"
#include "hotspot/hotspot.h"
#include "hotspot/mmdvm.h"
#include "hotspot/hotspotSlot.h"
#include "hotspot/dmrDataFrame.h"
#include "dmr/dmrData.h"
#include "dmr/fec/dmrFec.h"
#include "dmr/call/dmr_lc.h"

#define MS_LC_BYTES	HOTSPOT_MS_LC_BYTES
#define MS_GAP_MS	500U	// no host frame for this long: end the session once the modem's queues drain
#define MS_SYNC_MS	300U	// a BS-synced burst this recently: the MS path may key
#define MS_WAKE_ATTEMPTS	3U	// BS_Dwn_Act tries before the frames wait for a new call
#define MS_WAKE_LISTEN_MS	600U	// after each BS_Dwn_Act, before the next
#define MS_SPACE_MARGIN	2
#define MSQ_DEPTH	HOTSPOT_MS_SW_DEPTH
_Static_assert(MSQ_DEPTH < 128, "the 8-bit sequence wraps only beyond the queue");
// The pool must not make the union in hotspot.c larger than the standard data buffer it shares
_Static_assert(MSQ_DEPTH * sizeof(hotspotMsItem_t) <= DMR_DATA_MAX_BURSTS * sizeof(dmrBurst_t),
	       "the MS pool must fit the hotspot data buffer it shares, or it adds RAM");

typedef struct {
	dmr_emb_rx_t emb_rx;
	uint8_t emb_lc[MS_LC_BYTES];
	bool emb_valid;
	uint8_t net_index;	// the last voice position the host sent
	bool net_term;		// the host's last frame was a terminator: its repeats are dropped
} ms_slot_t;

static struct {
	bool enabled;
	uint8_t cc;		// the color code the state belongs to
	bool keyed;		// the modem's MS path (or the wake burst) is keyed
	bool end_req;
	bool bs_seen;		// a BS-synced burst has been heard in this mode
	uint32_t bs_ms;		// ... and when
	bool waking;		// a BS_Dwn_Act is on air / queued
	uint32_t wake_ms;	// when the last BS_Dwn_Act went out
	uint8_t wake_tries;
	uint32_t last_frame_ms;
	hotspotSlot_t rx[2];
	ms_slot_t tx[2];
	hotspotMsItem_t *q;	// the pool hotspot.c lends (hotspot_ms_storage())
	uint8_t q_next[MSQ_DEPTH];	// each slot's chain, then the free list
	uint8_t q_head[2], q_tail[2], q_count[2];
	uint8_t q_free_head, q_free_count, q_seq;
} ms;

static const hal_dmr_modem_t *modem(void)
{
	return hotspot_modem();
}

static bool supported(void)
{
	return hotspot_ms_supported();
}

static bool bs_synced(uint32_t now_ms)
{
	return ms.bs_seen && ((uint32_t)(now_ms - ms.bs_ms) <= MS_SYNC_MS);
}

static uint8_t q_total(void)
{
	return (uint8_t)(ms.q_count[0] + ms.q_count[1]);
}

static void q_clear(void)
{
	for (int i = 0; i < MSQ_DEPTH; i++) {
		ms.q_next[i] = (uint8_t)((i + 1 < MSQ_DEPTH) ? (i + 1) : 0xFF);
	}
	ms.q_free_head = 0;
	ms.q_free_count = MSQ_DEPTH;
	for (int k = 0; k < 2; k++) {
		ms.q_head[k] = ms.q_tail[k] = 0xFF;
		ms.q_count[k] = 0;
	}
	ms.q_seq = 0;
}

static bool q_push(int k, const dmr_tx_burst_t *b, const uint8_t *lc)
{
	hotspotMsItem_t *it;
	uint8_t i;

	if ((ms.q == NULL) || (ms.q_free_count == 0)) {
		return false;
	}
	i = ms.q_free_head;
	ms.q_free_head = ms.q_next[i];
	ms.q_free_count--;
	it = &ms.q[i];
	it->b = *b;
	it->has_lc = (lc != NULL);
	if (lc != NULL) {
		memcpy(it->lc, lc, MS_LC_BYTES);
	}
	it->seq = ms.q_seq++;
	ms.q_next[i] = 0xFF;
	if (ms.q_tail[k] == 0xFF) {
		ms.q_head[k] = i;
	} else {
		ms.q_next[ms.q_tail[k]] = i;
	}
	ms.q_tail[k] = i;
	ms.q_count[k]++;
	return true;
}

static int q_pick(void)
{
	int best = -1;
	uint8_t best_seq = 0;

	for (int k = 0; k < 2; k++) {
		if (ms.q_count[k] == 0) {
			continue;
		}
		uint8_t seq = ms.q[ms.q_head[k]].seq;

		if ((best < 0) || (int8_t)(seq - best_seq) < 0) {
			best = k;
			best_seq = seq;
		}
	}
	return best;
}

static void q_pop(int k)
{
	uint8_t i;

	if (ms.q_head[k] == 0xFF) {
		return;
	}
	i = ms.q_head[k];
	ms.q_head[k] = ms.q_next[i];
	if (ms.q_head[k] == 0xFF) {
		ms.q_tail[k] = 0xFF;
	}
	ms.q_next[i] = ms.q_free_head;
	ms.q_free_head = i;
	ms.q_free_count++;
	ms.q_count[k]--;
}

// The repeater's BS answer lets the host frames go out through the MS path; before that BS_Dwn_Act wakes it.
static void hw_feed(uint32_t now_ms)
{
	const hal_dmr_modem_t *m = modem();

	if (!ms.enabled || (m == NULL) || (m->ms_begin == NULL) || (m->ms_queue == NULL) ||
	    (m->ms_space == NULL) || ms.waking) {
		return;
	}
	if (!ms.keyed) {
		if ((q_total() == 0) || !bs_synced(now_ms)) {
			return;
		}
		if (!m->ms_begin(DMR_ACCESS_IMPOLITE)) {
			return;
		}
		ms.keyed = true;
		ms.end_req = false;
	}
	for (int k = 0; k < 2; k++) {
		while ((ms.q_count[k] > 0) && (m->ms_space((int8_t)(k + 1)) > MS_SPACE_MARGIN)) {
			hotspotMsItem_t *it = &ms.q[ms.q_head[k]];

			if (!m->ms_queue((int8_t)(k + 1), &it->b, it->has_lc ? it->lc : NULL)) {
				if (m->ms_abort != NULL) {
					m->ms_abort();
				}
				ms.keyed = false;
				return;
			}
			q_pop(k);
		}
	}
}

// Send BS_Dwn_Act through the modem's normal TX path before the MS session: the repeater answers with BS sync.
static void wake_poll(uint32_t now_ms)
{
	const hal_dmr_modem_t *m = modem();
	uint8_t csbk[12];
	dmr_tx_burst_t b;
	uint32_t id;
	int k;

	if (!ms.enabled || (m == NULL) || (m->tx_begin == NULL) || (m->tx_queue == NULL) ||
	    (m->tx_end == NULL)) {
		return;
	}
	if (bs_synced(now_ms)) {
		ms.wake_tries = 0;	// a data stream in progress still clears the wake attempts
		return;
	}
	if (ms.waking || ms.keyed) {
		return;
	}
	if (q_total() == 0) {
		ms.wake_tries = 0;
		return;
	}
	if (ms.wake_tries >= MS_WAKE_ATTEMPTS) {
		// The repeater did not answer: drop this start so a later host call can try again from a fresh count.
		if ((uint32_t)(now_ms - ms.wake_ms) >= MS_WAKE_LISTEN_MS) {
			q_clear();
			ms.wake_tries = 0;
		}
		return;
	}
	if ((ms.wake_tries > 0) && ((uint32_t)(now_ms - ms.wake_ms) < MS_WAKE_LISTEN_MS)) {
		return;
	}
	id = hotspot_dmr_id();
	if (id == 0) {
		return;
	}
	k = q_pick();
	if (k < 0) {
		return;
	}
	dmr_csbk_bs_activation(id, csbk);
	memset(&b, 0, sizeof(b));
	b.kind = DMR_BURST_CSBK;
	b.host_crc = true;
	b.len = 12;
	memcpy(b.payload, csbk, sizeof(csbk));
	if (!m->tx_begin(DMR_TIMING_OWN, (int8_t)(k + 1), DMR_ACCESS_IMPOLITE)) {
		return;
	}
	// The repeater expects the activation in the next two slots.
	for (int i = 0; i < 2; i++) {
		if (!m->tx_queue(&b)) {
			m->tx_abort();
			return;
		}
	}
	m->tx_end();
	ms.keyed = true;
	ms.waking = true;
	ms.wake_ms = now_ms;
	ms.wake_tries++;
}

static void rx_end(void)
{
	for (int k = 0; k < 2; k++) {
		if (hotspotUplinkCallOpen(&ms.rx[k].up)) {
			hotspotSlotLost(&ms.rx[k], k);
		}
		hotspotSlotReset(&ms.rx[k]);
	}
}

static void tx_end(void)
{
	const hal_dmr_modem_t *m = modem();

	if (ms.keyed && (m != NULL)) {
		if (ms.waking) {
			if (m->tx_abort != NULL) {
				m->tx_abort();
			}
		} else if (m->ms_abort != NULL) {
			m->ms_abort();
		} else if (m->tx_abort != NULL) {
			m->tx_abort();
		}
	}
	q_clear();
	ms.keyed = false;
	ms.end_req = false;
	ms.waking = false;
	ms.wake_tries = 0;
	for (int k = 0; k < 2; k++) {
		dmr_emb_rx_reset(&ms.tx[k].emb_rx);
		ms.tx[k].emb_valid = false;
		ms.tx[k].net_term = false;
	}
}

static void stop_state(void)
{
	rx_end();
	tx_end();
	hotspot_alt_data_reset();
	ms.bs_seen = false;
	memset(&ms.rx, 0, sizeof(ms.rx));
	memset(&ms.tx, 0, sizeof(ms.tx));
}

// Follow SET_CONFIG: mode and color code changes drop what belongs to the last one
static void follow_config(void)
{
	bool want = hotspot_ms_mode() && supported();
	uint8_t cc = hotspot_color_code();

	if (!want) {
		if (ms.enabled) {
			stop_state();
		}
		ms.enabled = false;
		return;
	}
	if (!ms.enabled || (cc != ms.cc)) {
		if (ms.enabled) {
			stop_state();
		}
		ms.cc = cc;
		ms.enabled = true;
	}
}

static bool alt_active(void)
{
	follow_config();
	return ms.enabled;
}

static void alt_poll(uint32_t now_ms)
{
	follow_config();
	if (!ms.enabled) {
		return;
	}
	for (int k = 0; k < 2; k++) {
		hotspotSlotPoll(&ms.rx[k], k, now_ms);
	}
	hw_feed(now_ms);
	wake_poll(now_ms);
	if (ms.keyed && !ms.end_req && (q_total() == 0) &&
	    ((uint32_t)(now_ms - ms.last_frame_ms) >= MS_GAP_MS)) {
		const hal_dmr_modem_t *m = modem();

		if ((m != NULL) && (m->ms_end != NULL)) {
			m->ms_end();
			ms.end_req = true;
		}
	}
}

static void alt_event(uint8_t kind, const dmr_burst_t *burst, uint32_t now_ms)
{
	follow_config();
	if (!ms.enabled) {
		return;
	}
	switch (kind) {
	case DMR_EV_BURST_RX:
		if (burst != NULL) {
			int k = (burst->ts == 1) ? 0 : 1;	// no slot number: slot 2, as the simplex engine

			if (burst->sync == DMR_SYNC_BS) {
				ms.bs_seen = true;
				ms.bs_ms = now_ms;
			}
			hotspotSlotBurst(&ms.rx[k], k, burst, now_ms);
			hw_feed(now_ms);
			wake_poll(now_ms);
		}
		break;
	case DMR_EV_TX_DONE:
		ms.keyed = false;
		ms.end_req = false;
		ms.waking = false;
		hw_feed(now_ms);
		wake_poll(now_ms);
		break;
	case DMR_EV_TX_REJECTED:
		ms.keyed = false;
		ms.end_req = false;
		ms.waking = false;
		ms.bs_seen = false;	// the modem lost it: wake again
		hw_feed(now_ms);
		wake_poll(now_ms);
		break;
	case DMR_EV_SYNC_LOST:
		ms.bs_seen = false;
		break;
	default:
		break;
	}
}

static void frame_emb(const uint8_t *frame, uint8_t *emb_hi, uint8_t frag[4], uint8_t *emb_lo)
{
	uint8_t mid[6];

	for (int k = 0; k < 6; k++) {
		mid[k] = (uint8_t)((frame[13 + k] << 4) | (frame[14 + k] >> 4));
	}
	*emb_hi = mid[0];
	memcpy(frag, mid + 1, 4);
	*emb_lo = mid[5];
}

static uint8_t net_burst(int8_t ts, uint8_t control, const uint8_t *frame, dmr_tx_burst_t *burst,
			 const uint8_t **lc_out)
{
	int k = ts - 1;
	uint8_t c = hotspot_frame_control(control, frame);
	dmr_tx_burst_t b;
	const uint8_t *lc = NULL;

	memset(&b, 0, sizeof(b));
	if (c & MMDVM_DMR_SYNC_DATA) {
		uint8_t dt = c & 0x0F;

		if (dt == DMR_TYPE_IDLE) {
			return 0xFF;	// the host has nothing for this slot
		}
		if ((dt == DMR_TYPE_TERMINATOR_LC) && ms.tx[k].net_term) {
			// The host repeats the terminator (normally 3 times) so it survives a lost burst; here the
			// radio's own timing repeats bursts, so drop the repeats and send it once.
			return 0xFF;
		}
		b.kind = dt;
		b.host_crc = true;	// the host's CRC goes out as sent (CRC_MCU_Control)
		if ((dt == DMR_TYPE_VOICE_LC_HEADER) || (dt == DMR_TYPE_TERMINATOR_LC) || (dt == DMR_TYPE_PI_HEADER)) {
			dmrFecBptcDecode(frame, b.payload);
			b.len = 12;
			if (dt == DMR_TYPE_VOICE_LC_HEADER) {
				memcpy(ms.tx[k].emb_lc, b.payload, MS_LC_BYTES);
				ms.tx[k].emb_valid = true;
				dmr_emb_rx_reset(&ms.tx[k].emb_rx);
			}
		} else {
			dmrBurst_t d;

			if (!dmrDataFrameToBurst(dt, frame, &d) || (d.length > DMR_PAYLOAD_MAX)) {
				return MMDVM_NAK_INVALID;
			}
			b.len = d.length;
			memcpy(b.payload, d.payload, d.length);
		}
	} else {
		uint8_t index;

		if (c & MMDVM_DMR_SYNC_AUDIO) {
			index = 0;
		} else if (((c & 0x0F) >= 1) && ((c & 0x0F) <= 5)) {
			index = c & 0x0F;
		} else {
			index = (uint8_t)((ms.tx[k].net_index + 1) % 6);	// control byte 0: B-F follow in order
		}
		b.kind = DMR_BURST_VOICE;
		b.voice_index = index;
		b.len = DMR_VOICE_BYTES;
		hotspot_frame_voice(frame, b.payload);
		ms.tx[k].net_index = index;
		if ((index >= 1) && (index <= 4)) {
			// The host's embedded LC (talker alias and GPS pass through): used from the next superframe
			uint8_t hi, lo, frag[4], cc, lcss, out[MS_LC_BYTES];
			bool pi;

			frame_emb(frame, &hi, frag, &lo);
			uint16_t emb = (uint16_t)((hi << 8) | lo);

			if ((dmrFecEmbDecode(emb, &cc, &pi, &lcss) >= 0) &&
			    dmr_emb_rx_push(&ms.tx[k].emb_rx, frag, lcss, out)) {
				memcpy(ms.tx[k].emb_lc, out, MS_LC_BYTES);
				ms.tx[k].emb_valid = true;
			}
		} else if ((index == 0) && ms.tx[k].emb_valid) {
			lc = ms.tx[k].emb_lc;
		}
	}
	ms.tx[k].net_term = (b.kind == DMR_BURST_TERMINATOR_LC);
	*burst = b;
	*lc_out = lc;
	return 0;
}

static uint8_t alt_net_frame(uint8_t command, uint8_t control, const uint8_t *frame, uint32_t now_ms)
{
	const hal_dmr_modem_t *m = modem();
	int8_t ts = (command == MMDVM_DMR_DATA1) ? 1 : 2;
	dmr_tx_burst_t b;
	const uint8_t *lc;
	uint8_t r;

	follow_config();
	if (!ms.enabled || (m == NULL) || (m->ms_begin == NULL)) {
		return MMDVM_NAK_WRONG_MODE;
	}
	r = net_burst(ts, control, frame, &b, &lc);
	if (r == 0xFF) {
		return 0;
	}
	if (r != 0) {
		return r;
	}
	if (ms.q_free_count <= MS_SPACE_MARGIN) {
		return MMDVM_NAK_FULL;
	}
	bool first = (q_total() == 0);
	if (!q_push((int8_t)(ts - 1), &b, lc)) {
		return MMDVM_NAK_FULL;
	}
	if (first || (b.kind == DMR_BURST_DATA_HEADER)) {
		ms.wake_tries = 0;	// a new call (or a new data list) wakes again
	}
	hw_feed(now_ms);
	wake_poll(now_ms);
	ms.last_frame_ms = now_ms;
	return 0;
}

static void alt_net_abort(void)
{
	tx_end();
}

static bool alt_transmitting(void)
{
	const hal_dmr_modem_t *m = modem();

	return ms.keyed || ((m != NULL) &&
		(((m->ms_keyed != NULL) && m->ms_keyed()) || ((m->is_transmitting != NULL) && m->is_transmitting())));
}

static void alt_stopped(void)
{
	stop_state();
	ms.enabled = false;
}

static uint8_t alt_space(int8_t ts)
{
	(void)ts;
	int s = ms.q_free_count;

	s -= MS_SPACE_MARGIN;
	return (uint8_t)((s < 0) ? 0 : ((s > 255) ? 255 : s));
}

static const hotspot_alt_t alt = {
	.active = alt_active, .poll = alt_poll, .event = alt_event, .net_frame = alt_net_frame,
	.net_abort = alt_net_abort, .transmitting = alt_transmitting, .stopped = alt_stopped,
	.space = alt_space,
};

void hotspot_ms_init(hotspotMsItem_t *storage)
{
	memset(&ms, 0, sizeof(ms));
	ms.q = storage;
	q_clear();
	for (int k = 0; k < 2; k++) {
		hotspotSlotReset(&ms.rx[k]);
		dmr_emb_rx_reset(&ms.tx[k].emb_rx);
	}
	hotspot_set_alt_ms(&alt);
}

#endif
