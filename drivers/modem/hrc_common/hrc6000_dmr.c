// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// HR_C6000 DMR: register sequences, burst status decode and the slot engine (see hrc6000_dmr.h for the model).
// Register facts: docs/spec/modem-hrc6000.md 2-7. Behavior rules: docs/spec/dmr-modem.md 6, docs/spec/gotchas.md 1, 3, 5.
#include <stddef.h>
#include <string.h>
#include "hrc6000_dmr.h"
#include "config.h"
#include "dmr/fec/dmrFec.h"
#include "dmr/ambe/ambeFec.h"
#include "hrc_soft.h"
#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
#include "hrc6000_bs.h"	// split duplex TX half: the BS outbound takes the chip over (e->bs)
#define BS_HOOK(call)	do { if (e->bs != NULL) { call; return; } } while (0)
#else
#define BS_HOOK(call)	do { } while (0)
#endif

#if CONFIG_DMR	// the whole file: DMR only

// Page 4 registers
#define R_MODE		0x10
#define R_CC		0x1F
#define R_ACCESS0	0x20
#define R_ACCESS1	0x21
#define R_CODEC_CTL	0x22
#define R_L2_CTL	0x40
#define R_SLOT_CTL	0x41
#define R_SLOT_STAT	0x42
#define R_TX_TYPE	0x50
#define R_RX_TYPE	0x51
#define R_RX_CC		0x52
#define R_RC_HI		0x53	// RC info bits 10-3
#define R_RC_LO		0x54	// bits 7-6: the voice EMB's LCSS; 2-0: RC info bits 2-0
#define R_SYNC_TYPE	0x5F
#define R_INT_FLAGS	0x82
#define R_INT_CLEAR	0x83
#define R_VOICE_ABN	0x98
#define P2_BURST_F	0x29	// page 2, not a register: voice burst F's embedded field, 4 bytes

// 0x40
#define L2_PASSIVE	0xC3	// TX + RX enabled, timing follows received bursts
#define L2_MASTER	0x20	// MasterMode: own timing
#define L2_ACTIVE	(L2_PASSIVE | L2_MASTER)	// TX + RX enabled, own timing
#define L2_MCU_CRC	0x08	// CRC_MCU_Control

// 0x41
#define CTL_TX		0x80	// send in the next slot
#define CTL_RX		0x50	// receive in the next slot
#define CTL_NONE	0x00
#define CTL_SYNC_FAIL	0x20	// drop sync, search again
#define CTL_CC_ANY	0x08	// CC_Match_Ctrl: deframe whatever the color code (5.4)

// 0x82
#define INT_REJECTED	0x80
#define INT_LATE_ENTRY	0x10
#define INT_RX_DATA	0x08
#define INT_RX_INFO	0x04	// information received (the HR_C5000: a call's LC and voice sync reports)
#define INT_VOICE_ABN	0x02

// 0x42 bit 7: the slot now starting is a transmit slot
#define STAT_TX_SLOT	0x80

// The CACH TC read at the timeslot interrupt: 1 = it gives the number of the slot now starting, 0 = of the slot that
// just ended. 0 on the HR_C6000: read as the slot starting, a radio through a full duplex repeater heard outbound
// TS2 as TS1 and transmitted its TS1 under outbound TS2, one slot off both ways (2026-10-27; aligned timing,
// ETSI TS 102 361-1 5.1.1 table 5.1). The HR_C5000 sets tc_last_rx instead (hardware-md380.md).
#ifndef HRC6000_DMR_TC_IS_SLOT_NOW
#define HRC6000_DMR_TC_IS_SLOT_NOW	0
#endif

// Timing rules (modem-hrc6000.md 4.2, 4.3, 5.3, 5.5; gotchas 1.2, 1.5)
#define IN_STEP_MIN_US		1000u
#ifndef IN_STEP_MAX_US
#define IN_STEP_MAX_US		12000u
#endif
#ifndef OUT_OF_STEP_US
#define OUT_OF_STEP_US		22000u
#endif
#define OUT_OF_STEP_RESYNC	2	// consecutive out-of-step reports before the receiver is restarted
#define BLANK_RESYNC		6	// voice reports without a number or sync after a header before a restart (a superframe)
#define BLANK_OFF		0xFFu
// A report this late is off the chip's normal 3-5 ms: its slot timing is off the sender's, and the TC read at the tick
// names the wrong slot from 9 ms on (gotchas 1.5). Lower than OUT_OF_STEP_US, which only bounds a report's own slot
#ifndef RESYNC_US
#define RESYNC_US		8000u
#endif
#define ECHO_US			2000u	// a report this soon after the tick can be the last slot's again (rx_report)
#define VOICE_DEDUP_US		45000u	// the same burst reported again
#define VOICE_DEDUP_BOTH_US	28000u	// any two voice bursts
#define PA_MIN_ON_US		20000u
#define PA_FORCE_OFF_US		40000u	// poll fallback when no timeslot interrupt came to drop the PA
#define STALL_US		200000u
#define HOLD_NO_TICK_US		35000u	// a hold after our transmission whose slot ticks stopped
#define HOLD_REPORT_US		8000u	// a slot's report comes this long after the tick that ends it, if at all
#define RX_LOST_TICKS		13u	// a reception is over (390 ms)
#define EMB_LC_TICKS		6u	// bursts B to E, which carry an embedded LC, take at least this long
#define RX_IDLE_TICKS		20u	// nothing taken while idle: restart the receiver
#define RX_IDLE_HEARD_TICKS	40u	// ... put off while the chip reports anything, at most this long (past a scan probe)
#define RX_RESUME_TICKS		50u	// a call with no terminator can come back this long after its voice (1.5 s, 5.6)
#define CC_MATCH_US		200000u
#define CC_SET_MATCHES		2u
#define CC_HOLD_MATCHES		8u
#define CC_RELEASE_TICKS	167u	// 5 s
#define CC_TICK_MATCHES		3u	// the same code at this many ticks of one phase running (120 ms) is followed
#define CC_TICK_QUIET		4u	// ... while no burst was taken for this many ticks
#define TC_STABLE		4u	// more than this many agreements
#define TC_RESYNC		3u	// more than this many disagreements
#define CACH_RUN		4u	// BS-sync bursts in slots in a row with the TC alternating: a CACH on air (the HR_C7000's TC_LOCK)
#define BS_RECENT_TICKS		40u
#define HUNT_US			390000u	// bs_by_mode chip, direct channel: dwell in each receive mode while nothing is taken; more
					// than a superframe, so each BS dwell holds a voice A (sync) the chip can find
// The first dwell once a carrier comes, in the family last heard. A carrier with gaps is a direct-mode sender's, keyed
// for each burst, its first header at the carrier edge: the chip finds the sync in that burst when the family is
// right; when not, the switch is in time for the second or third header. A carrier steady for HUNT_STEADY_AFTER_US is
// a sender that keys up ahead of its first header (an MMDVM hotspot's, about 0.55 s): the dwell moves to the family
// last heard on a steady carrier (BS until one is heard: a simplex hotspot frames its bursts so), so a hotspot's call
// after a portable's is heard from its first header. It stays 1.56 s: a key-up of up to about 1.2 s and the
// superframe to a late entry's first voice A (with 780 ms, a late entry after a 0.6 s key-up lost two superframes,
// and a 1.1 s key-up its headers)
#define HUNT_FIRST_US		60000u
// The first dwell in MS on a carrier with gaps: its first burst, then the switch to BS in the gap after that burst, not
// on the next burst: the poll (10 ms) and the detector's lag made a switch on the burst too late for its sync, and a
// per-burst BS call lost its second header (and with it the call's start) in 1 of 6 runs
#define HUNT_FIRST_MS_US	40000u
#define HUNT_STEADY_AFTER_US	80000u
#define HUNT_STEADY_US		1560000u
// A carrier with gaps whose first dwell, in MS, heard nothing: BS from the gap after its first burst for this long,
// over its second burst, so a BS sender keyed per burst (a simplex hotspot, issue 910) is heard from its second header;
// then the direct mode, restarted on the third burst, for HUNT_MS_US. A late entry (MS) loses its next voice A when
// that falls in this dwell: up to the fourth burst cost a portable's late entries 6 % of their voice on the bench, up
// to the third 2 %
#define HUNT_OTHER_US		60000u
// A carrier with gaps (a portable's, MS): the direct mode this long after the first dwell (or the BS one after it),
// restarted on a burst on air: a late entry's next voice A comes within a superframe
#define HUNT_MS_US		780000u
// A carrier is gone only after this long with none: the detector reads quiet between a direct-mode sender's bursts
// (27.5 ms, 60 ms apart)
#define CARRIER_HOLD_US		150000u
// A carrier the detector reads this soon after the channel was set was on already: a transmission joined (a scan stop, a
// channel change), not a key-up. Its sender is past any lead before its header, so the steady dwell is HUNT_US, not
// HUNT_STEADY_US: in the wrong family, the long dwell outlasted a scan's probe (700 ms) and the scan never stopped on
// such a call. The detector reads the new channel about 10 ms after the retune
#define HUNT_JOIN_US		30000u
#define CARRIER_LONG_US		1000000u	// a carrier on this long is a long one: t_quiet goes no further back
#define STEADY_DEFER_US		90000u	// three slots: a sync found takes its first report before the steady restart
#define ALIGN_TIMEOUT_TICKS	50u	// 1.5 s for a slot to align to
#define ALIGN_DEAF_TICKS	8u	// an aligned start's wait that hears nothing this long searches again
#define DONE_FALLBACK_TICKS	4u
#define STALE_LC_VOICE		6u	// voice bursts after which the embedded LC is trusted even if unchanged
#define SLOT_LC_GAP_TICKS	12u	// a slot's call is over after this long without its voice (360 ms)
#define SLOT_LC_BUSY_TICKS	72u	// a slot is busy this long after its LC or voice was last seen (2.2 s, 6 superframes)
#define SLOT_LC_OTHER_TICKS	2000u	// its voice not taken, a slot's call may go on this long after its header or LC (60 s)
#define SLOT_LC_AGAIN_TICKS	8u	// an LC neither call had counts when read again this much later (the next superframe)
#define SLOT_LC_ADOPT_READS	8u	// reads at F showing only the other slot's LC: this slot's call has the same one
// Voice read at the ticks (chips with rx_voice_read, hardware-md380.md 4.8)
#define TR_FIND_TICKS		40u	// reads to find the call's slot in (1.2 s) before the call counts as none
#define TR_END_MISSES		6u	// reads on the call's slot in a row without a new burst (360 ms): the call is over
#define TR_LOCK_FRAMES		2	// frames of three with a clean C0 word that make a read a burst while searching
#define TR_SYNC_ERRORS		4	// bit errors of 48 within which the receive tap holds a voice sync: burst A

enum { TXS_IDLE, TXS_START, TXS_RUN, TXS_ENDING };

#define KIND_UNSET	0xFEu
#define EV_N		HRC6000_DMR_EVQ_DEPTH
#define TXQ_N		HRC6000_DMR_TXQ_DEPTH

static const uint8_t sync_patterns[4][6] = {
	{ 0xD5, 0xD7, 0xF7, 0x7F, 0xD7, 0x57 },	// MS data
	{ 0xDF, 0xF5, 0x7D, 0x75, 0xDF, 0x5D },	// BS data
	{ 0xF7, 0xFD, 0xD5, 0xDD, 0xFD, 0x55 },	// direct mode TS1 data
	{ 0xD7, 0x55, 0x7F, 0x5F, 0xF7, 0xF5 },	// direct mode TS2 data
};

// AMBE+2 silence (modem-hrc6000.md 5.7), three frames
static const uint8_t ambe_silence[DMR_VOICE_BYTES] = {
	0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B,
	0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B,
	0xB9, 0xE8, 0x81, 0x52, 0x61, 0x73, 0x00, 0x2A, 0x6B,
};

// --- Chip-level helpers ---

static bool w(hrc_t *dev, uint8_t reg, uint8_t val)
{
	return hrc_write(dev, HRC_PAGE_SYS, reg, val);
}

static uint8_t r(hrc_t *dev, uint8_t reg)
{
	uint8_t v = 0;
	(void)hrc_read(dev, HRC_PAGE_SYS, reg, &v);
	return v;
}

bool hrc6000_dmr_enter(hrc_t *dev, uint8_t mod2, uint8_t mod1, uint8_t mic_gain)
{
	return hrc_chip(dev)->dmr_enter(dev, mod2, mod1, mic_gain);
}

bool hrc6000_dmr_chip_rx_restart(hrc_t *dev, uint8_t rx_ctl)
{
	bool ok = w(dev, R_L2_CTL, L2_PASSIVE);
	ok &= w(dev, R_SLOT_CTL, CTL_SYNC_FAIL);
	ok &= w(dev, R_SLOT_CTL, CTL_NONE);
	ok &= w(dev, R_SLOT_CTL, CTL_SYNC_FAIL);
	ok &= w(dev, R_SLOT_CTL, rx_ctl != 0 ? rx_ctl : CTL_RX);
	return ok;
}

bool hrc6000_dmr_set_cc(hrc_t *dev, uint8_t cc)
{
	return w(dev, R_CC, (uint8_t)((cc & 0x0Fu) << 4));
}

bool hrc6000_dmr_set_sync(hrc_t *dev, uint8_t family)
{
	uint8_t i = family == DMR_SYNC_BS ? 1 : family == DMR_SYNC_TS1 ? 2 : family == DMR_SYNC_TS2 ? 3 : 0;
	return hrc_write_burst(dev, HRC_PAGE_AUX, 0x04, sync_patterns[i], 6);
}

bool hrc6000_dmr_voice(hrc_t *dev, bool write, uint8_t *buf)
{
	if (dev->bus->voice != NULL) {
		return dev->bus->voice(dev->bus->ctx, write, buf, DMR_VOICE_BYTES);
	}
	return write ? hrc_write_burst(dev, HRC_PAGE_VOCODER, 0x00, buf, DMR_VOICE_BYTES)
		     : hrc_read_burst(dev, HRC_PAGE_VOCODER, 0x00, buf, DMR_VOICE_BYTES);
}

uint8_t hrc6000_dmr_access_reg(dmr_access_t access)
{
	switch (access) {
	case DMR_ACCESS_POLITE_CC: return 0xA2;		// 10: polite to own CC
	case DMR_ACCESS_POLITE_ALL: return 0x52;	// 01: polite to all
	default: return 0x02;				// impolite
	}
}

// --- Pure decode ---

void hrc6000_dmr_decode(uint8_t r51, uint8_t r52, uint8_t r5f, hrc6000_rx_status_t *st)
{
	static const uint8_t families[4] = { DMR_SYNC_MS, DMR_SYNC_BS, DMR_SYNC_TS1, DMR_SYNC_TS2 };
	uint8_t nib = (uint8_t)(r51 >> 4);
	st->sync_class = r51 & 3u;
	st->crc_ok = (r51 & 0x04u) == 0;
	st->pi = (r51 & 0x08u) != 0;
	st->cc = (uint8_t)(r52 >> 4);
	st->tc = (uint8_t)((r52 >> 2) & 1u);
	st->sync = families[r5f & 3u];
	st->kind = HRC6000_KIND_NONE;
	st->voice_index = 0;
	// Bench 2026-10-10 (one MS sync call: 8 headers, 96 voice, 3 terminators): the class was 2 for exactly the 11
	// headers and terminators, 1 for the 16 voice A, 0 for everything else, and a report came at every tick (both
	// slots). Class 0 reports carry a voice number in the low 3 bits of the type, with bit 7 set or clear (0x1-0x6
	// as often as 0x9-0xE, gotchas 1.3), and stale ones keep repeating the last number. So:
	//   class 2: the ETSI data type (the only class whose type is a data type)
	//   class 1: voice A (voice sync)
	//   class 0: a voice B-F candidate; its number from the low 3 bits when 1-6, else unknown. The engine takes it
	//            only within a superframe in progress on that slot, by sequence
	//   class 3: reverse channel, dropped
	// For voice, bit 3 (PI) is cleared: it is set on plain calls (the EMB PI is a reverse channel indicator, not privacy)
	uint8_t low = nib & 7u;
	switch (st->sync_class) {
	case 2:
		if (nib <= 0x0Bu) {
			st->kind = nib;
		}
		break;
	case 1:
		st->kind = DMR_BURST_VOICE;
		st->pi = false;
		break;
	case 0:
		st->kind = DMR_BURST_VOICE;
		st->voice_index = low >= 1u && low <= 6u ? (uint8_t)(low - 1u) : HRC6000_INDEX_UNKNOWN;
		st->pi = false;
		break;
	default:
		break;
	}
}

uint8_t hrc6000_dmr_payload_len(uint8_t kind)
{
	switch (kind) {
	case DMR_BURST_VOICE: return DMR_VOICE_BYTES;
	case DMR_BURST_RATE_34_DATA: return 18;
	case DMR_BURST_RATE_1_DATA: return 24;
	default: return 12;
	}
}

uint8_t hrc6000_dmr_reg50(uint8_t kind, uint8_t voice_index)
{
	if (kind == DMR_BURST_VOICE) {
		return (uint8_t)(0x08u | ((voice_index % 6u) << 4));
	}
	return (uint8_t)((kind & 0x0Fu) << 4);
}

// --- Engine: small helpers ---

static void tr_end(hrc6000_dmr_t *e);

static uint32_t now(hrc6000_dmr_t *e)
{
	return e->ops->now_us(e->ops->ctx);
}

static void lock(hrc6000_dmr_t *e)
{
	if (e->ops->lock != NULL) {
		e->ops->lock(e->ops->ctx);
	}
}

static void unlock(hrc6000_dmr_t *e)
{
	bool n = e->notify_req;	// pushes made under the lock wake the task after it (no RTOS call inside it)
	e->notify_req = false;
	if (e->ops->unlock != NULL) {
		e->ops->unlock(e->ops->ctx);
	}
	if (n && e->ops->notify != NULL) {
		e->ops->notify(e->ops->ctx);
	}
}

static void isr_done(hrc6000_dmr_t *e)
{
	if (e->notify_req) {
		e->notify_req = false;
		if (e->ops->notify != NULL) {
			e->ops->notify(e->ops->ctx);
		}
	}
}

// Event ring: producers are the ISRs and locked task code (never concurrent), the consumer the board's task
static hrc6000_dmr_evslot_t *ev_begin(hrc6000_dmr_t *e)
{
	uint8_t next = (uint8_t)((e->evq_head + 1u) % EV_N);
	if (next == e->evq_tail) {
		e->st.ev_overflow++;
		return NULL;
	}
	return &e->evq[e->evq_head];
}

static void ev_commit(hrc6000_dmr_t *e)
{
	__atomic_thread_fence(__ATOMIC_RELEASE);
	e->evq_head = (uint8_t)((e->evq_head + 1u) % EV_N);
	e->notify_req = true;
}

static void push(hrc6000_dmr_t *e, uint8_t kind, int8_t ts, uint32_t arg)
{
	hrc6000_dmr_evslot_t *s = ev_begin(e);
	if (s != NULL) {
		s->ev.kind = kind;
		s->ev.ts = ts;
		s->ev.flags = 0;
		s->ev.arg = arg;
		s->ev.burst = NULL;
		ev_commit(e);
	}
}

// A slot tick, with the AT bit of the slot's last CACH when one was read in the last two frames
static void push_tick(hrc6000_dmr_t *e, int8_t ts)
{
	hrc6000_dmr_evslot_t *s = ev_begin(e);
	if (s == NULL) {
		return;
	}
	s->ev.kind = DMR_EV_SLOT_TICK;
	s->ev.ts = ts;
	s->ev.flags = 0;
	if ((ts == 1 || ts == 2) && e->at_tick[ts - 1] != 0 && (uint32_t)(e->tick - e->at_tick[ts - 1]) <= 4u) {
		s->ev.flags = (uint8_t)(DMR_TICK_AT_KNOWN | (e->at_busy[ts - 1] ? DMR_TICK_AT_BUSY : 0u));
	}
	s->ev.arg = e->tick;
	s->ev.burst = NULL;
	ev_commit(e);
}

// The CACH short LC (ETSI TS 102 361-1 7.1.4) while both slots of a BS's signal are received (a trunked control
// channel): the chip assembles it from four CACHs; a change is a new one. The stack checks the CRC
static void slc_read(hrc6000_dmr_t *e)
{
	uint8_t b[5];
	if (hrc_chip(e->dev)->slc_rx_addr == 0 || !hrc_read_burst(e->dev, HRC_PAGE_DATA, hrc_chip(e->dev)->slc_rx_addr, b, 5) ||
	    memcmp(b, e->slc_last, 5) == 0) {
		return;
	}
	memcpy(e->slc_last, b, 5);
	uint64_t v = ((uint64_t)b[0] << 32) | ((uint64_t)b[1] << 24) | ((uint64_t)b[2] << 16) | ((uint64_t)b[3] << 8) | b[4];
	v >>= 4;	// the low 4 bits of the last byte are unused
	hrc6000_dmr_evslot_t *s = ev_begin(e);
	if (s != NULL) {
		s->ev.kind = DMR_EV_SHORT_LC;
		s->ev.ts = 0;
		s->ev.flags = (uint8_t)v;
		s->ev.arg = (uint32_t)(v >> 8) & 0x0FFFFFFFu;
		s->ev.burst = NULL;
		ev_commit(e);
		e->st.slc_reads++;
	}
}

static uint8_t txq_count(const hrc6000_dmr_t *e)
{
	return (uint8_t)((e->txq_head + TXQ_N - e->txq_tail) % TXQ_N);
}

