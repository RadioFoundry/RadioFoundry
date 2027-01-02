// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DMR modem contract (docs/spec/dmr-modem.md section 6): the driver owns the chip, its interrupts and the per-slot
// register work; the DMR stack (core/dmr) owns calls, filters and policy. They meet through a TX queue and RX events,
// so the stack runs at task level and never inside the slot interrupt.
#ifndef HAL_DMR_MODEM_H
#define HAL_DMR_MODEM_H

#include <stdint.h>
#include <stdbool.h>
#include "hal_traits.h"
#include "hal_audio.h"

// pcm_start's buffer: a block and room for the modem's packet framing around it
#define HAL_DMR_PCM_WORDS	(AUDIO_BLOCK_SAMPLES + 8)

// hal_dmr_modem_t.voice_frames
typedef enum { HAL_VF_OFF, HAL_VF_RELAY, HAL_VF_CODEC, HAL_VF_REPEAT } hal_vf_mode_t;

typedef enum { DMR_SYNC_NONE, DMR_SYNC_MS, DMR_SYNC_BS, DMR_SYNC_TS1, DMR_SYNC_TS2 } dmr_sync_family_t;

typedef enum {
	DMR_ACCESS_IMPOLITE,
	DMR_ACCESS_POLITE_CC,	// polite to own color code
	DMR_ACCESS_POLITE_ALL,
} dmr_access_t;

typedef enum {
	DMR_TIMING_OWN,		// direct mode, own timing
	DMR_TIMING_ALIGNED,	// aligned to the received signal (repeater), on the slot with the given TS
	DMR_TIMING_ASAP,
} dmr_timing_t;

// Burst kinds. Data types follow ETSI TS 102 361-1 9.3.6 (slot type); voice is separate
typedef enum {
	DMR_BURST_VOICE = 0x10,	// voice burst, index 0..5 (A..F) in dmr_burst_t.voice_index
	DMR_BURST_PI_HEADER = 0x0,
	DMR_BURST_VOICE_LC_HEADER = 0x1,
	DMR_BURST_TERMINATOR_LC = 0x2,
	DMR_BURST_CSBK = 0x3,
	DMR_BURST_MBC_HEADER = 0x4,
	DMR_BURST_MBC_CONT = 0x5,
	DMR_BURST_DATA_HEADER = 0x6,
	DMR_BURST_RATE_12_DATA = 0x7,
	DMR_BURST_RATE_34_DATA = 0x8,
	DMR_BURST_IDLE = 0x9,
	DMR_BURST_RATE_1_DATA = 0xA,
	DMR_BURST_USBD = 0xB,		// unified single block data
	// Not a burst: our slot is left empty, and received with tx_listen (an SFR's gap inside an inbound call: an idle
	// burst framed there corrupts the inbound burst decoded next to it, gotchas 14.4). Counts as taken (TX_SLOT_STARTED)
	DMR_BURST_EMPTY = 0x1F,
} dmr_burst_kind_t;

#define DMR_VOICE_BYTES		27	// three 72-bit AMBE+2 frames
#define DMR_PAYLOAD_MAX		27

typedef struct {
	uint8_t kind;		// dmr_burst_kind_t
	uint8_t voice_index;	// 0..5 for voice
	uint8_t sync;		// dmr_sync_family_t
	uint8_t cc;
	int8_t ts;		// 1 or 2, 0 = unknown
	bool crc_ok;
	bool pi;		// EMB pre-emption and power control indicator (RC in burst F's field), not privacy
	bool in_step;		// reported in time to be trusted (HR_C6000: unreliable while we transmit)
	bool lc_valid;		// lc[] holds a complete embedded LC (voice F) or the header / terminator LC
	bool lc_bad;		// voice: lc[] holds an embedded LC whose FEC held and whose checksum failed (Accept invalid CRC)
	int16_t rssi_dbm;	// 0 = unknown
	uint8_t len;		// payload bytes: 27 voice, 12 rate 1/2 (LC/CSBK/header 9+3 CRC), 18 rate 3/4, 24 rate 1
	uint8_t payload[DMR_PAYLOAD_MAX];
	uint8_t lc[9];		// full LC without CRC
} dmr_burst_t;

