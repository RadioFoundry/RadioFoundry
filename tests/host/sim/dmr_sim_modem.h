// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A simulated hal_dmr_modem_t for host tests: keeps a slot clock, sends queued bursts one per frame on our slot
// (recording what went "on air", with the embedded LC fragments it would spread over B-E), and lets a test inject
// received bursts and repeater activity.
#ifndef DMR_SIM_MODEM_H
#define DMR_SIM_MODEM_H

#include <stdint.h>
#include <stdbool.h>
#include "hal_dmr_modem.h"

#define SIM_AIR_MAX	512
#define SIM_QUEUE_DEPTH	8

typedef struct {
	uint8_t kind;		// dmr_burst_kind_t
	uint8_t voice_index;
	bool host_crc;
	uint8_t sync;		// dmr_tx_burst_t.sync_override
	uint8_t len;
	uint8_t payload[DMR_PAYLOAD_MAX];
	uint8_t lcss;		// voice: the EMB LCSS sent
	uint8_t emb[4];		// voice B-E: the 32 embedded signaling bits; F: the key field of the last header sent, zeros without one
	uint32_t slot;		// slot counter when sent
	int8_t ts;		// the timeslot of the transmission it went out in (tx_begin)
} sim_air_t;

typedef struct {
	// What the stack did
	bool started;
	dmr_config_t cfg;
	int8_t cc_filter;
	int8_t locked_ts;
	unsigned tx_begins;
	unsigned tx_listens;
	unsigned empty_slots;
	unsigned fills;		// tx_fill: a placeholder taken by a burst	// DMR_BURST_EMPTY taken: our slot left empty	// tx_listen calls during a transmission
	dmr_timing_t first_timing;	// of the first tx_begin since sim_reset
	int8_t first_ts;
	dmr_timing_t last_timing;
	int8_t last_ts;
	dmr_access_t last_access;
	unsigned tx_ends, tx_aborts, tx_releases, underflows;
	bool end_on_underflow;	// the HR_C7000 ends a transmission whose queue ran out after data or a terminator
	bool split_offer;		// tx_split(true) answers true (a second transmitter)
	bool split;			// on and not off since
	bool split_lost;		// the split given up while on (tx_split_stats.on false): the repeat goes out here
	unsigned split_ons, split_offs;	// tx_split calls
	unsigned configures;	// configure calls (each restarts a real modem's receiver)
	unsigned rx_restarts;	// rx_restart calls: the receiver drops its slot timing and searches again
	unsigned rx_moves;	// rx_moved calls: the receiver is on another frequency
	uint8_t emb_lc[9];
	bool emb_lc_set;
	uint8_t cur_f[4];	// voice burst F's field

	// Behavior knobs
	bool refuse_tx;		// tx_begin returns false
	bool refuse_start;	// start returns false (a board whose modem is not in DMR mode)
	uint8_t start_wait;	// slots a start takes before the first burst, on top of the wait for our slot
	bool reject_next;	// send DMR_EV_TX_REJECTED at the next slot
	bool repeater;		// on air: slot ticks with the slot number alternating (its CACH) and, while we don't
				// transmit, its idle burst (BS sync, our CC) in every slot: a real repeater's bursts
	uint8_t at_busy;	// repeater ticks: bit 0 / 1 = the CACH naming slot 1 / 2 has AT busy (flags known)
	bool at_unread;		// repeater ticks carry no AT (a modem that doesn't read it)
	bool wake_repeater_on_csbk;	// a BS_Dwn_Act on air starts the repeater (repeater = true)
	bool no_fill;		// tx_fill finds no placeholder (a modem without one, as a second transmitter)
	bool stalled;		// no slot timing: no ticks, nothing sent, no tx_done (a modem chip that doesn't answer)
	bool fault;		// the health hook reports a modem fault (a chip its driver is restarting)
	uint32_t recovers;
	bool held_slot_numbers;	// while transmitting, ticks carry slot numbers from the modem's own timing, repeater or
				// not (the HR_C6000 engine keeps the timing it last had)
	bool align_needs_repeater;	// an aligned start waits for repeater ticks; DMR_EV_TX_REJECTED, then
					// DMR_EV_TX_DONE, after 50 slots
	bool listen_bursts;	// the repeater's idle bursts heard while transmitting too: after tx_listen, in the slots
				// between ours
	bool ticks_only;	// repeater: its slot numbers but none of its bursts (a modem's slot labels from noise, issue 721)
	bool rx_ticks_only;	// no slot ticks while transmitting (a modem whose slot timing comes from received frames)
	bool free_ticks;	// slot numbers alternate with the repeater down too (the modem's own timing, held)
	bool listen_other_cc;	// the repeater's bursts carry another color code (a neighbor's repeater; no CC filter here)
	bool tick_cc_other;	// ticks carry DMR_TICK_CC_OTHER (a cach_ticks modem that read another color code)
	bool lose_own_csbk;	// a CSBK begun on DMR_TIMING_ASAP or ALIGNED never goes on air: TX done, no slot started
	unsigned lose_next;	// this many next CSBKs never go on air, whatever their timing
	bool no_split_listen;	// tx_listen_split refused (the radio's RF can't retune between bursts)
	bool listen_deaf;	// tx_listen_split taken, but no repeater burst heard while transmitting (sim_modem_gaps)
	bool lock_drops;	// the repeater's bursts in the slot rx_lock_slot left out aren't reported (the real engines)

	// State
	dmr_event_cb_t cb;
	void *ctx;
	uint32_t slot;
	bool tx_active;
	bool tx_ending;
	unsigned lost_tx;	// CSBKs lost so far (lose_own_csbk, lose_next)
	bool listening;		// tx_listen since the last tx_begin
	int8_t tx_parity;	// which slot parity is ours (0 / 1), set at tx_begin
	bool align_found;	// align_needs_repeater: the repeater's timing seen since tx_begin
	uint8_t start_left;	// start_wait: slots left
	unsigned align_wait;	// ... slots waited for it
	unsigned align_rejects;	// ... starts refused for the lack of it
	dmr_tx_burst_t q[SIM_QUEUE_DEPTH];
	uint8_t q_head, q_count;
	uint8_t cur_emb_lc[9];
	uint8_t pending_emb_lc[9];
	bool pending_emb;
	sim_air_t air[SIM_AIR_MAX];
	unsigned air_count;
} sim_modem_t;

extern sim_modem_t sim;
extern const hal_dmr_modem_t sim_modem;
extern const hal_dmr_modem_t sim_modem_gaps;	// the same with tx_listen_gaps
extern const hal_dmr_modem_t sim_modem_no_gps;	// the same with tx_no_gps_lc

void sim_reset(void);
// Advance one 30 ms slot: tick, send our burst if it is our slot, tx_done when drained
void sim_slot(void);
// Deliver a received burst to the stack
void sim_rx(const dmr_burst_t *b);
void sim_rx_at(const dmr_burst_t *b, uint32_t slot);	// with the modem's slot counter for it
void sim_event(uint8_t kind, int8_t ts);
// A CACH short LC as a modem reports it: 28 bits and the CRC-8 received (DMR_EV_SHORT_LC)
void sim_short_lc(uint32_t slc, uint8_t crc);
// A reverse channel heard between our bursts: the 11 RC info bits and DMR_RC_* flags (DMR_EV_RC)
void sim_rc(uint16_t info, uint8_t flags);

#endif
