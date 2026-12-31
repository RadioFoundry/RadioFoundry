// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The air interface (docs/spec/air-interface.md): symbols with time stamps between a provider (a modem chip in its
// physical layer mode, or the soft modem on a board's sample taps) and the framer (core/air). It knows no mode. A
// mode describes what it needs as a profile; a provider says how well it fits and then moves symbols in air order.
//
// Symbols are dibits everywhere: 01 = +3, 00 = +1, 10 = -1, 11 = -3 (the map every 4-level mode here shares), packed
// four to a byte, the first on air in bits 7-6 of byte 0. A 2-level mode uses only 01 (+) and 11 (-).
#ifndef HAL_AIR_H
#define HAL_AIR_H

#include <stdint.h>
#include <stdbool.h>

#define AIR_SYNC_SYMS_MAX	24	// 48 bits: the longest sync of any mode, and the width of a chip's correlator
#define AIR_SYNCS_MAX		8
#define AIR_CHUNK_SYMS_MAX	144	// one 30 ms record at 4800 symbols/s: the most a chunk holds, either direction
#define AIR_SOFT_OUTER		96	// soft value of a +3 symbol at the profile's deviation; +1 is a third of it

// AIR_SHAPE_HDQPSK: a phase step of n x pi/4 a symbol (n = +-1, +-3), received as the frequency it takes (receive only)
typedef enum { AIR_SHAPE_RRC, AIR_SHAPE_C4FM, AIR_SHAPE_GAUSS, AIR_SHAPE_NRZ, AIR_SHAPE_HDQPSK } air_shape_t;
// A shape no provider transmits: a provider may offer receive alone for it
static inline bool air_shape_rx_only(uint8_t shape) { return shape == AIR_SHAPE_HDQPSK; }
typedef enum { AIR_TIMING_CONTINUOUS, AIR_TIMING_TDMA } air_timing_t;

typedef enum {
	AIR_PROFILE_BENCH = 0,
	AIR_PROFILE_P25 = 1,
	AIR_PROFILE_NXDN48 = 2,
	AIR_PROFILE_NXDN96 = 3,
	AIR_PROFILE_M17 = 4,
	AIR_PROFILE_YSF = 5,
	AIR_PROFILE_P25P2 = 6,	// P25 Phase 2, receive only
} air_profile_id_t;

// air_sync_t.flags
#define AIR_SYNC_START_ONLY	0x01	// on air only at the start of a transmission (a preamble's tail + the first sync)
// The framer's level fit takes every symbol, wrong signs too. For patterns that differ from one another in no more symbols
// than max_errs allows: only the fit tells them apart (docs/spec/air-interface.md 5)
#define AIR_SYNC_FIT_ALL	0x02

// One fixed pattern a mode puts on air. A provider with a correlator of its own takes the first ones it can use (a
// modem chip: 24 symbols, all outer, not START_ONLY), as many as it holds, so a mode lists its patterns most useful
// first; the framer searches for all of them in the symbol stream itself
typedef struct {
	uint8_t id;			// the mode's own number for it; comes back in air_chunk_t.sync_id
	uint8_t nsyms;			// 8..AIR_SYNC_SYMS_MAX
	uint8_t max_errs;		// symbols in error still accepted
	uint8_t flags;			// AIR_SYNC_xxx
	// Where the frame starts, in symbols from the pattern's first: 0 the pattern opens the frame, positive the
	// frame starts inside it (a preamble ahead of the frame's own sync), negative the pattern sits inside the frame
	int8_t frame_at;
	uint8_t syms[AIR_SYNC_SYMS_MAX / 4];
} air_sync_t;