static void txq_flush(hrc6000_dmr_t *e)
{
	e->txq_tail = e->txq_head;
}

#if CONFIG_HOTSPOT_MS && HOTSPOT_MS_HW
#define MSQ_N	HRC6000_DMR_MSQ_DEPTH

static uint8_t msq_count(const hrc6000_dmr_t *e, int8_t ts)
{
	return e->ms_count[ts - 1];
}

static bool msq_empty(const hrc6000_dmr_t *e)
{
	return (e->ms_count[0] + e->ms_count[1]) == 0;
}

static hrc6000_ms_item_t *msq_peek(hrc6000_dmr_t *e, int8_t ts)
{
	if (e->ms_count[ts - 1] == 0) {
		return NULL;
	}
	return &e->msq[ts - 1][e->ms_head[ts - 1]];
}

static void msq_pop(hrc6000_dmr_t *e, int8_t ts)
{
	if (e->ms_count[ts - 1] == 0) {
		return;
	}
	e->ms_head[ts - 1] = (uint8_t)((e->ms_head[ts - 1] + 1u) % MSQ_N);
	e->ms_count[ts - 1]--;
}

static void msq_flush(hrc6000_dmr_t *e)
{
	e->ms_head[0] = e->ms_tail[0] = e->ms_count[0] = 0;
	e->ms_head[1] = e->ms_tail[1] = e->ms_count[1] = 0;
}
#endif

// 0x1F, and the code written there: on a chip that deframes any code, cc_cur follows the code heard without a write
static void cc_write(hrc6000_dmr_t *e, uint8_t cc)
{
	hrc6000_dmr_set_cc(e->dev, cc);
	e->cc_reg = cc;
}

static bool cc_any(const hrc6000_dmr_t *e)
{
	return e->cc_filter < 0;
}

static uint8_t rx_ctl(const hrc6000_dmr_t *e)
{
#ifdef HRC_FORCE_CC_ANY
	// Bench knob (issue 3): deframe whatever the color code, the channel's filter notwithstanding
	(void)e;
	return (uint8_t)(CTL_RX | CTL_CC_ANY);
#else
	return (uint8_t)(CTL_RX | (cc_any(e) && hrc_chip(e->dev)->cc_any_rx ? CTL_CC_ANY : 0u));
#endif
}

static bool rmo(const hrc6000_dmr_t *e)
{
	return e->cfg.repeater || (e->rmo_seen && (uint32_t)(e->tick - e->bs_tick) < BS_RECENT_TICKS);
}

// A CACH to read the TC and short LC from: a base station keys both slots, so its BS-sync bursts come in slots in a
// row with the TC alternating. A direct mode sender with BS sync (a simplex hotspot) keys every other slot with no
// CACH: 0x52 then holds junk, and slot labels taken from it flipped mid-call (issue 910). The chip also reports a
// burst again in the next slot, and a repeated BS idle is delivered (dedup exempts them), so two slots in a row alone
// prove nothing: the same TC twice is one burst seen twice. The HR_C7000 driver locks its TC the same way (TC_LOCK)
static bool cach_on_air(const hrc6000_dmr_t *e)
{
	return e->cfg.repeater || (rmo(e) && e->cach_seen);
}

// 0x10 for receive: the channel's, or on a bs_by_mode chip on a direct channel the mode the hunt is in
static uint8_t rx_mode(const hrc6000_dmr_t *e)
{
	return hrc_chip(e->dev)->dmr_mode(e->cfg.repeater || e->hunt_bs);
}

// The channel's 0x10 (on a chip where it differs by channel), and the hunt from the start of a direct mode dwell
// The carrier as if the channel had just been quiet: the next one is a new sender's
static void carrier_reset(hrc6000_dmr_t *e, uint32_t t)
{
	e->hunt_first = e->ops->carrier != NULL;	// with no detector, the timed hunt alone
	e->carrier_gaps = false;
	e->hunt_steady = false;
	e->hunt_other = false;
	e->hunt_ms = false;
	e->t_quiet = t;
	e->t_carrier = t - CARRIER_HOLD_US;
	e->hunt_joined = false;
}

// A new channel or frequency, the receiver restarted on it: its carrier is classified afresh, and one on already is a
// transmission joined
static void chan_set(hrc6000_dmr_t *e, uint32_t t)
{
	e->t_hunt = t;
	e->hunt_ext = false;
	carrier_reset(e, t);
	e->t_chan = t;
	e->hunt_join_open = true;
}

static void mode_reset(hrc6000_dmr_t *e)
{
	e->hunt_bs = false;
	e->bs_last = false;
	e->hunt_tx = false;
	chan_set(e, now(e));
	if (hrc_chip(e->dev)->mode_per_channel) {
		w(e->dev, R_MODE, rx_mode(e));
	}
}

static void set_ctl(hrc6000_dmr_t *e, uint8_t ctl)
{
	w(e->dev, R_SLOT_CTL, ctl);
	e->ctl_next = ctl;
}

// Ticks that no later tick can match as two before (voice_seen) or the one before (the echo rule): a report from
// before a restart pairs with none after it
static void seq_forget(hrc6000_dmr_t *e)
{
	for (int i = 0; i < 2; i++) {
		if (e->tick - e->seq_tick[i] < 3u) {	// older, it keeps its age: restarts in a row don't renew it
			e->seq_tick[i] = e->tick - 3u;
		}
	}
	e->raw_tick = e->tick - 3u;
}

static void forget_slots(hrc6000_dmr_t *e)
{
	e->phase_ts[0] = 0;
	e->phase_ts[1] = 0;
	e->own_ts = 0;
	e->tc_agree = 0;
	e->tc_disagree = 0;
	e->at_tick[0] = 0;
	e->at_tick[1] = 0;
	e->bs_slot_valid = false;
	e->bs_run = 0;
	e->cach_seen = false;
}

// An aligned start through a repeater still looking for its slot: the receiver runs on the chip's timing
static bool tx_waiting(const hrc6000_dmr_t *e)
{
	return e->tx_state == TXS_START && e->tx_timing == DMR_TIMING_ALIGNED && rmo(e) && !e->tx_found;
}

// The color code our bursts carry
static uint8_t tx_cc(const hrc6000_dmr_t *e)
{
	return e->cfg.cc >= 0 ? (uint8_t)e->cfg.cc : e->cc_cur;
}

// An over through a repeater, from its first burst on (not a wake-up, which has its own timing)
static bool rpt_over(const hrc6000_dmr_t *e)
{
	return e->cfg.repeater && e->tx_timing == DMR_TIMING_ALIGNED && (e->tx_state == TXS_RUN || e->tx_state == TXS_ENDING);
}

// A restart at the next timeslot interrupt. One already pending keeps its reason (a requested one, or the color code
// follow that rewrote 0x1F): a later ask in the same slot only asks for what that restart does anyway
static void restart_ask(hrc6000_dmr_t *e, uint8_t why)
{
	if (!e->restart_pending) {
		e->restart_why = why;
	}
	e->restart_pending = true;
}

static bool p2_read(hrc6000_dmr_t *e, uint8_t reg, uint8_t *buf, uint8_t n);
static bool lc_in_reception(const hrc6000_dmr_t *e);

// No tap to say whose LC page 2 holds (the HR_C5000's tick reads give the slot's own): the voice count alone
static bool tap_none(const hrc6000_dmr_t *e)
{
	return hrc_voice_at_ticks(e->dev) || hrc_chip(e->dev)->tap_addr[0] == 0u;
}

// The LC looked for afresh: a new look, or a call cut by a restart
static void tap_look(hrc6000_dmr_t *e)
{
	dmr_emb_rx_forget(&e->tr_emb);
	e->tap_seen = false;
	e->tap_two = false;
	e->p2_tap_ok = tap_none(e);
	e->lc_given = false;
	e->look_ts = 0;
	e->lc_kept = false;
	e->f_crc_bad = false;
	e->f_whole = false;
}

// What the reports up to now said: a restart, or a hold after our transmission, starts afresh
static void runs_clear(hrc6000_dmr_t *e)
{
	e->report_valid = false;
	e->voice_valid = false;
	e->out_of_step_run = 0;
	e->restart_pending = false;
	for (int i = 0; i < 2; i++) {
		e->blank_run[i] = BLANK_OFF;	// no lost sync restart until the next header
		e->vs[i].active &= e->vs[i].next != HRC6000_INDEX_UNKNOWN;	// nor voice from one whose reports were dropped
	}
}

// Voice on this slot phase within a reception's gap: taken (not only a header), or only its numbers reported
static bool voice_lately(const hrc6000_dmr_t *e, uint8_t ph)
{
	return (e->vs[ph].last != HRC6000_INDEX_UNKNOWN && e->tick - e->vs[ph].tick <= RX_LOST_TICKS) ||
	       (e->seq_moves[ph] && e->tick - e->seq_tick[ph] <= RX_LOST_TICKS);
}

// The slot numbers were forgotten: in direct mode without TS1 / TS2 sync the next call heard is slot 1 again, whichever it
// was before. With voice on both slots, a wrong caller would cost more than an LC refused (the tick reads don't tell)
static void slot_lc_turned(hrc6000_dmr_t *e)
{
	e->slot_lc_moved |= !hrc_voice_at_ticks(e->dev) && !rmo(e) && e->last_rx_sync != DMR_SYNC_TS1 &&
			    e->last_rx_sync != DMR_SYNC_TS2 && !(voice_lately(e, 0) && voice_lately(e, 1));
}

static void do_restart(hrc6000_dmr_t *e, uint8_t why)
{
	if (why < HRC6000_RS_COUNT) {
		e->st.rs_why[why]++;
	}
	hrc6000_dmr_chip_rx_restart(e->dev, rx_ctl(e));
	e->ctl_next = rx_ctl(e);
	forget_slots(e);
	seq_forget(e);
	e->held[0].valid = false;	// the timing they were heard in is gone
	e->held[1].valid = false;
	// A superframe kept open on the old timing's slot takes the stale reports there, a tick before the call's own
	// bursts, which then drop as repeats
	e->vs[0].active = false;
	e->vs[1].active = false;
	// The core ends the call and opens it again from its embedded LC, or the next talker's: the tap says whose, or
	// page 2 once it changes. With no tap to say, only the count from here. A call joined late and not named yet keeps
	// its look: page 2 may hold its LC already. Out of a reception, the next burst starts one, and its look
	if (lc_in_reception(e) && (e->lc_given || e->look_ts == 3u || tap_none(e))) {
		uint8_t lc[DMR_LC_BYTES];
		e->cap_pending = !p2_read(e, 0x00, lc, sizeof(lc));
		if (!e->cap_pending) {
			memcpy(e->stale_lc, lc, sizeof(e->stale_lc));
		}
		tap_look(e);
		e->look_ts = 3u;
		if (e->p2_tap_ok) {
			e->voice_since_start = 0;
		}
	}
	slot_lc_turned(e);
	e->rx_any = false;
	e->rx_tick = e->tick;
	runs_clear(e);
	e->tx_hold = false;
	// Every restart starts a new quiet period with its own idle restart, as the HR_C7000 driver's stale count does. The
	// chip can keep timing from a search and report nothing of a carrier that starts later: with the old period's
	// restart spent, it stayed deaf to an outbound for seconds (bench, after a channel change). The idle and lost
	// restarts are the period's own (their callers set idle_restarted again); a hunt dwell restarts on its own schedule
	if (why != HRC6000_RS_COUNT) {
		e->idle_restarted = false;
	}
	e->st.rx_restarts++;
}

// The end of a direct transmission (modem-hrc6000.md 6.6): receive on in passive timing for the next slot, without
// the restart. An answer that starts as our last burst ends (on the SDR bench, an MS simulator's link ACK to our
// confirmed data) came while a restart had the chip search for the sync again, and was missed on most tries. The
// report state and slot numbers are reset as at a restart; superframes and the LC look stay, but not
// a superframe whose reports were dropped. Nothing taken in that slot: the restart once its report is no longer due
// (HOLD_REPORT_US after the tick that ends it, from the poll; a restart at the tick lost that report), in time for an
// answer a slot later off our timing, which the held timing did not decode (late class 0 reports only)
static void tx_hold(hrc6000_dmr_t *e)
{
	w(e->dev, R_L2_CTL, L2_PASSIVE);	// passive timing from our active one
	set_ctl(e, rx_ctl(e));
	forget_slots(e);
	slot_lc_turned(e);
	e->held[0].valid = false;
	e->held[1].valid = false;
	e->rx_any = false;
	e->rx_tick = e->tick;
	runs_clear(e);
	e->tx_hold = true;
	e->hold_due = false;
	e->st.rx_holds++;
}

static void pa_drop(hrc6000_dmr_t *e, uint32_t t)
{

	if (!e->ops->rf(e->ops->ctx, false)) {
		e->st.rf_fail++;
	}
	e->pa_on = false;
	uint32_t us = t - e->t_pa_on;
	e->st.pa_on_us = (uint16_t)(us > 0xFFFFu ? 0xFFFFu : us);
	uint32_t ms = us / 1000u;
	e->st.last_pa_ms = (uint8_t)(ms > 255u ? 255u : ms);
	push(e, DMR_EV_TX_SLOT_ENDED, e->phase_ts[e->tx_phase], e->tick);
}

// --- Engine: transmit ---

static void write_page2(hrc6000_dmr_t *e, uint8_t addr, const uint8_t *data, uint8_t len, uint8_t size)
{
	uint8_t buf[24];
	if (size > sizeof(buf)) {
		size = sizeof(buf);
	}
	memset(buf, 0, size);
	memcpy(buf, data, len < size ? len : size);
	hrc_write_burst(e->dev, HRC_PAGE_DATA, addr, buf, size);
}

static void setup_burst(hrc6000_dmr_t *e, const dmr_tx_burst_t *b)
{
	uint8_t kind = b->kind;
	bool voice = kind == DMR_BURST_VOICE;
	uint8_t idx = (uint8_t)(b->voice_index % 6u);

	uint8_t family = b->sync_override != DMR_SYNC_NONE ? b->sync_override : DMR_SYNC_MS;
	if (family != e->sync_cur) {
		hrc6000_dmr_set_sync(e->dev, family);
		e->sync_cur = family;
	}

	// CRC_MCU_Control only for bursts that carry their own CRC; voice and idle never (gotchas 5.1)
	bool mcu_crc = !voice && kind != DMR_BURST_IDLE && b->host_crc && hrc_chip(e->dev)->mcu_crc;
	// A transmission aligned to a repeater that listens between its bursts (tx_listen) holds the timing it started
	// with: in passive timing the chip followed the outbound it heard in the listened slots and stepped its own bursts
	// every few seconds (104 us on the HR_C5000, about 63 us on the HR_C6000), away from the repeater's grid, and the
	// burst at each step reached the repeater with bit errors (issue 609). Without the listen the chip hears nothing
	// while it sends, so its timing was held already. An SFR (DMO framing) stays passive: there the timing it follows
	// is the inbound caller's. Once held, held to the end: rmo() can lapse under the over (a BS heard too long ago)
	e->tx_master = e->tx_master || (e->tx_listen && e->tx_timing != DMR_TIMING_OWN && rmo(e));
	uint8_t r40 = (uint8_t)((e->reg40 & (uint8_t)~L2_MCU_CRC) | (mcu_crc ? L2_MCU_CRC : 0u) |
				(e->tx_master ? L2_MASTER : 0u));
	if (r40 != e->reg40) {
		w(e->dev, R_L2_CTL, r40);
		e->reg40 = r40;
	}

	if (voice) {
		if (idx == 0 && e->emb_pending) {	// the embedded LC for B-E of this superframe
			write_page2(e, 0x00, e->emb_lc, 9, 12);
			e->emb_pending = false;
		}
		uint8_t frame[DMR_VOICE_BYTES];
		memcpy(frame, b->len >= DMR_VOICE_BYTES ? b->payload : ambe_silence, DMR_VOICE_BYTES);
		hrc6000_dmr_voice(e->dev, true, frame);
	} else if (kind == DMR_BURST_IDLE) {
		write_page2(e, 0x18, b->payload, b->len, 12);	// its own place, keeps the LC at 0x00
	} else {
		uint8_t size = hrc6000_dmr_payload_len(kind);
		uint8_t len = b->len;
		if (!b->host_crc && (kind == DMR_BURST_VOICE_LC_HEADER || kind == DMR_BURST_TERMINATOR_LC) && len > 9) {
			len = 9;	// the chip computes the RS(12,9) parity
		}
		uint8_t chip_crc = hrc_chip(e->dev)->crc_len(kind);
		if (chip_crc != 0) {
			size = chip_crc;	// the HR_C5000 appends the CRC to these 80 bits itself (gotchas 5.2)
			len = len < size ? len : size;
		}
		write_page2(e, 0x00, b->payload, len, size);
		uint8_t f[4];
		if (dmrFecPrivacyFieldOfHeader(kind, b->payload, b->len, f)) {
			write_page2(e, P2_BURST_F, f, sizeof(f), sizeof(f));
		}
		if (kind == DMR_BURST_TERMINATOR_LC) {
			uint8_t frame[DMR_VOICE_BYTES];
			memcpy(frame, ambe_silence, sizeof(frame));
			hrc6000_dmr_voice(e->dev, true, frame);
		}
	}
	w(e->dev, R_SLOT_CTL, CTL_TX);
	w(e->dev, R_TX_TYPE, (uint8_t)(hrc6000_dmr_reg50(kind, idx) | (voice ? hrc_chip(e->dev)->voice_lcss(idx) : 0u)));
	e->ctl_next = CTL_TX;

	e->last_kind = kind;
	if (voice) {
		e->last_voice = idx;
	} else if (kind == DMR_BURST_VOICE_LC_HEADER) {
		e->last_hdr = *b;
	}
	e->tx_last_setup = e->tick;
	e->tx_any_setup = true;
	e->st.tx_bursts++;
}

// Back to receive after a transmission (modem-hrc6000.md 6.3 steps 10-11, 6.1 restore of 0x40)
static void tx_finish(hrc6000_dmr_t *e)
{
	if (e->pa_on) {
		pa_drop(e, now(e));
	}
	if (e->sync_cur != DMR_SYNC_MS) {
		hrc6000_dmr_set_sync(e->dev, DMR_SYNC_MS);
		e->sync_cur = DMR_SYNC_MS;
	}
	cc_write(e, e->cc_cur);
	bool keep_timing = e->tx_timing != DMR_TIMING_OWN && rmo(e) && e->tx_any_setup;
	e->reg40 = L2_PASSIVE;
	if (keep_timing) {
		w(e->dev, R_L2_CTL, L2_PASSIVE);	// passive timing again, CRC_MCU_Control clear
		set_ctl(e, rx_ctl(e));
		e->rx_tick = e->tick;
	} else if (!rmo(e) && e->tx_any_setup && !e->restart_pending) {
		// direct: an answer comes on our timing; then follow whoever talks next. A restart asked for during TX (a
		// color code or frequency change) goes first: the hold would drop it
		tx_hold(e);
	} else {
		do_restart(e, e->restart_pending ? e->restart_why : HRC6000_RS_TX_END);
	}
	txq_flush(e);
	if (hrc_chip(e->dev)->tx_end != NULL) {
		hrc_chip(e->dev)->tx_end(e->dev);
	}
	e->tx_state = TXS_IDLE;
	e->tx_listen = false;
	e->tx_master = false;
	e->tap_reports = e->st.rc_reports;	// a report after the last tap read is not the next transmission's
	e->tx_end_req = false;
	e->tx_abort_req = false;
#if CONFIG_HOTSPOT_MS && HOTSPOT_MS_HW
	if (e->ms_active) {
		msq_flush(e);
		e->ms_active = false;
		e->ms_end_req = false;
	}
#endif
	e->st.tx_done++;
	push(e, DMR_EV_TX_DONE, e->tx_ts, e->tick);
}

static void tx_slot(hrc6000_dmr_t *e)
{
	if (e->tx_abort_req) {
		e->tx_state = TXS_ENDING;
		set_ctl(e, CTL_NONE);
		return;
	}
	if (txq_count(e) > 0) {
		dmr_tx_burst_t *b = &e->txq[e->txq_tail];
		if (b->kind == DMR_BURST_EMPTY) {
			set_ctl(e, e->tx_listen ? rx_ctl(e) : CTL_NONE);
			e->st.tx_empty++;
			push(e, DMR_EV_TX_SLOT_STARTED, e->phase_ts[e->tx_phase], e->tick);
		} else {
			setup_burst(e, b);
		}
		__atomic_thread_fence(__ATOMIC_RELEASE);
		e->txq_tail = (uint8_t)((e->txq_tail + 1u) % TXQ_N);
		return;
	}
	if (e->tx_end_req) {
		e->tx_state = TXS_ENDING;
		set_ctl(e, CTL_NONE);
		return;
	}
	// Underrun: keep a voice call going (dmr-modem.md 6.1 point 2), repeat a header, else leave the slot empty
	if (e->last_kind == DMR_BURST_VOICE) {
		e->st.tx_underrun++;
		dmr_tx_burst_t s = { .kind = DMR_BURST_VOICE, .voice_index = (uint8_t)((e->last_voice + 1u) % 6u),
			.len = DMR_VOICE_BYTES };
		memcpy(s.payload, ambe_silence, DMR_VOICE_BYTES);
		setup_burst(e, &s);
	} else if (e->last_kind == DMR_BURST_VOICE_LC_HEADER) {
		e->st.tx_underrun++;
		dmr_tx_burst_t h = e->last_hdr;
		setup_burst(e, &h);
	} else {
		if (e->last_kind != KIND_UNSET) {
			e->st.tx_underrun++;
		}
		set_ctl(e, CTL_NONE);
	}
}

