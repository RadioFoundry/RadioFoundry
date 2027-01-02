// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// HR_C7000 DMR slot engine (hrc7000_dmr.h; docs/spec/modem-hrc7000.md 3, 5, 6)
#include <string.h>
#include "hrc7000_dmr.h"
#include "dmr/call/dmr_lc.h"
#include "dmr/fec/dmrFec.h"
#include "modem/hrc_common/hrc_soft.h"
#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
#include "hrc7000_bs.h"	// split duplex TX half: the BS outbound takes the chip over (e->bs)
#define BS_ACTIVE(e)	((e)->bs != NULL)
#else
#define BS_ACTIVE(e)	false
#endif

// RX_TYPE_INFO (2.7)
#define RTI_ERR_MASK		0x7F000000u	// bits 30:24
#define RTI_CRC8		(1u << 30)
#define RTI_GOLAY		(1u << 29)
#define RTI_QR			(1u << 28)
#define RTI_CS			(1u << 27)
#define RTI_CRC16		(1u << 26)
#define RTI_RS			(1u << 25)
#define RTI_BLOCK		(1u << 24)
#define RTI_CACH_AT		(1u << 23)

// System interrupt causes (2.4)
#define SYS_LATE_LC		(1u << 2)
#define SYS_DEFRAME		(1u << 3)
#define SYS_SHORT_LC		(1u << 4)	// a CACH short LC assembled (RX RAM 0x2B-0x2F)
#define SYS_ABNORMAL		((1u << 5) | (1u << 6) | (1u << 16))

// LAYER2 values (2.5)
#define L2_PASSIVE		0xC0u
#define L2_ACTIVE		0xC3u
#define L2_RX_FOLLOW		0xC4u	// b2 tx_slave_auto_mode: TX slots follow the receiver's (receive through a repeater)
// Active timing with the receive slot edges following the received sync (b3 rx_master_auto_update): without it the
// receiver keeps our own slot edges while we send, and a station in the other slot isn't deframed (2.5)
#define L2_ACTIVE_RX_FOLLOW	0xCBu
#define TXRX_NONE		0x00u
#define TXRX_RX			0x40u
#define TXRX_TX			0x80u
#define TXRX_RX_VOICE		0x8040u
#define TXRX_SYNC_RELEASE	0x800000u	// b23: release the receive slot sync
#define TXRX_TX_SYNC_RELEASE	0x400000u	// b22: release the transmit slot sync
#define SLOTON_OFF		0x00u
#define SLOTON_RXTX		0x05u
// b5 dll_rx_open_tx (write 1, clears itself): the TX slot built from the receive slot, with LAYER2_CONTROL passive
// (tx_slave_auto_mode 0) and b0 dll_tx_slot_on set (DS 10.2.2.17)
#define SLOTON_RX_OPEN_TX	0x20u

// The chip slot the RX timeslot interrupt decides is the one LAYER2_STATUS b30 shows then (0), not the one after it
// (1). With the flag on the other slot the chip leaves the voice RAM unwritten, and every voice burst reads the same
// stale bytes: silence with every counter clean (voice.rx_peak about 6, exactly 3 bit errors a frame). 0 on every
// HR_C7000 radio measured (2026-10-17 to 2026-10-22, docs/spec/modem-hrc7000.md; one had the old
// default of 1). A board can still override it
#ifndef HRC7000_RX_NEXT_SLOT_XOR
#define HRC7000_RX_NEXT_SLOT_XOR	0u
#endif

#define VOICE_LOST_TICKS	13u	// about 390 ms without a voice burst on the call's slot
#define LOCAL_CC_ANY		(1u << 8)	// cc_opt 1: deframe a burst of any color code
#define RF_MODE_SYNC_AUTO	(1u << 12)	// adjustsyncmax: dynamic sync threshold; must be 0 with cc_opt 1
#define BUSY_US			360000u	// polite access: activity in the last 360 ms, unless a call ended with it
#define RX_LOST_TICKS		13u	// a reception is over (390 ms without a burst taken)
#define RX_IDLE_TICKS		20u	// slot timing but nothing taken for 600 ms: the timing is stale
#define POST_TX_HOLD_TICKS	5u	// after a direct transmission: an answer is awaited on our slot timing for 150 ms
#define SLOT_US			30000u
#define TC_LOCK			4u	// a repeater's slot numbering: this many BS bursts in a row with TC alternating
#define TC_LOCK_WAIT_TICKS	33u	// an aligned start through a repeater waits this long for the lock (1 s)
#define PA_OFF_US		20000u	// the PA goes off at the first tick at least this long after the RF TX interrupt
#define STALL_US		200000u
#define SYS_STUCK_US		50000u	// a system request pending this long with no handler run: its interrupt was lost
#define SYS_LOOPS		4u
#define AT_FRESH_TICKS		4u	// a slot's CACH AT bit is reported with the ticks for two frames after it was read

// TXS_LOCK: an aligned start through a repeater waits, still receiving, for the TC lock before it arms
enum { TXS_IDLE, TXS_LOCK, TXS_ARMING, TXS_RUN, TXS_DRAIN };
#define KIND_UNSET		0xFEu

static const uint8_t ambe_silence[9] = { 0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B };

// --- Pure helpers ---

void hrc7000_dmr_decode(uint32_t rti, hrc7000_rx_status_t *st)
{
	uint8_t vb = (uint8_t)((rti >> 12) & 0x7u);
	uint8_t dt = (uint8_t)((rti >> 8) & 0xFu);
	uint8_t sync_type = (uint8_t)(rti & 0x3u);
	static const uint8_t fam[4] = { DMR_SYNC_MS, DMR_SYNC_BS, DMR_SYNC_TS1, DMR_SYNC_TS2 };

	st->cc = (uint8_t)((rti >> 4) & 0xFu);
	st->sync = fam[(rti >> 2) & 0x3u];
	st->tc = (uint8_t)((rti >> 22) & 0x1u);
	st->chip_slot = (uint8_t)((rti >> 19) & 0x1u);
	st->pi = ((rti >> 17) & 0x1u) != 0;
	st->lcss = (uint8_t)((rti >> 15) & 0x3u);
	st->at = (rti & RTI_CACH_AT) != 0;
	st->voice_index = 0;
	if (vb >= 1 && vb <= 6) {
		st->kind = DMR_BURST_VOICE;
		st->voice_index = (uint8_t)(vb - 1u);
		// Burst A has no EMB (nothing to check); B-F carry the QR coded EMB
		st->crc_ok = vb == 1 ? true : (rti & RTI_QR) == 0;
		return;
	}
	if (sync_type != 2 || dt > DMR_BURST_RATE_1_DATA) {
		st->kind = HRC7000_KIND_NONE;	// RC, EMB-only without a number, reserved types
		st->crc_ok = false;
		return;
	}
	st->kind = dt;
	switch (dt) {
	case DMR_BURST_VOICE_LC_HEADER:
	case DMR_BURST_TERMINATOR_LC:
		st->crc_ok = (rti & (RTI_RS | RTI_GOLAY)) == 0;
		break;
	case DMR_BURST_RATE_12_DATA:
	case DMR_BURST_RATE_34_DATA:
	case DMR_BURST_RATE_1_DATA:
		st->crc_ok = (rti & (RTI_BLOCK | RTI_GOLAY)) == 0;	// informative: the packet CRC-32 decides
		break;
	case DMR_BURST_IDLE:
		st->crc_ok = (rti & RTI_GOLAY) == 0;
		break;
	default:	// PI header, CSBK, MBC, data header
		st->crc_ok = (rti & (RTI_CRC16 | RTI_GOLAY)) == 0;
		break;
	}
}

uint8_t hrc7000_dmr_payload_len(uint8_t kind)
{
	switch (kind) {
	case DMR_BURST_VOICE:
		return DMR_VOICE_BYTES;
	case DMR_BURST_RATE_34_DATA:
		return 18;
	case DMR_BURST_RATE_1_DATA:
		return 24;
	default:
		return 12;
	}
}

uint32_t hrc7000_dmr_send_type(uint8_t kind, uint8_t voice_index, bool lcss)
{
	static const uint8_t lcss_of[6] = { 0, 1, 3, 3, 2, 0 };	// user guide superframe: 0x08 0x19 0x2B 0x3B 0x4A 0x50
	if (kind == DMR_BURST_VOICE) {
		uint8_t i = voice_index % 6u;
		return 0x08u | ((uint32_t)i << 4) | (lcss ? lcss_of[i] : 0u);
	}
	return (uint32_t)(kind & 0xFu) << 4;
}

uint8_t hrc7000_dmr_emb_checksum(const uint8_t lc[9])
{
	uint32_t s = 0;
	for (int i = 0; i < 9; i++) {
		s += lc[i];
	}
	return (uint8_t)(s % 31u);
}

// --- Plumbing ---

static inline void w(hrc7000_dmr_t *e, uint32_t off, uint32_t v) { hrc7000_wr(e->dev, off, v); }
static inline uint32_t r(hrc7000_dmr_t *e, uint32_t off) { return hrc7000_rd(e->dev, off); }
static inline uint32_t now(hrc7000_dmr_t *e) { return e->ops->now_us(e->ops->ctx); }
static void lock(hrc7000_dmr_t *e) { if (e->ops->lock != NULL) e->ops->lock(e->ops->ctx); }
static void unlock(hrc7000_dmr_t *e) { if (e->ops->unlock != NULL) e->ops->unlock(e->ops->ctx); }

static uint8_t txq_count(const hrc7000_dmr_t *e)
{
	return (uint8_t)((e->txq_head + HRC7000_DMR_TXQ_DEPTH - e->txq_tail) % HRC7000_DMR_TXQ_DEPTH);
}

// Event slot to fill, or NULL when the queue is full (counted)
static hrc7000_dmr_evslot_t *ev_alloc(hrc7000_dmr_t *e)
{
	uint8_t next = (uint8_t)((e->evq_head + 1u) % HRC7000_DMR_EVQ_DEPTH);
	if (next == e->evq_tail) {
		e->st.ev_overflow++;
		return NULL;
	}
	hrc7000_dmr_evslot_t *s = &e->evq[e->evq_head];
	memset(&s->ev, 0, sizeof s->ev);
	return s;
}

static void ev_commit(hrc7000_dmr_t *e)
{
	e->evq_head = (uint8_t)((e->evq_head + 1u) % HRC7000_DMR_EVQ_DEPTH);
	if (e->ops->notify != NULL) {
		e->ops->notify(e->ops->ctx);
	}
}

// kind: the event's kind, with its flags in bits 15-8
static void ev_simple(hrc7000_dmr_t *e, unsigned kind, int8_t ts, uint32_t arg)
{
	hrc7000_dmr_evslot_t *s = ev_alloc(e);
	if (s == NULL) {
		return;
	}
	s->ev.kind = (uint8_t)kind;
	s->ev.ts = ts;
	s->ev.flags = (uint8_t)(kind >> 8);
	s->ev.arg = arg;
	ev_commit(e);
}