typedef enum {
	DMR_EV_SLOT_TICK,	// arg = slot counter; ts = TS if known
	// burst = the burst heard; arg = the slot counter (as in DMR_EV_SLOT_TICK, never 0) when it was heard, 0 if the
	// driver keeps none. One event per burst on air, in air order; events may reach the stack in batches, so the
	// stack orders and de-duplicates by voice_index and arg, never by arrival time
	DMR_EV_BURST_RX,
	DMR_EV_VOICE_LOST,	// ts = the slot
	DMR_EV_TX_SLOT_STARTED,
	DMR_EV_TX_SLOT_ENDED,
	DMR_EV_TX_REJECTED,	// polite access refused
	DMR_EV_TX_DONE,		// the last queued burst's slot has ended
	DMR_EV_SYNC_LOST,	// receiver restarted: a stall, timing out of step, or no sync behind a call's header
	// A CACH short LC from a BS (ETSI TS 102 361-1 7.1.4), as the chip assembled it, when it changes: arg = its 28
	// bits (SLCO, then 3 octets), flags = the CRC-8 received (unchecked). Optional: drivers that can't read it don't
	DMR_EV_SHORT_LC,
	// A reverse channel heard between our bursts (ETSI TS 102 361-1 5.1.5): arg = the 11 RC info bits, CRC unchecked
	// (dmrFecRcInfoDecode); flags DMR_RC_EMBEDDED when it was in place of a voice burst F's LC fragment, DMR_RC_WEAK
	// when it had many bit errors (dmrFecRcFromField) or only its symbols matched (dmrFecCeaseFromSymbols). Optional
	DMR_EV_RC,
	// A non-idle burst of the channel's color code that the driver doesn't deliver as DMR_EV_BURST_RX, such as voice of
	// a call it hasn't joined yet: ts = its slot, 0 if unknown. During an over through a repeater, any sign of the
	// repeater between our bursts, idle or not. Optional: a driver that delivers every burst sends none
	DMR_EV_ACTIVITY,
} dmr_event_kind_t;

// DMR_EV_SLOT_TICK flags: the AT bit of the last CACH that named this slot (ETSI TS 102 361-1 9.3.5, the inbound
// slot's access type), when the driver reads it and the reading is fresh. CC_OTHER: the last color code read on this
// channel is another one's (a cach_ticks modem: its ticks are then not our repeater's)
enum { DMR_TICK_AT_KNOWN = 1u, DMR_TICK_AT_BUSY = 2u, DMR_TICK_CC_OTHER = 4u };
enum { DMR_RC_EMBEDDED = 1u, DMR_RC_WEAK = 2u };

typedef struct {
	uint8_t kind;		// dmr_event_kind_t
	int8_t ts;
	uint8_t flags;		// DMR_EV_SLOT_TICK: DMR_TICK_*; DMR_EV_SHORT_LC: its CRC-8; DMR_EV_RC: DMR_RC_*; 0 otherwise
	uint32_t arg;
	const dmr_burst_t *burst;	// DMR_EV_BURST_RX only, valid during the callback
} dmr_event_t;

// Called by the driver from task level (its own deferred handler), never from the slot interrupt. Must not block long
typedef void (*dmr_event_cb_t)(const dmr_event_t *ev, void *ctx);

typedef struct {
	uint32_t own_id;
	int8_t cc;		// channel's TX code and initial RX filter; -1 = follow RX (no channel configured)
	dmr_access_t access;
	bool repeater;		// RMO framing (BS sync expected) vs DMO
} dmr_config_t;

typedef struct {
	uint8_t kind;		// dmr_burst_kind_t
	uint8_t voice_index;	// voice: 0..5
	bool host_crc;		// payload already carries its CRC (CRC_MCU_Control)
	uint8_t sync_override;	// dmr_sync_family_t, DMR_SYNC_NONE = normal MS sync
	uint8_t len;
	uint8_t payload[DMR_PAYLOAD_MAX];
} dmr_tx_burst_t;