// Over only once the last burst's slot has gone by: its PA dropped, the slot starting not a TX slot (gotchas 3.1, 3.2)
static void tx_end_check(hrc6000_dmr_t *e, uint8_t r42)
{
	uint32_t since = e->tick - e->tx_last_setup;
	bool done = !e->tx_any_setup || (since >= 2u && !e->pa_on && (r42 & STAT_TX_SLOT) == 0)
		|| since >= DONE_FALLBACK_TICKS;
	if (done) {
		tx_finish(e);
	}
}

// The slot just listened to, for a BS's outbound RC burst: EMB + RC in place of the sync (ETSI TS 102 361-1 6.4.2).
// The chip reports nothing for it, but its receive tap (tap_addr) holds the burst with that field where a voice burst's
// sync or EMB goes. Read the field and the voice bytes after it, which change per burst: an area unchanged since its
// last read holds the same burst, or a stale one, and is skipped. One slot is listened to between two reads, so an RC
// the chip reported since (rc_report: a class 3 or burst F) is this burst's: not counted twice
#define TAP_READ_LEN	12u	// the field (6) and as many voice bytes
static void rc_tap_read(hrc6000_dmr_t *e)
{
	const hrc_chip_t *chip = hrc_chip(e->dev);
	bool reported = e->st.rc_reports != e->tap_reports;
	e->tap_reports = e->st.rc_reports;
	if (e->cc_filter < 0) {
		return;
	}
	for (int a = 0; a < 2; a++) {
		uint8_t raw[TAP_READ_LEN];
		uint8_t addr = chip->tap_addr[a];
		if (addr == 0u || !hrc_read_burst(e->dev, HRC_PAGE_DATA, (uint8_t)(addr + chip->tap_field), raw, TAP_READ_LEN)) {
			continue;
		}
		uint32_t sum = 2166136261u;	// FNV-1a
		for (uint8_t i = 0; i < TAP_READ_LEN; i++) {
			sum = (sum ^ raw[i]) * 16777619u;
		}
		if (sum == e->tap_sum[a]) {
			continue;
		}
		e->tap_sum[a] = sum;
		e->st.rc_tap_changed++;
		uint8_t command;
		if (dmrFecRcFromField(raw, (uint8_t)e->cc_filter, &command) < 0 || reported) {
			continue;
		}
		e->st.rc_tap++;
		hrc6000_dmr_evslot_t *ev = ev_begin(e);
		if (ev != NULL) {
			ev->ev.kind = DMR_EV_RC;
			ev->ev.ts = -1;
			ev->ev.flags = 0;
			ev->ev.arg = dmrFecRcInfo(command);
			ev->ev.burst = NULL;
			ev_commit(e);
		}
	}
}

#if CONFIG_HOTSPOT_MS && HOTSPOT_MS_HW
// Hotspot MS mode: one key-up for the session, each slot's queue in its own slot, no TX_DONE between the bursts
static void ms_tx_tick(hrc6000_dmr_t *e, uint8_t r42)
{
	uint8_t next_phase = (uint8_t)((e->tick + 1u) & 1u);

	if (e->tx_abort_req || (e->ms_end_req && msq_empty(e) && e->tx_state == TXS_START)) {
		tx_finish(e);
		return;
	}
	switch (e->tx_state) {
	case TXS_START: {
		bool bs = e->rmo_seen && (uint32_t)(e->tick - e->bs_tick) < BS_RECENT_TICKS;
		bool ready = e->timing && bs && e->phase_ts[0] != 0 && e->phase_ts[1] != 0;
		if (ready && e->ops->tx_slot_found != NULL) {
			if (!e->tx_found) {
				e->tx_found = true;
				e->tx_go_tick = e->tick + 2u;
				e->ops->tx_slot_found(e->ops->ctx);
			}
			if ((int32_t)(e->tick - e->tx_go_tick) < 0) {
				ready = false;
			}
		}
		if (!ready) {
			set_ctl(e, rx_ctl(e));
			if (++e->tx_wait > ALIGN_TIMEOUT_TICKS) {
				e->st.tx_rejected++;
				push(e, DMR_EV_TX_REJECTED, 0, 1u);
				tx_finish(e);
			}
			return;
		}
		e->tx_phase = next_phase;
		e->tx_state = TXS_RUN;
	}
	/* fall through */
	case TXS_RUN: {
		uint8_t ts = e->phase_ts[next_phase];

		if (e->ms_end_req && msq_empty(e)) {
			e->tx_state = TXS_ENDING;
			set_ctl(e, CTL_NONE);
			tx_end_check(e, r42);
			return;
		}
		if (ts == 0) {
			set_ctl(e, rx_ctl(e));
			return;
		}
		hrc6000_ms_item_t *it = msq_peek(e, ts);
		if (it != NULL) {
			e->tx_phase = next_phase;
			e->tx_ts = ts;
			if (it->lc_valid && it->b.kind == DMR_BURST_VOICE && it->b.voice_index == 0) {
				hrc6000_dmr_set_embedded_lc(e, it->lc);
			}
			setup_burst(e, &it->b);
			msq_pop(e, ts);
		} else {
			set_ctl(e, e->tx_listen ? rx_ctl(e) : CTL_NONE);
		}
		return;
	}
	case TXS_ENDING:
		if (e->ctl_next != CTL_NONE) {
			set_ctl(e, CTL_NONE);
		}
		tx_end_check(e, r42);
		return;
	default:
		return;
	}
}
#endif

// One more tick of an aligned start's wait: refused once it found no slot in ALIGN_TIMEOUT_TICKS
static bool tx_wait_over(hrc6000_dmr_t *e)
{
	if (++e->tx_wait <= ALIGN_TIMEOUT_TICKS) {
		return false;
	}
	e->st.tx_rejected++;
	push(e, DMR_EV_TX_REJECTED, e->tx_ts, 1);	// arg 1: no slot timing to align to
	tx_finish(e);
	return true;
}

static void tx_tick(hrc6000_dmr_t *e, uint8_t r42)
{
	uint8_t next_phase = (uint8_t)((e->tick + 1u) & 1u);
#if CONFIG_HOTSPOT_MS && HOTSPOT_MS_HW
	if (e->ms_active) {
		ms_tx_tick(e, r42);
		return;
	}
#endif
	switch (e->tx_state) {
	case TXS_START: {
		if (e->tx_abort_req) {
			tx_finish(e);
			return;
		}
		if (e->restart_pending && tx_waiting(e)) {
			do_restart(e, e->restart_why);	// out of step (rx_report): the slots heard were the noise's
			(void)tx_wait_over(e);		// a sender out of step at every tick still ends in the refusal
			return;
		}
		bool go;
		if (e->tx_timing == DMR_TIMING_ALIGNED) {
			go = e->phase_ts[next_phase] != 0 && e->phase_ts[next_phase] == e->tx_ts;
			if (go && e->ops->tx_slot_found != NULL) {
				if (!e->tx_found) {
					// The board switches to TX now, one slot of ours ahead: it listened while we waited
					e->tx_found = true;
					e->tx_go_tick = e->tick + 2u;
					e->ops->tx_slot_found(e->ops->ctx);
				}
				go = (int32_t)(e->tick - e->tx_go_tick) >= 0;
			}
		} else {
			go = true;	// own timing just started, or the timing we have: the next slot is ours
		}
		if (!go) {
			// Nothing heard while waiting for a repeater's slot: after the restart that ends our wake-up, the HR_C5000
			// at times hears nothing of the outbound that follows (no interrupts, 0x52 frozen) until the next restart,
			// and the wait ran into the timeout ("Modem refused", issue 524). Search again, as an idle receiver does.
			// Only through a repeater (modem-hrc6000.md): in direct mode a restart drops the chip's sync and the passive
			// timing held after our last transmission (gotchas 1.12)
			if (rmo(e) && !e->tx_found && e->phase_ts[0] == 0 && e->phase_ts[1] == 0 && e->tx_wait > 0
			    && e->tx_wait % ALIGN_DEAF_TICKS == 0 && (uint32_t)(e->tick - e->rx_tick) > ALIGN_DEAF_TICKS - 2u) {
				do_restart(e, HRC6000_RS_ALIGN);
				e->tx_wait++;
				return;
			}
			if (tx_wait_over(e)) {
				return;
			}
			set_ctl(e, rx_ctl(e));	// keep listening while waiting for our slot
			return;
		}
		e->tx_phase = next_phase;
		if (e->tx_ts <= 0) {
			e->tx_ts = e->phase_ts[next_phase];
		}
		// Our bursts' code: cc_reg keeps the receive code, which tx_finish writes back
		hrc6000_dmr_set_cc(e->dev, tx_cc(e));
		e->tx_state = TXS_RUN;
		tx_slot(e);
		return;
	}
	case TXS_RUN:
		if (next_phase == e->tx_phase) {
			if (e->tx_listen) {
				rc_tap_read(e);	// the slot just listened to, before ours is set up
			}
			tx_slot(e);
			if (e->tx_state == TXS_ENDING) {
				// Nothing more to send: over at this tick if the last burst's slot has gone by. Waiting for the
				// next tick left our next slot closed and the RF on the carrier: an answer one frame after our
				// last burst (a confirmed data link ACK, 30 ms after its end) was missed on every try
				tx_end_check(e, r42);
			}
		} else {
			// The other slot: an SFR's inbound one is received (the PA dropped at its timeslot interrupt puts the
			// RF back to receive), else left closed
			set_ctl(e, e->tx_listen ? rx_ctl(e) : CTL_NONE);
		}
		return;
	case TXS_ENDING:
		if (e->ctl_next != CTL_NONE) {
			set_ctl(e, CTL_NONE);
		}
		tx_end_check(e, r42);
		return;
	default:
		return;
	}
}

// --- Engine: receive ---

// Voice read at the ticks: a call's reads are running
static bool tr_on(const hrc6000_dmr_t *e)
{
	return hrc_voice_at_ticks(e->dev) && e->tr_active;
}

// Voice read at the ticks: may a search lock the call on phase ph? On a repeater channel only once the TC names it
// the channel's slot: taken with no slot number, the other slot's call could start ours (issue 279)
static bool tr_slot_ok(const hrc6000_dmr_t *e, uint8_t ph)
{
	return e->lock_ts == 0 || e->phase_ts[ph] == e->lock_ts;
}

// ... and does the TC name phase ph as the other slot of a repeater channel's? (Unknown is not: a short TC loss keeps
// a lock and a header)
static bool tr_slot_other(const hrc6000_dmr_t *e, uint8_t ph)
{
	return e->lock_ts != 0 && e->phase_ts[ph] != 0 && e->phase_ts[ph] != e->lock_ts;
}

// CACH TC tracking at the timeslot interrupt (5.3); only in slots being received, while a repeater is heard
static void track_tc(hrc6000_dmr_t *e)
{
	uint8_t r52 = r(e->dev, R_RX_CC);
	int8_t heard = (int8_t)(((r52 >> 2) & 1u) ? 2 : 1);
	// The same CACH's AT bit (bit 3): kept for the slot its TC names, for the slot ticks (DMR_TICK_AT_*)
	e->at_tick[heard - 1] = e->tick;
	e->at_busy[heard - 1] = ((r52 >> 3) & 1u) != 0;
	if (!HRC6000_DMR_TC_IS_SLOT_NOW && !hrc_chip(e->dev)->tc_last_rx) {
		heard = (int8_t)(3 - heard);	// it was the slot that ended: the one starting is the other
	}
	// The HR_C5000 (tc_last_rx): bit 2 is 1 after a TS1 burst, so 1 = TS2 starting (on air through a duplex hotspot,
	// 2026-10-21: read as the slot that ended, every call landed on the other slot). own_ts already toggled this tick
	if (e->own_ts == 0) {
		e->own_ts = heard;
		e->tc_agree = 0;
		e->tc_disagree = 0;
	} else if (heard == e->own_ts) {
		if (e->tc_agree < 255u) {
			e->tc_agree++;
		}
	} else {
		e->tc_disagree++;
		if (e->tc_agree > 0) {
			e->tc_agree--;
		}
		if (e->tc_disagree > TC_RESYNC) {
			e->own_ts = heard;
			e->tc_agree = 0;
			e->tc_disagree = 0;
		}
	}
	if (e->tc_agree > TC_STABLE) {
		uint8_t ph = (uint8_t)(e->tick & 1u);
		e->phase_ts[ph] = e->own_ts;
		e->phase_ts[ph ^ 1u] = (int8_t)(3 - e->own_ts);
		e->tc_disagree = 0;
	} else if (e->tc_agree == 0) {
		e->phase_ts[0] = 0;
		e->phase_ts[1] = 0;
	}
}

static void cc_follow(hrc6000_dmr_t *e, uint8_t cc, uint32_t t)
{
	if (!cc_any(e) || e->cc_held || e->tx_state != TXS_IDLE) {
		return;
	}
	if (cc == e->cc_last && (uint32_t)(t - e->t_cc) < CC_MATCH_US) {
		e->cc_matches++;
	} else {
		e->cc_matches = 1;
	}
	e->cc_last = cc;
	e->t_cc = t;
	if (e->cc_matches >= CC_SET_MATCHES && cc != e->cc_cur) {
		e->cc_cur = cc;
		if (hrc_chip(e->dev)->cc_any_rx) {
			// The chip deframes any color code (rx_ctl): only note it, for our next transmission. A restart here
			// lost the first call after a color code change, its headers and often all of its voice
			return;
		}
		cc_write(e, cc);
		restart_ask(e, HRC6000_RS_CC);	// at the next timeslot interrupt: no busy wait here (gotchas 1.7)
	}
	if (e->cc_matches >= CC_HOLD_MATCHES && !hrc_chip(e->dev)->cc_any_rx) {
		e->cc_held = true;
		e->cc_hold_tick = e->tick;
	}
}

// A chip without any-CC deframing (the HR_C5000) raises no interrupt at all for a call in a code other than 0x1F's,
// so cc_follow never hears it. But 0x52 read at the timeslot interrupt holds the call's code in the slot it is on,
// and junk in the other (bench: the call's code at 45 % of the ticks, the rest spread over the other codes). The
// same code at CC_TICK_MATCHES ticks of one phase running is followed as cc_follow does. Only while nothing is
// taken: a call in 0x1F's code is never left for a code read in its empty slot
static void cc_tick_follow(hrc6000_dmr_t *e, uint8_t ph)
{
	if (!cc_any(e) || hrc_chip(e->dev)->cc_any_rx || e->cc_held || e->tx_state != TXS_IDLE || e->restart_pending ||
	    e->tick - e->rx_tick < CC_TICK_QUIET) {
		e->cc_tick_n[ph] = 0;
		return;
	}
	uint8_t cc = (uint8_t)(r(e->dev, R_RX_CC) >> 4);
	if (e->cc_tick_n[ph] == 0 || cc != e->cc_tick_last[ph]) {
		e->cc_tick_last[ph] = cc;
		e->cc_tick_n[ph] = 1;
		return;
	}
	if (++e->cc_tick_n[ph] < CC_TICK_MATCHES || cc == e->cc_cur) {
		return;
	}
	e->cc_tick_n[0] = e->cc_tick_n[1] = 0;
	e->cc_cur = cc;
	cc_write(e, cc);
	restart_ask(e, HRC6000_RS_CC);	// later in this timeslot interrupt (the idle branch), after the 0x1F write
}

// Raw evidence for the bench, before anything is dropped: status class and type, sync type, report timing
static void rx_evidence(hrc6000_dmr_t *e, uint8_t r51, uint8_t r5f, uint32_t dt)
{
	static const uint32_t edges_us[HRC6000_DT_BINS - 1] = { 1000u, 3000u, 6000u, 12000u, 22000u };
	e->st.last_r51 = r51;
	e->st.last_r5f = r5f;
	e->st.by_class[r51 & 3u]++;
	e->st.by_type[r51 >> 4]++;
	e->st.by_r5f[r5f & 3u]++;
	if (!e->timing) {
		return;
	}
	uint8_t bin = 0;
	while (bin < HRC6000_DT_BINS - 1 && dt >= edges_us[bin]) {
		bin++;
	}
	e->st.dt_hist[bin]++;
}

// The dedup state of a report taken (one per slot, the repeat check), whether or not it is delivered now
static void note_report(hrc6000_dmr_t *e, const hrc6000_rx_status_t *s, const dmr_burst_t *nb, uint32_t t)
{
	e->report_tick = e->tick;
	e->report_valid = true;
	e->t_report = t;
	e->last_rx_kind = s->kind;
	e->last_rx_index = s->voice_index;
	e->last_rx_sync = s->sync;
	memcpy(e->last_rx_payload, nb->payload, sizeof(e->last_rx_payload));
	if (s->kind == DMR_BURST_VOICE) {
		e->t_voice = t;
		e->voice_valid = true;
	}
}

static void held_drop(hrc6000_dmr_t *e, hrc6000_dmr_held_t *hd)
{
	if (hd->valid) {
		hd->valid = false;
		e->st.rx_lone++;
	}
}

// --- The sticky LC rule (modem-hrc6000.md 5.2, 5.6) ---
//
// Page 2 keeps the last LC the chip decoded until it decodes another, so the first embedded LC read in a new reception
// may be the previous call's. The engine captures page 2 when a reception starts and hands over an embedded LC only when
// it differs from that capture, or after more than STALE_LC_VOICE voice bursts (at F, or at the A after a whole
// superframe of this reception closed with a good F: page 2 then holds that superframe's LC). Where the LC is looked for:
//   - at burst F (B-E carry the embedded LC);
//   - at the next burst A while this reception has no LC yet: HIL 2026-10-10 (c8c9b23, test_late_entry) took a new LC
//     only at the second F of a late entry, as if page 2 still held the old LC at the first F's report (it is read at the
//     F's first report, the EMB one; the chip may write the LC it assembled after that). By the next A it is there;
//   - at F's repeated report and at the post-access interrupt (the chip acquired the call from its embedded signaling):
//     an LC that differs then is kept and handed over with the next voice burst.
// Every look until the LC is handed over goes into the LC trace (st.lc_tr) for the debug link.

static uint32_t lc_src(const uint8_t lc[9])
{
	return ((uint32_t)lc[6] << 16) | ((uint32_t)lc[7] << 8) | lc[8];
}

static void lc_note(hrc6000_dmr_t *e, char ev, char res, uint32_t src)
{
	hrc6000_dmr_stats_t *st = &e->st;
	if (st->lc_n < HRC6000_LC_TRACE_N) {
		hrc6000_lc_trace_t *t = &st->lc_tr[st->lc_n++];
		uint32_t tk = e->tick - e->cap_tick;
		t->ev = ev;
		t->res = res;
		t->tk = (uint8_t)(tk > 254u ? 255u : tk);
		t->vss = e->voice_since_start;
		t->src = src;
	}
	st->lc_serial++;
}

// Page 2 (or any data page area) into buf, read until two reads in a row agree: the chip rewrites page 2 while it
// puts an embedded LC together, and a read meanwhile can return bits of neither LC. False if no two reads agreed
static bool p2_read(hrc6000_dmr_t *e, uint8_t reg, uint8_t *buf, uint8_t n)
{
	uint8_t again[9];
	if (n > sizeof(again) || !hrc_read_burst(e->dev, HRC_PAGE_DATA, reg, buf, n)) {
		return false;
	}
	for (int i = 0; i < 3; i++) {
		if (!hrc_read_burst(e->dev, HRC_PAGE_DATA, reg, again, n)) {
			return false;
		}
		if (memcmp(buf, again, n) == 0) {
			return true;
		}
		memcpy(buf, again, n);
	}
	return false;
}

// The capture's read was unsettled: page 2 as first read settled is the capture. Later, not earlier: a capture of this
// call's own LC only holds it back until the voice count or the tap says it isn't stale, while a torn capture would
// let the last call's LC through as new
static void cap_settled(hrc6000_dmr_t *e, const uint8_t lc[9])
{
	memcpy(e->stale_lc, lc, sizeof(e->stale_lc));
	e->cap_pending = false;
	e->st.lc_cap_src = lc_src(lc);
}

// Page 2 into lc; true when it differs from the capture
static bool lc_read(hrc6000_dmr_t *e, uint8_t lc[9])
{
	if (!p2_read(e, 0x00, lc, 9)) {
		memcpy(lc, e->stale_lc, 9);	// unsettled: taken as unchanged this time
		return false;
	}
	if (e->cap_pending) {
		cap_settled(e, lc);
		return false;
	}
	return memcmp(lc, e->stale_lc, 9) != 0;
}

static bool lc_fresh(const hrc6000_dmr_t *e)
{
	return !e->heard_any || (uint32_t)(e->tick - e->heard_tick) > RX_LOST_TICKS;	// not reset by restarts
}

static bool lc_in_reception(const hrc6000_dmr_t *e)
{
	return e->heard_any && (uint32_t)(e->tick - e->heard_tick) <= RX_LOST_TICKS;
}

// A status report with no reception going on (class 0, no superframe open): page 2 now, the earliest look at a
// reception that starts mid-call, before the chip can have assembled this call's LC. Used by the capture below when
// the reception starts within RX_LOST_TICKS
static void capture_early(hrc6000_dmr_t *e)
{
	if (!lc_fresh(e) || (e->scap_valid && (uint32_t)(e->tick - e->scap_tick) <= RX_LOST_TICKS)) {
		return;
	}
	if (!p2_read(e, 0x00, e->scap_lc, sizeof(e->scap_lc))) {
		return;
	}
	e->scap_tick = e->tick;
	e->scap_valid = true;
}

