// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The packet layer (docs/spec/packet.md): AX.25 frames between the air, the host's KISS port and the protocols that use
// them. It owns the frame queue, the transmission the radio core keys (packet_tx_*), the receive path (the AFSK
// demodulator on the FM receive audio, packet_rx_*) and the KISS bytes for the host (packet_host_*). Its clients are
// sources: each one sets how and where its frames go (packet_src_set) and queues them (packet_send). APRS
// (core/aprs) is one; the KISS TNC for any AX.25 traffic (packet_tnc.h) is the other. The layer decides nothing about
// what a frame means: the clients check what they send.
//
// The radio task runs packet_poll and the packet_tx_* job calls; the clients and the host link reach it from any task
// through the calls that take the lock set with packet_set_lock. No RTOS calls here, so the host tests run it as is.
#ifndef RFOUNDRY_PACKET_H
#define RFOUNDRY_PACKET_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "config.h"
#include "packet/ax25.h"

#if CONFIG_PACKET

// The sources, in receive priority order (packet_rx_listen: the highest one that listens picks the frequency)
typedef enum { PACKET_SRC_APRS, PACKET_SRC_TNC, PACKET_SRC_COUNT } packet_src_t;

// Why a source's frames can't go (packet_src_cfg_t.block is the source's own code; 0 is "they can"). The TNC's codes
#define PACKET_OK		0
typedef enum {
	PACKET_NO_CALL = 1, PACKET_NO_FREQ, PACKET_NOT_AMATEUR, PACKET_NO_AFSK, PACKET_NOT_FM, PACKET_SCANNING,
} packet_block_t;

// How a source's frames go on the air, set by the source whenever it changes
typedef struct {
	uint8_t block;		// 0: its frames can go; else the source's reason (nothing is taken while it is set)
	uint32_t hz;		// transmit frequency
	bool narrow;		// 12.5 kHz
	uint8_t level;		// AFSK level 0-100
	uint8_t power;		// 0: the radio's current level (as for PTT), n: the board's level n - 1 (capped)
	uint8_t txdelay;	// preamble, 10 ms units (never fewer than the layer's minimum flags)
	uint8_t txtail;		// extra tail, 10 ms units (the tail flags always follow)
	// The user's channel as it is tuned (no retune, its subtone; the carrier sense is its squelch and DCD), else the
	// radio retunes to hz and listens settle_ms before its first carrier check
	bool on_channel;
	uint16_t settle_ms;
	uint8_t persist;	// p-persistent CSMA: p = (persist + 1) / 256 per clear slot
	uint16_t slot_ms;
	uint8_t tries;		// transmissions a frame gets (1: dropped after a failed one)
	uint32_t retry_ms;	// after a failed transmission, nothing of the source before
	uint32_t stale_ms;	// a frame not on the air this long after it was queued is dropped (0: never)
	uint32_t duty_ms;	// keyed time in any PACKET_DUTY_WINDOW_MS (0: no cap)
} packet_src_cfg_t;

#define PACKET_DUTY_WINDOW_MS	60000u

// How a transmission ended (packet_tx_done). The failures name the step that stopped it
typedef enum {
	PACKET_TX_SENT, PACKET_TX_BUSY, PACKET_TX_ABORTED, PACKET_TX_NO_KEY, PACKET_TX_NO_AFSK, PACKET_TX_TIMEOUT,
} packet_tx_result_t;

// A transmission for the radio core: the tones stay valid until packet_tx_done
typedef struct {
	uint32_t hz;
	bool narrow;
	uint8_t level;
	uint8_t power;		// as packet_src_cfg_t.power: packet_job_power
	const uint8_t *tones;
	uint16_t nbits;
	bool on_channel;
	uint16_t settle_ms;
	uint8_t persist;
	uint16_t slot_ms;
} packet_job_t;

// A job waiting for a clear channel this long ends as busy
#define PACKET_CSMA_GIVE_UP_MS	10000u

// What the radio task tells the layer every poll
typedef struct {
	bool fm_rx;		// receiving FM on the user's channel (its audio is worth demodulating)
	uint32_t rx_hz;		// on this frequency
	// The user's channel, for the TNC (packet_tnc.h): FM, where it transmits (0: receive only), 12.5 kHz, and whether
	// a zone or VFO scan or dual watch runs
	bool ch_fm;
	uint32_t ch_tx_hz;
	bool ch_narrow;
	bool scanning;
} packet_radio_t;

// Counters and state for the views (debug link, the APRS page)
typedef struct {
	uint32_t rf_sent, rf_failed, rf_busy;	// transmissions done, failed, given up on a busy channel or stale
	uint8_t rf_fail;	// packet_tx_result_t of the last failed one (PACKET_TX_SENT: none yet)
	bool rf_active;		// a transmission is taken
	uint32_t duty_holds;	// transmissions held back by a duty cycle
	uint32_t rx_frames, rx_bad;	// frames decoded, rejected
	uint32_t host_in, host_out, host_dropped;	// KISS data frames from / to the host; refused or not sent
	uint32_t serial;	// bumped on every change worth a redraw
} packet_view_t;

// --- Any task ---

void packet_set_lock(void (*lock)(void), void (*unlock)(void));
// The lock itself, for the layer's own modules (packet_tnc.c): short copies, no packet_* call while it is held
void packet_lock(void);
void packet_unlock(void);
void packet_get_view(packet_view_t *v);

// Start-up, before the clients (no lock)
void packet_init(uint32_t now_ms);