static uint32_t tick_arg(const hrc7000_dmr_t *e)
{
	return e->tick != 0 ? e->tick : 1u;
}

// 5.2: the DMR state machine reset through FM (step 1, the WORK_MODE pair of 5.1), burst F EMB from the chip, passive
// timing, drop slot sync, receive the next slot, slots on
// LAYER2_CONTROL while receiving. Through a repeater the TX slots follow the receiver from the start (0xC4, as stock
// does), so a transmission needs no LAYER2 write: written at the key-up instead it left the receiver without slot sync
// for about 1 s (2.5), and building the TX slot from the receive slot there (SLOTON b5) put the bursts on the
// repeater's grid only for one of the two slots (issue 72)
static uint32_t l2_rx(const hrc7000_dmr_t *e)
{
	return e->cfg.repeater ? L2_RX_FOLLOW : L2_PASSIVE;
}

// Every modem interrupt request still pending, dropped. If the interrupt controller misses a request (gotchas 2.9),
// the request keeps its line high, and a controller that acts on the line rising then never sees that source again.
// Not RF RX (a board's own handler may have it armed) nor the PCM pair (the audio driver's)
static void clear_requests(hrc7000_dmr_t *e)
{
	w(e, C7_INTERP_CLEAR, C7_INT_TS_TX | C7_INT_TS_RX | C7_INT_RF_TX);
	w(e, C7_SYS_INTERP_CLEAR, r(e, C7_SYS_INTERP_LIST));
}

// LOCAL_CC: the code we send, and with a filter the only one deframed (cc_opt 0). Without a filter, cc_opt 1 deframes
// every code. A scan through the codes heard nothing on air: it stepped on timeslot interrupts, which stop while the
// chip hears a code it doesn't deframe. cc_opt 1 needs the fixed sync threshold, so RF_MODE b12 follows it, cleared
// before cc_opt goes to 1 and set after it goes back to 0
static void set_cc(hrc7000_dmr_t *e, uint8_t cc)
{
	bool any = e->cc_filter < 0;
	uint32_t mode = r(e, C7_RF_MODE);
	uint32_t want = any ? mode & ~RF_MODE_SYNC_AUTO : mode | RF_MODE_SYNC_AUTO;

	if (any && want != mode) {
		w(e, C7_RF_MODE, want);
	}
	w(e, C7_LOCAL_CC, (cc & 0xFu) | (any ? LOCAL_CC_ANY : 0u));
	if (!any && want != mode) {
		w(e, C7_RF_MODE, want);
	}
}

// The engine runs from RAM (platform/hrc7000/common.ld), which is short: what is off its deadlines or a few
// instructions a burst goes in flash (.flashfunc) like the task-side code
#define ENG_FLASHFUNC	__attribute__((section(".flashfunc"), noinline))

// A voice call that stopped without a terminator leaves state in the chip that the restart's writes don't clear: the
// next call joined late then lost its first 1.7 s (measured, modem-hrc7000.md 5.2)
ENG_FLASHFUNC static void open_call_clear(hrc7000_dmr_t *e)
{
	if (e->voice_open != 0) {
		e->voice_open = 0;
		hrc7000_protocol_reset(e->dev);
		e->st.rx_call_resets++;
	}
}

// Every burst taken, on either slot: voice opens its chip slot's call, a good terminator closes it
ENG_FLASHFUNC static void open_call_track(hrc7000_dmr_t *e, const hrc7000_rx_status_t *s, uint32_t rti)
{
	uint8_t bit = (uint8_t)(1u << s->chip_slot);
	if (s->kind == DMR_BURST_VOICE || (rti & 0x3u) == 1u) {	// 1: a burst A, numbered or not
		e->voice_open |= bit;
	} else if (s->kind == DMR_BURST_TERMINATOR_LC && s->crc_ok) {
		e->voice_open &= (uint8_t)~bit;
	}
}

static void chip_rx_restart(hrc7000_dmr_t *e)
{
	open_call_clear(e);
	clear_requests(e);	// the restart discards what they would report; a stale one would keep its source dead
	if (e->tx_state == TXS_IDLE) {
		e->cc_cur = e->cc_filter >= 0 ? (uint8_t)e->cc_filter : e->cc_cur;
		set_cc(e, e->cc_cur);
	}
	w(e, C7_WORK_MODE, C7_WORK_MODE_FM);
	w(e, C7_WORK_MODE, C7_WORK_MODE_DMR);
	w(e, C7_VOICE_EMB_CTRL, e->tx_state == TXS_LOCK ? 0x00 : 0x02);	// 0: a start waits here for the TC lock (tx_begin)
	w(e, C7_LAYER2_CONTROL, l2_rx(e));
	w(e, C7_LAYER2_SLOTON, SLOTON_OFF);
	// The TX slot sync too, as stock does: kept, the TX slots stayed at the phase of our last transmission (the
	// wake-up, in our own timing) instead of taking the receiver's, and calls went out 10-20 ms off the repeater's
	// slot grid (issue 72, SDR bench, 2026-10-18). An SFR's aligned start builds its TX slot from the receiver the
	// same way, so every channel releases both
	w(e, C7_LAYER2_TXRX_CTRL, TXRX_SYNC_RELEASE | TXRX_TX_SYNC_RELEASE);
	w(e, C7_LAYER2_TXRX_CTRL, TXRX_RX);
	w(e, C7_LAYER2_SLOTON, SLOTON_RXTX);
	e->voice_chip_slot = -1;
	e->voice_slots = 0;
	e->voice_seq[0].active = e->voice_seq[1].active = false;
	e->tc_slot[0] = e->tc_slot[1] = 0;
	e->tc_agree = 0;
	e->cach_seen = false;
	e->at_flags[0] = e->at_flags[1] = 0;
	e->emb_pending = 0;
	// What was heard is gone with the slot timing. Kept, the polite check went on seeing a busy channel: an empty
	// channel gives no timeslot interrupts after the restart, so rx_resync never aged it out, and every PTT after a
	// data response was refused until the radio left DMR (on the SDR bench, 2026-11-03)
	e->rx_any = false;
	e->t_resync = now(e);
	e->resync_pending = false;
	e->idle_ticks = RX_IDLE_TICKS;
	e->st.rx_restarts++;
}

// The end of a direct transmission (5.2a): receive on, in passive timing from the next slot, without the restart. A
// restart there came about 25 ms into the slot after our terminator, where a confirmed data answer is already being
// received: the chip then reported it with BS sync (a timeslot from a TC bit there is none of) and on some radios a
// header CRC error, and the answer was lost (on the SDR bench, an MS simulator answering 30 ms after the start of our
// terminator). The slot syncs stay at our timing, on which a direct answer comes, until the channel has been quiet for
// POST_TX_HOLD_TICKS: rx_resync then restarts the receiver, so a station on a timing of its own is taken from then on
static void rx_hold(hrc7000_dmr_t *e)
{
	w(e, C7_LAYER2_CONTROL, L2_PASSIVE);
	w(e, C7_LAYER2_TXRX_CTRL, TXRX_RX);
	e->voice_chip_slot = -1;
	e->voice_slots = 0;
	e->voice_seq[0].active = e->voice_seq[1].active = false;
	e->tc_slot[0] = e->tc_slot[1] = 0;
	e->tc_agree = 0;
	e->cach_seen = false;
	e->emb_pending = 0;
	e->rx_any = false;	// the polite check's busy window starts again, as after a restart
	e->t_resync = now(e);
	e->resync_pending = true;
	e->idle_ticks = POST_TX_HOLD_TICKS;
	e->st.rx_holds++;
}

// The receiver's slot timing is dropped (5.2) when it stops giving bursts: at the end of a reception, and while the
// chip keeps the timing of a sender that left (it then only reports unusable and abnormal slots and takes no new
// call). After a restart, only new modem activity schedules another one.
// Modem activity: the stale count starts with the first after a restart (counting the slot it reports), not at the
// restart. After a long silence (an empty channel gives no slot interrupts) a count from the restart had run out, and
// the first interrupt of the next call restarted the receiver under its header. An armed count (a hold after TX) keeps
// its start
static void resync_arm(hrc7000_dmr_t *e)
{
	if (!e->resync_pending) {
		e->t_resync = now(e) - SLOT_US;
		e->resync_pending = true;
	}
}

static void rx_resync(hrc7000_dmr_t *e)
{
	if (!e->resync_pending) {
		return;
	}
	uint32_t quiet = now(e) - (e->rx_any ? e->t_rx : e->t_resync);
	if (quiet > (e->rx_any ? RX_LOST_TICKS : e->idle_ticks) * SLOT_US) {
		if (e->rx_any) {
			e->st.rx_lost++;
		} else {
			e->st.rx_stale++;
		}
		if (e->voice_chip_slot >= 0) {	// the restart drops the call: report it as rx_tick would have
			ev_simple(e, DMR_EV_VOICE_LOST, e->tc_slot[e->voice_chip_slot], tick_arg(e));
		}
		chip_rx_restart(e);
	}
}

static void rf_off(hrc7000_dmr_t *e)
{
	if (e->rf_tx) {
		e->rf_tx = false;
		uint32_t ms = (now(e) - e->t_rf_tx) / 1000u;
		e->st.last_pa_ms = (uint8_t)(ms > 255u ? 255u : ms);
		e->ops->rf(e->ops->ctx, false);
		ev_simple(e, DMR_EV_TX_SLOT_ENDED, e->tx_ts, tick_arg(e));
	}
}

// End of a transmission: RF off, queue emptied, TX_DONE, receiver back (6.3); restart: the full receiver restart
// even on a direct channel (a stall: it drops a lost interrupt request)
static void tx_finish(hrc7000_dmr_t *e, bool restart)
{
	w(e, C7_LAYER2_TXRX_CTRL, TXRX_NONE);
	rf_off(e);
	e->txq_tail = e->txq_head;
	e->tx_state = TXS_IDLE;
	e->tx_listen = false;
	e->st.tx_done++;
	// Through a repeater the restart at once, as the original firmware does: both slot syncs released and a new TC
	// lock, so the next transmission's slots come from the repeater's timing, not ours (issue 72). Direct: the hold
	if (restart || e->cfg.repeater || BS_ACTIVE(e)) {
		chip_rx_restart(e);
	} else {
		e->cc_cur = e->cc_filter >= 0 ? (uint8_t)e->cc_filter : e->cc_cur;
		set_cc(e, e->cc_cur);
		rx_hold(e);
	}
	ev_simple(e, DMR_EV_TX_DONE, e->tx_ts, tick_arg(e));
}

// --- Transmit ---

static void write_tx_ram(hrc7000_dmr_t *e, const uint8_t *p, uint8_t n)
{
	for (uint8_t i = 0; i < n; i++) {
		e->dev->buf[C7_TX_RAM + i] = p[i];
	}
}