// A look opens on the capture in stale_lc: nothing found or counted yet, a new trace
static void look_open(hrc6000_dmr_t *e, char how)
{
	e->voice_since_start = 0;
	e->cap_tick = e->tick;
	tap_look(e);
	for (int i = 0; i < 2; i++) {	// the look's F reads count from here (5.2)
		e->slot_lc[i].other_reads = 0;
		e->slot_lc[i].cand_ok = false;
	}
	e->st.lc_n = 0;
	e->st.lc_cap_how = how;
	e->st.lc_cap_src = lc_src(e->stale_lc);
	e->st.lc_cap_seq++;
	e->st.lc_serial++;
}

// A new reception: capture the sticky LC so a stale one isn't taken for this call's. Also for a lone burst A held back,
// so the capture is from the start of the reception and not from when its B confirmed it
static void capture_if_fresh(hrc6000_dmr_t *e, char how)
{
	if (lc_fresh(e)) {
		if (e->scap_valid && (uint32_t)(e->tick - e->scap_tick) <= RX_LOST_TICKS) {
			memcpy(e->stale_lc, e->scap_lc, sizeof(e->stale_lc));
			e->cap_pending = false;
			how = '0';
		} else {
			e->cap_pending = !p2_read(e, 0x00, e->stale_lc, sizeof(e->stale_lc));
		}
		e->scap_valid = false;
		e->p2_count_ok = true;
		look_open(e, how);
		if (e->pa_any && (uint32_t)(e->tick - e->pa_tick) <= RX_LOST_TICKS) {
			lc_note(e, 'p', e->pa_new ? 'k' : e->pa_src != e->st.lc_cap_src ? 'n' : 's', e->pa_src);
			// A chip whose decoder starts at this interrupt has the LC before its first burst, and the capture
			// then holds it: it differed from what page 2 held before, so it isn't sticky
			if (e->pa_new) {
				memcpy(e->lc_keep, e->pa_lc, sizeof(e->lc_keep));
				e->lc_kept = true;
				e->st.lc_pa_new++;
			}
			e->pa_new = false;
		}
	}
	e->heard_tick = e->tick;
	e->heard_any = true;
}

// Page 2 outside a voice burst's own report (F's repeat, the post-access interrupt): a voice LC that differs from the
// capture is kept for the next voice burst taken. Only a voice LC: an alias or GPS block kept would end nothing
static void lc_look_again(hrc6000_dmr_t *e, char ev, const uint8_t lc[9], uint32_t *counter)
{
	if (e->lc_given || !lc_in_reception(e)) {
		return;
	}
	bool changed = memcmp(lc, e->stale_lc, 9) != 0;
	bool voice = dmr_lc_is_voice(lc);
	bool keep = changed && !e->f_crc_bad && voice;
	if (keep && !e->lc_kept) {
		memcpy(e->lc_keep, lc, sizeof(e->lc_keep));
		e->lc_kept = true;
		(*counter)++;
	}
	lc_note(e, ev, !changed ? 's' : e->f_crc_bad ? 'c' : !voice ? 'a' : 'k', lc_src(lc));
}

// Two calls, one on each slot (issue 279; modem-hrc6000.md 5.2): page 2 holds the LC the chip assembled last, of
// either call, and on the bench the other slot's LC was there at this slot's F as often as not, so the core took it
// for a new call and the wanted call went quiet. An embedded voice LC read for a voice burst on ts is held back when it
// is the other slot's call's, or, with a different call on each slot, when it is neither (it may be the other slot's
// next talker; a new call on this slot comes with its header, or after a gap). Talker alias and GPS blocks (other
// FLCOs, also in page 2) can't be told apart by slot: they are held back while the other slot is busy, and never
// become a slot's call LC. Bursts with no slot number are left alone. The slots' LCs outlast a reception: with the
// voice read locked to one slot (the HR_C5000) or the other slot closed (a repeater channel), the other call's bursts
// are never taken, so the reception seems over while that call goes on. Its LC is then kept up to a long call's
// length after its header or LC was taken, and page 2 showing it keeps it busy. A call ended by its terminator, or
// one whose voice is taken, is only kept while busy. A new frequency or channel, or a start, forgets them
static bool slot_voice_taken(const hrc6000_dmr_t *e)
{
	return !hrc_voice_at_ticks(e->dev) && e->lock_ts == 0;
}

// Slot i's call LC was seen lately (its header, voice or LC, or page 2)
static bool slot_lc_busy(const hrc6000_dmr_t *e, int i)
{
	return e->slot_lc[i].known && (uint32_t)(e->tick - e->slot_lc[i].seen_tick) <= SLOT_LC_BUSY_TICKS;
}

// Slot i's call may still be going on, its LC in page 2
static bool slot_lc_live(const hrc6000_dmr_t *e, int i)
{
	const bool ended = !e->slot_lc[i].open;	// its terminator was heard
	return slot_lc_busy(e, i) || (e->slot_lc[i].known && !ended && !slot_voice_taken(e) &&
				      (uint32_t)(e->tick - e->slot_lc[i].call_tick) <= SLOT_LC_OTHER_TICKS);
}

// Slot i's call is going on: open, and its voice not gone quiet (it may have ended with no terminator heard)
static bool slot_lc_open(const hrc6000_dmr_t *e, int i)
{
	return e->slot_lc[i].open && (uint32_t)(e->tick - e->slot_lc[i].voice_tick) <= SLOT_LC_GAP_TICKS;
}

static void slot_lc_forget(hrc6000_dmr_t *e)
{
	memset(e->slot_lc, 0, sizeof(e->slot_lc));
	e->slot_lc_moved = false;
}

// The post-access reads: an LC seen before the look and an interrupted call's reads belong to the look that ends
static void pa_forget(hrc6000_dmr_t *e)
{
	e->pa_any = false;
	e->pa_new = false;
	e->resume_reads = 0;
}

// Another channel (issue 1759; modem-hrc6000.md 5.2): the reception ends, and the next burst starts a new one with
// its own capture
static void reception_end(hrc6000_dmr_t *e)
{
	e->heard_any = false;
	e->scap_valid = false;
	e->lc_given = false;
	e->lc_kept = false;
	pa_forget(e);
}

// at_f: the read at this slot's F (once per superframe)
static bool lc_slot_ok(hrc6000_dmr_t *e, int8_t ts, const uint8_t lc[9], bool at_f)
{
	if ((ts != 1 && ts != 2) || e->slot_lc_moved) {
		return true;
	}
	int me = ts - 1, other = 2 - ts;
	if (!dmr_lc_is_voice(lc)) {
		return !slot_lc_busy(e, other);
	}
	bool open = slot_lc_open(e, me);
	if (open && memcmp(lc, e->slot_lc[me].lc, 9) == 0) {
		return true;	// this slot's own call, even when the other slot's carries the same LC (a bridged group)
	}
	if (slot_lc_live(e, other) && memcmp(lc, e->slot_lc[other].lc, 9) == 0) {
		if (e->slot_lc[other].open && !slot_voice_taken(e)) {
			e->slot_lc[other].seen_tick = e->tick;	// still talking, as far as can be told
		}
		// This slot's own LC is normally found at F, at the A after it, or at F's repeat or the post-access
		// interrupt. Only the other's, at 8 F reads in a row: it is this call's too (a group on both slots, or the
		// other call over unseen)
		if (!open && at_f && e->slot_lc[me].other_reads < SLOT_LC_ADOPT_READS) {
			e->slot_lc[me].other_reads++;
		}
		return !open && e->slot_lc[me].other_reads >= SLOT_LC_ADOPT_READS;
	}
	if (at_f) {
		e->slot_lc[me].other_reads = 0;
	}
	// Neither call's: with one call it is that slot's next talker (no header, a terminator missed)
	if (!slot_lc_live(e, other)) {
		return true;
	}
	// This slot's call goes on: its talker can't change without a gap, and a locked slot never sees the other's voice,
	// so that call's busy window may have lapsed while it still talks (bench: a mix of the two handed over
	// mid-call, 2.2 s into it)
	if (open) {
		return false;
	}
	// With the other slot's call maybe going on, page 2 once held an LC neither call had (bench: a mix
	// of the two). A real LC comes again with the next superframe: handed over when it is read again a superframe
	// later (at F or the A after it)
	if (e->slot_lc[me].cand_ok && memcmp(lc, e->slot_lc[me].cand, 9) == 0) {
		return (uint32_t)(e->tick - e->slot_lc[me].cand_tick) >= SLOT_LC_AGAIN_TICKS;
	}
	memcpy(e->slot_lc[me].cand, lc, 9);
	e->slot_lc[me].cand_ok = true;
	e->slot_lc[me].cand_tick = e->tick;
	return false;
}

// ts's call has this LC (open: its voice goes on; a terminator closes it). Only voice LCs
static void lc_slot_set(hrc6000_dmr_t *e, int8_t ts, const uint8_t lc[9], bool open)
{
	if ((ts != 1 && ts != 2) || !dmr_lc_is_voice(lc)) {
		return;
	}
	if (e->slot_lc_moved) {
		slot_lc_forget(e);
	}
	int i = ts - 1;
	memcpy(e->slot_lc[i].lc, lc, 9);
	e->slot_lc[i].known = true;
	e->slot_lc[i].open = open;
	e->slot_lc[i].seen_tick = e->tick;
	e->slot_lc[i].voice_tick = e->tick;
	e->slot_lc[i].call_tick = e->tick;
	e->slot_lc[i].other_reads = 0;
	e->slot_lc[i].cand_ok = false;
}

// A call that stopped with no terminator and comes back (modem-hrc6000.md 5.6). Page 2 is sticky, so its LC being the
// call's proves nothing, but this interrupt comes once the chip has assembled the LC of what is on air now. Reads a
// superframe apart both showing the interrupted call's LC: the same call. One read isn't enough, as page 2 may lag
// the interrupt (gotchas 1.4a), and another caller's voice must never be played under the old LC. True on that second
// read and after it
static bool lc_resume_look(hrc6000_dmr_t *e, const uint8_t lc[9])
{
	bool same = false;
	for (int i = 0; i < 2; i++) {
		same |= e->slot_lc[i].known && e->slot_lc[i].open &&
			(uint32_t)(e->tick - e->slot_lc[i].voice_tick) <= RX_RESUME_TICKS &&
			memcmp(lc, e->slot_lc[i].lc, 9) == 0;
	}
	uint32_t since = e->tick - e->resume_tick;
	if (!same || e->resume_reads == 0 || since > RX_LOST_TICKS) {
		e->resume_reads = same ? 1u : 0u;
		e->resume_tick = e->tick;
		return false;
	}
	if (since >= SLOT_LC_AGAIN_TICKS) {
		e->resume_reads = 2u;
		e->resume_tick = e->tick;
	}
	return e->resume_reads >= 2u;
}

// The post-access interrupt (0x82 bit 4)
static void lc_post_access(hrc6000_dmr_t *e)
{
	uint8_t lc[9];
	if (!p2_read(e, 0x00, lc, sizeof(lc))) {
		return;		// being rewritten: nothing to learn from this interrupt
	}
	if (e->tick - e->chan_tick < EMB_LC_TICKS) {	// the last channel's call's: the capture to tell the next one's from
		cap_settled(e, lc);
		e->scap_valid = false;
		return;
	}
	if (e->cap_pending && lc_in_reception(e)) {
		cap_settled(e, lc);
		return;
	}
	e->pa_tick = e->tick;
	e->pa_any = true;
	e->pa_src = lc_src(lc);
	e->pa_new = false;
	bool resumed = lc_resume_look(e, lc);
	if (!lc_in_reception(e)) {
		e->pa_new = dmr_lc_is_voice(lc) && memcmp(lc, e->stale_lc, 9) != 0;
		memcpy(e->pa_lc, lc, sizeof(e->pa_lc));
		return;
	}
	if (resumed && !e->lc_given && !e->lc_kept) {
		memcpy(e->lc_keep, lc, sizeof(e->lc_keep));
		e->lc_kept = true;
		e->st.lc_resumed++;
		lc_note(e, 'P', 'r', lc_src(lc));
		return;
	}
	bool was = e->f_crc_bad;
	e->f_crc_bad = false;	// the chip's own word that the embedded LC is complete
	lc_look_again(e, 'P', lc, &e->st.lc_pa_new);
	e->f_crc_bad = was;
}

// One burst's embedded fragment into tr_emb. Burst E carries only the LC's Hamming parity (ETSI TS 102 361-1 B.2.1:
// the matrix goes out by column, E has columns 12-15), and the HR_C6000's tap gave E with bits cleared in some
// superframes of a call whose other fragments were right every time. B-D whose own parity holds then give the LC
static dmr_emb_result_t tr_emb_put(hrc6000_dmr_t *e, const uint8_t frag[4], uint8_t lcss)
{
	bool whole = lcss == DMR_LCSS_LAST && e->tr_emb.next == 3u;
	dmr_emb_result_t r = dmr_emb_rx_take(&e->tr_emb, frag, lcss, e->tr_emb_lc);
	if (whole && r == DMR_EMB_NONE) {
		r = dmr_emb_lc_decode_bd(e->tr_emb.bits, e->tr_emb_lc);
		e->st.tr_emb_bd += r != DMR_EMB_NONE;
	}
	return r;
}

// A chip that plays the voice itself (no tick reads, the HR_C6000): while a look is open, each voice burst's EMB field
// from the receive tap. The chip never puts an embedded LC whose checksum failed in page 2, nor flags its CRC, and
// after a scan step page 2 kept the last call's LC through a whole call (modem-hrc6000.md 5.2). So page 2 unchanged
// counts only once the tap put the capture's LC together, and another good LC the tap gives twice running is the
// call's own (once isn't enough: these reads miss bursts and can be torn). One whose checksum failed goes up flagged,
// for the core's repeat rule. The area that changed since the last read holds a new burst (tap_sum, which the RC reads
// use only while we transmit); with a call on each slot both may have, and the one whose LCSS is burst idx's is ours
static void emb_tap_read(hrc6000_dmr_t *e, uint8_t idx)
{
	const hrc_chip_t *chip = hrc_chip(e->dev);
	uint8_t frag[4], lcss = 0, code = 0;
	int found = 0;
	bool ours = false;
	bool next = (uint32_t)(e->tick - e->tap_tick) == 2u;	// no read of ours missed: a second burst is the other slot's
	e->tap_tick = e->tick;
	for (int a = 0; a < 2; a++) {
		uint8_t f[6];
		uint8_t addr = chip->tap_addr[a];
		if (addr == 0u || !p2_read(e, (uint8_t)(addr + chip->tap_field), f, sizeof(f))) {
			continue;
		}
		uint32_t sum = 2166136261u;	// FNV-1a
		for (uint8_t i = 0; i < sizeof(f); i++) {
			sum = (sum ^ f[i]) * 16777619u;
		}
		if (sum == e->tap_sum[a]) {
			continue;
		}
		e->tap_sum[a] = sum;
		uint8_t cc, l;
		bool pi;
		int err = dmrFecEmbDecode((uint16_t)((uint16_t)f[0] << 8 | f[5]), &cc, &pi, &l);
		// Any color code heard: cc_cur may still be another call's, so the fragments of one LC need only share theirs
		// A single fragment (F's, or an area never written) is no part of an LC
		if (err < 0 || err > 1 || l == DMR_LCSS_SINGLE || (!cc_any(e) && cc != e->cc_cur)) {
			continue;
		}
		bool fits = l == dmr_emb_lcss(idx);
		if (found++ > 0) {
			e->tap_two |= fits && ours && next;
			if (ours || !fits) {
				continue;
			}
		}
		memcpy(frag, &f[1], sizeof(frag));
		lcss = l;
		code = cc;
		ours = fits;
	}
	if (found == 0) {
		return;
	}
	if (lcss != DMR_LCSS_FIRST && code != e->tap_cc) {
		dmr_emb_rx_drop(&e->tr_emb);
		return;
	}
	e->tap_cc = code;
	dmr_emb_result_t r = tr_emb_put(e, frag, lcss);
	if (r == DMR_EMB_LC && !e->cap_pending && memcmp(e->tr_emb_lc, e->stale_lc, sizeof(e->stale_lc)) == 0) {
		e->p2_tap_ok = true;
		e->p2_count_ok = true;	// a bad checksum before it said nothing about the talker
	}
	if (r == DMR_EMB_LC_BAD_CS) {
		e->tr_emb_ok = !e->tap_two;
		e->tr_emb_bad = true;
		e->tr_emb_tick = e->tick;
	} else if (r == DMR_EMB_LC && dmr_lc_is_voice(e->tr_emb_lc)) {
		if (e->tap_seen && !e->tap_two && memcmp(e->tr_emb_lc, e->tap_lc, sizeof(e->tap_lc)) == 0) {
			e->tr_emb_ok = true;
			e->tr_emb_bad = false;
			e->tr_emb_tick = e->tick;
			e->st.tr_emb_lcs++;
		}
		memcpy(e->tap_lc, e->tr_emb_lc, sizeof(e->tap_lc));
		e->tap_seen = true;
	}
}

// At a voice burst of the read slot (index idx): at its F, the slot's own embedded LC into lc, when tr_emb put it
// together from the B-E just before (its E two ticks back). Not page 2's, so neither sticky nor the other slot's
static dmr_emb_result_t tr_emb_take(hrc6000_dmr_t *e, uint8_t idx, uint8_t lc[9])
{
	if (idx != 5u) {
		return DMR_EMB_NONE;
	}
	bool own = e->tr_emb_ok && (uint32_t)(e->tick - e->tr_emb_tick) <= 2u;
	e->tr_emb_ok = false;
	if (!own) {
		return DMR_EMB_NONE;
	}
	// An alias or GPS block too, or an LC whose checksum failed: the tap delivers, so page 2 unchanged is stale for the
	// rest of the reception. A call whose tap voice LCs are then lost shows no caller until one arrives: better than a
	// stale caller
	e->p2_count_ok = false;
	if (e->tr_emb_bad) {
		return DMR_EMB_LC_BAD_CS;	// page 2 may still have it whole; tr_emb_lc keeps it for lc_bad
	}
	memcpy(lc, e->tr_emb_lc, sizeof(e->tr_emb_lc));
	return DMR_EMB_LC;
}