typedef struct {
	uint16_t sym_rate;		// symbols per second: 4800, 2400, 1200
	uint8_t levels;			// 2 or 4
	uint8_t shape;			// air_shape_t
	uint8_t shape_param;		// roll-off or BT, x 100
	uint8_t shaper;			// 1: the pulse also carries the shaper sin(pi f T) / (pi f T) (NXDN, TS 1-A 3.4)
	uint16_t dev_outer_hz;		// deviation of the outer symbol; the inner one is a third of it (4 levels)
	uint8_t timing;			// air_timing_t
	uint8_t bw;			// radio_bw_t the mode wants
	uint16_t slot_syms;		// TDMA: symbols per slot; continuous: 0
	// The longest run of symbols between two 24-symbol patterns inside a transmission, 0 when none recurs (only
	// START_ONLY ones, or shorter syncs). A provider that receives only while it sees such patterns compares this
	// with what it can coast
	uint16_t sync_every_syms;
	// The longest run of symbols between two syncs of any length inside a transmission (a mode whose recurring
	// sync is shorter than 24 symbols); 0 = sync_every_syms. The soft modem holds its timing this long,
	// and looks harder for syncs whole multiples of it apart
	uint16_t sync_any_syms;
	uint16_t sync_period_syms;	// symbols from one sync to the next when every unit is that long; 0 = none
	uint8_t id;			// air_profile_id_t; 0 = a bench or debug-link profile
	uint8_t idle;			// four dibits a provider sends when a continuous transmission runs dry
	// What a soft modem receiving the profile adds (AIR_RX_*): a mode's own choice, 0 for the plain receiver. Only
	// where the build has them (CONFIG_AIR_RX_ADAPT) and the session lent their memory (air_softmodem_lend)
	uint8_t rx_opts;
	uint8_t nsyncs;
	air_sync_t sync[AIR_SYNCS_MAX];
} air_profile_t;

// air_profile_t.rx_opts (docs/spec/air-interface.md 6.3)
#define AIR_RX_EQ		0x01	// an adaptive equalizer on the symbols: inter-symbol interference a repeater adds
#define AIR_RX_TONE		0x02	// a CTCSS tone found under the signal and notched out of the samples
#define AIR_RX_DCS		0x04	// a DCS code found under the signal, its waveform learned and taken off the samples

// What a provider answers for a profile (fit). 0 = can't
enum {
	AIR_FIT_RX		= 1u << 0,
	AIR_FIT_TX		= 1u << 1,
	AIR_FIT_SOFT		= 1u << 2,	// a soft value per received symbol
	AIR_FIT_SHAPE_APPROX	= 1u << 3,	// the transmit pulse is the provider's own, not the profile's
	AIR_FIT_DEV_APPROX	= 1u << 4,	// transmit deviation off by more than a tenth
	AIR_FIT_RATE_DOUBLED	= 1u << 5,	// carries half the provider's rate: the framer sends each symbol twice
	AIR_FIT_NEEDS_SYNC	= 1u << 6,	// receive starts only at a 24-symbol pattern: no late entry on shorter syncs
	AIR_FIT_TDMA		= 1u << 7,	// slot clock and per-slot keying
	AIR_FIT_FULL_DUPLEX	= 1u << 8,
	AIR_FIT_UNTESTED	= 1u << 15,	// from register facts, never checked on air on this board
};

// air_chunk_t.flags
#define AIR_CHUNK_GAP		0x01	// symbols were lost between the chunk before and this one
#define AIR_CHUNK_FREE_RUN	0x02	// longer than the profile's sync spacing since the provider saw a sync: its timing coasts
#define AIR_CHUNK_SLOT		0x04	// TDMA: symbol 0 opens a slot
#define AIR_CHUNK_NO_SIGNAL	0x08	// the provider knows nothing is on air (squelched): symbols are noise

// Received symbols, in air order. A chunk starts wherever the provider's record does, never at a frame boundary
typedef struct {
	uint32_t t_us;			// the provider's clock (now_us) at the center of symbol 0
	uint16_t nsyms;			// 1..AIR_CHUNK_SYMS_MAX
	int16_t sync_at;		// symbol where the provider's correlator saw a profile sync start; -1 none. A hint
	uint8_t sync_id;
	uint8_t flags;			// AIR_CHUNK_xxx
	int16_t rssi_dbm;		// 0 unknown
	const uint8_t *hard;		// dibits, as the provider sliced them
	const int8_t *soft;		// one per symbol, AIR_SOFT_OUTER = +3 at nominal; NULL without AIR_FIT_SOFT
} air_chunk_t;

// air_tx_chunk_t.flags
#define AIR_TX_LAST		0x01	// the transmission ends when this chunk has left the air
#define AIR_TX_SLOT_EMPTY	0x02	// TDMA: nothing is sent in this slot