// The data sync pattern the next burst is sent with (2.2); the chip sends a voice burst with its complement
static void set_send_sync(hrc7000_dmr_t *e, uint8_t family)
{
	static const uint32_t pattern[][2] = {
		[DMR_SYNC_MS] = { 0xD5D7F7, 0x7FD757 }, [DMR_SYNC_BS] = { 0xDFF57D, 0x75DF5D },
		[DMR_SYNC_TS1] = { 0xF7FDD5, 0xDDFD55 }, [DMR_SYNC_TS2] = { 0xD7557F, 0x5FF7F5 },
	};
	if (family == e->send_sync || family < DMR_SYNC_MS || family > DMR_SYNC_TS2) {
		return;
	}
	w(e, C7_SEND_DATA_SYNC_H, pattern[family][0]);
	w(e, C7_SEND_DATA_SYNC_L, pattern[family][1]);
	e->send_sync = family;
}

static void arm(hrc7000_dmr_t *e, const dmr_tx_burst_t *b)
{
	uint8_t kind = b->kind;
	set_send_sync(e, b->sync_override != DMR_SYNC_NONE ? b->sync_override : DMR_SYNC_MS);
	if (kind == DMR_BURST_VOICE) {
		uint8_t idx = (uint8_t)(b->voice_index % 6u);
		for (uint8_t i = 0; i < DMR_VOICE_BYTES; i++) {
			e->dev->buf[C7_VOICE_RAM + i] = i < b->len ? b->payload[i] : ambe_silence[i % 9u];
		}
		if (idx == 0) {
			// Burst A: the LC the chip spreads over B-E, with its 5-bit checksum (2.8)
			const uint8_t *lc = e->emb_set ? e->emb_lc : e->call_lc;
			uint8_t buf10[10];
			memcpy(buf10, lc, 9);
			buf10[9] = hrc7000_dmr_emb_checksum(lc);
			write_tx_ram(e, buf10, 10);
		}
		e->next_voice = (uint8_t)((idx + 1u) % 6u);
		w(e, C7_LAYER2_SEND_TYPE, hrc7000_dmr_send_type(kind, idx, e->lcss));
	} else {
		uint8_t n;
		uint8_t buf[24];
		memset(buf, 0, sizeof buf);
		switch (kind) {
		case DMR_BURST_VOICE_LC_HEADER:
		case DMR_BURST_TERMINATOR_LC:
			// 9 LC bytes and 3 zero bytes: the chip adds RS(12,9) with the header / terminator mask
			memcpy(buf, b->payload, b->len < 9 ? b->len : 9);
			if (kind == DMR_BURST_VOICE_LC_HEADER) {
				memcpy(e->call_lc, buf, 9);
			}
			n = 12;
			break;
		case DMR_BURST_PI_HEADER:
		case DMR_BURST_CSBK:
		case DMR_BURST_MBC_HEADER:
		case DMR_BURST_DATA_HEADER:
			// 10 bytes: the chip appends the CRC-16 with its mask; a host CRC can't be kept (gotchas 5.2)
			memcpy(buf, b->payload, b->len < 10 ? b->len : 10);
			n = 10;
			break;
		default:
			n = hrc7000_dmr_payload_len(kind);
			memcpy(buf, b->payload, b->len < n ? b->len : n);
			break;
		}
		write_tx_ram(e, buf, n);
		uint8_t f[4];
		if (dmrFecPrivacyFieldOfHeader(kind, b->payload, b->len, f)) {
			for (uint8_t i = 0; i < 4; i++)
				e->dev->buf[C7_TX_RAM + 0x29u + i] = f[i];
		}
		w(e, C7_LAYER2_SEND_TYPE, hrc7000_dmr_send_type(kind, 0, false));
		if (kind == DMR_BURST_VOICE_LC_HEADER || kind == DMR_BURST_PI_HEADER) {
			e->last_hdr = *b;
		}
	}
	w(e, C7_LAYER2_TXRX_CTRL, TXRX_TX);
	e->ops->pa_arm(e->ops->ctx);	// every arming starts the PA one-shot (hardware-dm32.md 8.6)
	e->last_kind = kind;
#if RFOUNDRY_RX_SETTLES
	e->tx_prev_arm = e->tx_last_arm;
#endif
	e->tx_last_arm = e->tick;
	e->tx_any = true;
	e->st.tx_bursts++;
}

// A slot we don't send in while transmitting. A call there needs the voice-access flag as in rx_tick: with 0x40 alone
// the chip reports voice bursts B-F without a burst number (modem-hrc7000.md 5.3)
static void listen_write(hrc7000_dmr_t *e)
{
	w(e, C7_LAYER2_TXRX_CTRL, !e->tx_listen ? TXRX_NONE
				  : (e->listen_voice || e->voice_chip_slot >= 0) ? TXRX_RX_VOICE : TXRX_RX);
}

// The slot just listened to, for a BS's outbound RC burst: EMB + RC in place of the sync (ETSI TS 102 361-1 6.4.2),
// which the chip doesn't report. Its receive tap holds each burst received, the CACH and then the burst deframed, a
// voice-layout burst's 48-bit sync / EMB / RC field first, in two areas (modem-hrc7000.md 5.4). The second area's first
// bytes are overwritten by the first's soft values, so its field is taken from its own soft values (one byte per bit,
// tap_symbol). An area unchanged since its last read holds the same burst, or a stale one, and is skipped. The chip
// acts on a slot set-up in the slot after, so a read sees the slot listened to before our last one: until that is a
// slot after our first burst (rc_live), what the tap holds came before this transmission (the cease that ended the last
// one, repeated in the hang time) and only its checksums are taken. One slot is listened to between two reads: one RC
// at most
#define TAP_AREA_0	(C7_RX_RAM + 0x30u + 3u)	// the field, after the CACH
#define TAP_SOFT_FIELD_0	(C7_RX_RAM + 0x48u)	// the first area's soft values, no CACH
#define TAP_SOFT_1	(C7_RX_RAM + 0x1C8u)		// the second area's soft values, no CACH
// The symbols before the field, in tap symbols: the area holds the field (24), the slot type's place (10: burst symbols
// 49-53, then 78-82) and then the info bits from burst symbol 0 (modem-hrc6000.md 5.8)
#define TAP_SYM_SLOT	24u
#define TAP_SYM_INFO	34u
#define TAP_SYM_BEFORE(s)	((s) >= 49u ? TAP_SYM_SLOT + (s) - 49u : TAP_SYM_INFO + (s))	// burst symbol s < 54
#define TAP_HARD_LEN	12u	// the field (6) and as many voice bytes: they change per burst
#define TAP_SOFT_LEN	(2u * (TAP_SYM_INFO + 49u))	// the soft values the symbols are taken from: up to the field
// Read after our burst is armed, off its deadline, so from flash
ENG_FLASHFUNC static uint32_t tap_hash(const volatile uint8_t *p, uint8_t n)
{
	uint32_t sum = 2166136261u;	// FNV-1a
	for (uint8_t i = 0; i < n; i++) {
		sum = (sum ^ p[i]) * 16777619u;
	}
	return sum;
}

// Area a's soft value of tap symbol at, DMR_SYMBOL_SOFT for +1: the first area's 6-bit signed (modem-hrc6000.md 5.8),
// the second's 7-bit while we send (modem-hrc7000.md 5.4), both negative for a 1. Where the first area's hard bits lie
// over its soft values (the field's first 6 symbols), from the bits
static inline int8_t tap_symbol(const hrc7000_dmr_t *e, int a, uint8_t at)
{
	const volatile uint8_t *buf = e->dev->buf;
	if (a == 0 && at < 6u) {
		return (int8_t)(dmrFecDibitSymbol((uint8_t)(buf[TAP_AREA_0 + at / 4u] >> (6u - 2u * (at % 4u))))
				* DMR_SYMBOL_SOFT);
	}
	int shift = a == 0 ? 2 : 1;
	return (int8_t)((int8_t)(buf[(a == 0 ? TAP_SOFT_FIELD_0 : TAP_SOFT_1) + 2u * at] << shift) >> shift);
}

ENG_FLASHFUNC static void rc_tap_read(hrc7000_dmr_t *e)
{
	// The checksums (tap_sum) of the first area's hard bits, the second's soft values and the first's soft
	// values. Bit i: checksum i changed. The bits are decoded when they changed, the symbols when their soft
	// values did (bit 3, the second area's symbols: its soft values, bit 1)
	static const uint16_t tap_at[3] = { TAP_AREA_0, TAP_SOFT_1, TAP_SOFT_FIELD_0 };
	unsigned changed = 0;
	for (int i = 0; i < 3; i++) {
		uint32_t sum = tap_hash(&e->dev->buf[tap_at[i]], i == 0 ? TAP_HARD_LEN : TAP_SOFT_LEN);
		changed |= (unsigned)(sum != e->tap_sum[i]) << i;
		e->tap_sum[i] = sum;
	}
	if (!e->rc_live || e->cc_filter < 0) {
		return;
	}
	changed |= (changed & 2u) << 2;
	e->st.rc_tap_changed += (uint32_t)(((changed & 5u) != 0) + ((changed >> 1) & 1u));
	int rank = -1;		// dmrFecRcRank of the best so far
	bool weak = false;
	uint8_t command = 0;
	// Both areas' bits first, then their symbols while no cease was found: a clean RC in one isn't sent as a weak one
	// the other gave
	for (int step = 0; step < 4 && rank < 2 - (step >> 1); step++) {
		int a = step & 1;
		if (!((changed >> step) & 1u)) {
			continue;
		}
		uint8_t c;
		if (step < 2) {
			uint8_t field[6];
			const volatile uint8_t *p = &e->dev->buf[a == 0 ? TAP_AREA_0 : TAP_SOFT_1];
			for (unsigned i = 0; i < 6u; i++) {
				field[i] = p[i];
			}
			for (unsigned i = 0; a != 0 && i < 48u; i++) {	// negative: a 1, shifted in over the soft values
				field[i / 8u] = (uint8_t)(field[i / 8u] << 1 | ((p[i] >> 6) & 1u));
			}
			bool w;
			if (dmrFecRcFromField(field, (uint8_t)e->cc_filter, &c, &w) >= 0 && dmrFecRcRank(c, w) > rank) {
				rank = dmrFecRcRank(c, w);
				command = c;
				weak = w;
			}
			continue;
		}
		// While we send, the receiver's symbol timing slides, 3 symbols in a minute: matched by its symbols,
		// with those before the field
		int8_t sym[DMR_CEASE_LATE + 24];
		for (unsigned i = 0; i < sizeof sym; i++) {
			sym[i] = tap_symbol(e, a, i < DMR_CEASE_LATE ? (uint8_t)TAP_SYM_BEFORE(54u + i - DMR_CEASE_LATE)
								: (uint8_t)(i - DMR_CEASE_LATE));
		}
		if (dmrFecCeaseFromSymbols(sym, (uint8_t)e->cc_filter, &c)) {
			rank = 1;
			command = c;
			weak = true;
		}
	}
	if (rank >= 0) {
		e->st.rc_tap++;
		ev_simple(e, DMR_EV_RC | (weak ? (unsigned)DMR_RC_WEAK << 8 : 0u), -1, dmrFecRcInfo(command));
	}
}