// Deliver a burst taken: reception bookkeeping, slot number, counters, the event. tick: the tick of its report (the
// slot that ended at tick - 1 ... the report is for the slot that just ended)
static void take(hrc6000_dmr_t *e, const hrc6000_rx_status_t *s, const dmr_burst_t *nb, uint32_t tick, bool in_step,
		 bool on_time, uint8_t dms, bool tx)
{
	bool voice = s->kind == DMR_BURST_VOICE;

	capture_if_fresh(e, 'T');

	// Slot numbers (see hrc6000_dmr.h): the report is for the slot that just ended
	uint8_t ph = (uint8_t)((tick - 1u) & 1u);
	bool bs = s->sync == DMR_SYNC_BS;
	if (bs) {
		e->bs_tick = e->tick;
		e->rmo_seen = true;
		uint32_t gap = tick - 1u - e->bs_slot;
		if (!e->bs_slot_valid || gap != 0u) {	// a second report of the same slot changes nothing
			bool next = e->bs_slot_valid && gap == 1u && s->tc != e->bs_tc;
			e->bs_run = next ? (uint8_t)(e->bs_run < CACH_RUN ? e->bs_run + 1u : CACH_RUN) : 1u;
		}
		e->bs_tc = s->tc;
		if (!e->cach_seen && e->bs_run >= CACH_RUN) {
			e->cach_seen = true;
			if (!e->cfg.repeater) {
				e->phase_ts[0] = 0;	// direct mode guesses (below): the TC numbers the slots from now on
				e->phase_ts[1] = 0;
			}
		}
		e->bs_slot = tick - 1u;
		e->bs_slot_valid = true;
	}
	// Direct mode (BS sync too while no CACH is on air): number the slot heard, so an aligned reply keys in step with
	// the sender instead of waiting for a TC that never comes (refused at ALIGN_TIMEOUT_TICKS)
	if (on_time && !tx && !e->cfg.repeater && !(bs && cach_on_air(e))) {
		int8_t want = s->sync == DMR_SYNC_TS2 ? 2 : 1;
		bool tdma = s->sync == DMR_SYNC_TS1 || s->sync == DMR_SYNC_TS2;
		if (e->phase_ts[ph] == 0 || (tdma && e->phase_ts[ph] != want)) {
			e->phase_ts[ph] = want;
			e->phase_ts[ph ^ 1u] = (int8_t)(3 - want);
		}
	}

	if (tr_on(e) && e->tr_ph < 0 && s->kind == DMR_BURST_VOICE_LC_HEADER && !tr_slot_other(e, ph)) {
		e->tr_hdr_ph = (int8_t)ph;
		e->tr_skip_ph = (int8_t)ph;	// its voice skipped while the slot is unknown still counts A-F
		e->tr_skip_all = false;
	}
	e->rx_tick = e->tick;
	e->rx_any = true;
	if (hrc_chip(e->dev)->bs_by_mode) {
		e->t_hunt = now(e);	// the hunt stays in the mode that heard it
		if (!tx) {
			// The family the mode hears (no sync type register: a direct channel's bursts say MS either way)
			e->bs_last = bs || e->hunt_bs;
			if (e->ops->carrier != NULL && !e->carrier_gaps &&
			    (int32_t)(e->t_carrier - e->t_quiet) >= (int32_t)HUNT_STEADY_AFTER_US) {
				e->bs_steady = e->bs_last;	// a steady sender's (a portable's carrier shows a gap by now)
			}
		}
	}
	e->tx_hold = false;	// an answer: the reception holds the timing as any does
	e->idle_restarted = false;
	if (voice && e->voice_since_start < 255u) {
		e->voice_since_start++;
	}
	e->st.last_cc = s->cc;
	e->st.last_sync = s->sync;
	// A BS-sync burst with no CACH on air has no slot number (dmr-modem.md 2.3: direct mode)
	int8_t ts_out = bs && !cach_on_air(e) ? 0 : e->phase_ts[ph];
	e->st.last_ts = ts_out;
	if (!s->crc_ok) {
		e->st.rx_crc_err++;
		if (voice) {
			e->st.rx_crc_voice++;
			e->st.crc_voice_idx = s->voice_index;
			e->st.crc_voice_n = e->voice_since_start;
		}
	}
	switch (s->kind) {
	case DMR_BURST_VOICE: e->st.rx_voice++; break;
	case DMR_BURST_VOICE_LC_HEADER: e->st.rx_lc_header++; break;
	case DMR_BURST_TERMINATOR_LC: e->st.rx_terminator++; break;
	case DMR_BURST_CSBK: case DMR_BURST_MBC_HEADER: case DMR_BURST_MBC_CONT: e->st.rx_csbk++; break;
	case DMR_BURST_IDLE: e->st.rx_idle++; break;
	default: e->st.rx_data++; break;
	}

	hrc6000_dmr_evslot_t *slot = ev_begin(e);
	if (slot == NULL) {
		return;
	}
	dmr_burst_t *b = &slot->burst;
	*b = *nb;
	b->kind = s->kind;
	b->voice_index = s->voice_index;
	b->sync = s->sync;
	b->cc = s->cc;
	b->ts = ts_out;
	b->crc_ok = s->crc_ok;
	b->pi = s->pi;
	b->in_step = in_step && !tx;	// what the chip says while it sends is suspect (7.8)
	if (voice) {
		// A call on the other slot: the LC given for the reception may be that call's, so this slot's call has its own
		// to find, and an unchanged page 2 at A counts after STALE_LC_VOICE as at F (the capture may have been taken
		// just after this call's F, when page 2 already held its LC)
		int8_t ts = b->ts;
		bool two = (ts == 1 || ts == 2) && slot_lc_live(e, 2 - ts);
		// After this slot's terminator, or a restart in a named call: voice on the other slot whose LC isn't known yet.
		// Page 2 can turn to that one, so only this slot's own F names its call. (A restart closes that slot's
		// superframe, not its tick.) With the slot not known yet, the voice may also be this call's own from before
		// a restart that moved it to the other tick: its LC then comes up to a superframe later
		bool unnamed = e->look_ts != 0 && voice_lately(e, (uint8_t)(tick & 1u)) &&
			       ((ts != 1 && ts != 2) || ((e->look_ts & ts) != 0 && !slot_lc_open(e, 2 - ts)));
		bool looking = !e->lc_given || (two && !slot_lc_open(e, ts - 1));
		// The receive tap gives the slot's own embedded LC first (the HR_C5000's tick reads, emb_tap_read on the
		// HR_C6000); page 2 below serves a superframe whose tap LC was lost
		if (looking && !hrc_voice_at_ticks(e->dev) && s->voice_index != HRC6000_INDEX_UNKNOWN) {
			emb_tap_read(e, s->voice_index);
		}
		// Page 2 unchanged is this call's after more than a superframe of its voice, unless the tap gave the
		// reception an LC: then it is the last call's (modem-hrc6000.md 5.2), at F and at A alike. On the HR_C6000
		// only once its tap showed the capture's LC (emb_tap_read)
		bool counted = e->voice_since_start > STALE_LC_VOICE && e->p2_count_ok && e->p2_tap_ok;
		dmr_emb_result_t tap = tr_emb_take(e, s->voice_index, b->lc);
		if (tap == DMR_EMB_LC) {
			// The tick reads take the locked slot's bursts only; the HR_C6000's areas aren't per slot
			b->lc_valid = hrc_voice_at_ticks(e->dev) || lc_slot_ok(e, ts, b->lc, true);
			// An alias or GPS block leaves the look open: the A reread trusts page 2 only after a good F
			e->f_crc_bad = !dmr_lc_is_voice(b->lc) && !s->crc_ok;
			e->f_whole = e->voice_since_start >= 6u;
			if (!e->lc_given) {
				e->st.lc_f_new++;
				lc_note(e, 'F', 'e', lc_src(b->lc));
			}
		} else if (tap == DMR_EMB_LC_BAD_CS) {
			// The tap's LC failed its checksum: it goes up flagged, and page 2 (not per slot) isn't read in its place,
			// at F nor at the A reread
			memcpy(b->lc, e->tr_emb_lc, sizeof(b->lc));
			b->lc_bad = lc_slot_ok(e, ts, b->lc, false);
			e->f_crc_bad = true;
			e->f_whole = false;
		} else if (s->voice_index == 5) {	// the embedded LC of B-E is assembled by F
			bool changed = lc_read(e, b->lc);
			bool mine = lc_slot_ok(e, ts, b->lc, s->crc_ok);
			b->lc_valid = s->crc_ok && (changed || counted) && mine;
			e->st.lc_other_slot += s->crc_ok && (changed || counted) && !mine;
			e->f_crc_bad = !s->crc_ok;
			e->f_whole = s->crc_ok && e->voice_since_start >= 6u;
			if (!e->lc_given) {
				char res = !s->crc_ok ? 'c' : !mine ? 'o' : changed ? 'n' : b->lc_valid ? 'v' : 's';
				e->st.lc_f_new += res == 'n';
				e->st.lc_f_stale += res == 's';
				e->st.lc_f_count += res == 'v';
				e->st.lc_f_crc += res == 'c';
				lc_note(e, 'F', res, lc_src(b->lc));
			}
		} else if (s->voice_index == 0 && looking && !e->lc_kept) {
			// No LC yet: the last superframe's may have reached page 2 only after its F was read. Unchanged, it is
			// this call's own once a whole superframe of this reception closed with a good F: the same talker
			// again (HIL 2026-11-14: held back to the second F, a late entry played 8 bursts instead of 12)
			bool changed = lc_read(e, b->lc);
			bool mine = !unnamed && lc_slot_ok(e, ts, b->lc, false);
			bool same = counted && (two || e->f_whole);
			b->lc_valid = (changed || same) && !e->f_crc_bad && mine;
			e->st.lc_a_new += b->lc_valid;
			e->st.lc_other_slot += (changed || same) && !e->f_crc_bad && !mine;
			lc_note(e, 'A', !mine ? 'o' : b->lc_valid ? (changed ? 'n' : 'v') : !changed ? 's' : 'c', lc_src(b->lc));
			e->f_crc_bad = false;
			e->f_whole = false;
		}
		if (!b->lc_valid && e->lc_kept && !e->lc_given) {
			e->lc_kept = false;
			if (!unnamed && lc_slot_ok(e, ts, e->lc_keep, false)) {
				memcpy(b->lc, e->lc_keep, sizeof(b->lc));	// seen at F's repeat or the post-access interrupt
				b->lc_valid = true;
				e->st.lc_kept++;
			} else {
				e->st.lc_other_slot++;
			}
		}
		// The tap's LC that failed its checksum goes up flagged for the core's Accept invalid CRC, unless a kept LC
		// took its place. It never ends the look: the core decides. Page 2 never holds one (modem-hrc6000.md)
		if (b->lc_valid) {
			b->lc_bad = false;
		}
		// Only a voice LC ends the look: an alias or GPS block names no call (the core starts none from one)
		if (b->lc_valid && dmr_lc_is_voice(b->lc)) {
			e->lc_given = true;
			e->lc_kept = false;
			lc_slot_set(e, ts, b->lc, true);
		} else if ((ts == 1 || ts == 2) && slot_lc_open(e, ts - 1)) {
			e->slot_lc[ts - 1].voice_tick = e->tick;
			e->slot_lc[ts - 1].seen_tick = e->tick;
		}
	} else if (s->kind == DMR_BURST_VOICE_LC_HEADER || s->kind == DMR_BURST_TERMINATOR_LC) {
		dmr_emb_rx_forget(&e->tr_emb);	// the superframes before it are another call's
		memcpy(b->lc, b->payload, sizeof(b->lc));
		b->lc_valid = s->crc_ok;
		if (s->crc_ok) {	// this call's LC from its own header: the embedded one may now equal it
			if (!e->lc_given && s->kind == DMR_BURST_VOICE_LC_HEADER) {
				lc_note(e, 'H', memcmp(b->lc, e->stale_lc, sizeof(b->lc)) != 0 ? 'n' : 's', lc_src(b->lc));
			}
			memcpy(e->stale_lc, b->lc, sizeof(e->stale_lc));
			e->cap_pending = false;
			e->voice_since_start = STALE_LC_VOICE + 1u;
			e->p2_count_ok |= s->kind == DMR_BURST_VOICE_LC_HEADER;
			e->lc_given = true;
			e->lc_kept = false;
			lc_slot_set(e, b->ts, b->lc, s->kind == DMR_BURST_VOICE_LC_HEADER);
			if (s->kind == DMR_BURST_TERMINATOR_LC && !tap_none(e)) {
				tap_look(e);	// page 2 can keep this LC into the next call
				e->look_ts = b->ts > 0 ? (uint8_t)b->ts : 7u;
			}
		}
	}
	if (s->kind == DMR_BURST_TERMINATOR_LC) {
		// A terminator on the other slot must not stop the shared voice decoder.
		if (b->ts == 0 || e->tr_ph < 0 || e->phase_ts[e->tr_ph] == 0 || ph == (uint8_t)e->tr_ph) {
			tr_end(e);
		}
	}
	slot->ev.kind = DMR_EV_BURST_RX;
	slot->ev.ts = b->ts;
	slot->ev.flags = 0;
	slot->ev.arg = tick;	// DMR_EV_BURST_RX: the slot counter of the report (never 0); the stack orders bursts by it
	slot->ev.burst = NULL;
	slot->dms = dms;
	slot->soft_tag = 0;
	slot->soft_tag = voice ? 0u : e->soft_pending;
	e->soft_pending = 0;
	ev_commit(e);
}

// One received-data report. Returns whether the color code in 0x52 belongs to a burst (for the CC follower): not for
// voice (burst A has no CC on air; B-F under the CC filter get the filter's) nor for unusable reports.
// at_tick: serviced from the timeslot interrupt, before the tick advanced: the report's interrupt was not taken in its
// slot (no edge seen), so its delay is unknown; it still belongs to the slot that ended at e->tick
// The reverse channel heard between our bursts (ETSI TS 102 361-1 5.1.5, 6.4.2; hrc6000-registers.md 2.2): a
// dedicated RC burst (sync class 3), or an embedded one in burst F (ETSI 6.4.2: LCSS 00, a single fragment, and PI 1;
// the chip's PI is unreliable on voice, so not checked). The chip gives the 11 RC info bits in 0x53 / 0x54; the core
// checks their CRC, which also drops burst F's usual null fragment
static void rc_report(hrc6000_dmr_t *e, const hrc6000_rx_status_t *s, uint8_t r51)
{
	bool dedicated = s->sync_class == 3u;
	if (!dedicated && !(s->kind == DMR_BURST_VOICE && s->voice_index == 5u)) {
		return;
	}
	uint8_t hi = r(e->dev, R_RC_HI);
	uint8_t lo = r(e->dev, R_RC_LO);
	if (!dedicated && (lo >> 6) != 0u) {
		return;
	}
	e->st.rc_reports++;
	e->st.rc_last = (uint32_t)r51 << 16 | (uint32_t)hi << 8 | lo;
	hrc6000_dmr_evslot_t *ev = ev_begin(e);
	if (ev != NULL) {
		ev->ev.kind = DMR_EV_RC;
		ev->ev.ts = -1;
		ev->ev.flags = dedicated ? 0u : DMR_RC_EMBEDDED;
		ev->ev.arg = (uint32_t)hi << 3 | (lo & 7u);
		ev->ev.burst = NULL;
		ev_commit(e);
	}
}

// The soft values of a control burst whose CRC failed, for hrc6000_dmr_pop to combine (dmr-modem.md 2.2.1): read over
// the bus into the staging buffer and converted in place. Not while we send (the tap then holds what the chip heard
// between our bursts, if anything)
static void soft_stage(hrc6000_dmr_t *e, const hrc6000_rx_status_t *s, bool tx)
{
	dmrSoftComb_t *c = e->soft;
	uint16_t at = hrc_chip(e->dev)->soft_tap;
	bool control = s->kind == DMR_BURST_CSBK || s->kind == DMR_BURST_MBC_HEADER || s->kind == DMR_BURST_MBC_CONT ||
		       s->kind == DMR_BURST_DATA_HEADER;
	if (c == NULL || at == 0u || s->crc_ok || !control || tx) {
		return;
	}
	uint8_t tag;
	int8_t *v = dmrSoftCombStage(c, &tag);
	if (!hrc_ram(e->dev, HRC_PAGE_DATA, (uint16_t)(at + HRC_SOFT_INFO_OFS), (uint8_t *)v, DMR_SOFT_BITS, false)) {
		return;
	}
	for (uint16_t i = 0; i < DMR_SOFT_BITS; i++) {
		v[i] = hrc_soft_value((uint8_t)v[i]);
	}
	e->soft_pending = tag;
}

// A late entry report on a chip that reports no voice burst of a call it hasn't joined (rx_voice_read, the HR_C5000):
// the chip put together the embedded LC of a call in our color code, a superframe in, the earliest word of the call.
// A call already joined counts the same either way. Chips with voice reports have voice_seen, earlier and with a
// surer slot
static void late_seen(hrc6000_dmr_t *e)
{
	if (!hrc_voice_at_ticks(e->dev) || e->cc_filter < 0 || e->tx_state != TXS_IDLE || e->seen_tick == e->tick) {
		return;
	}
	e->seen_tick = e->tick;
	push(e, DMR_EV_ACTIVITY, e->phase_ts[(e->tick - 1u) & 1u], e->tick);
}

// A numbered voice report of our color code that no call takes (one not joined yet), as DMR_EV_ACTIVITY: a call's,
// once its number follows the one two ticks before on the same slot phase. A stale report repeats its number, and a
// report at the end of a slot (at a retune) can carry a number with no voice behind it, so neither counts. The port
// can't tell: a chip may not refresh it for a call it hasn't joined
static void voice_seen(hrc6000_dmr_t *e, const hrc6000_rx_status_t *s, bool on_time)
{
	if (!on_time || s->voice_index == HRC6000_INDEX_UNKNOWN) {
		return;
	}
	uint8_t ph = (uint8_t)((e->tick - 1u) & 1u);
	bool next = e->seq_tick[ph] == e->tick - 2u && s->voice_index == (e->seq_index[ph] + 1u) % 6u;
	// Not an old number repeated, nor the other slot's burst reported again a tick later
	e->seq_moves[ph] = s->voice_index != e->seq_index[ph] &&
			   !(e->seq_tick[ph ^ 1u] == e->tick - 1u && s->voice_index == e->seq_index[ph ^ 1u]);
	e->seq_index[ph] = s->voice_index;
	e->seq_tick[ph] = e->tick;
	if (!next || e->tx_state != TXS_IDLE || e->seen_tick == e->tick) {
		return;
	}
	e->seen_tick = e->tick;
	if (e->cc_filter < 0) {
		return;
	}
	push(e, DMR_EV_ACTIVITY, s->sync == DMR_SYNC_BS && !cach_on_air(e) ? 0 : e->phase_ts[ph], e->tick);
}

// A voice LC header read from page 2. Returns whether it is a new one: page 2 keeps the last header through the voice
// and after it, and stale type 0 reports show it (gotchas 1.18), so the last one seen again is no new header unless a
// terminator came since
static bool header_seen(hrc6000_dmr_t *e, const uint8_t lc[DMR_LC_BYTES])
{
	bool new = !e->hdr_seen || memcmp(lc, e->hdr_lc, sizeof(e->hdr_lc)) != 0;
	memcpy(e->hdr_lc, lc, sizeof(e->hdr_lc));
	e->hdr_seen = true;
	return new;
}

// A voice number or voice sync on this slot phase: no lost sync restart until its next header
static void sync_found(hrc6000_dmr_t *e, uint8_t ph)
{
	e->blank_run[ph] = BLANK_OFF;
	e->sync_tick[ph] = e->tick;
}

