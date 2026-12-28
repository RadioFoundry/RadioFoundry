// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// HR_C7000 in DMR: burst status decode, burst framing codes and the slot engine behind hal_dmr_modem.h
// (docs/spec/modem-hrc7000.md 2-7; docs/spec/dmr-modem.md 6; docs/spec/gotchas.md 2).
//
// The engine is board independent. The board wires the modem interrupts (system 61, TX timeslot 62, RX timeslot 63,
// RF TX 64) to hrc7000_dmr_isr_*(), runs a task that drains the engine's events (hrc7000_dmr_pop) into the DMR
// stack, and supplies the ops: the per-burst RF switch (FD6818 idle -> TX at the RF TX interrupt; PA off and back to
// RX after the burst), the PA one-shot (armed with every burst, it keys the PA "DMR PA" ms later: hardware-dm32.md
// 8.6), a microsecond clock, a lock that keeps the modem interrupts out, and "wake the task".
//
// Timing model (modem-hrc7000.md 3, 3.1): at every timeslot interrupt the CPU decides what the chip does in the coming
// slot: LAYER2_TXRX_CTRL = 0x80 sends the burst whose payload and LAYER2_SEND_TYPE were just written, 0x40 receives,
// 0x8040 receives with the voice-access flag, 0 does nothing. While transmitting the engine ticks on the TX timeslot
// interrupt, otherwise on the RX one (the working firmware's rule). A transmission uses every other tick (one burst
// per 60 ms), starting at the first tick after tx_begin.
//
// Receive: the chip receives every slot (0x40), and bursts are reported by the system interrupt (bit 3, deframe) with
// their status in RX_TYPE_INFO, which carries the slot (current_rx_slot), the CACH TC bit and the sync family. Slot
// numbers: through a repeater from TC; TDMA direct mode from the sync family; simplex as a label from the chip's slot
// number (1 or 2, stable while the timing holds).
//
// A BS signal's CACH (a repeater, a control channel): once the TC lock holds, each slot tick carries the TS
// starting there and the AT bit of the last CACH that named it (RX_TYPE_INFO b23, DMR_TICK_AT_*); the short LC the
// chip assembles (system interrupt bit 4, RX RAM 0x2B-0x2F) is reported when it changes (hrc7000_dmr_short_lc).
//
// A received burst's event arg is the tick of the slot after the one it was in, as on the HR_C6000 (hrc6000_dmr.h): the
// deframe comes near the end of the burst's slot, either side of the next timeslot interrupt, so one that comes in the
// first half of a slot is counted to the slot before. The split duplex RX half times bursts from it (split-duplex.md 7).
#ifndef HRC7000_DMR_H
#define HRC7000_DMR_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"
#include "hrc7000.h"
#include "hal_traits.h"
#include "hal_dmr_modem.h"
#include "dmr/fec/dmrSoftComb.h"
#include "modem/hrc_common/hrc_voice_seq.h"

// --- Pure helpers ---

// RX_TYPE_INFO fields (2.7)
typedef struct {
	uint8_t kind;		// dmr_burst_kind_t, HRC7000_KIND_NONE = not a usable burst (RC, no type)
	uint8_t voice_index;	// 0..5 for voice
	uint8_t sync;		// dmr_sync_family_t of the received sync (MS, BS, TS1, TS2)
	uint8_t cc;
	uint8_t tc;		// CACH TC (repeater: the timeslot of this burst, 0 = TS1)
	uint8_t chip_slot;	// current_rx_slot
	bool pi;
	bool crc_ok;
	bool at;		// CACH AT bit (repeater: the inbound slot TC names is busy)
	uint8_t lcss;
} hrc7000_rx_status_t;

#define HRC7000_KIND_NONE	0xFFu