// In a TX state that ticks on the TX vector (not the TC lock wait, which still receives)
static bool tx_ticking(const hrc7000_dmr_t *e)
{
	return e->tx_state != TXS_IDLE && e->tx_state != TXS_LOCK;
}

// A repeater's slot numbering (modem-hrc7000.md 5.3): the CACH TC of BS-sourced bursts, locked once it alternated
// TC_LOCK times in a row; the estimate then runs on with the slot ticks. The first bursts after the receiver syncs
// to a repeater can carry a wrong TC (LAYER2_STATUS b31 still set): a TX slot picked from one of them was the wrong
// one about half the time (issue 72, on the SDR bench, 2026-10-18)
static void track_tc(hrc7000_dmr_t *e, const hrc7000_rx_status_t *s)
{
	e->rx_bs = s->sync == DMR_SYNC_BS;
	if (!e->rx_bs) {
		e->tc_agree = 0;
		return;
	}
	// A burst's deframe comes near the end of its slot, around the next timeslot interrupt: in the first half of a slot
	// it is the previous slot's burst. Counting it to the slot of the last interrupt either way set the estimate one
	// slot off in some runs and not others (on the SDR bench, 2026-10-18)
	uint32_t us = now(e) - e->t_tick;
	bool early = us < SLOT_US / 2u;
	uint32_t slot = e->tick - (early ? 1u : 0u);
	e->st.rx_deframe_ms = (uint8_t)(us / 1000u > 255u ? 255u : us / 1000u);
	bool next = e->tc_agree > 0 && s->tc != e->tc_prev && slot - e->tc_tick == 1u;
	e->tc_agree = next ? (uint8_t)(e->tc_agree < 255u ? e->tc_agree + 1u : 255u) : 1u;
	e->tc_prev = s->tc;
	e->tc_tick = slot;
	e->tc_est = early ? (uint8_t)(s->tc ^ 1u) : s->tc;	// the slot started at the last interrupt
	if (e->tc_agree >= TC_LOCK) {
		e->cach_seen = true;
	}
	// The same CACH's AT bit, for the slot its TC names (DMR_TICK_AT_*): a BS signal's inbound busy state
	e->at_tick[s->tc] = e->tick;
	e->at_flags[s->tc] = (uint8_t)(DMR_TICK_AT_KNOWN | (s->at ? DMR_TICK_AT_BUSY : 0u));
}

// The lock holds while the repeater is heard: a burst in the last 390 ms
static bool tc_locked(const hrc7000_dmr_t *e)
{
	return e->tc_agree >= TC_LOCK && e->tick - e->tc_tick <= RX_LOST_TICKS;
}

// Aligned start (2.5): LAYER2_CONTROL stays passive and the TX slot is built from the receive slot. Writing
// LAYER2_CONTROL (0xC3, or 0xC4 for the TX slots to follow) left the receiver without slot sync for about 1 s, deaf to
// an SFR's inbound call (2026-10-16)
static void aligned_arm(hrc7000_dmr_t *e)
{
	w(e, C7_LAYER2_SLOTON, SLOTON_RXTX | SLOTON_RX_OPEN_TX);
	w(e, C7_LAYER2_TXRX_CTRL, TXRX_NONE);
	set_cc(e, e->cfg.cc >= 0 ? (uint8_t)e->cfg.cc : e->cc_cur);
	e->tx_state = TXS_ARMING;
}

// The TC lock wait, at each receive tick: arm once locked, give up (TX_REJECTED, nothing sent) after
// TC_LOCK_WAIT_TICKS: without the lock there is no slot on the repeater to key in
static void lock_tick(hrc7000_dmr_t *e)
{
	if (e->tx_abort_req) {
		tx_finish(e, false);
	} else if (tc_locked(e)) {
		e->st.txb_lock_wait = e->tx_wait;
		e->st.txb_tc_agree = e->tc_agree;
		e->st.txb_deframe_ms = e->st.rx_deframe_ms;
		// No LAYER2_CONTROL or SLOTON write: in 0xC4 the TX slots already follow the receiver. The coming slot is
		// received when the start listens: our first burst can be in the one after, and with both slots gone without
		// receiving, the receiver heard nothing for the whole transmission
		listen_write(e);
		set_cc(e, e->cfg.cc >= 0 ? (uint8_t)e->cfg.cc : e->cc_cur);
		e->tx_state = TXS_ARMING;
	} else if (++e->tx_wait > TC_LOCK_WAIT_TICKS) {
		e->st.tx_rejected++;
		e->st.txb_lock_wait = e->tx_wait;
		ev_simple(e, DMR_EV_TX_REJECTED, e->tx_ts, 1u);	// arg 1: no slot timing to align to
		tx_finish(e, false);
	}
}

// Nothing left to send: the last burst goes on air now. On our own timing in direct mode the receive slot sync is
// released here. The receiver hears the channel until our first burst's RF switch, and slot timing taken from anything
// then ran on unseen through the transmission: the hold after it (rx_hold) kept that timing, not ours, and an answer at
// another phase was lost. Nothing on the channel is heard from here until our burst ends, so none is left to come back.
// Aligned, or listening while we send, the timing is a sender's we follow: kept. Once a transmission, so from flash
ENG_FLASHFUNC static void drain_begin(hrc7000_dmr_t *e)
{
	bool release = e->tx_timing == DMR_TIMING_OWN && !e->tx_listen && !e->cfg.repeater;
	w(e, C7_LAYER2_TXRX_CTRL, release ? TXRX_SYNC_RELEASE : TXRX_NONE);
	e->tx_state = TXS_DRAIN;
}

static void tx_tick(hrc7000_dmr_t *e)
{
	if (e->tx_abort_req) {
		tx_finish(e, false);
		return;
	}
	// The slot just listened to ends now, ours starts: its tap is read once ours is set up (the decode is flash code)
	bool tap = e->tx_listen && e->tx_state == TXS_RUN && e->tx_our_next;
	bool armed = e->tx_any;		// a burst of ours before this tick's
	switch (e->tx_state) {
	case TXS_ARMING:
		// Own timing: the first slot is ours. Aligned to an SFR or a direct-mode station (no CACH): the slot whose
		// number (LAYER2_STATUS b31) is ours; the first one after an aligned start is the one the received bursts
		// came in (on the SDR bench, 2026-10-16)
		// Through a repeater: the next slot is ours when the one starting now (the TC estimate) is the other TS
		if (e->tx_timing != DMR_TIMING_ALIGNED) {
			e->tx_our_next = true;
		} else if (e->tx_bs) {
			e->tx_our_next = (e->tc_est ^ 1u) == (uint8_t)(e->tx_ts - 1);
			uint32_t us = e->t_tick - e->t_rx_tick;
			e->st.txa_rx_us = (uint16_t)(us / 100u > 65535u ? 65535u : us / 100u);
			e->st.txa_est = (uint8_t)(e->tc_est | (e->tx_our_next ? 2u : 0u));
		} else {
			uint32_t b31 = (r(e, C7_LAYER2_STATUS) >> 31) & 1u;
			e->tx_our_next = b31 == e->tx_chip_slot;
			uint32_t us = e->t_tick - e->t_rx_tick;
			e->st.txa_rx_us = (uint16_t)(us / 100u > 65535u ? 65535u : us / 100u);
			e->st.txa_est = (uint8_t)(b31 | (e->tx_our_next ? 2u : 0u));
		}
		e->tx_state = TXS_RUN;
		// fall through
	case TXS_RUN:
		if (!e->tx_our_next) {
			listen_write(e);
			e->tx_our_next = true;
			break;
		}
		if (txq_count(e) > 0) {
			dmr_tx_burst_t b = e->txq[e->txq_tail];
			e->txq_tail = (uint8_t)((e->txq_tail + 1u) % HRC7000_DMR_TXQ_DEPTH);
			if (b.kind == DMR_BURST_EMPTY) {
				// Our slot left empty (an SFR's gap in the inbound call, gotchas 14.4): nothing armed, so no RF TX
				// interrupt; the slot still counts as ours for the caller and is received like the other one
				listen_write(e);
				e->st.tx_empty++;
				ev_simple(e, DMR_EV_TX_SLOT_STARTED, e->tx_ts, tick_arg(e));
				e->tx_our_next = false;
				break;
			}
			arm(e, &b);
		} else if (e->tx_end_req && e->tx_any) {
			drain_begin(e);
			break;
		} else if (e->last_kind == DMR_BURST_VOICE) {
			dmr_tx_burst_t s = { .kind = DMR_BURST_VOICE, .voice_index = e->next_voice, .len = 0 };
			e->st.tx_underrun++;
			arm(e, &s);
		} else if (e->last_kind == DMR_BURST_VOICE_LC_HEADER || e->last_kind == DMR_BURST_PI_HEADER) {
			dmr_tx_burst_t h = e->last_hdr;
			e->st.tx_underrun++;
			arm(e, &h);
		} else if (e->tx_any) {
			// Data or CSBK list ran out: end of the list
			drain_begin(e);
			break;
		} else {
			w(e, C7_LAYER2_TXRX_CTRL, TXRX_NONE);	// nothing queued yet: keep the turn
			break;
		}
		e->tx_our_next = false;
		break;
	case TXS_DRAIN:
		// The burst armed at tick k is on air in the slot from tick k+1 to k+2
		w(e, C7_LAYER2_TXRX_CTRL, TXRX_NONE);
		if ((uint32_t)(e->tick - e->tx_last_arm) >= 2u) {
			tx_finish(e, false);
		}
		break;
	default:
		break;
	}
	if (tap) {
		rc_tap_read(e);
		e->rc_live = armed;	// the next read's slot comes after a burst of ours
	}
}

// --- Receive ---

static void emb_drop(hrc7000_dmr_t *e, uint8_t cs) { e->emb_pending &= (uint8_t)~(1u << cs); }

// A CACH to number the slots from: a repeater channel, or a TC lock since the receiver synced (BS bursts in slots in a
// row, TC alternating) while BS bursts still come. A direct mode sender with BS sync (a simplex hotspot) keys every
// other slot with no CACH, so its TC is junk: numbered from it, its bursts landed on the other slot and the call was
// dropped (issue 928). Held past the lock itself: one missed burst breaks the run, and the other slot's bursts then
// went up unnumbered, taken as ours, until the lock came back
static bool cach_on_air(const hrc7000_dmr_t *e)
{
	return e->cfg.repeater || (e->cach_seen && e->tick - e->tc_tick <= RX_LOST_TICKS);
}