static bool rx_report(hrc6000_dmr_t *e, uint32_t t, uint8_t r52, bool at_tick)
{
	e->soft_pending = 0;	// staged for this report's burst only
	uint8_t r51 = r(e->dev, R_RX_TYPE);
	// The HR_C5000 has no sync type register: the family the channel expects (direct MS, repeater BS)
	uint8_t r5f = hrc_chip(e->dev)->sync_reg ? r(e->dev, R_SYNC_TYPE) : (e->cfg.repeater ? 1u : 0u);
	hrc6000_rx_status_t s;
	hrc6000_dmr_decode(r51, r52, r5f, &s);

	bool tx = e->tx_state != TXS_IDLE;
	uint32_t dt = t - e->t_tick;
	uint32_t dms = dt / 1000u;
	rx_evidence(e, r51, r5f, dt);
	e->report_any_tick = e->tick;
	e->st.last_report_ms = (uint8_t)(at_tick || dms > 255u ? 255u : dms);
	bool in_step = !at_tick && e->timing && dt >= IN_STEP_MIN_US && dt <= IN_STEP_MAX_US;
	// Within the slot it belongs to, early or late: good enough to name the slot (in_step is only the chip's normal
	// 1-12 ms; bench 2026-10-10 on 90ce091: reports 12-22 ms after the tick)
	bool on_time = !at_tick && e->timing && dt >= IN_STEP_MIN_US && dt < OUT_OF_STEP_US;
	e->report_dms = (uint8_t)(at_tick || dms > 254u ? 255u : dms);
	if (tx && e->tx_listen) {
		rc_report(e, &s, r51);
	}

	// The system line can fall again at the next tick for a report already read: the same 0x52, the type nibble
	// cleared (bench: 0x92 then 0x02, 1 ms into the next slot). Taken as the new slot's report, it was delivered as
	// a PI header and the slot's own report, 3-20 ms later, was dropped as a second one in the slot
	bool echo = e->timing && !at_tick && dt < ECHO_US && e->raw_tick == e->tick - 1u && (r51 & 0xF0u) == 0u &&
		    (e->raw_r51 & 0xF0u) != 0u && (r51 & 0x0Fu) == (e->raw_r51 & 0x0Fu) && r52 == e->raw_r52;
	if (echo) {
		e->st.rx_dup++;
		e->st.rx_echo++;
		return false;
	}
	e->raw_r51 = r51;
	e->raw_r52 = r52;
	e->raw_tick = e->tick;
	// A repeater's bursts between ours: the sign that it is up is read at the ticks (rpt_over)
	if (s.sync == DMR_SYNC_BS && rpt_over(e)) {
		return false;
	}
	if (s.kind == HRC6000_KIND_NONE) {
		e->st.rx_rc++;
		return false;
	}
	if (hrc_voice_at_ticks(e->dev) && s.kind == DMR_BURST_VOICE) {
		// The chip's voice class reports don't carry a burst: the voice is read at the ticks (tr_tick)
		e->st.rx_rc++;
		return false;
	}
	bool cc_real = s.sync_class != 1;
	if (s.kind != DMR_BURST_VOICE) {
		e->st.last_data_r51 = r51;
	}
	// The HR_C5000 reports data 25 ms after the tick as a rule, so its reports never count as out of step
	if (e->timing && !at_tick && !e->sys_late && dt >= RESYNC_US && !hrc_voice_at_ticks(e->dev)) {
		e->st.rx_out_of_step++;
		// The chip's timing is off the sender's (it locked to noise): resynchronize (gotchas 1.5). At once
		// while waiting for a repeater's slot: the wait is a slot or two, and that timing keys in the wrong one
		if ((!tx && ++e->out_of_step_run >= OUT_OF_STEP_RESYNC) || tx_waiting(e)) {
			restart_ask(e, HRC6000_RS_OOS);
			e->out_of_step_run = 0;
		}
	} else if (in_step) {
		e->out_of_step_run = 0;
	}

	// One report per slot (gotchas 1.2)
	if (e->timing && e->report_valid && e->report_tick == e->tick) {
		e->st.rx_dup++;
		e->st.rx_dup_slot++;
		return cc_real;
	}
	// No rule on the report's delay alone: a report off the 1-12 ms window used to be dropped as an extra one if a
	// burst was taken in the last two slots, which on the bench (90ce091, reports 12-22 ms after the tick) dropped
	// every other voice burst (A, C, E). A second report for one burst is caught by the one-per-slot rule (same
	// tick), the repeat rules below (same number in the next slot) and the stale rule

	// The payload now: the repeat check below compares it
	dmr_burst_t nb;
	memset(&nb, 0, sizeof(nb));
	bool voice = s.kind == DMR_BURST_VOICE;
	bool hdr = false;	// a voice LC header read as type 0
	// A number left over from the last call is the last one reported, on either slot
	bool num_new = false;
	if (voice && s.voice_index != HRC6000_INDEX_UNKNOWN) {
		num_new = s.voice_index != e->last_num[0] && s.voice_index != e->last_num[1];
		e->last_num[e->tick & 1u] = s.voice_index;
		e->any_num = s.voice_index;
	}
	nb.len = hrc6000_dmr_payload_len(s.kind);
	if (voice) {
		hrc6000_dmr_voice(e->dev, false, nb.payload);
	} else {
		hrc_read_burst(e->dev, HRC_PAGE_DATA, 0x00, nb.payload, nb.len);
		if (s.kind == DMR_BURST_PI_HEADER && !hrc_voice_at_ticks(e->dev) &&
		    !dmr_crc16_ok(nb.payload, DMR_CRC_MASK_PI)) {
			uint8_t lc[DMR_LC_BYTES];
			hdr = dmr_lc_decode_full(nb.payload, DMR_RS_MASK_VOICE_HEADER, lc) == 0 && dmr_lc_is_voice(lc);
			if (hdr && header_seen(e, lc)) {
				s.kind = DMR_BURST_VOICE_LC_HEADER;	// can read 0 until the timing settles (gotchas 1.18)
				s.crc_ok = true;
			}
		} else if (s.crc_ok && s.kind == DMR_BURST_VOICE_LC_HEADER) {
			(void)header_seen(e, nb.payload);
		} else if (s.crc_ok && s.kind == DMR_BURST_TERMINATOR_LC) {
			e->hdr_seen = false;
		}
		soft_stage(e, &s, tx);
	}

	// The same burst reported again at the next timeslot interrupt (bench 2026-10-09: every voice burst came twice,
	// both in step, 30 ms apart, so the 28 ms window let both through). A repeat: within 45 ms of the burst taken,
	// same kind and voice number, and for data the same payload (two calls on two slots never share one). TS1 / TS2
	// direct mode sync on different slots are two calls, not a repeat. Idle bursts with BS sync are exempt: every one
	// carries the same bits, and a base station sends a burst in every slot, so on a carrier idle on both slots the
	// next slot's idle looks like a repeat. Dropping them hid the carrier (a trunked call's hang of idles timed out);
	// a repeated idle delivered costs nothing, it carries no information
	bool same = e->report_valid && (s.kind == e->last_rx_kind || (hdr && e->last_rx_kind == DMR_BURST_VOICE_LC_HEADER))
		    && !(s.kind == DMR_BURST_IDLE && s.sync == DMR_SYNC_BS)
		    && !(s.sync != e->last_rx_sync && (s.sync == DMR_SYNC_TS1 || s.sync == DMR_SYNC_TS2))
		    && (voice ? s.voice_index == e->last_rx_index : memcmp(nb.payload, e->last_rx_payload, nb.len) == 0);
	if (same && (uint32_t)(t - e->t_report) < VOICE_DEDUP_US) {
		e->st.rx_dup++;
		e->st.rx_dup_repeat++;
		if (voice && s.voice_index == 5 && !e->lc_given) {
			uint8_t lc[9];
			(void)lc_read(e, lc);
			lc_look_again(e, 'f', lc, &e->st.lc_rep_new);	// the burst's own report, after the EMB one
		}
		return cc_real;
	}
	// The same voice number in the very next slot, whatever the delays (a late report and the empty slot's)
	if (same && voice && s.voice_index != HRC6000_INDEX_UNKNOWN && (uint32_t)(e->tick - e->report_tick) <= 1u) {
		e->st.rx_dup++;
		e->st.rx_dup_extra++;
		return cc_real;
	}
	if (voice && e->voice_valid && (uint32_t)(t - e->t_voice) < VOICE_DEDUP_BOTH_US) {
		e->st.rx_dup++;		// any voice within 28 ms of the last (gotchas 1.2)
		e->st.rx_dup_repeat++;
		return cc_real;
	}

	// Voice by superframe, per slot phase (the report is for the slot that just ended): a class 1 report (voice
	// sync) is burst A and starts or restarts the superframe; a class 0 report is taken only while a superframe is
	// in progress on its slot, as the next burst. Its own number is used when it makes sense (a missed burst then
	// doesn't shift the rest); the number of the burst just taken is a stale report (dropped).
	// A voice sync with no header or superframe before it on its slot is held back, not delivered: only a burst B
	// on the same slot one frame later (class 0, number 2; any number when deframing any color code, below) makes it the
	// start of a call (late entry); anything else
	// and it was noise or the other slot's echo of A (bench 2026-10-10: 6 such reports made 102 voice bursts of a
	// 96-burst call). Burst A has no color code on air (voice sync instead of the EMB), so it gets the superframe's
	uint8_t vph = (uint8_t)((e->tick - 1u) & 1u);
	bool other = e->tick - e->sync_tick[vph ^ 1u] <= RX_LOST_TICKS;
	hrc6000_dmr_vstate_t *vs = &e->vs[vph];
	hrc6000_dmr_held_t *hd = &e->held[vph];
	// The chip deframes only bursts of the color code in 0x1F (modem-hrc6000.md 5.4): voice it reports under the CC
	// filter is ours. 0x52 is not reliable for voice (A has no CC on air; bench 2026-10-10 on 90ce091: CC 5 in 0x52
	// for every voice burst of a CC 2 call, reports late in the slot)
	bool cc_fix = voice && e->cc_filter >= 0;
	if (voice) {
		bool live = vs->active && (uint32_t)(e->tick - vs->tick) <= RX_LOST_TICKS;
		uint16_t sum = hrc_voice_sum(nb.payload);
		if (s.sync_class == 1) {
			s.voice_index = 0;
			if (!live) {
				voice_seen(e, &s, on_time);
				held_drop(e, hd);	// an earlier lone A that nothing followed
				hd->valid = true;
				hd->s = s;
				hd->nb = nb;
				hd->t = t;
				hd->tick = e->tick;
				hd->in_step = in_step;
				hd->on_time = on_time;
				hd->dms = e->report_dms;
				capture_if_fresh(e, 'A');
				note_report(e, &s, &nb, t);
				return false;
			}
			sync_found(e, vph);
			if (!cc_fix && s.cc != vs->cc) {
				e->st.rx_a_cc++;
				s.cc = vs->cc;
			}
		} else if (!live) {
			// B one frame after the lone A. Deframing any color code (rx_ctl), the chip keeps the voice number
			// of the last call it decoded in full while it receives a call in a code other than 0x1F's: there
			// the frame and new voice say B (seq_by_count numbers the rest). A late entry in another code was missed.
			// The 0x52 CC can't tell the codes apart (above), so this holds for a call in 0x1F's code too; a stale
			// repeat of A's report brings no new voice and stays out
			bool stale_numbers = (rx_ctl(e) & CTL_CC_ANY) != 0u && hd->valid && sum != hrc_voice_sum(hd->nb.payload);
			if (!(hd->valid && (uint32_t)(e->tick - hd->tick) == 2u && (s.voice_index == 1u || stale_numbers))) {
				e->st.rx_no_call++;	// stale status on the empty slot, or after the call: never voice
				voice_seen(e, &s, on_time);
				capture_early(e);
				return cc_real;
			}
			// B after a lone A: the A was a call's (late entry). Deliver it first, with B's color code
			hd->valid = false;
			hd->s.cc = cc_fix ? (uint8_t)e->cc_filter : s.cc;
			take(e, &hd->s, &hd->nb, hd->tick, hd->in_step, hd->on_time, hd->dms, tx);
			s.voice_index = 1u;	// the superframe state follows below, as for any B
			sync_found(e, vph);
		} else {
			// The timing runs on with no sync found: no number and no voice sync for a superframe (gotchas 1.20). Only
			// right after the header: later it is a fade, and a restart would cost more than the wait
			// Deframing any color code, the chip keeps an old number through a call in another code (above)
			if (num_new) {
				sync_found(e, vph);
			} else if ((s.voice_index == HRC6000_INDEX_UNKNOWN || (rx_ctl(e) & CTL_CC_ANY) == 0u) &&
				   e->blank_run[vph] < BLANK_RESYNC) {
				e->blank_run[vph]++;
			}
			// Not while a call or data is decoded on the other slot, or a call there is being joined
			if (e->blank_run[vph] == BLANK_RESYNC && !tx && !other && e->tick - e->seen_tick > RX_LOST_TICKS) {
				restart_ask(e, HRC6000_RS_DEAF);
			}
			// With the other slot decoded, such reports after a header are stale ones, no call's voice (an SFR's
			// repeat, whose header came through: gotchas 14.12)
			if ((other || vs->next == HRC6000_INDEX_UNKNOWN) && !num_new && e->blank_run[vph] != BLANK_OFF) {
				vs->last = HRC6000_INDEX_UNKNOWN;	// still at the header: the count above goes on
				vs->next = HRC6000_INDEX_UNKNOWN;	// ... but the next burst isn't A
				vs->tick = e->tick;
				e->st.rx_stale++;
				return cc_real;
			}
			uint8_t seq = hrc_voice_seq_by_count(e->timing, e->tick, vs, &s.voice_index, sum);
			if (seq & HRC_VOICE_SEQ_STALE) {
				e->st.rx_stale++;
				return cc_real;
			}
			e->st.rx_seq_fill += (seq & HRC_VOICE_SEQ_FILL) != 0u;
			e->st.rx_seq_jump += (seq & HRC_VOICE_SEQ_JUMP) != 0u;
			e->st.rx_seq_fix += (seq & HRC_VOICE_SEQ_FIX) != 0u;
		}
		if (s.sync_class != 1) {
			vs->cc = s.cc;
		}
		vs->active = true;
		vs->last = s.voice_index;
		vs->next = (uint8_t)((s.voice_index + 1u) % 6u);
		vs->sum = sum;
		vs->tick = e->tick;
	} else {
		// A type 0 report can be an idle or a stale burst (gotchas 1.17), this call's PI header too
		if (s.kind != DMR_BURST_IDLE && s.kind != DMR_BURST_PI_HEADER && s.crc_ok) {
			e->sync_tick[vph] = e->tick;
			if (s.kind == DMR_BURST_TERMINATOR_LC) {
				// It ends what was decoded here, but the other slot can carry an SFR's repeat of it: no
				// lost sync restart yet
				e->sync_tick[vph] = e->tick - RX_LOST_TICKS - 1u;
				e->seen_tick = e->tick;
			}
		}
		held_drop(e, hd);	// a lone A followed by data on its slot: not a call
		// A PI header comes between the voice LC header and burst A: it keeps a superframe opened by a header, and
		// anywhere else it opens nothing (bench 2026-10-10: terminators read late came as type 0, and the stale
		// reports after the call were then taken as voice). A call joined at its PI header starts at A (held for B)
		bool pi_in_header = s.kind == DMR_BURST_PI_HEADER && vs->active &&
				    (vs->last == HRC6000_INDEX_UNKNOWN || e->blank_run[vph] != BLANK_OFF) &&
				    (uint32_t)(e->tick - vs->tick) <= RX_LOST_TICKS;
		if (s.kind == DMR_BURST_VOICE_LC_HEADER || pi_in_header) {
			vs->active = true;	// voice A comes next (with its sync)
			if (s.kind == DMR_BURST_VOICE_LC_HEADER) {
				e->blank_run[vph] = 0;
				vs->next = 0;
				if (!other) {
					// With the other slot quiet, only the very last number can be left over
					e->last_num[0] = e->last_num[1] = e->any_num;
				}
			} else if (vs->last != HRC6000_INDEX_UNKNOWN) {
				vs->next = 0;
			}
			vs->last = HRC6000_INDEX_UNKNOWN;
			vs->cc = s.cc;
			vs->tick = e->tick;
		} else {
			vs->active = false;	// terminator or data: no voice on this slot until the next A or header
		}
	}

	if (cc_fix && s.cc != (uint8_t)e->cc_filter) {
		e->st.rx_a_cc++;
		s.cc = (uint8_t)e->cc_filter;
	}
	note_report(e, &s, &nb, t);
	take(e, &s, &nb, e->tick, in_step, on_time, e->report_dms, tx);
	return cc_real;
}

// --- Engine: ISRs ---

static void sys_service(hrc6000_dmr_t *e, uint32_t t, bool at_tick);

// --- Voice read at the ticks (chips with rx_voice_read) ---
// The HR_C5000 reports a call's headers, terminator and late entry, but not its voice bursts. Once a call starts the
// decoder runs and the voice port is read at every tick: the reads that carry the call's bursts (their C0 words
// check) name its slot, and from then on only that slot's reads count, A to F in turn. The port keeps its last burst
// after the call, so a read that hasn't changed is no burst

static void tr_end(hrc6000_dmr_t *e)
{
	if (tr_on(e)) {
		hrc_chip(e->dev)->rx_decode(e->dev, false);
		e->tr_active = false;
	}
}

// A sending radio repeats its header for about 600 ms before the voice. Until the call's slot is found each header
// starts the decoder again and restarts the search window. What the port holds when the decoder starts is the last
// burst of an earlier call: it is no burst of this one, or it would lock a slot and end the call once it never changes
// late: a late entry report, a call already in its voice: no longer only the phase of a header heard before it
static void tr_begin(hrc6000_dmr_t *e, bool late)
{
	if (!hrc_voice_at_ticks(e->dev) || e->tx_state != TXS_IDLE) {
		return;
	}
	if (e->tr_active) {
		if (e->tr_ph < 0) {
			hrc_chip(e->dev)->rx_decode(e->dev, true);
			e->tr_wait = 0;
			if (late && e->tr_hdr_ph >= 0) {
				e->tr_hdr_ph = -1;
				e->tr_skip_ph = -1;
			}
		}
		return;
	}
	hrc_chip(e->dev)->rx_decode(e->dev, true);
	e->tr_active = true;
	e->tr_ph = -1;
	e->tr_hdr_ph = -1;
	e->tr_skip_ph = -1;
	e->tr_skip_all = false;
	e->tr_index = 0;
	e->tr_miss = 0;
	e->tr_wait = 0;
	dmr_emb_rx_reset(&e->tr_emb);
	e->tr_emb_ok = false;
	e->tr_named = false;	// p2_count_ok stays: it belongs to the reception (capture_if_fresh), not to this read
	e->tr_cont_tick = e->tick - 3u;	// no continuation read yet: no later read is two ticks after this
	if (!hrc_chip(e->dev)->rx_voice_read(e->dev, e->tr_last)) {
		memset(e->tr_last, 0, sizeof(e->tr_last));
	}
	e->st.tr_calls++;
}

// A read's frames whose C0 code word has at most one bit error (0-3)
static int frames_good(const uint8_t v[DMR_VOICE_BYTES])
{
	int good = 0;
	for (int f = 0; f < 3; f++) {
		uint32_t c[4];
		uint16_t data;
		ambeDeinterleave(v + 9 * f, c);
		int err = ambeGolay24Decode(c[0], &data);
		good += err >= 0 && err <= 1;
	}
	return good;
}

// The receive tap holds the 48-bit field of the burst in the voice port (hardware-md380.md 4.9): A's sync, or B-F's
// EMB around 32 embedded signaling bits. Page 2 doesn't always get the read call's embedded LC: with a call on each
// slot it kept the other's, and a call joined at D with no header left the last call's there (modem-hrc6000.md 5.2).
// So the slot's embedded LC is put together here from its own bursts, for its F. The EMB also names B and E: the
// count starts at the first burst read, which is A only for a call heard from its start
// Bit errors from the nearest voice sync (ETSI TS 102 361-1 9.1.1: BS, MS, direct TS1, direct TS2)
static int voice_sync_errors(const uint8_t f[6])
{
	static const uint8_t sync[4][6] = {
		{ 0x75, 0x5F, 0xD7, 0xDF, 0x75, 0xF7 }, { 0x7F, 0x7D, 0x5D, 0xD5, 0x7D, 0xFD },
		{ 0x5D, 0x57, 0x7F, 0x77, 0x57, 0xFF }, { 0x7D, 0xFF, 0xD5, 0xF5, 0x5D, 0x5F },
	};
	int best = 48;
	for (int i = 0; i < 4; i++) {
		int n = 0;
		for (int j = 0; j < 6; j++) {
			n += __builtin_popcount((unsigned)(f[j] ^ sync[i][j]));
		}
		best = n < best ? n : best;
	}
	return best;
}

static void tr_emb(hrc6000_dmr_t *e)
{
	uint8_t f[6];
	uint8_t cc, lcss;
	bool pi;
	if (!hrc_read_burst(e->dev, HRC_PAGE_DATA, 0x30, f, sizeof(f))) {
		dmr_emb_rx_drop(&e->tr_emb);
		return;
	}
	int err = dmrFecEmbDecode((uint16_t)((uint16_t)f[0] << 8 | f[5]), &cc, &pi, &lcss);
	int8_t at = -1;
	if (voice_sync_errors(f) <= TR_SYNC_ERRORS) {
		at = 0;
		err = -1;	// no fragment
	} else if (err >= 0 && err <= 1 && cc == e->cc_cur) {
		if (lcss == DMR_LCSS_FIRST || lcss == DMR_LCSS_LAST) {
			at = lcss == DMR_LCSS_FIRST ? 1 : 4;
		} else if (!e->tr_named) {
			// The lock's first bursts: a single fragment is F; C and D carry the same EMB, so a count at neither
			// goes to C, and the next burst (D again, or E) confirms or moves it. A continuation read right after
			// one is D, even when the first was counted as D (else the count went 3, 2: a gap of four to the stack)
			bool after_cont = lcss == DMR_LCSS_CONTINUATION && (uint32_t)(e->tick - e->tr_cont_tick) == 2u;
			at = lcss == DMR_LCSS_SINGLE ? 5 : after_cont ? 3
				: (e->tr_index == 2u || e->tr_index == 3u) ? (int8_t)e->tr_index : 2;
		}
		if (lcss == DMR_LCSS_CONTINUATION) {
			e->tr_cont_tick = e->tick;
		}
	}
	if (at >= 0 && (uint8_t)at != e->tr_index) {
		e->tr_index = (uint8_t)at;
		e->st.tr_index_fix++;
	}
	if (at >= 0 && (at != 2 && at != 3)) {
		e->tr_named = true;
	}
	if (err < 0 || cc != e->cc_cur) {
		dmr_emb_rx_drop(&e->tr_emb);	// A's sync, or a field that can't be trusted: no fragment
		return;
	}
	dmr_emb_result_t r = tr_emb_put(e, &f[1], lcss);
	if (r != DMR_EMB_NONE) {
		e->tr_emb_ok = true;
		e->tr_emb_bad = r == DMR_EMB_LC_BAD_CS;
		e->tr_emb_tick = e->tick;
		e->st.tr_emb_lcs += !e->tr_emb_bad;
	}
}

// A burst is in the port one tick after its slot's report (hardware-md380.md 4.9): the read at tick t is the burst
// reported at t - 1, so it is named and counted from t - 1, and its phase is the tick's own. Learned from the first read
// that checked, this relation took the other call's bursts for ours with traffic on both slots (issue 279)
static void tr_tick(hrc6000_dmr_t *e)
{
	uint32_t rtick = e->tick - 1u;
	if (rtick == 0u) {
		return;		// no report tick before the first: the slot counter is never 0
	}
	uint8_t ph = (uint8_t)(e->tick & 1u);
	if (e->tr_ph >= 0 && tr_slot_other(e, (uint8_t)e->tr_ph)) {
		// The TC now names the call's phase the other slot (a resync): look for the channel's slot again. The
		// header's phase goes too (it was that call's), and the frames go on counting A-F at the old phase, so
		// a lock back on it keeps its burst index
		e->tr_skip_ph = e->tr_ph;
		e->tr_skip_all = true;
		e->tr_ph = -1;
		e->tr_hdr_ph = -1;
		e->tr_wait = 0;
	}
	// Every tick, the other slot's too. A silent talker's bursts are the same bytes every time, so a read is compared
	// with the last tick's, not with this slot's last burst: the port moving at the tick between says the chip wrote
	// it, and only a port that stopped is a lost burst
	dmr_burst_t nb;
	memset(&nb, 0, sizeof(nb));
	nb.len = DMR_VOICE_BYTES;
	int good = e->tr_port_ok ? frames_good(e->tr_port) : -1;
	memcpy(nb.payload, e->tr_port, DMR_VOICE_BYTES);
	bool fresh = good >= 0 && memcmp(nb.payload, e->tr_last, sizeof(e->tr_last)) != 0;
	if (good >= 0) {
		memcpy(e->tr_last, nb.payload, sizeof(e->tr_last));
	}
	if (e->tr_ph >= 0 && ph != (uint8_t)e->tr_ph) {
		return;
	}
	if (e->tr_ph < 0) {
		// With a call on each slot both phases hold bursts, and the first read that checks may be the other call's
		// (issue 279): the lock goes to the phase of the header that started the read, and on a repeater channel
		// only to the channel's slot. A header the TC names the other slot's is forgotten
		if (e->tr_hdr_ph >= 0 && tr_slot_other(e, (uint8_t)e->tr_hdr_ph)) {
			e->tr_hdr_ph = -1;
		}
		bool burst = fresh && good >= TR_LOCK_FRAMES;
		if (burst && (e->tr_hdr_ph < 0 || ph == (uint8_t)e->tr_hdr_ph) && tr_slot_ok(e, ph)) {
			e->tr_ph = (int8_t)ph;
			dmr_emb_rx_reset(&e->tr_emb);	// fragments of this slot's call only
			e->tr_emb_ok = false;
			e->tr_named = false;
		} else {
			// Frames not taken on the phase still counted (a header's call before its slot is known, a lock
			// dropped): the index moves on as it would have
			if (ph == (uint8_t)e->tr_skip_ph && (e->tr_skip_all || burst)) {
				e->tr_index = (uint8_t)((e->tr_index + 1u) % 6u);
			}
			if (++e->tr_wait >= TR_FIND_TICKS) {
				tr_end(e);
			}
			return;
		}
	}
	if (!fresh || good == 0) {
		// A burst lost or the call over (the port keeps its last read, or holds noise with no frame that checks):
		// the index moves on either way, one burst per frame
		e->tr_index = (uint8_t)((e->tr_index + 1u) % 6u);
		if (fresh) {
			e->st.tr_miss_bad++;
		} else {
			e->st.tr_miss_same++;
		}
		if (++e->tr_miss >= TR_END_MISSES) {
			tr_end(e);
		}
		return;
	}
	e->tr_miss = 0;
	tr_emb(e);
	hrc6000_rx_status_t s;
	memset(&s, 0, sizeof(s));
	s.kind = DMR_BURST_VOICE;
	s.voice_index = e->tr_index;
	s.sync = e->cfg.repeater ? DMR_SYNC_BS : DMR_SYNC_MS;
	s.cc = e->cc_cur;
	s.crc_ok = good >= TR_LOCK_FRAMES;
	e->st.tr_bursts++;
	take(e, &s, &nb, rtick, true, true, 0, false);
	e->tr_index = (uint8_t)((e->tr_index + 1u) % 6u);
}