void hrc7000_dmr_decode(uint32_t rx_type_info, hrc7000_rx_status_t *st);
// Payload bytes in the RX / TX RAM for a burst kind (12, 18 for rate 3/4, 24 for rate 1, 27 for voice)
uint8_t hrc7000_dmr_payload_len(uint8_t kind);
// LAYER2_SEND_TYPE for a burst: data type << 4; voice 0x08 | index << 4 | LCSS (user guide LCSS when lcss is true:
// A 0, B 1, C 3, D 3, E 2, F 0)
uint32_t hrc7000_dmr_send_type(uint8_t kind, uint8_t voice_index, bool lcss);
// 5-bit checksum of a full LC for the embedded LC (TS 102 361-1 B.3.11: sum of the nine bytes mod 31)
uint8_t hrc7000_dmr_emb_checksum(const uint8_t lc[9]);

// --- Slot engine ---

#define HRC7000_DMR_TXQ_DEPTH	12
#if CONFIG_HOTSPOT_MS && HOTSPOT_MS_HW
// Hotspot MS mode's per-slot queue: a burst and, for voice A, its embedded LC
#define HRC7000_DMR_MSQ_DEPTH	6
typedef struct {
	dmr_tx_burst_t b;
	uint8_t lc[9];
	bool lc_valid;
} hrc7000_ms_item_t;
#endif
#define HRC7000_DMR_EVQ_DEPTH	24

typedef struct {
	// RF switch from the interrupts: tx = RF chip to TX for our burst (RF TX interrupt); else PA off, RF chip to RX
	void (*rf)(void *ctx, bool tx);
	// Start the PA one-shot (called whenever a burst is armed); the board keys the PA when it expires
	void (*pa_arm)(void *ctx);
	uint32_t (*now_us)(void *ctx);
	void (*lock)(void *ctx);	// keep the modem interrupts out (task-level calls)
	void (*unlock)(void *ctx);
	void (*notify)(void *ctx);	// events queued: wake the board's task
	void *ctx;
} hrc7000_dmr_ops_t;

typedef struct {
	uint32_t ticks;		// timeslot interrupts that ticked the engine
	uint32_t ts_tx_ints, ts_rx_ints, sys_ints, rftx_ints;
	uint32_t rx_voice, rx_lc_header, rx_terminator, rx_csbk, rx_data, rx_idle;
	uint32_t rx_crc_err;	// delivered with a bad flag: the receivers check what they take
	uint32_t rx_settle;	// voice bursts sliced again as the receiver settled after one of ours (BOARD_RX_SETTLES)
	uint32_t rx_unusable;	// RC or no type: dropped
	uint32_t late_entry;	// system interrupt bit 2
	uint32_t slot_abnormal;	// bits 5, 6, 16
	uint32_t rx_restarts;
	uint32_t rx_lost, rx_stale;	// receiver restarts: reception over, stale slot timing
	uint32_t rx_holds;	// direct transmissions ended without the restart, held for an answer (5.2a)
	uint32_t ev_overflow;
	uint32_t tx_bursts, tx_underrun, tx_rejected, tx_done;
	uint32_t tx_empty;	// our slots left empty on request (DMR_BURST_EMPTY): received like the other slot
	uint32_t rx_in_tx[2];	// bursts deframed while we send, by ticks since our last arming (even, odd)
	uint32_t stalls;
	uint32_t sys_stuck;	// system requests pending with no handler run, dropped (hrc7000_dmr_poll)
	uint32_t slc_reads;	// CACH short LCs reported (DMR_EV_SHORT_LC), CRC not checked
	uint32_t rc_tap;	// RCs decoded from the receive tap after a listen slot (rc_tap_read): DMR_EV_RC
	uint32_t rc_tap_changed;	// tap areas found changed there (a new burst), RC or not
	uint32_t last_rx_type_info;
	uint32_t last_sys_list;
	uint32_t last_l2_status;
	uint8_t last_cc;
	int8_t last_ts;
	uint8_t tx_state;
	uint8_t last_pa_ms;	// RF TX interrupt to the PA off, last burst
	// The last tx_begin's slot choice (diagnostics): timing used, our chip slot, and the reception it came from
	uint8_t txb_timing, txb_chip_slot, txb_rx_chip_slot, txb_rx_age;
	int8_t txb_ts, txb_last_ts;
	uint32_t txb_rx_type_info;
	// The last 8 bursts received, 4 bits each, newest in b3:0: b3 CACH TC, b2 chip slot (RX_TYPE_INFO b19), b1:0
	// LAYER2_STATUS b31:30 read as the burst was taken
	uint32_t rx_hist;
	uint32_t txb_rx_hist;	// rx_hist at the last tx_begin
	uint8_t txb_tc_agree;	// TC lock count when it armed
	uint8_t txb_lock_wait;	// slot ticks it waited for the TC lock (0 none)
	uint8_t rx_deframe_ms;	// last BS burst's deframe, ms after the timeslot interrupt before it
	uint8_t txb_deframe_ms;	// rx_deframe_ms when it armed
	uint16_t txa_rx_us;	// first TX tick of an aligned start: 0.1 ms after the last receive tick
	uint8_t txa_est;	// ... its TC estimate (repeater) or LAYER2_STATUS b31 (SFR) in b0, the next slot ours in b1
	uint8_t rx_call_resets;	// receiver restarts with the protocol layer reset: a call had no terminator (wraps)
} hrc7000_dmr_stats_t;