// The TS a burst with no slot number of its own counts as: the chip slot's last one known, else by chip slot
static int8_t chip_slot_ts(const hrc7000_dmr_t *e, uint8_t cs)
{
	return e->tc_slot[cs] != 0 ? e->tc_slot[cs] : (int8_t)(cs + 1);
}

// The slot number a burst goes up with (0: none). *dmo: the one an aligned start counts it as
static int8_t slot_ts(hrc7000_dmr_t *e, const hrc7000_rx_status_t *s, int8_t *dmo)
{
	switch (s->sync) {
	case DMR_SYNC_BS:
		if (!cach_on_air(e)) {
			// No slot number (dmr-modem.md 2.3: direct mode). An aligned reply keys as after MS sync
			*dmo = chip_slot_ts(e, s->chip_slot);
			return 0;
		}
		e->tc_slot[s->chip_slot] = (int8_t)(s->tc + 1);
		e->tc_slot[s->chip_slot ^ 1u] = (int8_t)(2 - s->tc);
		*dmo = (int8_t)(s->tc + 1);
		return *dmo;
	case DMR_SYNC_TS1:
	case DMR_SYNC_TS2:
		// TDMA direct mode sync names the slot too: kept for the voice bursts after it (no sync of their own), so
		// an SFR user tells the talker's copy from the repeat on every burst
		e->tc_slot[s->chip_slot] = s->sync == DMR_SYNC_TS1 ? 1 : 2;
		e->tc_slot[s->chip_slot ^ 1u] = s->sync == DMR_SYNC_TS1 ? 2 : 1;
		*dmo = e->tc_slot[s->chip_slot];
		return *dmo;
	default:
		*dmo = chip_slot_ts(e, s->chip_slot);
		return *dmo;
	}
}

static void rx_tick(hrc7000_dmr_t *e)
{
	if (e->voice_chip_slot >= 0 && (uint32_t)(e->tick - e->voice_tick) > VOICE_LOST_TICKS) {
		ev_simple(e, DMR_EV_VOICE_LOST, e->tc_slot[e->voice_chip_slot], tick_arg(e));
		e->voice_chip_slot = -1;
	}
	for (uint8_t cs = 0; cs < 2; cs++) {
		if ((e->voice_slots & (1u << cs)) && (uint32_t)(e->tick - e->voice_slot_tick[cs]) > VOICE_LOST_TICKS) {
			e->voice_slots &= (uint8_t)~(1u << cs);
			e->voice_seq[cs].active = false;
			emb_drop(e, cs);	// a call that faded after its LC: the next headerless caller must not show it
		}
	}
	rx_resync(e);
	uint32_t status = r(e, C7_LAYER2_STATUS);
	e->st.last_l2_status = status;
	uint8_t next = (uint8_t)((((status >> 30) & 1u) ^ HRC7000_RX_NEXT_SLOT_XOR) & 1u);
	// The voice-access flag on every chip slot with a call on it, not only the one of the last voice burst: without it
	// the chip leaves the voice RAM unwritten, and the burst reads the bytes of the last one decoded. An SFR user hears
	// voice on both slots, so a flag that followed the last burst was always on the wrong slot, and the listener played
	// the call's first decoded burst over and over (the three-radio SFR test, 2026-10-20)
	w(e, C7_LAYER2_TXRX_CTRL, (e->voice_slots & (1u << next)) ? TXRX_RX_VOICE : TXRX_RX);
}

#if CONFIG_DMR
// The soft values of a control burst whose CRC failed, for hrc7000_dmr_pop to combine (dmr-modem.md 2.2.1). The tap
// holds the burst just deframed at RX 0x48 (modem-hrc7000.md 5.4); while we send it reads another way, so not then
#define TAP_SOFT_0	(C7_RX_RAM + 0x48u + HRC_SOFT_INFO_OFS)
ENG_FLASHFUNC static void soft_stage(hrc7000_dmr_t *e, const dmr_burst_t *b, uint8_t *tag)
{
	dmrSoftComb_t *c = e->soft;
	bool control = b->kind == DMR_BURST_CSBK || b->kind == DMR_BURST_MBC_HEADER || b->kind == DMR_BURST_MBC_CONT ||
		       b->kind == DMR_BURST_DATA_HEADER;
	if (c == NULL || b->crc_ok || !control || e->tx_state != TXS_IDLE) {
		return;
	}
	int8_t *v = dmrSoftCombStage(c, tag);
	for (uint32_t i = 0; i < DMR_SOFT_BITS; i++) {
		v[i] = hrc_soft_value(e->dev->buf[TAP_SOFT_0 + i]);
	}
}
#endif

#if RFOUNDRY_RX_SETTLES
// A burst heard right after one of ours with an RF chip that settles in it (hrc7000_t.rx_settles): through its first half
// the soft values grow, and the caller's frequency offset fades out of them. The chip slices them at a fixed 16 and 0.
// That half is sliced again from the tap's second area (modem-hrc7000.md 5.4), with the size and offset that fit best
#define SETTLE_SOFT	(C7_RX_RAM + 0x1C8u + 48u)	// past the middle field
#define SETTLE_SYMBOLS	54	// up to the middle field: the first voice frame and half the second
#define SETTLE_EMPTY	128u	// all their sizes together in an area without a burst
#define SETTLE_OFS_MAX	12	// 1/64 of a soft value per symbol; with the steps next to it, about 1.2 kHz off
#define SETTLE_OFS_STEP	4

typedef struct {
	int8_t start;	// the level between inner and outer symbols at the burst's start, in 1/4
	int8_t rise;	// its rise per symbol, in 1/64; 0: a receiver at full size
	int8_t slope;	// the offset's fall per symbol, to 0 at the middle field
} settle_t;

// How far the soft values v (in halves) are from the nearest symbols, in 1/64, if the receiver settles as f says.
// Counted up to most. Those symbols go into half, if given
ENG_FLASHFUNC static uint32_t settle_fit(const int8_t v[SETTLE_SYMBOLS], settle_t f, uint32_t most, uint8_t *half)
{
	uint32_t miss = 0;
	for (int32_t k = 0; k < SETTLE_SYMBOLS && miss < most; k++) {
		int32_t x = v[k] * 32 - f.slope * (SETTLE_SYMBOLS - k), level = f.start * 16 + f.rise * k;
		int32_t size = x < 0 ? -x : x;
		bool outer = size > level;
		int32_t d = size - (outer ? level + level / 2 : level / 2);
		miss += (uint32_t)(d < 0 ? -d : d);
		if (half != NULL) {
			uint32_t sh = 6u - 2u * ((uint32_t)k & 3u);
			half[k >> 2] = (uint8_t)((half[k >> 2] & ~(3u << sh)) | ((x > 0 ? 2u : 0u) | outer) << sh);
		}
	}
	return miss;
}

ENG_FLASHFUNC static void rx_settle(hrc7000_dmr_t *e, uint8_t *voice)
{
	static const int8_t full[] = { 64, 54, 46 }, rises[] = { 12, 9, 16 };	// the usual deviation, and others
	// The burst armed three ticks ago went out in the slot before the one reported. It is the last one armed if the
	// slot since was left empty
	if (!e->dev->rx_settles || !tx_ticking(e) || (e->tick - e->tx_prev_arm != 3u && e->tick - e->tx_last_arm != 3u)) {
		return;
	}
	int8_t v[SETTLE_SYMBOLS];
	uint32_t sum = 0;
	for (uint32_t k = 0; k < SETTLE_SYMBOLS; k++) {
		// The soft value negated: b6 is 1 for a symbol over 0, also with a size of 0
		uint32_t x = e->dev->buf[SETTLE_SOFT + 2u * k], low = x & 0x3Fu, over = x >> 6 & 1u;
		uint32_t size = over && low != 0u ? 64u - low : low;
		// The area holds this burst if the signs are those of the chip's voice
		if (size > 2u && (voice[k >> 2] >> (7u - 2u * (k & 3u)) & 1u) != over) {
			return;
		}
		sum += size;
		int32_t half = size != 0u ? (int32_t)(2u * size) : 1;
		v[k] = (int8_t)(over ? half : -half);
	}
	if (sum < SETTLE_EMPTY) {
		return;
	}
	settle_t best = { full[0], 0, 0 };
	uint32_t miss = settle_fit(v, best, UINT32_MAX, NULL);
	for (uint32_t i = 1; i < sizeof full; i++) {
		settle_t f = { full[i], 0, 0 };
		uint32_t m = settle_fit(v, f, miss, NULL);
		if (m < miss) {
			miss = m;
			best = f;
		}
	}
	// Coarse over the whole range, from no offset outward, then the slopes next to the best
	for (uint32_t r = 0; r < sizeof rises; r++) {
		for (int32_t i = 0; i <= 2 * (SETTLE_OFS_MAX / SETTLE_OFS_STEP); i++) {
			settle_t f = { rises[r], rises[r], (int8_t)((i & 1 ? i + 1 : -i) / 2 * SETTLE_OFS_STEP) };
			uint32_t m = settle_fit(v, f, miss, NULL);
			if (m < miss) {
				miss = m;
				best = f;
			}
		}
	}
	if (best.start == full[0]) {
		return;		// settled already, and the chip's level is the right one
	}
	settle_t f = { best.start, best.rise, (int8_t)(best.slope - SETTLE_OFS_STEP) };
	for (uint32_t i = 1; i < 2u * SETTLE_OFS_STEP; i++) {
		f.slope++;
		uint32_t m = settle_fit(v, f, miss, NULL);
		if (m < miss) {
			miss = m;
			best = f;
		}
	}
	(void)settle_fit(v, best, UINT32_MAX, voice);
	e->st.rx_settle++;
}
#endif

