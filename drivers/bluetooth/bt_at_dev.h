// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The radio's Bluetooth module, whatever its wiring (docs/spec/bluetooth.md 2): the parser (bt_at.h), its life
// (bt_at_session.h), the user's requests and the audio path (bt_at_ctl.h) and the serial data link as a byte stream
// (bt_at_stream.h), run from the board's key scan. The board gives only its transport (bt_at_port_t): where the
// module's bytes come from and go, its supply switch if any, and when audio is live. It exposes the module to the core
// as board.bt (bt_at_dev_hal) and adds the PTT and keys of the linked devices to its key scan.
//
// One module per radio: the state is this file's
#ifndef BT_AT_DEV_H
#define BT_AT_DEV_H

#include <stdbool.h>
#include <stdint.h>
#include "hal_bt.h"

// The audio path the board switches (bt_at_port_t.route, CONFIG_BT_AUDIO)
enum {
	BT_AT_ROUTE_NONE,	// the radio's own speaker and microphone
	BT_AT_ROUTE_RX,		// received audio to the module (the radio's speaker too with local set)
	BT_AT_ROUTE_TX,		// the module's microphone into the transmitter
};

// One part of a send: a send is a whole command line, or a tunnel's header, payload and CR LF sent from where each
// sits (no copy into a frame buffer)
typedef struct {
	const void *p;
	uint16_t n;
} bt_at_part_t;
#define BT_AT_SEND_MAX		255u	// a send's bytes, all parts together: one option board text frame

typedef struct {
	// Optional: move what the transport received into the parser (bt_at_dev_byte); called first in each poll, never
	// under lock
	void (*service)(void);
	// Send the parts as one (BT_AT_SEND_MAX bytes at most, count 3 at most); false: not now (sent again later)
	bool (*send)(const bt_at_part_t *parts, uint8_t count);
	// Optional: switch the module's supply; false: not now. NULL: no switch (a restart the session asks is skipped)
	bool (*supply)(bool on);
	// Optional: no audio path live, so the module's state may change (a module on the microphone line loads it)
	bool (*quiet)(void);
	// Optional: what the radio's audio does now (bt_at_ctl.h BT_AT_RADIO_*), for the hands-free path
	uint8_t (*radio_audio)(void);
	// Optional: switch the radio's side of the audio path (BT_AT_ROUTE_*; local: the radio's speaker plays too)
	void (*route)(uint8_t path, bool local);
	// Optional: keep the parser to itself (a parser fed from an interrupt or another task); never held across a send
	void (*lock)(void);
	void (*unlock)(void);
	uint8_t steps;			// the set-up steps the module takes (bt_at_session_steps), 0 all
	// The transport takes the bytes A5 5A as a frame start anywhere (an option board): no tunnel send may hold the
	// pair, so a chunk ends after the A5 and the 5A starts the next (bt_at_stream.h)
	bool no_a55a;
	// The hands-free levels in the module's range, HAL_BT_GAIN_LEVELS each; NULL: never sent
	const uint8_t *mic_gains, *spk_gains;
} bt_at_port_t;

// From the board's input init, with the supply on
void bt_at_dev_init(const bt_at_port_t *port);
// A byte from the module, and a transport error (from an interrupt or under the transport's lock)
void bt_at_dev_byte(uint8_t c);
void bt_at_dev_error(void);
// From the key scan: the session's next step, the user's requests, the audio path, the data link. Returns
// BT_AT_KEY_* held by the linked devices
#define BT_AT_KEY_PTT		0x01u
#define BT_AT_KEY_MONITOR	0x02u
uint8_t bt_at_dev_poll(uint32_t now);
// The key a speaker microphone in the tunnel holds (bt_at_mic.h), in the radio's key numbering, 0 none (BT_AT_MIC)
uint8_t bt_at_dev_mic_key(void);
// A speaker mic's channel knob steps since the last call (0 while Bluetooth is off)
int8_t bt_at_dev_detents(void);
// A link is up and the module is in use: its supply stays on
bool bt_at_dev_linked(void);
// A linked device plays the received audio (hands-free speaker; CONFIG_BT_AUDIO, else false)
bool bt_at_dev_audio_out(void);
// For the board's diagnostics: the session's state name, versions, the APRS board's frames, supply restarts
typedef struct {
	const char *state, *module, *board;
	uint32_t aprs, aprs_bad, restarts;
	uint32_t in, out, chunks, refused, drops;	// the data link's bytes (CONFIG_BT_HOSTLINK)
} bt_at_dev_diag_t;
void bt_at_dev_diag(bt_at_dev_diag_t *d);

extern const hal_bt_t bt_at_dev_hal;

#endif