// Modem interrupts the driver found lost and recovered from (health). The first one's state is kept for the debug
// link: the time and four words the driver's source names (its interrupt controller's). The caller zeroes the struct:
// a driver fills only what it keeps
typedef struct {
	uint32_t stalls;	// transmissions dropped: no slot interrupt came while sending
	uint32_t stuck;		// requests found pending with no handler run, dropped
	uint32_t first_ms;	// hal_millis at the first of either, 0 none yet
	uint32_t first_regs[4];
	// A modem chip that runs its own firmware can stop answering: fault while it doesn't and the driver restarts it
	// (no transmission can start then), recovers the restarts that brought it back
	bool fault;
	uint32_t recovers;
} dmr_modem_health_t;

#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
// Split duplex TX half (docs/spec/split-duplex.md 5): the CACH before one outbound burst (core/dmr/fec/dmrCach.h)
typedef struct {
	uint8_t at;		// access type of the inbound slot with the same number: 1 busy
	uint8_t tc;		// the outbound slot after the CACH: 0 TS1, 1 TS2
	uint8_t lcss;		// short LC fragment: 1 first, 3 continuation, 2 last
	uint32_t payload;	// 17 bits, P(16) in bit 16
	uint32_t bits;		// all 24 bits interleaved (figure B.9), TX(23) in bit 23
	uint32_t slc;		// lcss first: the short LC (28 bits) these four fragments carry, for a chip that encodes it
	uint8_t slc_crc;	// ... and its CRC-8 (-1 B.3.7)
} dmr_cach_t;

#define DMR_BS_REGS_MAX		4

// The continuous BS outbound's setup (bs_start)
typedef struct {
	uint8_t cc;
	uint8_t variant;	// BS framing experiment (split-duplex.md 10.1): 0 the driver default
	uint8_t nregs;		// variant 255: raw (register, value) pairs written at key-up, restored at unkey
	uint8_t regs[DMR_BS_REGS_MAX][2];
} dmr_bs_config_t;

// What the driver does with the CACH bits (split-duplex.md 3.1, INFO byte 4)
enum { DMR_BS_CACH_NONE, DMR_BS_CACH_OURS, DMR_BS_CACH_CHIP, DMR_BS_CACH_UNKNOWN };
#endif

// The second transmitter's state (tx_split_stats), for the debug view
typedef struct {
	bool on;		// the split is on: tx_split(true) and neither turned off nor given up (fallbacks) since
	bool ready;		// the other transmitter is armed and in the role: a transmission begun now goes out there
	bool remote;		// the transmission begun last went out there
	uint32_t events;	// its events heard back
	uint32_t bursts;	// bursts sent to it
	uint32_t ends_forced;	// transmissions ended here because it went quiet
	uint32_t fallbacks;	// splits given up (never ready): this modem transmitted instead
} dmr_split_stats_t;