// A voice burst of the call on this slot that the chip gave no number, or a wrong one (modem-hrc7000.md 5.3b): the slot
// count since the last one says which it is. After one misread burst the chip can go on for the rest of the call
// without numbers and without writing the voice RAM, while the sync and the EMB it reports stay good. Dropped, those
// bursts ended in the 390 ms loss and a restart: 0.5 to 1 s without voice (bench, 2026-12-29).
// The burst confirms the count with its sync (burst A) or a good EMB with the call's color code and the LCSS of its place
// (B-F: first, middle, middle, last, single; noise passes the first two at times). Without that only VOICE_BLIND_MAX in
// a row are taken, so a sender that left without a terminator isn't followed into noise.
// The chip can also lose the slot timing and find only the bursts A, by their sync. The second one in a row with no good
// burst between isn't taken: the loss and its restart bring the call back, where the bursts A alone kept it open
#define VOICE_BLIND_MAX	1u
ENG_FLASHFUNC static bool voice_by_count(hrc7000_dmr_t *e, uint32_t rti, hrc7000_rx_status_t *s)
{
	hrc_voice_seq_t *q = &e->voice_seq[s->chip_slot];
	uint32_t gap = e->tick - q->tick;
	uint32_t sync = rti & 0x3u;	// 0 EMB, 1 voice sync
	bool numbered = s->kind == DMR_BURST_VOICE;
	uint8_t want = 0;

	if (tx_ticking(e) || !q->active || sync > 1u || (!numbered && s->kind != HRC7000_KIND_NONE)) {
		return false;
	}
	if (q->last == HRC_VOICE_INDEX_UNKNOWN) {	// a header so far: only the voice sync starts the count
		q->lone = 0;
		if (numbered || sync != 1u) {
			return false;
		}
	} else {
		if (gap < 2u || (gap & 1u) != 0u || gap > VOICE_LOST_TICKS) {
			return false;
		}
		want = (uint8_t)((q->last + gap / 2u) % 6u);
	}
	if (sync == 1u && want != 0u) {
		return false;	// a superframe of its own: a numbered A starts the count again
	}
	bool emb = (rti & RTI_QR) == 0u;
	bool ours = q->cc == HRC_VOICE_CC_UNKNOWN || s->cc == q->cc;
	static const uint8_t lcss[6] = { 0xFF, 1, 3, 3, 2, 0 };
	bool sure = sync == 1u || (emb && ours && s->lcss == lcss[want]);
	if (sure) {
		q->blind = 0;
		q->lone = sync != 1u ? 0u : q->lone < 2u ? (uint8_t)(q->lone + 1u) : 2u;
		if (q->lone == 2u && !numbered) {
			q->blind = VOICE_BLIND_MAX;	// nor the one after it
			return false;
		}
	}
	if (numbered && s->voice_index == want && (sure || !emb || ours)) {
		return false;	// the chip has it right
	}
	if (!sure) {
		if (q->blind >= VOICE_BLIND_MAX) {
			return false;
		}
		q->blind++;
		s->cc = q->cc != HRC_VOICE_CC_UNKNOWN ? q->cc : s->cc;
	}
	s->kind = DMR_BURST_VOICE;
	s->voice_index = want;
	s->crc_ok = sure || want == 0u;
	e->st.rx_counted++;
	return true;
}

// The voice of the burst just deframed from the receive tap (5.4), for one the chip kept out of its voice RAM. The hard
// bits of chip slot 1 are whole; the soft values overwrite the end of chip slot 0's, so its voice comes from those
#define TAP_HARD_1	(C7_RX_RAM + 0x60u + 9u)	// after the CACH (3 bytes) and the sync / EMB field (6)
#define TAP_SOFT_VOICE	(C7_RX_RAM + 0x48u + 48u)
ENG_FLASHFUNC static void tap_voice(const hrc7000_dmr_t *e, uint8_t chip_slot, uint8_t v[DMR_VOICE_BYTES])
{
	if (chip_slot != 0u) {
		for (uint32_t i = 0; i < DMR_VOICE_BYTES; i++) {
			v[i] = e->dev->buf[TAP_HARD_1 + i];
		}
		return;
	}
	memset(v, 0, DMR_VOICE_BYTES);
	for (uint32_t i = 0; i < DMR_VOICE_BYTES * 8u; i++) {
		if ((e->dev->buf[TAP_SOFT_VOICE + i] & 0x20u) != 0u) {
			v[i / 8u] |= (uint8_t)(0x80u >> (i & 7u));
		}
	}
}

// A voice burst taken: its voice, from the tap where the chip kept it back, and the count for the next one
ENG_FLASHFUNC static void voice_note(hrc7000_dmr_t *e, const hrc7000_rx_status_t *s, bool counted, uint16_t sum,
				     uint8_t v[DMR_VOICE_BYTES])
{
	hrc_voice_seq_t *seq = &e->voice_seq[s->chip_slot];
	if (counted && sum == seq->sum) {
		tap_voice(e, s->chip_slot, v);
	}
	if (s->voice_index != 0u && s->crc_ok) {
		seq->cc = s->cc;
	} else if (!seq->active) {
		seq->cc = HRC_VOICE_CC_UNKNOWN;	// burst A has none on air: the one reported is noise
	}
	if (!seq->active) {
		seq->lone = 0;
	}
	seq->active = true;
	seq->last = s->voice_index;
	seq->next = (uint8_t)((s->voice_index + 1u) % 6u);
	seq->sum = sum;	// the RAM's own, so the next burst shows whether the chip wrote it
	seq->tick = e->tick;
}

static void rx_burst(hrc7000_dmr_t *e)
{
	uint32_t rti = r(e, C7_RX_TYPE_INFO);
	hrc7000_rx_status_t s;
	uint8_t voice_payload[DMR_VOICE_BYTES];
	e->st.last_rx_type_info = rti;
	if (tx_ticking(e)) {
		e->st.rx_in_tx[(e->tick - e->tx_last_arm) & 1u]++;	// which slot the chip hears in (tx_listen)
	}
	if (tx_ticking(e) && !e->tx_listen) {
		return;	// not receiving while we send, unless asked to (tx_listen)
	}
	hrc7000_dmr_decode(rti, &s);
	bool keyed_voice = tx_ticking(e) && e->tx_listen && e->voice_seq[s.chip_slot].active;
	if (s.kind == HRC7000_KIND_NONE && keyed_voice && (e->voice_slots & (1u << s.chip_slot)) &&
	    ((rti >> 12) & 0x7u) == 0u && (rti & 0x3u) == 0u) {
		s.kind = DMR_BURST_VOICE;
		s.voice_index = e->voice_seq[s.chip_slot].last;
		s.crc_ok = (rti & RTI_QR) == 0u;
	}
	bool counted = voice_by_count(e, rti, &s);
	open_call_track(e, &s, rti);
	if (s.kind == HRC7000_KIND_NONE) {
		e->st.rx_unusable++;
		return;
	}
	if (s.kind == DMR_BURST_VOICE) {
		for (uint8_t i = 0; i < DMR_VOICE_BYTES; i++) {
			voice_payload[i] = e->dev->buf[C7_VOICE_RAM + i];
		}
		hrc_voice_seq_t *seq = &e->voice_seq[s.chip_slot];
		uint16_t sum = hrc_voice_sum(voice_payload);
		// A burst A the chip found by its sync restarts the count, which can run on wrongly over a gap. A number left
		// over from an A comes without the sync
		bool found_a = s.voice_index == 0u && (rti & 0x3u) == 1u;
		if (keyed_voice && !found_a && (hrc_voice_seq_by_count(true, e->tick, seq, &s.voice_index, sum) &
				    HRC_VOICE_SEQ_STALE)) {
			return;
		}
		voice_note(e, &s, counted, sum, voice_payload);
	}
	track_tc(e, &s);	// first: the burst that completes the TC lock gets its slot number
	int8_t dmo = 0;
	int8_t ts = slot_ts(e, &s, &dmo);
	e->rx_ts = dmo;
	e->rx_tick = e->tick;
	e->t_rx = now(e);
	e->rx_any = true;
	e->rx_call_end = false;
	e->st.last_cc = s.cc;
	e->st.last_ts = ts;
	e->rx_chip_slot = s.chip_slot;
	e->st.rx_hist = (e->st.rx_hist << 4) | ((uint32_t)s.tc << 3) | ((uint32_t)s.chip_slot << 2) |
			((r(e, C7_LAYER2_STATUS) >> 30) & 3u);
	if (e->lock_ts != 0 && ts != e->lock_ts) {
		emb_drop(e, s.chip_slot);
		return;
	}
	// An MBC continuation is a block with no CRC of its own (the last one carries the whole MBC's), so the chip's flag
	// says nothing about it: it goes up and the caller checks the MBC
	bool header = s.kind != DMR_BURST_VOICE && s.kind != DMR_BURST_RATE_12_DATA && s.kind != DMR_BURST_RATE_34_DATA &&
		      s.kind != DMR_BURST_RATE_1_DATA && s.kind != DMR_BURST_MBC_CONT;
	if (header) {
		emb_drop(e, s.chip_slot);	// no voice call in progress on this slot, even with a bad CRC
	}
	// Every burst goes up, a bad CRC flagged (dmr-modem.md 2.2): the receivers check what they take, and a channel set to
	// accept an invalid CRC takes one that repeats. A bad LC changes no call state, except while we send: the chip's
	// verdict is wrong at times then, and the caller checks the LC itself or rebuilds it from the call's (gotchas 14.1;
	// an SFR lost every terminator heard while keyed to an RS flag)
	bool trust = s.crc_ok || e->tx_state != TXS_IDLE;
	if (!s.crc_ok) {
		e->st.rx_crc_err++;
	}
	hrc7000_dmr_evslot_t *slot = ev_alloc(e);
	if (slot == NULL) {
		return;
	}
	dmr_burst_t *b = &slot->burst;
	memset(b, 0, sizeof *b);
	b->kind = s.kind;
	b->voice_index = s.voice_index;
	b->sync = s.sync;
	b->cc = s.cc;
	b->ts = ts;
	b->crc_ok = s.crc_ok;
	b->pi = s.pi;
	b->in_step = true;
	b->len = hrc7000_dmr_payload_len(s.kind);
	if (s.kind == DMR_BURST_VOICE) {
		memcpy(b->payload, voice_payload, DMR_VOICE_BYTES);
#if RFOUNDRY_RX_SETTLES
		rx_settle(e, b->payload);
#endif
		if (e->emb_pending & (1u << s.chip_slot)) {
			memcpy(b->lc, e->emb_rx[s.chip_slot], 9);
			b->lc_valid = true;
			emb_drop(e, s.chip_slot);
		}
		e->voice_chip_slot = (int8_t)s.chip_slot;
		e->voice_tick = e->tick;
		e->voice_slots |= (uint8_t)(1u << s.chip_slot);
		e->voice_slot_tick[s.chip_slot] = e->tick;
		e->st.rx_voice++;
	} else {
		for (uint8_t i = 0; i < b->len; i++) {
			b->payload[i] = e->dev->buf[C7_RX_RAM + i];
		}
		switch (s.kind) {
		case DMR_BURST_VOICE_LC_HEADER:
		case DMR_BURST_PI_HEADER:
			if (s.kind == DMR_BURST_PI_HEADER) {
				e->st.rx_data++;
				// While we send, a voice burst or terminator can be misread as one, and the chip's verdict be wrong
				trust = dmr_crc16_ok(b->payload, DMR_CRC_MASK_PI);
			} else {
				memcpy(b->lc, b->payload, 9);
				b->lc_valid = trust;
				e->st.rx_lc_header += trust;
			}
			if (!trust) {
				break;
			}
			e->listen_voice = true;
			// The call's voice follows on this slot: burst A gets the flag too
			e->voice_slots |= (uint8_t)(1u << s.chip_slot);
			e->voice_slot_tick[s.chip_slot] = e->tick;
			e->voice_seq[s.chip_slot].active = true;
			e->voice_seq[s.chip_slot].last = HRC_VOICE_INDEX_UNKNOWN;
			e->voice_seq[s.chip_slot].next = 0;
			e->voice_seq[s.chip_slot].cc = s.cc;
			e->voice_seq[s.chip_slot].tick = e->tick;
			break;
		case DMR_BURST_TERMINATOR_LC:
			memcpy(b->lc, b->payload, 9);
			b->lc_valid = trust;
			if (!trust) {
				break;
			}
			if (e->voice_chip_slot == (int8_t)s.chip_slot) {
				e->voice_chip_slot = -1;
			}
			e->voice_slots &= (uint8_t)~(1u << s.chip_slot);
			e->voice_seq[s.chip_slot].active = false;
			e->listen_voice = false;
			// Direct mode: the call is over and the channel free, as the call stack's own check has it. A reply keyed
			// now is aligned to that call (DMR_CALL_ALIGN_MS, 300 ms) and was refused for the rest of the busy window.
			// Through a repeater a terminator is its hang, and a call there is impolite anyway (gotchas 1.8). Only a good
			// CRC (trust also takes a bad one while transmitting) and no call left on the other slot frees the channel
			e->rx_call_end = !e->cfg.repeater && e->voice_slots == 0 && s.crc_ok;
			e->st.rx_terminator++;
			break;
		case DMR_BURST_CSBK:
		case DMR_BURST_MBC_HEADER:
		case DMR_BURST_MBC_CONT:
			e->st.rx_csbk++;
			break;
		case DMR_BURST_IDLE:
			e->st.rx_idle++;
			break;
		default:
			e->st.rx_data++;
			break;
		}
	}
	slot->soft_tag = 0;
#if CONFIG_DMR
	soft_stage(e, b, &slot->soft_tag);
#endif
	slot->ev.kind = DMR_EV_BURST_RX;
	slot->ev.ts = ts;
	slot->ev.flags = 0;
	// The slot after the burst's (hrc7000_dmr.h): a deframe late in a slot is that slot's burst
	slot->ev.arg = tick_arg(e) + ((now(e) - e->t_tick >= SLOT_US / 2u) ? 1u : 0u);
	ev_commit(e);
}

