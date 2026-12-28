// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Simulated DMR modem for the host tests (see dmr_sim_modem.h)
#include <string.h>
#include "dmr_sim_modem.h"
#include "dmr/call/dmr_lc.h"
#include "dmr/fec/dmrFec.h"

sim_modem_t sim;

static void emit(uint8_t kind, int8_t ts, uint32_t arg, const dmr_burst_t *b)
{
	dmr_event_t ev = { .kind = kind, .ts = ts, .arg = arg, .burst = b };

	if (sim.cb)
		sim.cb(&ev, sim.ctx);
}

static bool start(const dmr_config_t *cfg, dmr_event_cb_t cb, void *ctx)
{
	if (sim.refuse_start)
		return false;
	sim.started = true;
	sim.cfg = *cfg;
	sim.cb = cb;
	sim.ctx = ctx;
	return true;
}

static void stop(void) { sim.started = false; sim.cb = NULL; }
static void configure(const dmr_config_t *cfg) { sim.cfg = *cfg; sim.configures++; }
static void rx_restart(void) { sim.rx_restarts++; }
static void rx_lock_slot(int8_t ts) { sim.locked_ts = ts; }

static bool tx_begin(dmr_timing_t t, int8_t ts, dmr_access_t a)
{
	if (sim.tx_begins++ == 0) {
		sim.first_timing = t;
		sim.first_ts = ts;
	}
	sim.last_timing = t;
	sim.last_ts = ts;
	sim.last_access = a;
	memset(sim.cur_f, 0, 4);
	if (sim.refuse_tx || sim.aborting)
		return false;
	sim.tx_active = true;
	sim.tx_ending = false;
	sim.listening = false;
	sim.align_found = false;
	sim.align_wait = 0;
	sim.start_left = sim.start_wait;
	sim.q_head = sim.q_count = 0;
	// Repeater ticks label even slots TS1 and odd slots TS2; aligned TX must honor that clock.
	sim.tx_parity = t == DMR_TIMING_ALIGNED && sim.repeater && (ts == 1 || ts == 2)
		? (int8_t)(ts - 1) : (int8_t)((sim.slot + 1) & 1);
	return true;
}

static bool tx_queue(const dmr_tx_burst_t *b)
{
	if (!sim.tx_active || sim.q_count >= SIM_QUEUE_DEPTH)
		return false;
	sim.q[(sim.q_head + sim.q_count) % SIM_QUEUE_DEPTH] = *b;
	sim.q_count++;
	return true;
}

static int8_t tx_fill(const dmr_tx_burst_t *b)
{
	if (sim.no_fill) {
		return -1;
	}
	for (uint8_t i = 0; i < sim.q_count; i++) {
		dmr_tx_burst_t *q = &sim.q[(sim.q_head + i) % SIM_QUEUE_DEPTH];
		if (q->kind == DMR_BURST_EMPTY) {
			*q = *b;
			sim.fills++;
			return (int8_t)(sim.q_count - 1 - i);
		}
	}
	return -1;
}

static uint8_t tx_queue_space(void) { return (uint8_t)(SIM_QUEUE_DEPTH - sim.q_count); }
static void tx_end(void) { sim.tx_ends++; sim.tx_ending = true; }

static void tx_release(void) { sim.tx_releases++; }

static void tx_abort(void)
{
	bool was = sim.tx_active;

	sim.tx_aborts++;
	sim.q_count = 0;
	if (was && sim.late_abort) {	// a slot already set up: it ends at the next one
		sim.aborting = true;
		return;
	}
	sim.tx_active = false;
	if (was)
		emit(DMR_EV_TX_DONE, sim.last_ts, sim.slot, NULL);	// as the HR_C5000, HR_C6000 and HR_C7000 drivers do
}

static void set_embedded_lc(const uint8_t lc[9])
{
	memcpy(sim.pending_emb_lc, lc, 9);
	sim.pending_emb = true;
	memcpy(sim.emb_lc, lc, 9);
	sim.emb_lc_set = true;
}

static void tx_listen(void)
{
	if (sim.tx_active) {
		sim.tx_listens++;
		sim.listening = true;
	}
}

static bool tx_listen_split(void)
{
	if (sim.no_split_listen || !sim.listen_bursts) {
		return false;	// a test without listen_bursts models a radio that hears nothing while sending
	}
	tx_listen();
	return sim.tx_active;
}

// A split the sim gives up (sim.split_lost): the repeat goes out here again
static void tx_split_stats(dmr_split_stats_t *s)
{
	s->on = sim.split && !sim.split_lost;
	s->remote = s->on;
}

static bool tx_split(bool on)
{
	if (on) {
		sim.split_ons++;
		sim.split = sim.split_offer;
	} else {
		sim.split_offs++;
		sim.split = false;
	}
	return sim.split;
}