#ifdef HRC5000_TICK_LOG
hrc_tick_rec_t hrc_tick_log[HRC_TICK_LOG_N];
volatile uint8_t hrc_tick_n;
volatile bool hrc_tick_armed;
uint8_t hrc_tick_snap[2][HRC_SNAP_LEN];
static uint8_t tick_t_count;

// Interrupt context. A tick reads the voice port too: whether the HR_C5000 leaves a burst there for the MCU, and at
// which tick (hardware-md380.md 4.8)
static void tick_log(hrc6000_dmr_t *e, char kind, uint8_t flags, uint8_t r42, uint32_t dt, bool voice)
{
	if (!hrc_tick_armed || hrc_tick_n >= HRC_TICK_LOG_N) {
		return;
	}
	if (hrc_tick_n == 0) {
		tick_t_count = 0;
	}
	if (kind == 'T') {
		// Where in the voice RAM a received burst lands: a wide read at two ticks in the middle of a call
		if ((tick_t_count == HRC_SNAP_AT || tick_t_count == HRC_SNAP_AT + 1) && e->dev->bus->voice != NULL) {
			e->dev->bus->voice(e->dev->bus->ctx, false, hrc_tick_snap[tick_t_count - HRC_SNAP_AT], HRC_SNAP_LEN);
		}
		tick_t_count++;
	}
	hrc_tick_rec_t *q = &hrc_tick_log[hrc_tick_n];
	memset(q, 0, sizeof(*q));
	q->kind = kind;
	q->flags = flags;
	q->r42 = r42;
	q->r51 = r(e->dev, R_RX_TYPE);
	q->r52 = r(e->dev, R_RX_CC);
	q->r90 = r(e->dev, 0x90);
	q->dt = dt;
	q->ph = (uint8_t)(e->tick & 1u);
	if (voice) {
		uint8_t v[DMR_VOICE_BYTES];
		hrc6000_dmr_voice(e->dev, false, v);
		uint16_t h = 0x1D0Fu;
		for (unsigned i = 0; i < sizeof(v); i++) {
			h = (uint16_t)((h << 5) ^ (h >> 11) ^ v[i]);
		}
		q->vh = h;
		memcpy(q->v, v, sizeof(v));
	}
	hrc_tick_n++;
}
#endif

// The HR_C5000 holds a burst in the voice port for only about 1 ms after the tick, then overwrites it with bytes that
// don't check (hardware-md380.md 4.9). Read after the tick's other register work, or behind a system interrupt, bursts
// were lost at random, and the voice came and went (gotchas 1.16)
// The port read alone: at the elevated level the board may run it at, nothing else (the frame check is tr_tick's)
static void tick_port_read(hrc6000_dmr_t *e)
{
	e->tr_port_ok = e->running && tr_on(e) && e->tx_state == TXS_IDLE &&
			hrc_chip(e->dev)->rx_voice_read(e->dev, e->tr_port);
}

void hrc6000_dmr_isr_tick_port(hrc6000_dmr_t *e)
{
	tick_port_read(e);
	e->tr_port_read = true;
}

bool hrc6000_dmr_reads_voice(const hrc6000_dmr_t *e)
{
	return e->dev != NULL && hrc_voice_at_ticks(e->dev);
}

void hrc6000_dmr_isr_timeslot(hrc6000_dmr_t *e)
{
	bool port_read = e->tr_port_read;
	e->tr_port_read = false;
	if (!e->running) {
		return;
	}
	// The voice port before anything else on the bus, unless the board read it already (gotchas 1.16)
	if (!port_read) {
		tick_port_read(e);
	}
	BS_HOOK(hrc6000_bs_isr_timeslot(e));
	uint32_t t = now(e);
	// A report whose system interrupt was not taken in its slot (the line held low, no edge): service it now, before
	// the tick advances, so it is read before the chip moves on and is counted for the slot it belongs to (the
	// board's task would otherwise pend it later, in the next slot)
	if (e->ops->sys_line_low != NULL && e->ops->sys_line_low(e->ops->ctx)) {
		e->st.sys_at_tick++;
		sys_service(e, t, true);
	}
	if (e->pa_on && e->pa_on_tick == e->tick) {
		uint32_t lead = t - e->t_pa_on;
		e->st.pa_lead_us = (uint16_t)(lead > 0xFFFFu ? 0xFFFFu : lead);
	}
	// PA off first: our burst of the slot that just ended (hardware-dm1701.md 6, gotchas 3.4)
	if (e->pa_on && (uint32_t)(t - e->t_pa_on) > PA_MIN_ON_US) {
		pa_drop(e, t);
	}
	e->tick++;
	e->st.ticks++;
#ifdef HRC5000_TICK_LOG
	uint32_t tick_dt = t - e->t_tick;
#endif
	e->t_tick = t;
	e->timing = true;
	uint8_t ctl_before = e->ctl_ended;
	uint8_t ctl_ended = e->ctl_now;
	e->ctl_ended = ctl_ended;
	e->ctl_now = e->ctl_next;
	uint8_t r42 = r(e->dev, R_SLOT_STAT);
	e->st.last_r42 = r42;
#ifdef HRC5000_TICK_LOG
	tick_log(e, 'T', 0, r42, tick_dt, true);
#endif
	if (tr_on(e) && e->tx_state == TXS_IDLE) {
		tr_tick(e);
	}

	bool idle = e->tx_state == TXS_IDLE || e->tx_state == TXS_START;
	// The slot number toggles every tick, received or not: once locked the HR_C6000 receives one slot in two, and a
	// transmission skips the compare altogether (toggled only per compare, it fell out of step and resynced onto the
	// wrong slot: a TS2 call moved to TS1 mid-call, 2026-10-27)
	if (e->own_ts != 0) {
		e->own_ts = (int8_t)(3 - e->own_ts);
	}
	// The TC read here is the slot that ended (HRC6000_DMR_TC_IS_SLOT_NOW 0, the HR_C5000's tc_last_rx). It is
	// right only when that slot and the one before it were both received: after a slot not received (ours, sending,
	// or closed by the lock) the next read is junk too (gotchas 1.10)
	bool ended = hrc_chip(e->dev)->tc_last_rx || !HRC6000_DMR_TC_IS_SLOT_NOW;
	uint8_t tc_ctl = ended ? ctl_ended : e->ctl_now;
	uint8_t tc_prev = ended ? ctl_before : ctl_ended;
	if (idle && (tc_ctl & CTL_RX) != 0 && (tc_prev & CTL_RX) != 0 && cach_on_air(e)) {
		track_tc(e);
	}
	// The other slot heard between our bursts: the repeater is up if 0x52 holds its color code. A report isn't asked: the
	// HR_C5000 gives none for voice, and the HR_C6000 goes on giving them once the repeater stops, its color code
	// then right by chance only (modem-hrc6000.md 5.3)
	if (rpt_over(e) && (ctl_ended & CTL_RX) != 0 && r(e->dev, R_RX_CC) >> 4 == tx_cc(e)) {
		push(e, DMR_EV_ACTIVITY, 0, e->tick);
	}
	uint8_t ph = (uint8_t)(e->tick & 1u);
	if (idle && (ctl_ended & CTL_RX) != 0) {
		cc_tick_follow(e, ph);
	}
	push_tick(e, e->phase_ts[ph]);
	if (idle && e->lock_ts == 0 && (ctl_ended & CTL_RX) != 0 && cach_on_air(e)) {
		slc_read(e);
	}
	for (int k = 0; k < 2; k++) {	// a lone burst A whose B (one frame later) did not come
		if (e->held[k].valid && (uint32_t)(e->tick - e->held[k].tick) > 2u) {
			held_drop(e, &e->held[k]);
		}
	}

	if (e->tx_state == TXS_IDLE) {
		uint32_t quiet = e->tick - e->rx_tick;
		if (e->cc_held && quiet > CC_RELEASE_TICKS) {
			e->cc_held = false;
			e->cc_matches = 0;
		}
		if (e->restart_pending) {
			do_restart(e, e->restart_why);
			push(e, DMR_EV_SYNC_LOST, 0, e->tick);
		} else if (e->tx_hold && !e->rx_any && quiet > 0 && !e->hold_due) {
			e->hold_due = true;	// the answer slot is over: the restart once its report is no longer due (poll)
		} else if (e->rx_any && quiet > RX_LOST_TICKS) {
			do_restart(e, HRC6000_RS_LOST);		// a reception is over (5.5)
			e->idle_restarted = true;
		} else if (!e->rx_any && !e->idle_restarted && quiet > RX_IDLE_TICKS &&
			   (e->tick - e->report_any_tick > RX_IDLE_TICKS || quiet > RX_IDLE_HEARD_TICKS)) {
			// Once per quiet period, not every 600 ms: a restart drops the sync, and one landing in a call's
			// header phase cost the headers (bench 2026-10-09: 43 restarts in 21 s, no header taken). A chip that
			// locked to noise is caught by the out-of-step rule instead, unless its reports stay in step (gotchas
			// 1.20). Put off while the chip reports anything, taken or not, so a scan stop or a wake hearing a sender is
			// left to acquire it; not for good, since a chip on junk timing (the HR_C5000 has no out-of-step rule)
			// reports junk
			do_restart(e, HRC6000_RS_IDLE);
			e->idle_restarted = true;
		} else {
			uint8_t ctl = rx_ctl(e);
			if (e->lock_ts > 0 && !hrc_chip(e->dev)->tc_last_rx) {	// closing a slot would freeze the HR_C5000's TC
				int8_t nts = e->phase_ts[ph ^ 1u];
				if (nts != 0 && nts != e->lock_ts) {
					ctl = CTL_NONE;
				}
			}
			set_ctl(e, ctl);
		}
	} else {
		tx_tick(e, r42);
	}
	e->st.tx_state = e->tx_state;
	isr_done(e);
}

// The system interrupt's work: from its own ISR, or from the timeslot ISR when the line is still low there (at_tick)
#ifdef HRC5000_INT_LOG
// Bench knob (issue 3): the first 40 system interrupts after boot, recorded here (interrupt context: no dlog) and
// written to the debug log by the board's probe task: flags (0x82), type (0x51), CC (0x52), slot status (0x42),
// microseconds since the timeslot tick, serviced at the tick
hrc_int_rec_t hrc_int_log[HRC_INT_LOG_N];
volatile uint8_t hrc_int_n;
#endif