typedef struct {
	dmr_event_t ev;
	dmr_burst_t burst;
	uint8_t soft_tag;	// the burst's soft values staged in soft (dmrSoftCombStage), 0 none
} hrc7000_dmr_evslot_t;

typedef struct {
	hrc7000_t *dev;
	const hrc7000_dmr_ops_t *ops;
	bool running;
	// FM receive audio half ready (SYS_INTERP bit 14, modem-hrc7000.md 8.5): called from the system interrupt whether
	// or not the engine runs, NULL for none. Set it after hrc7000_dmr_init
	void (*fm_rx)(void);
	bool lcss;		// LCSS on voice bursts B-E (user guide); false = 0 on every burst like the 2026 builds
	dmr_config_t cfg;
	int8_t cc_filter;	// -1 any (LOCAL_CC cc_opt 1)
	int8_t lock_ts;

	uint32_t tick;
	uint32_t t_tick;
	uint32_t t_rx_tick;	// time of the last receive-vector tick
	uint32_t sys_seen, t_sys_seen;	// the stuck request check: sys_ints, and since when a request has waited
	bool sys_waiting;	// a request seen pending with sys_ints at sys_seen (since t_sys_seen)
	bool tick_tx;		// the last tick came on the TX vector
	bool timing;
	// Receive
	uint32_t rx_tick;	// tick of the last burst taken
	uint32_t t_rx;		// wall time of the last burst taken (polite access and receive recovery)
	bool rx_any;
	bool rx_call_end;	// the last burst taken was a call's terminator: polite access sees a free channel
	uint32_t t_resync;	// wall time of the last receiver restart or post-TX hold
	bool resync_pending;	// modem activity or a post-TX hold needs quiet-time recovery
	uint8_t idle_ticks;	// quiet ticks before the stale restart: RX_IDLE_TICKS, POST_TX_HOLD_TICKS after a hold
	uint8_t rx_chip_slot;	// chip slot of the last burst taken (an aligned start's reference)
	int8_t rx_ts;		// its TS as an aligned start counts it: the slot number given, or for a BS burst with no
				// CACH (none given) the one MS sync would get
	int8_t voice_chip_slot;	// chip slot of the voice call being received, -1 none
	uint32_t voice_tick;
	hrc_voice_seq_t voice_seq[2];	// voice number and RAM checksum by chip slot
	// Each chip slot with a voice call on it (bit n: chip slot n), and its last voice burst or header: each gets the
	// voice-access flag. Two at once for an SFR user, who hears the talker's copy and the repeat (modem-hrc7000.md 5.3)
	uint8_t voice_slots;
	uint8_t voice_open;	// chip slots (bit n) with voice heard and no terminator since: chip_rx_restart clears the chip's call
	uint32_t voice_slot_tick[2];
	int8_t tc_slot[2];	// TS (1/2) of each chip slot, learned from BS-sync bursts (TC), 0 unknown
	bool rx_bs;		// the last burst taken was BS-sourced (a repeater, or a direct mode sender with BS sync)
	uint8_t tc_agree;	// BS bursts in a row, one per slot, with TC alternating (the lock: TC_LOCK)
	uint8_t tc_prev;	// TC of the last BS burst, and its tick
	bool cach_seen;		// a TC lock since the receiver last synced: a CACH is on air (cach_on_air)
	uint32_t tc_tick;
	uint8_t tc_est;		// TC estimate of the slot now starting (toggled every tick)
	// Per TC: the tick the last CACH AT bit naming it was read at and DMR_TICK_AT_* (0 none since the restart)
	uint32_t at_tick[2];
	uint8_t at_flags[2];
	// The short LC: new ones counted by the system interrupt, the count and the bytes last read (hrc7000_dmr_short_lc)
	volatile uint8_t slc_seq;
	uint8_t slc_seen;
	uint8_t slc_last[5];
	uint8_t cc_cur;		// receive code; LOCAL_CC uses cfg.cc during TX
	uint8_t emb_pending;	// late entry: bit n, an embedded LC waits for the next voice burst of chip slot n
	uint8_t emb_rx[2][9];	// per chip slot: the next burst after an LC is usually the other slot's
	// Transmit
	uint8_t tx_state;
	uint8_t tx_timing;
	int8_t tx_ts;
	uint8_t tx_access;
	uint8_t tx_chip_slot;	// aligned timing without CACH: the chip slot we send in (LAYER2_STATUS b31)
	bool tx_bs;		// aligned timing through a repeater: our slot from the TC estimate
	bool tx_our_next;	// the coming slot (the one being decided) is ours
	bool tx_end_req, tx_abort_req;
	uint8_t tx_wait;
	uint32_t tx_last_arm;	// tick of the last burst armed
#if RFOUNDRY_RX_SETTLES
	uint32_t tx_prev_arm;	// and of the one before
#endif
	bool tx_any;
	bool tx_listen;		// the other slot is received while we send (an SFR's inbound slot)
	bool listen_voice;	// a voice call was heard on that slot: receive it with the voice-access flag
	uint32_t tap_sum[2];	// a checksum of each receive tap area at its last read: only a changed one is decoded
	uint8_t send_sync;	// dmr_sync_family_t in SEND_DATA_SYNC now, DMR_SYNC_NONE = not known
	volatile uint8_t evq_head, evq_tail;	// (they fill the gap before evq)
	// evq (the events, receive's) through last_hdr lend an air session their memory (platform/hrc7000/dmr_glue.c)
	hrc7000_dmr_evslot_t evq[HRC7000_DMR_EVQ_DEPTH];
	dmr_tx_burst_t txq[HRC7000_DMR_TXQ_DEPTH];
	volatile uint8_t txq_head, txq_tail;
	dmr_tx_burst_t last_hdr;
	uint8_t last_kind;
	uint8_t next_voice;
	uint8_t emb_lc[9];
	bool emb_set;
#if CONFIG_HOTSPOT_MS && HOTSPOT_MS_HW
	bool ms_active;
	bool ms_end_req;
	hrc7000_ms_item_t msq[2][HRC7000_DMR_MSQ_DEPTH];
	uint8_t ms_head[2], ms_tail[2], ms_count[2];
#endif
	uint8_t call_lc[9];	// LC of the last voice header sent (embedded LC when none was set)
	// RF / PA
	bool rf_tx;
	uint32_t t_rf_tx;

#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
	struct hrc7000_bs *bs;	// split duplex BS outbound in charge of the chip (hrc7000_bs.c), NULL otherwise
#endif

#if CONFIG_DMR
	// Soft combining of control bursts whose CRC failed (dmr-modem.md 2.2.1): the glue's task sets it while DMR runs,
	// NULL otherwise. The receive interrupt stages, hrc7000_dmr_pop combines
	dmrSoftComb_t *volatile soft;
#endif

	hrc7000_dmr_stats_t st;
} hrc7000_dmr_t;