typedef struct {
	uint16_t nsyms;			// tx_chunk_syms, or less in the AIR_TX_LAST chunk
	uint8_t flags;			// AIR_TX_xxx
	uint32_t at_slot;		// TDMA: the slot counter this chunk is for, 0 = the next free one
	uint8_t syms[AIR_CHUNK_SYMS_MAX / 4];
} air_tx_chunk_t;

typedef enum {
	AIR_EV_RX,		// chunk
	AIR_EV_TX_STARTED,	// t_us = the first queued symbol on air
	AIR_EV_TX_UNDERRUN,	// the queue ran dry before an AIR_TX_LAST chunk: idle symbols went out
	AIR_EV_TX_DONE,		// transmit stopped: the AIR_TX_LAST chunk has left the air, tx_abort is through, or the
				// provider's path failed; receiving again. arg = air_tx_end_reason_t (AIR_TX_END_STALLED: failed)
	AIR_EV_TX_SPACE,	// a chunk left the queue for the air: tx_space grew
	AIR_EV_SLOT,		// TDMA: a slot boundary, arg = its counter, t_us = its time
} air_event_kind_t;

typedef enum {
	AIR_TX_END_UNKNOWN = 0,	// provider supplied no reason
	AIR_TX_END_DRAINED = 1,	// the provider confirmed the tail after the last chunk
	AIR_TX_END_ABORTED = 2,	// stopped by the owner (abort, suspend, or close)
	AIR_TX_END_STALLED = 3,	// stopped by a watchdog or a missed key
} air_tx_end_reason_t;

typedef struct {
	uint8_t kind;			// air_event_kind_t
	uint32_t t_us;
	uint32_t arg;
	const air_chunk_t *chunk;	// AIR_EV_RX only, valid during the callback
} air_event_t;

// Called by the provider at task level (its deferred handler), never from an interrupt. Must not block
typedef void (*air_event_cb_t)(const air_event_t *ev, void *ctx);

// A measuring signal in place of symbols (the debug link's air bench, docs/spec/debuglink.md 3.28): a sine at the tap's
// sample rate whose phase step grows by step x grow / 2^32 a sample (an exponential sweep; grow 0: a steady tone).
// Past the soft modem's pulse and the tap's tx_eq and tx_lf: it measures the tap's own path
typedef struct {
	uint64_t step;		// the first sample's phase step, a turn = 2^64
	uint32_t grow;
	uint32_t n;		// samples of sine, faded in and out over fade
	uint32_t lead, tail;	// samples of nothing before (after the tap's tx_settle_ms) and after
	uint16_t fade;
	uint16_t dev_hz;	// peak deviation
} air_tx_signal_t;

// What a provider's receive side delivered since the session opened (debug link, HIL): a field the provider doesn't
// have stays 0
typedef struct {
	uint32_t records;	// receive records the chip gave (a correlator provider)
	uint32_t synced;	// ... of those, with a sync detection
	uint32_t halves;	// FM copy halves taken (a tap provider); a board's own tap: the reads of it
	uint32_t overruns;	// ... dropped: the task was behind; a board's own tap: holes in its samples' times
	uint32_t chunks;	// chunks handed to the framer (AIR_EV_RX)
	uint32_t copy_restarts;	// the copy set up again after no half came for a while (a tap provider)
	uint32_t lost_ms;	// ... the first since start-up or a stats reset: its uptime (0: none) and four words the
	uint32_t lost_regs[4];	// platform took around the poll that found it, as its provider's spec lists them
	uint32_t tx_slots;	// transmit: slots or sample buffers sent ...
	uint32_t tx_underruns;	// ... sent idle mid-transmission: nothing came in time
	uint32_t tx_stalls;	// transmissions ended because the chip's clock stopped
} air_rx_counts_t;

// A tap provider receiving this long with no copy half (one comes every few tens of ms), in a session or for the
// board's baseband tap, sets the copy up again and counts it in copy_restarts: a copy that stopped would otherwise stay
// deaf until the session or the tap ends
#define AIR_COPY_STALL_US	200000u

// The platform's record of the first copy restart (air_rx_counts_t.lost_ms, lost_regs), one copy for every platform
typedef struct {
	uint32_t seen;		// copy_restarts at the last note (0 again when a session or the tap starts)
	uint32_t ms;
	uint32_t regs[4];
} air_lost_rec_t;