static void set_cc_filter(int8_t cc) { sim.cc_filter = cc; }
static bool is_transmitting(void) { return sim.tx_active; }

static void health(dmr_modem_health_t *h)
{
	h->fault = sim.fault;
	h->recovers = sim.recovers;
}

const hal_dmr_modem_t sim_modem = {
	.start = start, .stop = stop, .configure = configure, .rx_restart = rx_restart, .rx_lock_slot = rx_lock_slot,
	.tx_begin = tx_begin, .tx_queue = tx_queue, .tx_queue_space = tx_queue_space, .tx_end = tx_end,
	.tx_abort = tx_abort, .tx_release = tx_release, .set_embedded_lc = set_embedded_lc, .set_cc_filter = set_cc_filter,
	.is_transmitting = is_transmitting, .tx_listen = tx_listen, .tx_listen_split = tx_listen_split, .tx_fill = tx_fill,
	.health = health,
	.tx_split = tx_split, .tx_split_stats = tx_split_stats,
};

// The same, its split listening with gaps (tx_listen_gaps)
const hal_dmr_modem_t sim_modem_gaps = {
	.start = start, .stop = stop, .configure = configure, .rx_restart = rx_restart, .rx_lock_slot = rx_lock_slot,
	.tx_begin = tx_begin, .tx_queue = tx_queue, .tx_queue_space = tx_queue_space, .tx_end = tx_end,
	.tx_abort = tx_abort, .set_embedded_lc = set_embedded_lc, .set_cc_filter = set_cc_filter,
	.is_transmitting = is_transmitting, .tx_listen = tx_listen, .tx_listen_split = tx_listen_split, .tx_fill = tx_fill,
	.tx_listen_gaps = true,
};

// The same, a modem that can't send GPS Info mid-call (tx_no_gps_lc)
const hal_dmr_modem_t sim_modem_no_gps = {
	.start = start, .stop = stop, .configure = configure, .rx_restart = rx_restart, .rx_lock_slot = rx_lock_slot,
	.tx_begin = tx_begin, .tx_queue = tx_queue, .tx_queue_space = tx_queue_space, .tx_end = tx_end,
	.tx_abort = tx_abort, .tx_release = tx_release, .set_embedded_lc = set_embedded_lc, .set_cc_filter = set_cc_filter,
	.is_transmitting = is_transmitting, .tx_listen = tx_listen, .tx_listen_split = tx_listen_split, .tx_fill = tx_fill,
	.health = health,
	.tx_no_gps_lc = true,
};

void sim_reset(void)
{
	memset(&sim, 0, sizeof(sim));
}

void sim_rx(const dmr_burst_t *b)
{
	emit(DMR_EV_BURST_RX, b->ts, 0, b);
}

void sim_rx_at(const dmr_burst_t *b, uint32_t slot)
{
	emit(DMR_EV_BURST_RX, b->ts, slot, b);
}

void sim_event(uint8_t kind, int8_t ts)
{
	emit(kind, ts, 0, NULL);
}

void sim_short_lc(uint32_t slc, uint8_t crc)
{
	dmr_event_t ev = { .kind = DMR_EV_SHORT_LC, .flags = crc, .arg = slc };

	if (sim.cb)
		sim.cb(&ev, sim.ctx);
}

void sim_rc(uint16_t info, uint8_t flags)
{
	dmr_event_t ev = { .kind = DMR_EV_RC, .ts = -1, .flags = flags, .arg = info };

	if (sim.cb)
		sim.cb(&ev, sim.ctx);
}

static void send_one(void)
{
	dmr_tx_burst_t b = sim.q[sim.q_head];

	sim.q_head = (uint8_t)((sim.q_head + 1) % SIM_QUEUE_DEPTH);
	sim.q_count--;
	emit(DMR_EV_TX_SLOT_STARTED, 0, sim.slot, NULL);
	if (b.kind == DMR_BURST_EMPTY) {
		sim.empty_slots++;	// nothing on air: no air[] entry
		return;
	}
	sim_air_t *a = sim.air_count < SIM_AIR_MAX ? &sim.air[sim.air_count++] : NULL;
	if (b.kind == DMR_BURST_VOICE && b.voice_index == 0 && sim.pending_emb) {
		memcpy(sim.cur_emb_lc, sim.pending_emb_lc, 9);	// new embedded LC from this superframe
		sim.pending_emb = false;
	}
	if (a) {
		memset(a, 0, sizeof(*a));
		a->kind = b.kind;
		a->voice_index = b.voice_index;
		a->host_crc = b.host_crc;
		a->sync = b.sync_override;
		a->len = b.len;
		memcpy(a->payload, b.payload, b.len);
		a->slot = sim.slot;
		a->ts = sim.last_ts;
		dmrFecPrivacyFieldOfHeader(b.kind, b.payload, b.len, sim.cur_f);	// as every driver
		if (b.kind == DMR_BURST_VOICE) {
			a->lcss = dmr_emb_lcss(b.voice_index);
			if (b.voice_index >= 1 && b.voice_index <= 4) {
				uint8_t frag[4][4];

				dmr_emb_lc_encode(sim.cur_emb_lc, frag);
				memcpy(a->emb, frag[b.voice_index - 1], 4);
			}
			if (b.voice_index == 5) {
				memcpy(a->emb, sim.cur_f, 4);
			}
		}
	}
	emit(DMR_EV_TX_SLOT_ENDED, 0, sim.slot, NULL);
	if (b.kind == DMR_BURST_CSBK && b.payload[0] == 0xB8 && sim.wake_repeater_on_csbk)
		sim.repeater = true;
}