void hrc7000_dmr_init(hrc7000_dmr_t *e, hrc7000_t *dev, const hrc7000_dmr_ops_t *ops);

// The chip has just entered DMR (hrc7000_dmr_enter): engine on, receiver (re)started (5.2). Task level
void hrc7000_dmr_run(hrc7000_dmr_t *e);
// Leaving DMR: any transmission dropped at once (RF to RX, PA off), engine off. Task level
void hrc7000_dmr_halt(hrc7000_dmr_t *e);

// ISR entry points (one priority, never nested)
void hrc7000_dmr_isr_sys(hrc7000_dmr_t *e);
void hrc7000_dmr_isr_timeslot(hrc7000_dmr_t *e, bool tx_vector);
void hrc7000_dmr_isr_rftx(hrc7000_dmr_t *e);

// Task side
bool hrc7000_dmr_pop(hrc7000_dmr_t *e, dmr_event_t *ev, dmr_burst_t *burst);
void hrc7000_dmr_poll(hrc7000_dmr_t *e);	// every few ms: stall watchdog
// Task-side, after the events are popped: a new CACH short LC as a DMR_EV_SHORT_LC (arg its 28 bits, flags the
// CRC-8 received, unchecked), when one came and differs from the last. Kept out of the interrupt and out of SRAM
// (hrc7000_cach.c): it changes every 120 ms at most
bool hrc7000_dmr_short_lc(hrc7000_dmr_t *e, dmr_event_t *ev);