void packet_src_set(uint8_t src, const packet_src_cfg_t *c);
// One AX.25 frame (no FCS) from src into the queue. False when the queue is full or the frame too long; the source's
// block is looked at when it is taken, not here
bool packet_send(uint8_t src, const uint8_t *frame, size_t n, uint32_t now_ms);
// The same for a frame to encode (ax25_encode), straight into the queue: no copy of it on the caller's side. False
// when it doesn't fit the queue's room
bool packet_send_ax25(uint8_t src, const ax25_frame_t *f, uint32_t now_ms);
// Drop src's frames not yet taken
void packet_flush(uint8_t src);
// A KISS data frame from the host was taken (ok) or refused: the clients count them here, for one view
void packet_host_in(bool ok);

// The host's KISS output: on with the KISS setting (its owner, APRS); all, every decodable frame received goes to the
// host (the TNC; else UI frames with no layer 3 only)
void packet_host_set(bool on);
void packet_host_all(bool all);
// One KISS frame (type, data) for the host, whole or not at all. False when the host output is off or full
bool packet_host_emit(uint8_t type, const uint8_t *data, size_t n);
// KISS-encoded bytes for the host: copies up to max, returns the count (0 = nothing waiting)
size_t packet_host_output(uint8_t *out, size_t max);
// Or the same output a frame at a time, not KISS-encoded (type byte first): the next frame into out, its length (0 =
// none waiting). Waits while a frame packet_host_output has begun is still under way (0); one longer than max is
// dropped and counted
size_t packet_host_frame_take(uint8_t *out, size_t max);

// In a 2 m, 1.25 m or 70 cm amateur band, and in a band the board transmits in: the checks every source applies to
// where it transmits (docs/spec/aprs.md 3)
bool packet_amateur_hz(uint32_t hz);
bool packet_band_tx(uint32_t hz);

// --- The radio task ---

// Every radio poll, before packet_tx_pending: stale frames, the TNC, the receive path
void packet_poll(const packet_radio_t *r, uint32_t now_ms);
// A transmission is waiting (the radio core then checks it can start)
bool packet_tx_pending(uint32_t now_ms);
// The radio core starts it: fills job. False: nothing after all
bool packet_tx_take(packet_job_t *job, uint32_t now_ms);
void packet_tx_done(packet_tx_result_t r, uint32_t now_ms);
// The level a job keys at, the radio's current one given
uint8_t packet_job_power(const packet_job_t *job, uint8_t current);

// --- Receive (CONFIG_PACKET_RX) ---

// A source's receive: its frames (sink, NULL for none) and where it listens (0: nowhere; PACKET_RX_CHANNEL: the user's
// channel as it is tuned). Received frames go to every sink; the highest source that listens picks the frequency
typedef void (*packet_rx_fn)(const uint8_t *frame, size_t n, uint32_t now_ms);
#define PACKET_RX_CHANNEL	0xFFFFFFFFu
void packet_rx_listen(uint8_t src, uint32_t hz, packet_rx_fn sink);

#if CONFIG_PACKET_RX
// The receive path's diagnostics (debug link): the largest sample since it started (0: only silence, the squelch never
// opened or no audio arrives), tone decisions, the HDLC decoder's good frames, FCS errors and aborts, and the starts
// the board's receive path refused
typedef struct {
	uint16_t peak;
	uint32_t bits, frames, fcs_errors, aborts, start_fails;
} packet_rx_stats_t;
void packet_rx_stats(packet_rx_stats_t *out);
// Received audio (packet_poll reads it from the board's receive path or the PCM stream while receiving FM)
void packet_rx_audio(const int16_t *s, size_t n, uint32_t now_ms);
// A decoded AX.25 frame (without the FCS): from the demodulator, or the tests. To the host and every sink
void packet_rx_frame(const uint8_t *frame, size_t n, uint32_t now_ms);
#endif
// The radio can receive packets: a build with CONFIG_PACKET_RX on a board with an AFSK receive path (board.afsk->rx_*)
// or FM receive audio on its PCM stream (AUDIO_TAP_FM_RX)
bool packet_can_receive(void);
// The receive path is running (the receiver must stay awake: no battery saving)
bool packet_rx_listening(void);
// The squelch holds after a carrier so the decoder hears a packet's end (aprs.md 5.3): always on a packet frequency, on
// the user's channel only while the demodulator is inside a transmission (radio task)
bool packet_rx_squelch_hold(void);
// The receive path hears a packet transmission (afsk_demod_dcd): an on-channel job's carrier sense (radio task)
bool packet_rx_dcd(void);
// The frequency the receive path decodes on, 0 when receiving is off or the radio can't (radio task)
uint32_t packet_rx_freq(void);
// Stop the receive path at once (radio task): before tuning away from its frequency
void packet_rx_release(void);

#else
static inline void packet_host_set(bool on) { (void)on; }
static inline size_t packet_host_output(uint8_t *out, size_t max) { (void)out; (void)max; return 0; }
static inline size_t packet_host_frame_take(uint8_t *out, size_t max) { (void)out; (void)max; return 0; }
static inline bool packet_tx_pending(uint32_t now_ms) { (void)now_ms; return false; }
static inline bool packet_can_receive(void) { return false; }
static inline bool packet_rx_listening(void) { return false; }
static inline bool packet_rx_squelch_hold(void) { return false; }
static inline bool packet_rx_dcd(void) { return false; }
static inline uint32_t packet_rx_freq(void) { return 0u; }
static inline void packet_rx_release(void) {}
#endif

#endif