// The tick's slot (the TC estimate once locked to a BS signal, else 0) and the AT bit of the last CACH that named it
static void push_tick(hrc7000_dmr_t *e)
{
	hrc7000_dmr_evslot_t *slot = ev_alloc(e);
	if (slot == NULL) {
		return;
	}
	int8_t ts = 0;
	uint8_t fl = 0;
	if (!tx_ticking(e) && tc_locked(e)) {
		uint8_t i = e->tc_est;
		ts = (int8_t)(i + 1u);
		if (e->tick - e->at_tick[i] <= AT_FRESH_TICKS) {
			fl = e->at_flags[i];
		}
	}
	slot->ev.flags = fl;
	slot->ev.kind = DMR_EV_SLOT_TICK;
	slot->ev.ts = ts;
	slot->ev.arg = tick_arg(e);
	ev_commit(e);
}

// --- ISRs ---

void hrc7000_dmr_isr_sys(hrc7000_dmr_t *e)
{
	e->st.sys_ints++;
	for (uint32_t n = 0; n < SYS_LOOPS; n++) {
		uint32_t list = r(e, C7_SYS_INTERP_LIST);
		if (list == 0) {
			break;
		}
		w(e, C7_SYS_INTERP_CLEAR, list);
		e->st.last_sys_list = list;
		if ((list & C7_SYS_FM_RX) != 0 && e->fm_rx != NULL) {
			e->fm_rx();
		}
		if (!e->running) {
			continue;
		}
#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
		if (e->bs != NULL) {
			hrc7000_bs_isr_sys(e, list);	// nothing is received meanwhile
			continue;
		}
#endif
		if (list & (SYS_DEFRAME | SYS_ABNORMAL)) {
			resync_arm(e);
		}
		if (list & SYS_LATE_LC) {
			// RX RAM is shared: keep the LC for the reporting chip slot, not the next slot heard (issue 495)
			e->st.late_entry++;
			uint32_t info = r(e, C7_RX_TYPE_INFO);
			hrc7000_rx_status_t s;
			hrc7000_dmr_decode(info, &s);
			emb_drop(e, s.chip_slot);
			if ((info & RTI_CS) == 0) {
				for (uint8_t i = 0; i < 9; i++) {
					e->emb_rx[s.chip_slot][i] = e->dev->buf[C7_RX_RAM + i];
				}
				e->emb_pending |= (uint8_t)(1u << s.chip_slot);
			}
		}
		if (list & SYS_DEFRAME) {
			rx_burst(e);
		}
		// A new short LC in RX RAM, read task-side (hrc7000_dmr_short_lc). Only while a CACH is on air: a
		// direct or SFR signal has no CACH, and the RAM keeps the last one
		if ((list & SYS_SHORT_LC) && e->rx_bs && cach_on_air(e) && !tx_ticking(e)) {
			e->slc_seq++;
		}
		if (list & SYS_ABNORMAL) {
			e->st.slot_abnormal++;
		}
	}
}

void hrc7000_dmr_isr_timeslot(hrc7000_dmr_t *e, bool tx_vector)
{
	w(e, C7_INTERP_CLEAR, tx_vector ? C7_INT_TS_TX : C7_INT_TS_RX);
	if (tx_vector) {
		e->st.ts_tx_ints++;
	} else {
		e->st.ts_rx_ints++;
	}
#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
	if (e->running && e->bs != NULL) {
		hrc7000_bs_isr_timeslot(e);	// either vector: the physical layer's slot clock
		return;
	}
#endif
	if (!e->running || tx_vector != tx_ticking(e)) {
		return;	// TX states tick on the TX vector, the rest on the RX vector
	}
	uint32_t t = now(e);
	// Slots alternate: the estimate is the TC of the slot now starting. Through a repeater the receive timing keeps
	// running when the TX slots take over (l2_rx), and the first TX-vector interrupt came either a slot after the
	// last receive one or about 5 ms after it, in the same slot: counted as a new slot there, the estimate was one
	// slot off and the call went out on the other slot (on the SDR bench, 2026-10-18)
	bool same_slot = tx_vector && !e->tick_tx && t - e->t_rx_tick < SLOT_US / 2u;
	if (!same_slot) {
		e->tc_est ^= 1u;
	}
	e->tick_tx = tx_vector;
	e->tick++;
	e->st.ticks++;
	e->t_tick = t;
	if (!tx_vector) {
		e->t_rx_tick = t;
	}
	e->timing = true;
	if (e->rf_tx && (uint32_t)(e->t_tick - e->t_rf_tx) >= PA_OFF_US) {
		rf_off(e);
	}
	if (tx_ticking(e)) {
		tx_tick(e);
	} else {
		if (e->tx_state == TXS_LOCK) {
			lock_tick(e);
		}
		if (!tx_ticking(e)) {
			resync_arm(e);
			rx_tick(e);	// armed: the TX vector ticks from the next slot
		}
	}
	e->st.tx_state = e->tx_state;
	push_tick(e);
}

void hrc7000_dmr_isr_rftx(hrc7000_dmr_t *e)
{
	w(e, C7_INTERP_CLEAR, C7_INT_RF_TX);
	e->st.rftx_ints++;
#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
	if (e->running && e->bs != NULL) {
		hrc7000_bs_isr_rftx(e);
		return;
	}
#endif
	if (!e->running || e->tx_state == TXS_IDLE || !e->tx_any) {
		return;
	}
	e->ops->rf(e->ops->ctx, true);	// FD6818 idle -> TX, 3.1 ms ahead of the burst
	e->rf_tx = true;
	e->t_rf_tx = now(e);
	ev_simple(e, DMR_EV_TX_SLOT_STARTED, e->tx_ts, tick_arg(e));
}

// --- Task side ---

void hrc7000_dmr_init(hrc7000_dmr_t *e, hrc7000_t *dev, const hrc7000_dmr_ops_t *ops)
{
	memset(e, 0, sizeof *e);
	e->dev = dev;
	e->ops = ops;
	e->lcss = true;
	e->cc_filter = -1;
	e->cfg.cc = -1;
	e->voice_chip_slot = -1;
	e->idle_ticks = RX_IDLE_TICKS;
	e->cc_cur = 1;
}

void hrc7000_dmr_run(hrc7000_dmr_t *e)
{
	lock(e);
	e->tx_state = TXS_IDLE;
	e->tx_listen = false;
	e->txq_tail = e->txq_head;
	e->rx_any = false;
	chip_rx_restart(e);
	e->sys_seen = e->st.sys_ints;	// the stuck request check starts over
	e->sys_waiting = false;
	e->running = true;
	unlock(e);
}

void hrc7000_dmr_halt(hrc7000_dmr_t *e)
{
	lock(e);
#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
	hrc7000_bs_release(e);	// leaving DMR ends the BS outbound too: PA off, the chip back in layer 2
#endif
	bool was_tx = e->tx_state != TXS_IDLE;
	w(e, C7_LAYER2_TXRX_CTRL, TXRX_NONE);
	rf_off(e);
	e->tx_state = TXS_IDLE;
	e->tx_listen = false;
	e->txq_tail = e->txq_head;
	e->running = false;
	if (was_tx) {
		ev_simple(e, DMR_EV_TX_DONE, e->tx_ts, tick_arg(e));
	}
	unlock(e);
}

bool hrc7000_dmr_pop(hrc7000_dmr_t *e, dmr_event_t *ev, dmr_burst_t *burst)
{
	if (e->evq_tail == e->evq_head) {
		return false;
	}
	const hrc7000_dmr_evslot_t *s = &e->evq[e->evq_tail];
	*ev = s->ev;
	if (ev->kind == DMR_EV_BURST_RX) {
		*burst = s->burst;
		ev->burst = burst;
#if CONFIG_DMR
		dmrSoftComb_t *c = e->soft;
		if (s->soft_tag != 0 && c != NULL) {
			(void)dmrSoftCombTake(c, s->soft_tag, burst->ts == 2 ? 1u : 0u, burst->payload);
		}
#endif
	} else {
		ev->burst = NULL;
	}
	e->evq_tail = (uint8_t)((e->evq_tail + 1u) % HRC7000_DMR_EVQ_DEPTH);
	return true;
}