void sim_slot(void)
{
	if (sim.stalled)
		return;
	sim.slot++;
	int8_t ts = sim.repeater || sim.free_ticks || (sim.held_slot_numbers && sim.tx_active)
		? (int8_t)(1 + (sim.slot & 1)) : 0;

	dmr_event_t tick = { .kind = DMR_EV_SLOT_TICK, .ts = ts, .arg = sim.slot };
	if (ts != 0) {
		tick.flags = (uint8_t)(DMR_TICK_AT_KNOWN | ((sim.at_busy >> (ts - 1)) & 1u ? DMR_TICK_AT_BUSY : 0u));
	}
	if (sim.cb && !(sim.rx_ticks_only && sim.tx_active))
		sim.cb(&tick, sim.ctx);
	if (sim.aborting) {
		sim.aborting = sim.tx_active = false;
		emit(DMR_EV_TX_DONE, sim.last_ts, sim.slot, NULL);
		return;
	}
	if (sim.tx_active && sim.align_needs_repeater && sim.last_timing == DMR_TIMING_ALIGNED && !sim.align_found) {
		if (sim.repeater && (sim.last_ts == 1 || sim.last_ts == 2)) {
			sim.align_found = true;
			sim.tx_parity = (int8_t)(sim.last_ts - 1);
		} else if (++sim.align_wait > 24) {	// the 25th slot, as the HR_C6000 engine (ALIGN_TIMEOUT_TICKS)
			sim.align_rejects++;
			sim.tx_active = false;
			sim.q_count = 0;
			emit(DMR_EV_TX_REJECTED, sim.last_ts, 1, NULL);
			emit(DMR_EV_TX_DONE, 0, sim.slot, NULL);	// as the HR_C6000 and HR_C7000 engines do
			return;
		} else {
			return;
		}
	}
	if (sim.repeater && (!sim.tx_active ? !sim.ticks_only :
	    sim.listen_bursts && (int8_t)(sim.slot & 1) != sim.tx_parity && sim.listening && !sim.listen_deaf)) {
		dmr_burst_t b;

		memset(&b, 0, sizeof(b));
		b.sync = DMR_SYNC_BS;
		b.kind = DMR_BURST_IDLE;
		b.cc = (uint8_t)((sim.cfg.cc + (sim.listen_other_cc ? 1 : 0)) & 15);
		b.ts = ts;
		b.crc_ok = true;
		emit(DMR_EV_BURST_RX, ts, sim.slot, &b);
	}
	if (sim.tx_active && sim.start_left != 0) {
		sim.start_left--;
		return;
	}
	if (!sim.tx_active || (int8_t)(sim.slot & 1) != sim.tx_parity)
		return;
	if (sim.reject_next) {
		sim.reject_next = false;
		sim.tx_active = false;
		sim.q_count = 0;
		emit(DMR_EV_TX_REJECTED, 0, 0, NULL);
		return;
	}
	if (sim.q_count && sim.q[sim.q_head].kind == DMR_BURST_CSBK &&
	    (sim.lose_next > 0 || (sim.lose_own_csbk && sim.last_timing != DMR_TIMING_OWN))) {
		if (sim.lose_next > 0)
			sim.lose_next--;
		sim.lost_tx++;
		sim.tx_active = false;
		sim.q_count = 0;
		emit(DMR_EV_TX_DONE, 0, sim.slot, NULL);	// as the HR_C6000 engine: done, never keyed
		return;
	}
	if (sim.q_count) {
		send_one();
		if (sim.q_count == 0 && sim.tx_ending) {
			sim.tx_active = false;
			emit(DMR_EV_TX_DONE, 0, sim.slot, NULL);
		}
	} else if (sim.tx_ending) {
		sim.tx_active = false;
		emit(DMR_EV_TX_DONE, 0, sim.slot, NULL);
	} else {
		sim.underflows++;	// a real modem would send silence here
		if (sim.end_on_underflow) {
			sim.tx_active = false;
			emit(DMR_EV_TX_DONE, 0, sim.slot, NULL);
		}
	}
}