// tx_release, play_*, voice_frames, voice_ahead, ms_sync_only, slot_verified, clears_crc9 and cach_ticks are read only
// where board.mk says BOARD_PACKET_MODEM := y (hal_traits.h)
typedef struct {
	// Chip on and in DMR mode (after the board's RF side is in DMR mode); events start flowing to cb
	bool (*start)(const dmr_config_t *cfg, dmr_event_cb_t cb, void *ctx);
	void (*stop)(void);		// back to the FM / idle state of the chip
	// The chip's rate 3/4 encoder doesn't start each block in state 0 (TS 102 361-1 B.2.2), so receivers decode
	// octets 0-1 wrong: the core sends no rate 3/4 of its own (confirmed data goes at rate 1/2)
	bool tx_rate34_bad;
	// Optional (NULL: it can): true while the chip can't send a GPS Info LC mid-call, so the core leaves it out of our
	// overs
	bool (*tx_no_gps_lc)(void);
	void (*configure)(const dmr_config_t *cfg);
	void (*rx_restart)(void);
	// Optional (NULL: nothing to do). After rx_restart, the receiver is on another frequency: what the modem keeps of
	// the last one's transmitters (another system's outbound heard there) goes
	void (*rx_moved)(void);
	void (*rx_lock_slot)(int8_t ts);	// 1, 2, or 0 for both
	// Optional (NULL: nothing to do). A receive change (slot, own ID, key, digital monitor off with a call on the
	// other slot...) or a fade ended the stack's call, or made what it was given moot: a modem that gives a call's LC
	// once looks for the next call's afresh, so a call still on the air is reported again with its LC
	void (*rx_call_ended)(void);
	bool (*tx_begin)(dmr_timing_t timing, int8_t ts, dmr_access_t access);
	// Queue one burst for our next free slot; false if the queue is full (depth >= 8)
	// A PI header also sets the embedded field of every voice burst F after it to the call's algorithm and key
	// ID, and a voice LC header or terminator sets it to a null message (dmrFecPrivacyFieldOfHeader): a
	// receiver that missed the header has them from there alone. tools/check_modem_hooks.py checks that each
	// driver does it. A new transmission starts with a null message
	bool (*tx_queue)(const dmr_tx_burst_t *b);
	uint8_t (*tx_queue_space)(void);
	void (*tx_end)(void);		// send what is queued, then DMR_EV_TX_DONE
	void (*tx_abort)(void);
	// Optional. The call is ending but runs to its superframe boundary: a modem that takes the voice from the
	// microphone itself sends silence from here on (the stack does that for the voice it gives the modem)
	void (*tx_release)(void);
	// Optional (NULL: can't), a modem with its own vocoder (CAP_MODEM_VOICE): it plays voice frames the MCU gives it
	// while its DMR side is stopped, for an air mode whose voice is the DMR air frame's AMBE+2 (NXDN, YSF DN).
	// play_begin sets the vocoder up (false: the modem can't now, as while started); play_frame takes one 72-bit air
	// frame (9 bytes, as a DMR voice burst carries it) at the air's pace, 20 ms each; play_end plays what is held and
	// stops
	bool (*play_begin)(void);
	void (*play_frame)(const uint8_t ambe72[9]);
	void (*play_end)(void);
	// Optional (NULL: can't), the reverse for transmit: the modem's vocoder encodes the microphone with its DMR side
	// stopped and hands the MCU its 72-bit air frames. rec_begin starts the encoder (false: can't now); rec_frame
	// takes the oldest frame made (false: none yet), one each 20 ms; rec_end stops the encoder
	bool (*rec_begin)(void);
	bool (*rec_frame)(uint8_t ambe72[9]);
	void (*rec_end)(void);
	// Optional (NULL: can't), for a board with no PCM path of its own (RFOUNDRY_NO_PCM): the modem's microphone and
	// speaker as PCM while its DMR side is stopped, for an air mode whose voice the MCU codes (P25's IMBE, YSF VW).
	// pcm_start (false: can't now) takes buf, HAL_DMR_PCM_WORDS words the modem may also frame its packets in, and
	// calls cb(block, block, ctx) from its own task every 20 ms: block (AUDIO_BLOCK_SAMPLES, inside buf) holds the
	// microphone's samples, and what cb leaves there plays on the speaker. pcm_stop returns once no call of cb runs
	bool (*pcm_start)(int16_t *buf, audio_block_cb_t cb, void *ctx);
	void (*pcm_stop)(void);
	// Optional (NULL: nothing to do): the stream's microphone feeds a transmission that another chip sends, from
	// before key-up to after release. The modem keeps its own outputs off that chip's modulation meanwhile; pcm_stop
	// ends it too
	void (*pcm_tx)(bool on);
	// Optional (NULL: can't), a modem with its own vocoder (CAP_MODEM_VOICE): the voice through the MCU (hal_vf_mode_t).
	// HAL_VF_RELAY, for a role that relays it (the hotspot): the voice bursts it reports carry the frames heard, as a
	// burst modem's do (silence frames for a call on the slot it isn't locked to, whose voice it doesn't decode), and
	// the voice bursts queued go out with their frames, not the encoder's. HAL_VF_CODEC, for a stack that changes the
	// frames (privacy): the same, and in a call the decoder plays only the frames given to play_frame, and from
	// tx_begin rec_frame gives the encoder's. HAL_VF_REPEAT, for a repeater role: as HAL_VF_RELAY, and both ways at
	// once: the modem receives through its own transmissions (tx_listen has nothing left to do), so the board keeps a
	// receiver on for it (hal_rx2_t.duplex). Set before start(). HAL_VF_OFF (at start): its own vocoder alone
	void (*voice_frames)(uint8_t mode);
	// With HAL_VF_REPEAT, the voice bursts the modem takes ahead of the one on the air: it wants the voice in blocks, so
	// a role that repeats a call has this many before the call's first goes out. 0: no HAL_VF_REPEAT
	uint8_t voice_ahead;
	bool ms_sync_only;	// sync_override isn't read: every burst goes out with the MS sync
	void (*set_embedded_lc)(const uint8_t lc[9]);	// spread over B-E from the next superframe
	// The receive filter: -1 = any, else the configured code (the call layer passes nothing else, so a driver that
	// writes it to the chip's one CC register leaves the TX code as configured). configure() keeps any-CC listening:
	// callers set the filter after start() and configure()
	void (*set_cc_filter)(int8_t cc);
	bool (*is_transmitting)(void);	// slot state, never the PA
	// Optional (NULL: at once). A repeater's outbound being received: true once the modem has settled which of its
	// slots is which, so an aligned tx_begin lands on the slot asked and not the other one
	bool (*slot_verified)(void);
	// Optional (NULL: never). A carrier came back moments ago and the modem has not settled on it yet (a repeater's
	// outbound may be there, not yet heard: a key-up listens for it before waking the repeater)
	bool (*rx_acquiring)(void);
	// Optional (NULL: the driver can't). For the transmission begun last: receive in the slots between our bursts and
	// report what is heard there, with the RF switched back to receive per burst (an SFR's inbound slot, sfr.md 3)
	void (*tx_listen)(void);
	// Optional (NULL: can't): tx_listen on a split channel too, the RF retuned to the receive frequency between our
	// bursts (a duplex repeater's outbound heard during our over). False when this radio's RF can't: not listening
	bool (*tx_listen_split)(void);
	// tx_listen_split hears the repeater in only some of the slots between our bursts, at times in none for seconds:
	// enough for its reverse channel, but silence there doesn't mean the repeater dropped (no drop check)
	bool tx_listen_gaps;
	// Optional: b takes the place of the oldest DMR_BURST_EMPTY still queued (not yet set up). Returns how many queued
	// entries come after it, -1 when none is left (an SFR's repeat then goes out 90 ms after the inbound burst instead
	// of behind the placeholders queued for the gap)
	int8_t (*tx_fill)(const dmr_tx_burst_t *b);
	// Optional (NULL: one transmitter). A radio with a second transmitter (another SoC's): on, the transmissions begun
	// from here go out on that one while this modem goes on receiving, so the receiver never turns around for our
	// bursts (an SFR's repeat, sfr.md 3 item 7). The tx_* calls and their events are the same. False: no second
	// transmitter now (down). Off: back to this modem's own
	bool (*tx_split)(bool on);
	void (*tx_split_stats)(dmr_split_stats_t *s);	// optional, with tx_split
	// Optional (NULL: not kept): lost modem interrupts found and recovered from since start
	void (*health)(dmr_modem_health_t *h);
	// The modem clears octet 0 bit 0 and octet 1 of each block after a data header with A set (it takes them for a
	// confirmed block's CRC-9): the data stack may then solve them from the CRC-32 (dmrDataSetClearedBitsRepair).
	// Such a driver reports a data block that failed its FEC with crc_ok false: nothing else tells a bad block
	bool clears_crc9;
	// Its DMR_EV_SLOT_TICKs are CACHs heard (a repeater's idle outbound gives it no frames), never slot numbers kept
	// running on the timing it last had: they keep a repeater up even where its bursts are reported too
	bool cach_ticks;
	// Decodes one slot's voice at a time in direct mode: a single frequency repeater's user hears either the talker or
	// the repeat, whichever the receiver found first, never both (gotchas 14.12)
	bool rx_one_copy;
#if defined(CONFIG_HOTSPOT_SPLIT) && CONFIG_HOTSPOT_SPLIT
	// Split duplex (docs/spec/split-duplex.md), all optional (NULL: the driver can't; the role is not offered).
	// The modem clock: free-running microseconds (wraps), the clock slot_clock is stamped in. RX half and TIME
	uint32_t (*now_us)(void);
	// The latest slot boundary (timeslot interrupt): its count (as DMR_EV_SLOT_TICK's arg) and modem clock time; ts:
	// the outbound slot that started there in the BS outbound (1 or 2), else 0. False while no slot clock runs
	bool (*slot_clock)(uint32_t *counter, uint32_t *t_us, int8_t *ts);
	// TX half: the continuous BS outbound. bs_start: receiver off, own slot clock running, not keyed yet (true when
	// running). bs_key: key the continuous outbound, starting with an outbound TS1 slot (idle bursts where nothing
	// is queued) / unkey after the slot on air, the queues dropped. bs_queue: the burst and its CACH for the next free
	// outbound slot ts (1 or 2), in order per slot, and emb_lc, 9 bytes: for voice burst A the embedded LC for B-E of its
	// superframe, for voice burst F its 32-bit field in the first 4 (else NULL); false when that slot's queue is full.
	// bs_pending: a non-idle burst accepted by bs_queue or bs_queue_at has not reached air yet. bs_stop: unkey at
	// once, back to normal receive (the hotspot restarts it)
	bool (*bs_start)(const dmr_bs_config_t *cfg);
	void (*bs_key)(bool on);
	bool (*bs_queue)(int8_t ts, const dmr_tx_burst_t *b, const dmr_cach_t *cach, const uint8_t *emb_lc);
	uint8_t (*bs_space)(int8_t ts);
	bool (*bs_pending)(void);
	void (*bs_stop)(void);
	bool (*bs_keyed)(void);		// the PA is up for the outbound (keyed and on air)
	uint8_t bs_cach;		// DMR_BS_CACH_xxx
	// Optional, the scheduled stream and ALIGN (split-duplex.md 3.8, 3.9). bs_queue_at: as bs_queue, for the one
	// slot that slot_clock numbers counter (the slot set up at that boundary): played there, dropped (counted) once
	// that slot has passed, never moved; its slot is the queue's ts. bs_restart: not keyed, the slot clock restarts so
	// that a boundary falls at t_us (the next one of t_us + k x 30 ms at least 2 ms ahead; waits for it) and slot_clock
	// gives ts at that boundary; false when keyed or not running. bs_air_delay_us: a slot boundary to the start of
	// that slot on air, 0 unknown
	bool (*bs_queue_at)(uint32_t counter, int8_t ts, const dmr_tx_burst_t *b, const dmr_cach_t *cach,
			    const uint8_t *emb_lc);
	bool (*bs_restart)(uint32_t t_us, int8_t ts);
	int16_t bs_air_delay_us;
	// Optional, ALIGN's slewing (split-duplex.md 3.8): keyed or not, one slot from the next boundary is us longer
	// (negative: shorter), rounded to the driver's step (bs_slew_step_us) and limited to what it can do in one slot.
	// Returns the change it will make, 0 when none (us under half a step, or one still pending)
	int32_t (*bs_slew)(int32_t us);
	uint16_t bs_slew_step_us;
#endif
} hal_dmr_modem_t;

#endif