void hrc7000_dmr_poll(hrc7000_dmr_t *e)
{
	lock(e);
#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
	if (e->running && e->bs != NULL) {
		hrc7000_bs_poll(e);
		unlock(e);
		return;
	}
#endif
	if (e->running && e->tx_state != TXS_IDLE && (uint32_t)(now(e) - e->t_tick) > STALL_US) {
		// No timeslot interrupt for 200 ms while sending: drop the transmission and restart the receiver
		// (tx_finish restarts the receiver, which drops every pending request: a lost one is why it stalled)
		e->st.stalls++;
		e->t_tick = now(e);
		tx_finish(e, true);
		ev_simple(e, DMR_EV_SYNC_LOST, 0, tick_arg(e));
	}
	if (e->running && e->tx_state == TXS_IDLE) {
		rx_resync(e);	// receive slot interrupts can stop while system interrupts continue
	}
	// A system request pending since an earlier poll with no handler run in between: its interrupt was lost, and
	// with its line kept high no later one would come (received bursts gone for good). Dropped, so the next rises.
	// The 50 ms count from the first poll that saw it pending, not from the poll before: after a late poll a request
	// that came just now (its handler held off by this poll's lock) isn't a lost one
	uint32_t pend = e->running ? r(e, C7_SYS_INTERP_LIST) & r(e, C7_SYS_INTERP_MASK) : 0u;
	if (pend == 0u || e->st.sys_ints != e->sys_seen) {
		e->sys_seen = e->st.sys_ints;
		e->sys_waiting = false;
	} else if (!e->sys_waiting) {
		e->sys_waiting = true;
		e->t_sys_seen = now(e);
	} else if ((uint32_t)(now(e) - e->t_sys_seen) > SYS_STUCK_US) {
		e->st.sys_stuck++;
		w(e, C7_SYS_INTERP_CLEAR, r(e, C7_SYS_INTERP_LIST));
		e->sys_waiting = false;
	}
	unlock(e);
}

void hrc7000_dmr_configure(hrc7000_dmr_t *e, const dmr_config_t *cfg)
{
	lock(e);
	bool framing = cfg->repeater != e->cfg.repeater;	// LAYER2_CONTROL changes with it (l2_rx)
	e->cfg = *cfg;
	if (e->cc_filter >= 0)
		e->cc_filter = cfg->cc;
	if (BS_ACTIVE(e)) {
		// The BS outbound's bursts carry their color code; the receiver takes this one when it runs again
	} else if (e->running && e->tx_state == TXS_IDLE && e->cc_filter >= 0 && (uint8_t)e->cc_filter != e->cc_cur) {
		chip_rx_restart(e);
	} else if (e->running && framing && e->tx_state == TXS_IDLE) {
		chip_rx_restart(e);
	}
	unlock(e);
}

void hrc7000_dmr_rx_restart(hrc7000_dmr_t *e)
{
	lock(e);
	if (e->running && e->tx_state == TXS_IDLE && !BS_ACTIVE(e)) {
		chip_rx_restart(e);
	}
	unlock(e);
}

void hrc7000_dmr_rx_lock_slot(hrc7000_dmr_t *e, int8_t ts)
{
	lock(e);
	if (ts != e->lock_ts) {
		e->emb_pending = 0;
	}
	e->lock_ts = ts;
	unlock(e);
}

bool hrc7000_dmr_tx_begin(hrc7000_dmr_t *e, dmr_timing_t timing, int8_t ts, dmr_access_t access)
{
	lock(e);
	bool ok = e->running && e->tx_state == TXS_IDLE && !BS_ACTIVE(e);
	if (ok && access != DMR_ACCESS_IMPOLITE && e->rx_any && !e->rx_call_end && (uint32_t)(now(e) - e->t_rx) < BUSY_US &&
	    (access == DMR_ACCESS_POLITE_ALL || (e->cfg.cc >= 0 && e->st.last_cc == (uint8_t)e->cfg.cc))) {
		e->st.tx_rejected++;
		ev_simple(e, DMR_EV_TX_REJECTED, ts, tick_arg(e));
		ok = false;
	}
	if (ok) {
		e->tx_timing = (uint8_t)timing;
		e->tx_ts = ts;
		e->tx_access = (uint8_t)access;
		e->tx_end_req = false;
		e->tx_abort_req = false;
		e->tx_any = false;
		e->tx_listen = false;
		// A call heard before we key, its voice still to come: an SFR keys after an AES call's PI header (gotchas 14.17).
		e->listen_voice = !e->cfg.repeater && e->voice_slots != 0u;
		e->send_sync = DMR_SYNC_NONE;	// written with the first burst (a re-init may have put MS back)
		e->tx_wait = 0;
		e->last_kind = KIND_UNSET;
		e->next_voice = 0;
		e->t_tick = now(e);	// the stall watchdog counts from here
		// 6.1 step 1: codec buffers cleared, nothing in the next slot
		w(e, C7_AUDIO_BUFFER_CLR, 0x03);
		// Burst F's field comes from our TX RAM 0x29-0x2C, not from the RC encoder (2.8): no key until a PI header is
		// sent, which changes only the RAM (arm). Switched at the first burst F instead, the chip dropped that burst
		// and the over slipped 81.6 ms (measured on the SDR bench)
		for (uint8_t i = 0; i < 4; i++)
			e->dev->buf[C7_TX_RAM + 0x29u + i] = 0;
		w(e, C7_VOICE_EMB_CTRL, 0x00);
		// Through a repeater (a CACH on air): the slot from the TC lock. Aligned to a direct mode station, BS sync
		// too when no CACH came with it: the slot its bursts came in (issue 928: the lock never came, refused)
		e->tx_bs = timing == DMR_TIMING_ALIGNED && e->rx_bs && ts > 0 && cach_on_air(e);
		if (e->tx_bs) {
			e->tx_state = TXS_LOCK;	// lock_tick arms with the lock
		} else if (timing == DMR_TIMING_ALIGNED && e->rx_any) {
			// Our chip slot (no CACH): the received one for the same TS, else the other
			e->tx_chip_slot = ts == e->rx_ts ? e->rx_chip_slot : (uint8_t)(e->rx_chip_slot ^ 1u);
			aligned_arm(e);
		} else {
			e->tx_timing = (uint8_t)DMR_TIMING_OWN;
			w(e, C7_LAYER2_CONTROL, L2_ACTIVE);	// active timing: we own the slot clock
			w(e, C7_LAYER2_TXRX_CTRL, TXRX_NONE);
			set_cc(e, e->cfg.cc >= 0 ? (uint8_t)e->cfg.cc : e->cc_cur);
			e->tx_state = TXS_ARMING;
		}
		uint32_t age = (now(e) - e->t_rx) / SLOT_US;	// slots, by wall time: the ticks may have stopped
		e->st.txb_tc_agree = e->tc_agree;
		e->st.txb_lock_wait = 0;
		e->st.txb_timing = e->tx_timing;
		e->st.txb_chip_slot = e->tx_chip_slot;
		e->st.txb_rx_chip_slot = e->rx_chip_slot;
		e->st.txb_rx_age = (uint8_t)(e->rx_any ? (age > 254u ? 254u : age) : 255u);
		e->st.txb_ts = ts;
		e->st.txb_last_ts = e->rx_ts;	// the TS the aligned pick went by
		e->st.txb_rx_type_info = e->st.last_rx_type_info;
		e->st.txb_rx_hist = e->st.rx_hist;
	}
	unlock(e);
	return ok;
}

void hrc7000_dmr_tx_listen(hrc7000_dmr_t *e)
{
	lock(e);
	if (e->tx_state != TXS_IDLE) {
		e->tx_listen = true;
		e->rc_live = false;
		if (e->tx_timing != DMR_TIMING_ALIGNED) {
			w(e, C7_LAYER2_CONTROL, L2_ACTIVE_RX_FOLLOW);	// aligned: the receiver already keeps its passive timing
		} else if (e->tx_state == TXS_ARMING) {
			// The inbound slot before our first burst: no tick comes for it as the slot interrupts change over
			listen_write(e);
		}
	}
	unlock(e);
}

bool hrc7000_dmr_tx_queue(hrc7000_dmr_t *e, const dmr_tx_burst_t *b)
{
	lock(e);
	bool ok = txq_count(e) < HRC7000_DMR_TXQ_DEPTH - 1u;
	if (ok) {
		e->txq[e->txq_head] = *b;
		e->txq_head = (uint8_t)((e->txq_head + 1u) % HRC7000_DMR_TXQ_DEPTH);
	}
	unlock(e);
	return ok;
}

int8_t hrc7000_dmr_tx_fill(hrc7000_dmr_t *e, const dmr_tx_burst_t *b)
{
	int8_t after = -1;
	lock(e);
	uint8_t n = txq_count(e);
	for (uint8_t i = 0; i < n; i++) {
		dmr_tx_burst_t *q = &e->txq[(e->txq_tail + i) % HRC7000_DMR_TXQ_DEPTH];
		if (q->kind == DMR_BURST_EMPTY) {
			*q = *b;
			after = (int8_t)(n - 1u - i);
			break;
		}
	}
	unlock(e);
	return after;
}

uint8_t hrc7000_dmr_tx_queue_space(const hrc7000_dmr_t *e)
{
	return (uint8_t)(HRC7000_DMR_TXQ_DEPTH - 1u - txq_count(e));
}

void hrc7000_dmr_tx_end(hrc7000_dmr_t *e)
{
	lock(e);
	e->tx_end_req = true;
	if (e->tx_state != TXS_IDLE && !e->tx_any && txq_count(e) == 0) {
		tx_finish(e, false);	// nothing queued and nothing sent
	}
	unlock(e);
}

void hrc7000_dmr_tx_abort(hrc7000_dmr_t *e)
{
	lock(e);
	if (e->tx_state != TXS_IDLE) {
		e->tx_abort_req = true;
	}
	unlock(e);
}

void hrc7000_dmr_set_embedded_lc(hrc7000_dmr_t *e, const uint8_t lc[9])
{
	lock(e);
	memcpy(e->emb_lc, lc, 9);
	e->emb_set = true;
	unlock(e);
}

void hrc7000_dmr_set_cc_filter(hrc7000_dmr_t *e, int8_t cc)
{
	lock(e);
	e->cc_filter = cc;
	if (e->running && e->tx_state == TXS_IDLE && !BS_ACTIVE(e)) {
		if (cc >= 0 && (uint8_t)cc != e->cc_cur) {
			chip_rx_restart(e);
		} else {
			set_cc(e, e->cc_cur);	// cc_opt on or off; a call on this code goes on
		}
	}
	unlock(e);
}

bool hrc7000_dmr_is_transmitting(const hrc7000_dmr_t *e)
{
#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
	if (e->bs != NULL) {
		return hrc7000_bs_keyed(e) || e->bs->keyed;	// the outbound on air (or keying up)
	}
#endif
	return e->tx_state != TXS_IDLE;
}

bool hrc7000_dmr_slot_clock(const hrc7000_dmr_t *e, uint32_t *counter, uint32_t *t_us, int8_t *ts)
{
	if (!e->timing) {
		return false;
	}
	// The timeslot interrupt updates all three: read again if it came in between, or t_us and ts could be a slot apart
	uint32_t c;

	do {
		c = *(const volatile uint32_t *)&e->tick;
		*t_us = *(const volatile uint32_t *)&e->t_tick;
		*ts = 0;
#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
		if (e->bs != NULL) {
			*ts = *(const volatile int8_t *)&e->bs->ts_tick;
		}
#endif
	} while (c != *(const volatile uint32_t *)&e->tick);
	*counter = c;
	return true;
}
