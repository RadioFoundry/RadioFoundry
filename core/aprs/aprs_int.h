// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Inside the APRS engine: what aprs.c (the engine: settings, beacon triggers, the view) and aprs_ax25.c (everything
// AX.25: frames, AFSK jobs, messages, KISS, receive; CONFIG_APRS_AFSK) share. One state block, aprs_s: the radio task
// changes it in aprs_tick / aprs_rf_* / aprs_rx_*, other tasks through the any-task calls; every access is under
// LOCK() (the scheduler held: short copies only). Not for other modules: they use aprs.h.
#ifndef RFOUNDRY_APRS_INT_H
#define RFOUNDRY_APRS_INT_H

#include "aprs/aprs.h"
#include "aprs/aprs_beacon.h"
#include "aprs/aprs_fmt.h"
#include "codeplug/codeplug.h"
#include "settings/settings.h"
#include "aprs/aprs_igate.h"	// the digipeater modes are a setting
#if CONFIG_APRS_AFSK
#include "aprs/afsk.h"

#define QUEUE_LEN	2		// frames waiting for the air
#define QUEUE_HDR	4u		// each frame in the pool: length (16 bits), kind, tries, then the frame
#define QUEUE_POOL	(2u * QUEUE_HDR + AX25_FRAME_MAX + 144u)	// the longest frame, then one of ours: a message
					// with a 3-hop path is 121 B
#define TONES_BYTES	512		// one transmission: preamble, frames, tail (4096 symbols, 3.4 s)
#if CONFIG_APRS_RX
#define OUT_RING	512		// frames for the host: received frames, iGate lines
#else
#define OUT_RING	256		// only our own lines to APRS-IS
#endif

#endif

typedef struct {
	aprs_cfg_t cfg;
	aprs_beacon_cfg_t bcfg;
	aprs_beacon_t bc;
	uint32_t now;
	bool dmr_due;		// a digital beacon to send (outside the lock)
	uint32_t dmr_due_ms;	// ... since when: it waits for a DMR channel up to APRS_DMR_WAIT_MS
	bool reload;
	bool dst_check;		// the DMR destination was set: the codeplug's key of it, if any, goes over it again
	uint8_t kv_seen;	// codeplug_kv_serial() when that key was last read
	aprs_view_t v;
#if CONFIG_APRS_AFSK
	// The AX.25 half (aprs_ax25.c)
	char comment[CODEPLUG_APRS_COMMENT + 1];	// from the codeplug's APRS configuration 1
	char test_call[AX25_CALL_LEN + 4];
	ax25_addr_t me;
	bool me_ok;
	uint8_t block;
	bool cp_writing;	// aprs_to_codeplug runs: the record and its markers in settings may differ for a moment
	uint8_t q[QUEUE_POOL];	// the queue's frames back to back (QUEUE_HDR each), oldest first
	uint16_t q_used;
	uint8_t qn;
	uint8_t taken;		// frames in the transmission under way
	uint32_t rf_next_ms;	// no transmission before
	bool rf_wait;		// the last try was busy or failed: wait for rf_next_ms
	uint8_t tones[TONES_BYTES];
	struct {
		bool active;
		char to[AX25_CALL_LEN + 4];
		char text[APRS_MSG_TEXT_MAX + 1];
		char msgno[APRS_MSGNO_MAX + 1];
		uint8_t tries;
		uint32_t next_ms;
		bool acked;
		bool want_ack;
	} out;
	uint16_t msg_seq;
	uint8_t ring[OUT_RING];		// frames for the host, each a 16-bit length, the type byte and the data
	uint16_t r_head, r_len;
	uint16_t o_left;		// aprs_host_output: bytes of the frame under way still to encode
	uint8_t o_esc;			// its escape's second byte, still to send (0: none)
	bool o_mid;			// its closing FEND still to send
	uint8_t host_tokens;
	uint32_t host_refill_ms;
	uint32_t ident_ms;
	uint32_t cp_serial;
	// Scratch, under the lock: each use ends before the next starts (aprs_rx_frame queues its ack before it builds
	// the gate line), so the two share the space
	union {
		char info[AX25_INFO_MAX + 1];	// an information field
#if CONFIG_APRS_RX
		char gate[AX25_TNC2_MAX + 20];	// a received frame as an APRS-IS line
#endif
	};
#if CONFIG_APRS_RX
	aprs_station_t st[APRS_STATIONS];
	uint8_t nst;
	aprs_msg_t msgs[APRS_MESSAGES];
	uint8_t nmsg;
	aprs_dedup_t dedup_gate, dedup_digi, dedup_is;
	afsk_demod_t demod;
	bool rx_running;
	uint16_t rx_peak;
	uint32_t rx_start_fails, rx_retry_ms;	// starts the board refused; the next try (RX_RETRY_MS later)
	bool rx_retry_wait;			// the last start was refused: wait for rx_retry_ms
#endif
#endif
} aprs_state_t;