static void sys_service(hrc6000_dmr_t *e, uint32_t t, bool at_tick)
{
	// The line stays low while any flag is set: clear what was read, and go again if it is still asserted
	for (int pass = 0; pass < 3; pass++) {
		uint8_t flags = r(e->dev, R_INT_FLAGS);
		uint8_t r52 = r(e->dev, R_RX_CC);
#ifdef HRC5000_INT_LOG
		if (hrc_int_n < HRC_INT_LOG_N) {
			hrc_int_rec_t *q = &hrc_int_log[hrc_int_n];
			q->pass = (uint8_t)pass;
			q->flags = flags;
			q->r51 = r(e->dev, R_RX_TYPE);
			q->r52 = r52;
			q->r42 = r(e->dev, R_SLOT_STAT);
			q->at_tick = at_tick;
			q->dt = t - e->t_tick;
			hrc_read_burst(e->dev, HRC_PAGE_DATA, 0x00, q->lc, sizeof(q->lc));
			hrc_int_n++;
		}
#endif
		if (flags == 0) {
			break;
		}
#ifdef HRC5000_TICK_LOG
		if (!hrc_tick_armed && hrc_tick_n == 0) {
			hrc_tick_armed = true;
		}
		tick_log(e, 'S', flags, r(e->dev, R_SLOT_STAT), t - e->t_tick, false);
#endif
		// A call's header, late entry or information report: its voice is read at the ticks from now on
		if ((flags & (INT_RX_DATA | INT_RX_INFO | INT_LATE_ENTRY)) != 0) {
			tr_begin(e, (flags & INT_LATE_ENTRY) != 0);
		}
		if ((flags & INT_REJECTED) != 0 && e->tx_state != TXS_IDLE && e->tx_access != DMR_ACCESS_IMPOLITE
		    && !e->tx_abort_req) {
			e->st.tx_rejected++;
			push(e, DMR_EV_TX_REJECTED, e->tx_ts, 0);
			e->tx_abort_req = true;
			txq_flush(e);
		}
		if ((flags & INT_LATE_ENTRY) != 0) {
			e->st.late_entry++;
			late_seen(e);
			lc_post_access(e);
		}
		bool cc_real = true;
#ifdef HRC_INT_04_RX
		// Bench knob (issue 3): on the HR_C5000 the voice sync reports come with flag 0x04 alone: read them too
		if ((flags & (INT_RX_DATA | 0x04u)) != 0) {
#else
		if ((flags & INT_RX_DATA) != 0) {
#endif
			cc_real = rx_report(e, t, r52, at_tick);
		}
		if ((flags & INT_VOICE_ABN) != 0) {
			uint8_t v = r(e->dev, R_VOICE_ABN);
			if ((v & 0x02u) != 0) {
				e->st.voice_lost++;
				push(e, DMR_EV_VOICE_LOST, 1, e->tick);
			}
			if ((v & 0x04u) != 0) {
				e->st.voice_lost++;
				push(e, DMR_EV_VOICE_LOST, 2, e->tick);
			}
		}
		if (cc_real) {
			cc_follow(e, (uint8_t)(r52 >> 4), t);
		}
		w(e->dev, R_INT_CLEAR, flags);
		if (e->ops->sys_line_low == NULL || !e->ops->sys_line_low(e->ops->ctx)) {
			break;
		}
	}
}

void hrc6000_dmr_isr_sys(hrc6000_dmr_t *e)
{
	if (!e->running) {
		return;
	}
	BS_HOOK(hrc6000_bs_isr_sys(e));
	uint32_t t = now(e);
	e->st.sys_ints++;
	sys_service(e, t, false);
	isr_done(e);
}

void hrc6000_dmr_isr_sys_late(hrc6000_dmr_t *e)
{
	e->sys_late = true;
	hrc6000_dmr_isr_sys(e);
	e->sys_late = false;
}

void hrc6000_dmr_isr_rftx(hrc6000_dmr_t *e)
{
	if (!e->running) {
		return;
	}
	BS_HOOK(hrc6000_bs_isr_rftx(e));
	uint32_t t = now(e);
	e->st.rftx_ints++;
	if (e->tx_state == TXS_IDLE) {
		return;		// nothing of ours set up: never key the PA
	}
	if (e->ops->rf(e->ops->ctx, true)) {
		bool was_on = e->pa_on;
		e->pa_on = true;
		e->t_pa_on = t;
		e->pa_on_tick = e->tick;
		if (!was_on) {
			push(e, DMR_EV_TX_SLOT_STARTED, e->phase_ts[e->tx_phase], e->tick);
		}
	} else {
		e->st.rf_fail++;
	}
	isr_done(e);
}

// --- Engine: task side ---

void hrc6000_dmr_init(hrc6000_dmr_t *e, hrc_t *dev, const hrc6000_dmr_ops_t *ops)
{
	memset(e, 0, sizeof(*e));
	e->dev = dev;
	e->ops = ops;
	e->cc_filter = -1;	// until configured (bring-up without the stack): follow whatever color code is heard
	e->cfg.cc = -1;
	e->cc_cur = 1;
	e->sync_cur = DMR_SYNC_MS;
	e->reg40 = L2_PASSIVE;
	e->last_kind = KIND_UNSET;
	e->bs_steady = true;	// BS until a steady sender is heard: a simplex hotspot's family
}

void hrc6000_dmr_run(hrc6000_dmr_t *e)
{
	lock(e);
	e->tx_state = TXS_IDLE;
	txq_flush(e);
#if CONFIG_HOTSPOT_MS && HOTSPOT_MS_HW
	msq_flush(e);
	e->ms_active = false;
	e->ms_end_req = false;
#endif
	e->tick = 0;
	e->chan_tick = 0u - EMB_LC_TICKS;	// a start is no change: no old call to tell from
	e->seen_tick = UINT32_MAX;
	seq_forget(e);
	e->timing = false;
	e->pa_on = false;
	e->rmo_seen = false;
	e->bs_slot_valid = false;
	e->bs_run = 0;
	e->cach_seen = false;
	e->reg40 = L2_PASSIVE;
	e->sync_cur = DMR_SYNC_MS;
	e->cc_held = false;
	e->cc_matches = 0;
	e->heard_any = false;
	e->idle_restarted = false;
	e->report_any_tick = 0;	// from before the tick restarted
	e->sync_tick[0] = e->sync_tick[1] = 0u - RX_LOST_TICKS - 1u;
	e->seq_moves[0] = e->seq_moves[1] = false;
	e->seq_tick[0] = e->seq_tick[1] = 0u - 3u;
	e->tx_hold = false;
	memset(e->vs, 0, sizeof(e->vs));
	memset(e->held, 0, sizeof(e->held));
	slot_lc_forget(e);	// their ticks are from before the tick restarted
	// The channel's 0x10 again: whoever held the chip while the engine was halted (an air session) left its own
	mode_reset(e);
	hrc6000_dmr_set_sync(e->dev, DMR_SYNC_MS);
	if (e->cc_filter >= 0) {
		e->cc_cur = (uint8_t)e->cc_filter;
	}
	cc_write(e, e->cc_cur);
	do_restart(e, HRC6000_RS_CMD);
	e->running = true;
	unlock(e);
}

void hrc6000_dmr_halt(hrc6000_dmr_t *e)
{
#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
	if (e->bs != NULL) {
		hrc6000_bs_stop(e);
	}
#endif
	lock(e);
	tr_end(e);
	if (e->pa_on) {
		pa_drop(e, now(e));
	}
	if (e->tx_state != TXS_IDLE) {
		e->tx_state = TXS_IDLE;
		push(e, DMR_EV_TX_DONE, e->tx_ts, e->tick);
	}
	txq_flush(e);
#if CONFIG_HOTSPOT_MS && HOTSPOT_MS_HW
	msq_flush(e);
	e->ms_active = false;
	e->ms_end_req = false;
#endif
	if (e->running && e->sync_cur != DMR_SYNC_MS) {
		hrc6000_dmr_set_sync(e->dev, DMR_SYNC_MS);
		e->sync_cur = DMR_SYNC_MS;
	}
	e->running = false;
	e->timing = false;
	unlock(e);
}

bool hrc6000_dmr_pop(hrc6000_dmr_t *e, dmr_event_t *ev, dmr_burst_t *burst)
{
	if (e->evq_tail == e->evq_head) {
		return false;
	}
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	const hrc6000_dmr_evslot_t *s = &e->evq[e->evq_tail];
	*ev = s->ev;
	e->pop_dms = 255;
	if (ev->kind == DMR_EV_BURST_RX) {
		*burst = s->burst;
		ev->burst = burst;
		e->pop_dms = s->dms;
		dmrSoftComb_t *c = e->soft;
		if (s->soft_tag != 0 && c != NULL) {
			(void)dmrSoftCombTake(c, s->soft_tag, burst->ts == 2 ? 1u : 0u, burst->payload);
		}
	}
	__atomic_thread_fence(__ATOMIC_RELEASE);
	e->evq_tail = (uint8_t)((e->evq_tail + 1u) % EV_N);
	return true;
}

// A chip that hears BS sync only in repeater mode (bs_by_mode), on a direct channel: while nothing is taken, switch
// 0x10 between the channel's direct mode and repeater mode every HUNT_US, so a direct sender framing its bursts with
// BS sync (a simplex hotspot: one burst every 60 ms, no CACH) is heard as well as an MS one. The chip finds a BS-framed
// call's sync only at a header or voice A, once a superframe, so a dwell is longer than a superframe. A burst taken
// keeps the mode (take() moves t_hunt) until the reception has been over for HUNT_US. The slot numbers stay direct mode's:
// with no CACH on air a BS-sync burst goes up with ts 0 (cach_on_air). Transmissions key in the channel's own mode; the
// first dwell after one is in the mode of the last burst taken before it, as the answer comes framed as that sender's
static void hunt_restart(hrc6000_dmr_t *e)
{
	if (e->restart_pending) {
		// A restart asked for while no timeslot interrupt came to make it (the color code filter set after start,
		// on a quiet channel): this one makes it, else it stays pending and the hunt with it
		do_restart(e, e->restart_why);
		push(e, DMR_EV_SYNC_LOST, 0, e->tick);
	} else {
		do_restart(e, HRC6000_RS_COUNT);	// not counted by reason: the hunt's own counter
	}
}

// A new dwell in the mode the hunt is in, the receiver restarted
static void hunt_dwell_restart(hrc6000_dmr_t *e, uint32_t t)
{
	e->t_hunt = t;
	e->hunt_ext = false;
	hunt_restart(e);
}

static void hunt_switch(hrc6000_dmr_t *e, uint32_t t, bool bs)
{
	e->t_hunt = t;
	e->hunt_ext = false;
	e->hunt_bs = bs;
	w(e->dev, R_MODE, rx_mode(e));
	e->st.hunt_flips++;
	hunt_restart(e);
}

static void hunt(hrc6000_dmr_t *e, uint32_t t)
{
	if (!hrc_chip(e->dev)->bs_by_mode || !hrc_chip(e->dev)->mode_per_channel || e->cfg.repeater) {
		return;
	}
	bool quiet = false, on = false;
	if (e->ops->carrier != NULL && (e->tx_state != TXS_IDLE || e->tx_hold)) {
		// Our own transmission and its answer slot: the detector may read our carrier. The answer is a new sender's
		carrier_reset(e, t);
		e->hunt_join_open = false;
	} else if (e->ops->carrier != NULL) {
		if (e->ops->carrier(e->ops->ctx)) {
			on = true;
			if (e->hunt_join_open) {
				e->hunt_join_open = false;
				e->hunt_joined = (uint32_t)(t - e->t_chan) <= HUNT_JOIN_US;
			}
			e->t_carrier = t;
			if ((uint32_t)(t - e->t_quiet) > CARRIER_LONG_US) {
				e->t_quiet = t - CARRIER_LONG_US;	// past every test against it, and no wrap (take())
			}
		} else if ((uint32_t)(t - e->t_carrier) < CARRIER_HOLD_US) {
			if (!e->carrier_gaps && e->hunt_first && e->hunt_steady) {
				e->t_hunt = t;	// the key-up is over: a superframe from its first gap (below)
			}
			e->carrier_gaps = true;
		} else {
			quiet = true;
			e->t_carrier = t - CARRIER_HOLD_US;	// stays past the hold however long the quiet (no wrap)
			if ((uint32_t)(t - e->t_chan) > HUNT_JOIN_US) {
				e->hunt_join_open = false;	// a carrier from here on keys up
			}
		}
	}
	if (quiet) {
		// Also while a reception's hold is on: a call after another one keys up before that hold ends
		carrier_reset(e, t);
	}
	if (e->tx_state != TXS_IDLE || e->tx_hold ||
	    (e->rx_any && e->timing && (uint32_t)(e->tick - e->rx_tick) <= RX_LOST_TICKS)) {
		// A transmission, its answer slot or a reception is going on: a full dwell once it is over
		e->t_hunt = t;
		e->hunt_ext = false;
		return;
	}
	if (e->hunt_tx) {
		// Over: a BS-framed sender answers in BS sync (a simplex hotspot), anyone else in the channel's mode, which
		// the transmission keyed in
		e->hunt_tx = false;
		if (e->bs_last && !e->hunt_bs) {
			hunt_switch(e, t, true);
		}
		return;
	}
	if (quiet) {
		// A quiet channel: wait in the family last heard, so a call's first header is heard (a switch costs it)
		if (e->hunt_bs != e->bs_last) {
			hunt_switch(e, t, e->bs_last);
		} else if (e->restart_pending) {
			hunt_restart(e);	// a restart left pending (a color code filter set here): no switch to make it
		}
		e->t_hunt = t;
		e->hunt_ext = false;
		return;
	}
	if (e->timing && !e->hunt_ext && (int32_t)(e->t_tick - e->t_hunt) > 0) {
		// The chip found a sync in this dwell and ticks: a dwell from here, once, so the engine can take the
		// burst (a find near the end of a dwell was switched away before the first report was taken)
		e->t_hunt = e->t_tick;
		e->hunt_ext = true;
	}
	if (e->hunt_first && !e->carrier_gaps && !e->hunt_steady && e->ops->carrier != NULL &&
	    (uint32_t)(t - e->t_quiet) >= HUNT_STEADY_AFTER_US &&
	    !(e->hunt_ext && (uint32_t)(t - e->t_quiet) < HUNT_STEADY_AFTER_US + STEADY_DEFER_US)) {
		// (deferred while the chip ticks on a sync found in this dwell: its first report is a slot away, and a
		// restart now would lose the burst)
		// A restart also when the mode stays: after a call the chip finds a header's sync but no MS voice sync until
		// a restart with a signal on air (one on the quiet channel does not help), so a late entry was heard only
		// from the hunt's first switch back, about 1.25 s after the key-up
		e->hunt_steady = true;
		if (e->hunt_bs != e->bs_steady) {
			hunt_switch(e, t, e->bs_steady);
		} else if (e->hunt_joined && !e->restart_pending) {
			// The channel's own restart was made with this carrier on air: another one would lose the search
			e->t_hunt = t;
			e->hunt_ext = false;
		} else {
			hunt_dwell_restart(e, t);
		}
		return;
	}
	// A carrier seen steady first, then with gaps, is a sender keying per burst after its key-up: a hotspot's late
	// entry (BS) or a portable's call with a lead (MS). Its family's dwell goes on for a superframe from the first gap,
	// so a late entry's voice A comes in it, then the direct mode. The steady dwell kept to its end lost a portable's
	// call after a hotspot's whole; moving the dwell at the gaps lost a hotspot's late entries
	bool to_other = e->hunt_first && e->carrier_gaps && !e->hunt_steady && !e->hunt_bs;
	uint32_t dwell = e->hunt_ms ? HUNT_MS_US : e->hunt_other ? HUNT_OTHER_US :
			 e->hunt_first && e->hunt_steady ? (e->hunt_joined || e->carrier_gaps ? HUNT_US : HUNT_STEADY_US) :
			 !e->hunt_first ? HUNT_US :
			 to_other ? HUNT_FIRST_MS_US : e->carrier_gaps ? HUNT_FIRST_US : HUNT_STEADY_US;
	if ((uint32_t)(t - e->t_hunt) < dwell || (e->carrier_gaps && !on && !to_other)) {
		// With gaps, the switch waits for a burst on air: the restart it makes finds no MS voice sync in a gap
		return;
	}
	if (to_other) {
		// A carrier with gaps, the first dwell in MS over: a BS sender keyed per burst after an MS call (a simplex
		// hotspot) has its second header in the short BS dwell. Straight to the direct mode, such a call
		// lost its headers and a superframe (bench runs)
		e->hunt_first = false;
		e->hunt_other = true;
		hunt_switch(e, t, true);
		return;
	}
	if ((e->hunt_first && e->carrier_gaps && (!e->hunt_steady || e->hunt_bs)) || e->hunt_other) {
		// A carrier with gaps is most often a direct-mode portable's, MS framed: the first dwells over, the direct
		// mode for HUNT_MS_US, restarted with a burst on air, so a late entry is heard from its next voice A. Back
		// and forth every HUNT_US, a third to most late entries lost a superframe (bench runs); a dwell back in
		// the family last heard after a BS call lost late entries whole
		e->hunt_first = false;
		e->hunt_other = false;
		e->hunt_ms = true;
		if (e->hunt_bs) {
			hunt_switch(e, t, false);
		} else {
			hunt_dwell_restart(e, t);
		}
		return;
	}
	e->hunt_ms = false;
	e->hunt_first = false;
	hunt_switch(e, t, !e->hunt_bs);
}

void hrc6000_dmr_poll(hrc6000_dmr_t *e)
{
	BS_HOOK(hrc6000_bs_poll(e));
	lock(e);
	if (e->running) {
		uint32_t t = now(e);
		bool ms_waiting = false;
#if CONFIG_HOTSPOT_MS && HOTSPOT_MS_HW
		ms_waiting = e->ms_active;
#endif
		if (e->pa_on && (uint32_t)(t - e->t_pa_on) > PA_FORCE_OFF_US) {
			pa_drop(e, t);
		}
		if (e->tx_hold && !e->rx_any && e->tx_state == TXS_IDLE
		    && (uint32_t)(t - e->t_tick) > (e->hold_due ? HOLD_REPORT_US : HOLD_NO_TICK_US)) {
			do_restart(e, HRC6000_RS_TX_END);	// no answer on our timing: follow whoever talks next
		}
		hunt(e, t);
		if ((e->timing || ms_waiting) && (uint32_t)(t - e->t_tick) > STALL_US) {
			e->timing = false;
			bool busy = e->tx_state != TXS_IDLE || (e->rx_any && (uint32_t)(e->tick - e->rx_tick) <= RX_LOST_TICKS);
			if (e->tx_state != TXS_IDLE) {
				e->tx_any_setup = false;	// nothing more will go out
				e->st.tx_stalls++;
				tx_finish(e);
			} else if (busy) {
				do_restart(e, HRC6000_RS_STALL);
			}
			if (busy) {
				e->st.stalls++;
				push(e, DMR_EV_SYNC_LOST, 0, e->tick);
			}
		}
	}
	unlock(e);
}

void hrc6000_dmr_configure(hrc6000_dmr_t *e, const dmr_config_t *cfg)
{
	lock(e);
	if (cfg->cc != e->cfg.cc || cfg->repeater != e->cfg.repeater) {
		slot_lc_forget(e);	// another channel: its slots carry other calls
		reception_end(e);
	}
	e->cfg = *cfg;
	hrc_set_dmr_id(e->dev, cfg->own_id);
	mode_reset(e);		// the HR_C5000's 0x10 differs by channel
	if (e->cc_filter >= 0) {
		// An any-CC filter (-1) stays: the caller sets the filter after configure
		e->cc_filter = cfg->cc;
		e->cc_cur = (uint8_t)cfg->cc;
		if (e->tx_state == TXS_IDLE) {
			cc_write(e, e->cc_cur);	// during TX 0x1F frames our bursts: tx_finish writes it
		}
	}
	e->cc_held = false;
	if (e->running && e->tx_state == TXS_IDLE) {
		do_restart(e, HRC6000_RS_CMD);
	} else if (e->running) {
		restart_ask(e, HRC6000_RS_CMD);	// after the transmission (tx_finish, the idle tick)
	}
	unlock(e);
}

void hrc6000_dmr_rx_restart(hrc6000_dmr_t *e)
{
	lock(e);
	slot_lc_forget(e);	// a new frequency (or a scan step): its slots carry other calls
	reception_end(e);
	e->chan_tick = e->tick;
	if (e->running) {
		// A scan step between channels alike (no configure): the hunt's carrier is the new frequency's
		chan_set(e, now(e));
		if (e->tx_state == TXS_IDLE) {
			do_restart(e, HRC6000_RS_CMD);
		} else {
			restart_ask(e, HRC6000_RS_CMD);
		}
	}
	unlock(e);
}

void hrc6000_dmr_rx_lock_slot(hrc6000_dmr_t *e, int8_t ts)
{
	lock(e);
	e->lock_ts = ts > 0 && ts <= 2 ? ts : 0;
	unlock(e);
}

// The stack ended its call (a slot change, own ID, key, a fade): the reception goes on, and a look opens for the next
// call's LC on page 2 as it is now. The ended call's capture and count say nothing about the next call (a different
// call on the other slot must not take a lagging page 2 by count)
void hrc6000_dmr_rx_call_ended(hrc6000_dmr_t *e)
{
	lock(e);
	pa_forget(e);
	// Else the next burst starts a reception, and its look; halted, the chip is not the engine's
	if (e->running && lc_in_reception(e)) {
		e->cap_pending = !p2_read(e, 0x00, e->stale_lc, sizeof(e->stale_lc));
		look_open(e, 'E');
	}
	unlock(e);
}

static bool tx_start(hrc6000_dmr_t *e, dmr_timing_t timing, int8_t ts, dmr_access_t access, bool ms)
{
	lock(e);
	bool ok = e->running && e->tx_state == TXS_IDLE;
	if (ok) {
		tr_end(e);	// a reception's decoder stops: the vocoder now encodes
		uint32_t t = now(e);
		bool have_timing = e->timing && (uint32_t)(t - e->t_tick) < 100000u;
		e->t_tick = t;	// the stall watchdog counts from here (the MS wait included)
		if (timing == DMR_TIMING_ASAP && !have_timing) {
			timing = DMR_TIMING_OWN;
		}
		// Direct mode with no slot heard to number: nothing to align to, so our own timing, as the HR_C7000 driver
		// does. Waiting refused the start at ALIGN_TIMEOUT_TICKS when a late entry report with no burst behind it
		// (at a retune) had asked for an aligned start
		if (timing == DMR_TIMING_ALIGNED && !rmo(e) && e->phase_ts[0] == 0 && e->phase_ts[1] == 0) {
			timing = DMR_TIMING_OWN;
		}
		e->tx_timing = (uint8_t)timing;
		e->tx_ts = timing == DMR_TIMING_ALIGNED ? ts : 0;
		e->tx_access = (uint8_t)access;
		e->tx_end_req = false;
		e->tx_abort_req = false;
		e->tx_any_setup = false;
		// A halt under a transmission leaves both set (tx_finish never ran): this one listens only when asked
		e->tx_listen = false;
		e->tx_master = false;
		e->tx_wait = 0;
		e->tx_found = false;
		e->last_kind = KIND_UNSET;
		// A restart still pending (a color code set with no tick since) stays: tx_finish or the idle tick makes it
		e->tx_state = TXS_START;
#if CONFIG_HOTSPOT_MS && HOTSPOT_MS_HW
		e->ms_active = ms;
		e->ms_end_req = false;
		if (ms) {
			e->tx_ts = 0;		// no fixed slot: each tick takes phase_ts[]
			e->tx_listen = true;	// listen to the slot we are not sending
		}
#else
		(void)ms;
#endif
		if (e->hunt_bs) {
			e->hunt_bs = false;	// a direct transmission keys in the channel's mode, not the hunt's
			w(e->dev, R_MODE, rx_mode(e));
		}
		e->hunt_tx = hrc_chip(e->dev)->bs_by_mode;	// the first dwell after it: hunt()
		// modem-hrc6000.md 6.2: access policy and encoder start, then own timing for direct mode
		if (hrc_chip(e->dev)->tx_begin != NULL) {
			hrc_chip(e->dev)->tx_begin(e->dev, hrc6000_dmr_access_reg(access));
		}
		// No key in burst F until a PI header is sent (setup_burst): the chip sends TX RAM 0x29-0x2C as it is
		// (modem-hrc6000.md 6.2)
		static const uint8_t null_f[4];
		write_page2(e, P2_BURST_F, null_f, sizeof(null_f), sizeof(null_f));
		e->reg40 = timing == DMR_TIMING_OWN ? L2_ACTIVE : L2_PASSIVE;
		if (timing == DMR_TIMING_OWN) {
			w(e->dev, R_L2_CTL, L2_ACTIVE);
		}
	}
	unlock(e);
	return ok;
}

bool hrc6000_dmr_tx_begin(hrc6000_dmr_t *e, dmr_timing_t timing, int8_t ts, dmr_access_t access)
{
	return tx_start(e, timing, ts, access, false);
}

bool hrc6000_dmr_tx_queue(hrc6000_dmr_t *e, const dmr_tx_burst_t *b)
{
	lock(e);
	bool ok = txq_count(e) < TXQ_N - 1u;
	if (ok) {
		e->txq[e->txq_head] = *b;
		__atomic_thread_fence(__ATOMIC_RELEASE);
		e->txq_head = (uint8_t)((e->txq_head + 1u) % TXQ_N);
	}
	unlock(e);
	return ok;
}

uint8_t hrc6000_dmr_tx_queue_space(const hrc6000_dmr_t *e)
{
	return (uint8_t)(TXQ_N - 1u - txq_count(e));
}

void hrc6000_dmr_tx_listen(hrc6000_dmr_t *e)
{
	lock(e);
	if (e->tx_state != TXS_IDLE) {
		e->tx_listen = true;
	}
	unlock(e);
}

int8_t hrc6000_dmr_tx_fill(hrc6000_dmr_t *e, const dmr_tx_burst_t *b)
{
	int8_t after = -1;
	lock(e);
	uint8_t n = txq_count(e);
	for (uint8_t i = 0; i < n; i++) {
		dmr_tx_burst_t *q = &e->txq[(e->txq_tail + i) % TXQ_N];
		if (q->kind == DMR_BURST_EMPTY) {
			*q = *b;
			after = (int8_t)(n - 1u - i);
			break;
		}
	}
	unlock(e);
	return after;
}

void hrc6000_dmr_tx_end(hrc6000_dmr_t *e)
{
	lock(e);
	if (e->tx_state != TXS_IDLE) {
		e->tx_end_req = true;
	}
	unlock(e);
}

void hrc6000_dmr_tx_abort(hrc6000_dmr_t *e)
{
	lock(e);
	if (e->tx_state != TXS_IDLE) {
		e->tx_abort_req = true;
		txq_flush(e);
		if (e->tx_state == TXS_START) {
			tx_finish(e);
		} else if (e->ctl_next == CTL_TX && e->tick == e->tx_last_setup) {
			set_ctl(e, CTL_NONE);	// best effort: cancel the burst set up for the next slot
		}
	}
	unlock(e);
}

#if CONFIG_HOTSPOT_MS && HOTSPOT_MS_HW
bool hrc6000_dmr_ms_begin(hrc6000_dmr_t *e, dmr_access_t access)
{
	return tx_start(e, DMR_TIMING_ALIGNED, 0, access, true);
}

bool hrc6000_dmr_ms_queue(hrc6000_dmr_t *e, int8_t ts, const dmr_tx_burst_t *b, const uint8_t lc[9])
{
	if (ts != 1 && ts != 2) {
		return false;
	}
	lock(e);
	bool ok = e->ms_active && e->ms_count[ts - 1] < MSQ_N;
	if (ok) {
		hrc6000_ms_item_t *it = &e->msq[ts - 1][e->ms_tail[ts - 1]];
		it->b = *b;
		it->lc_valid = lc != NULL;
		if (lc != NULL) {
			memcpy(it->lc, lc, sizeof(it->lc));
		}
		e->ms_tail[ts - 1] = (uint8_t)((e->ms_tail[ts - 1] + 1u) % MSQ_N);
		e->ms_count[ts - 1]++;
		e->ms_end_req = false;	// a frame after the gap keeps the session
		if (e->tx_state == TXS_ENDING) {
			e->tx_state = TXS_RUN;
		}
	}
	unlock(e);
	return ok;
}

uint8_t hrc6000_dmr_ms_space(const hrc6000_dmr_t *e, int8_t ts)
{
	if (ts != 1 && ts != 2) {
		return 0;
	}
	return (uint8_t)(MSQ_N - msq_count(e, ts));
}

void hrc6000_dmr_ms_end(hrc6000_dmr_t *e)
{
	lock(e);
	if (e->ms_active) {
		e->ms_end_req = true;
		if (e->tx_state == TXS_IDLE) {
			e->ms_active = false;
		}
	}
	unlock(e);
}

void hrc6000_dmr_ms_abort(hrc6000_dmr_t *e)
{
	lock(e);
	if (e->ms_active) {
		msq_flush(e);
		e->ms_end_req = false;
		if (e->tx_state == TXS_IDLE) {
			e->ms_active = false;
		} else {
			e->tx_abort_req = true;
			txq_flush(e);
			if (e->tx_state == TXS_START) {
				tx_finish(e);
			}
		}
	}
	unlock(e);
}

bool hrc6000_dmr_ms_keyed(const hrc6000_dmr_t *e)
{
	return e->ms_active && e->tx_state != TXS_IDLE;
}
#endif

void hrc6000_dmr_set_embedded_lc(hrc6000_dmr_t *e, const uint8_t lc[9])
{
	lock(e);
	memcpy(e->emb_lc, lc, sizeof(e->emb_lc));
	e->emb_set = true;
	e->emb_pending = true;
	unlock(e);
}

void hrc6000_dmr_set_cc_filter(hrc6000_dmr_t *e, int8_t cc)
{
	lock(e);
	// The same filter again changes nothing: a restart would drop the sync. The call layer sets the filter on every
	// reconfigure, and a trunked call followed on the control channel's carrier then lost its voice syncs
	if (cc == e->cc_filter) {
		unlock(e);
		return;
	}
	e->cc_filter = cc;
	e->cc_held = false;
	e->cc_matches = 0;
	// Only a new code restarts (5.1). Any code from the code in force, or back to it (digital monitor on or off),
	// keeps the sync: a restart's gap ended a call heard across it, and the rest of it stayed silent (bench). The code
	// in force is the receive code written to 0x1F (cc_cur follows any code heard), also while 0x1F frames our bursts
	if (cc >= 0) {
		bool changed = (uint8_t)cc != e->cc_reg;
		e->cc_cur = (uint8_t)cc;
		if (e->running && e->tx_state == TXS_IDLE) {
			cc_write(e, e->cc_cur);
		}
		if (e->running && changed) {
			restart_ask(e, HRC6000_RS_CMD);	// during TX, once it ends (tx_finish)
		}
	}
	unlock(e);
}

bool hrc6000_dmr_tx_last_out(const hrc6000_dmr_t *e)
{
	return (e->tx_state == TXS_RUN || e->tx_state == TXS_ENDING) && e->tx_end_req && !e->tx_listen && txq_count(e) == 0;
}

bool hrc6000_dmr_is_transmitting(const hrc6000_dmr_t *e)
{
#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
	if (e->bs != NULL) {
		return hrc6000_bs_keyed(e) || e->bs->keyed;	// the outbound on air (or keying up)
	}
#endif
	return e->tx_state != TXS_IDLE;
}

void hrc6000_dmr_stats(const hrc6000_dmr_t *e, hrc6000_dmr_stats_t *out)
{
	*out = e->st;
}

#endif	// CONFIG_DMR
