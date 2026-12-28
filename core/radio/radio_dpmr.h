// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// dPMR peer to peer voice on a channel, the radio core's side (docs/spec/dpmr.md 6): the engine
// (core/dpmr/dpmr_engine.h) on the memory it runs in, its voice frames to and from the vocoder the board hosts for
// DMR, the channel's dPMR parameters, and a compact view for the radio view. radio_sm.c decides when dPMR runs and
// keys the transmitter (radio_air.h); nothing here keys it.
//
// The parameters of a stored dPMR channel are its own (docs/spec/dpmr-codeplug.md); the VFO and a channel whose mode
// was changed to dPMR for now take the RAM settings the debug link changes (radio_req_dpmr_settings).
#ifndef RADIO_DPMR_H
#define RADIO_DPMR_H

#include <stdbool.h>
#include <stdint.h>
#include "config.h"
#include "codeplug/codeplug.h"
#include "dpmr/dpmr_codeplug.h"
#include "radio/radio_air.h"

// The dPMR settings (RAM only, reset at start-up; dpmr.md 6.2): a channel block's fields (dpmr_codeplug.h)
typedef dpmr_chan_t radio_dpmr_settings_t;

#define RADIO_DPMR_CC_MAX	63

// view flags
#define RADIO_DPMR_ON		0x01u	// the engine runs on this channel
#define RADIO_DPMR_RX		0x02u	// a call is being received
#define RADIO_DPMR_PLAYED	0x04u	// ... and passes the squelch (its voice plays)
#define RADIO_DPMR_LATE		0x08u	// ... was entered without its header
#define RADIO_DPMR_IDS		0x10u	// ... and its addresses are known (src, dst)
#define RADIO_DPMR_CSF		0x20u	// the addressing in force is configured (24-bit), else initial (a Common ID)
#define RADIO_DPMR_OPEN		0x40u	// the squelch in force plays every call of the channel code
#define RADIO_DPMR_CC_AUTO	0x80u	// the channel code in force follows the frequency

// The radio view's part (radio_view_t.dpmr): the call heard now, or the last one
typedef struct {
	uint8_t flags;		// RADIO_DPMR_*
	uint8_t tx;		// air_tx_state_t of the engine
	uint8_t cc;		// the channel code number in force
	uint8_t mode;		// the call heard: its communication mode (DPMR_MODE_*)
	uint16_t fit;		// what the board's provider gives dPMR (AIR_FIT_*), 0: nothing
	uint32_t src;		// the caller's address, 0 not known yet
	uint32_t dst;		// the address called
	uint32_t talk;		// what PTT calls
	uint32_t own;		// what we send as our address
} radio_dpmr_view_t;

// Counters for the debug link (any task reads them; the radio task writes them while dPMR runs)
typedef struct {
	radio_air_counts_t air;		// rx_calls, tx_calls, tx_filler; the session's rx_chunks, tx_underruns, tx_syms
	uint32_t calls, frames, hi_fail, cch_fail, cc_rejects, voice, voice_held, fec_bits, ends;	// the call layer's
	uint32_t begins, begin_fails;	// engine starts, and the ones the provider refused (no provider, no fit, no memory)
	// A modem that plays the voice itself: frames handed to it, calls it wouldn't play. Written by the provider's task
	uint32_t modem_frames, modem_refused, modem_tx_frames;
} radio_dpmr_stats_t;

#if CONFIG_DPMR
extern const radio_air_ops_t radio_dpmr_air;

void radio_dpmr_init(void);
// The board's provider gives dPMR something (receive or transmit; any task): what the UI and the mode request offer
// dPMR on
bool radio_dpmr_fits(void);
uint32_t radio_dpmr_fit(void);		// AIR_FIT_*
// A channel read from the codeplug, as the radio runs it: a live dPMR channel (kind 7) becomes RADIO_MODE_DPMR where
// the board carries dPMR and its frequency allows a digital mode. False: left as read (parked)
bool radio_dpmr_take(channel_t *ch);
void radio_dpmr_settings(radio_dpmr_settings_t *out);		// any task
void radio_dpmr_set_settings(const radio_dpmr_settings_t *s);	// radio task (RREQ_DPMR_SET)
// The parameters in force, as settings with nothing left to a default: false when the engine isn't running. Any task
bool radio_dpmr_in_force(radio_dpmr_settings_t *out);

// Radio task. begin: the board tuned in its digital mode, its DMR stack stopped; the audio stream starts. number: the
// stored channel ch is (0: the VFO, or none): a live dPMR channel's tag gives the parameters, else the settings. False:
// no memory, no provider or no fit (dPMR then receives nothing and refuses PTT)
bool radio_dpmr_begin(const channel_t *ch, uint16_t number);
void radio_dpmr_end(void);
bool radio_dpmr_running(void);
void radio_dpmr_retuned(void);
// The settings changed: the engine takes them (not while transmitting)
void radio_dpmr_apply(const channel_t *ch, uint16_t number);
// Every tick: the view and the counters. True when the view changed
bool radio_dpmr_poll(radio_dpmr_view_t *v);

void radio_dpmr_stats(radio_dpmr_stats_t *out);
void radio_dpmr_reset_stats(void);
#endif

#endif