extern aprs_state_t aprs_s;
extern void (*aprs_lock_fn)(void);
extern void (*aprs_unlock_fn)(void);
#define LOCK()		aprs_lock_fn()
#define UNLOCK()	aprs_unlock_fn()

// Lock held: something worth a redraw changed
static inline void aprs_changed(void)
{
	aprs_s.v.serial++;
}

static inline uint16_t aprs_kmh_to_kn(uint16_t kmh)
{
	return kmh == 0xFFFFu ? APRS_SPEED_NONE : (uint16_t)(((uint32_t)kmh * 1000u + 926u) / 1852u);
}

// A settings record being changed that holds no APRS settings yet gets the defaults, marked stored, so one field can
// be saved into it
void aprs_cfg_store_defaults(settings_t *s);

// --- What the engine asks of the AX.25 half; nothing when it isn't built ---
#if CONFIG_APRS_AFSK
// Start-up, after aprs_s was cleared (no lock)
void aprs_ax25_init(uint32_t now_ms);
// Who we are, from the settings and the codeplug (reads storage: outside the lock)
void aprs_ax25_identity(void);
// The same from settings the caller has read: reload_cfg passes its copy, so the radio task's stack holds one settings_t
void aprs_ax25_identity_from(const settings_t *st);
// Every tick, outside the lock: the identity again when the codeplug changed, and now and then
void aprs_ax25_poll(uint32_t now_ms);
// Every tick, lock held, before the beacon triggers: the host's rate limit, old station positions, what blocks RF
void aprs_ax25_tick(uint32_t now_ms);
// A beacon is due (lock held): the packet is built, queued for RF when rf says so and RF isn't blocked, and sent to
// APRS-IS when that is on. True when it went anywhere
bool aprs_ax25_beacon(const position_fix_t *f, bool rf);
// Every tick, lock held, after the beacon triggers: the message waiting for its ack, and this half's view fields
void aprs_ax25_service(void);
// "Send now" has somewhere to go on this half (lock held)
bool aprs_ax25_can_send(void);
// This half's part of a view copy (lock held)
void aprs_ax25_view(aprs_view_t *v);
#if CONFIG_APRS_RX
// The receive path: on while receiving FM with the setting on (radio task, outside the lock)
void aprs_ax25_rx_service(const aprs_radio_t *r, uint32_t now_ms);
#endif
#else
static inline void aprs_ax25_init(uint32_t now_ms) { (void)now_ms; }
static inline void aprs_ax25_identity(void) {}
static inline void aprs_ax25_identity_from(const settings_t *st) { (void)st; }
static inline void aprs_ax25_poll(uint32_t now_ms) { (void)now_ms; }
static inline void aprs_ax25_tick(uint32_t now_ms) { (void)now_ms; }
static inline bool aprs_ax25_beacon(const position_fix_t *f, bool rf) { (void)f; (void)rf; return false; }
static inline void aprs_ax25_service(void) {}
static inline bool aprs_ax25_can_send(void) { return false; }
static inline void aprs_ax25_view(aprs_view_t *v) { (void)v; }
#endif

#endif