// hal_dmr_modem.h commands (task level; each takes the lock)
void hrc7000_dmr_configure(hrc7000_dmr_t *e, const dmr_config_t *cfg);
void hrc7000_dmr_rx_restart(hrc7000_dmr_t *e);
void hrc7000_dmr_rx_lock_slot(hrc7000_dmr_t *e, int8_t ts);
bool hrc7000_dmr_tx_begin(hrc7000_dmr_t *e, dmr_timing_t timing, int8_t ts, dmr_access_t access);
// After tx_begin: receive the other slot between our bursts until the transmission ends
void hrc7000_dmr_tx_listen(hrc7000_dmr_t *e);
bool hrc7000_dmr_tx_queue(hrc7000_dmr_t *e, const dmr_tx_burst_t *b);
uint8_t hrc7000_dmr_tx_queue_space(const hrc7000_dmr_t *e);
// b in place of the oldest queued DMR_BURST_EMPTY; the number of entries queued after it, -1 when there is none
int8_t hrc7000_dmr_tx_fill(hrc7000_dmr_t *e, const dmr_tx_burst_t *b);
void hrc7000_dmr_tx_end(hrc7000_dmr_t *e);
void hrc7000_dmr_tx_abort(hrc7000_dmr_t *e);
#if CONFIG_HOTSPOT_MS && HOTSPOT_MS_HW
bool hrc7000_dmr_ms_begin(hrc7000_dmr_t *e, dmr_access_t access);
bool hrc7000_dmr_ms_queue(hrc7000_dmr_t *e, int8_t ts, const dmr_tx_burst_t *b, const uint8_t lc[9]);
uint8_t hrc7000_dmr_ms_space(const hrc7000_dmr_t *e, int8_t ts);
void hrc7000_dmr_ms_end(hrc7000_dmr_t *e);
void hrc7000_dmr_ms_abort(hrc7000_dmr_t *e);
bool hrc7000_dmr_ms_keyed(const hrc7000_dmr_t *e);
#endif
void hrc7000_dmr_set_embedded_lc(hrc7000_dmr_t *e, const uint8_t lc[9]);
void hrc7000_dmr_set_cc_filter(hrc7000_dmr_t *e, int8_t cc);
bool hrc7000_dmr_is_transmitting(const hrc7000_dmr_t *e);
// The latest slot boundary (hal_dmr_modem_t.slot_clock): its tick and time; ts the outbound slot that started there
// while the BS outbound runs, else 0. False while no slot clock runs
bool hrc7000_dmr_slot_clock(const hrc7000_dmr_t *e, uint32_t *counter, uint32_t *t_us, int8_t *ts);

#endif