// After the provider's poll, atomic against every other task (the stats reset and the view run in others; a lock
// that masks only the modem's sources is not enough): true when copy_restarts rose since the last note, keeping
// regs and the time when it is the first
static inline bool air_lost_note(air_lost_rec_t *r, uint32_t restarts, const uint32_t regs[4], uint32_t now_ms)
{
	if (restarts == r->seen) {
		return false;
	}
	r->seen = restarts;
	if (r->ms == 0) {
		for (unsigned i = 0; i < 4u; i++) {
			r->regs[i] = regs[i];
		}
		r->ms = now_ms | 1u;
	}
	return true;
}

// A provider. One session at a time: open ... close. The core stops the board's DMR stack before open (the provider
// may run on its chip, interrupts and task) and starts it again after close. What every provider keeps while a
// session is open:
//  1. Raw receive never reaches the speaker: the speaker path carries only what the core plays through hal_audio_t.
//     open fails when the board can't guarantee that.
//  2. The microphone, tones and beeps never reach the modulator.
//  3. It keys the transmitter only inside the core's permission: between hal_radio_t.tx() (the core's inhibit, band
//     and power checks; on some boards it only arms the PA and the modem keys it) and tx_off(), which the core calls
//     at AIR_EV_TX_DONE. Never by itself.
//  4. close puts the board back so FM and DMR work as before, without a restart.
typedef struct {
	uint32_t (*fit)(const air_profile_t *p);
	// Start a session on the tuned channel (the board's RF side is already in its digital mode): receiving, events to
	// cb. p stays valid until close. False: no fit, or rule 1 or 2 can't be kept
	bool (*open)(const air_profile_t *p, air_event_cb_t cb, void *ctx);
	void (*close)(void);
	// Drop what the receiver holds and search again (after a retune; the framer calls it when it loses a signal)
	void (*rx_restart)(void);
	// Transmit: queue at least one chunk, hal_radio_t.tx(), then tx_begin. Modulation starts with the oldest queued chunk
	// (AIR_EV_TX_STARTED) and runs until the AIR_TX_LAST one. tx_queue is false when the queue is full; tx_space is the
	// number of chunks it takes now. tx_end: no more will come: as AIR_TX_LAST on the newest queued chunk. tx_abort:
	// stop at once and drop the queue. An active transmission reports AIR_EV_TX_DONE
	bool (*tx_begin)(void);
	bool (*tx_queue)(const air_tx_chunk_t *c);
	uint8_t (*tx_space)(void);
	void (*tx_end)(void);
	void (*tx_abort)(void);
	uint32_t (*now_us)(void);	// free-running microseconds (wraps): the clock of every t_us here
	// Optional, TDMA providers (NULL: can't). The latest slot boundary; one slot from the next boundary us longer
	// (negative: shorter), returns the change it will make
	bool (*slot_clock)(uint32_t *counter, uint32_t *t_us);
	int32_t (*slot_slew)(int32_t us);
	// Optional (NULL: not counted, a chip does the work). What receive costs this MCU since open: the microseconds
	// the provider spent turning samples into symbols, and the microseconds of signal they covered. false: a chip
	// does the work for the profile that is open (nothing is counted, the two are 0)
	bool (*rx_load)(uint32_t *work_us, uint32_t *span_us);
	// Optional (NULL: not counted). The receive side's counters (air_rx_counts_t); false while no session is open
	bool (*rx_counts)(air_rx_counts_t *c);
	// Optional (NULL: can't). The next transmission sends s instead of symbols: tx_signal, then hal_radio_t.tx() and
	// tx_begin as for symbols; AIR_EV_TX_DONE after the tail. False while transmitting or when the provider has no tap
	bool (*tx_signal)(const air_tx_signal_t *s);
	// Optional (NULL: none). The air time of a transmission before its first queued symbol (a provider that sends idle
	// symbols while the carrier settles): a voice path skips that much of the microphone
	uint16_t (*tx_settle_ms)(void);
	uint16_t tx_chunk_syms;		// symbols per transmit chunk (every chunk but the last is full)
	uint8_t tx_queue_depth;		// chunks the queue holds
	uint16_t tx_lead_ms;		// how far ahead of the air the queue must be kept: the framer holds this much queued
	uint16_t time_accuracy_us;	// of t_us
} hal_air_t;

#endif
