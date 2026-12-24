// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The NXDN modem contract (docs/spec/nxdn.md 7.1): a baseband that runs NXDN's air interface and its voice itself. The
// driver hands on each received frame's layer 3 messages, already decoded (FEC, CRC, the SACCH superframe); the NXDN
// engine (core/nxdn) owns calls, the squelch and policy, as on the air interface path. Voice never crosses: the
// modem plays what it receives and encodes the microphone when it transmits.
#ifndef HAL_NXDN_MODEM_H
#define HAL_NXDN_MODEM_H

#include <stdint.h>
#include <stdbool.h>

#define NXDN_MODEM_MSG_BYTES	10u	// a FACCH1's layer 3 message; a SACCH superframe's takes the first 9
#define NXDN_MODEM_MSGS		2u

// One received frame
typedef struct {
	uint8_t lich;		// the LICH's seven bits (NXDN TS 1-A 4.5.3), parity dropped
	int8_t ran;		// from the frame's SR, -1 when the frame carried none
	uint8_t nmsg;		// messages below, 0..NXDN_MODEM_MSGS
	uint8_t fails;		// blocks the frame should carry whose CRC failed
	bool sacch[NXDN_MODEM_MSGS];	// msg[i] is a superframe's SACCH message the modem put together; else a FACCH1
	uint8_t msg[NXDN_MODEM_MSGS][NXDN_MODEM_MSG_BYTES];
	int16_t rssi_dbm;	// 0 unknown
} nxdn_modem_frame_t;

// Called from the driver's task
typedef struct {
	void (*frame)(const nxdn_modem_frame_t *f, void *ctx);
	void (*lost)(void *ctx);	// the signal went: a call in progress ended without its release
} nxdn_modem_events_t;

typedef struct {
	// Receive on the tuned channel. The modem may need time to get ready (a chip restart): frames come once it is;
	// a transmission asked before then is refused. False: it can't now
	bool (*begin)(bool rate9600, const nxdn_modem_events_t *ev, void *ctx);
	void (*end)(void);
	// Whether the call being received is heard: the modem plays its voice to the board's speaker path
	void (*play)(bool on);
	// A voice call: its VCALL and TX_REL messages (NXDN_MODEM_MSG_BYTES each, as a FACCH1 carries them) and the RAN,
	// kept for tx_go. False: not ready
	bool (*tx_begin)(const uint8_t *vcall, const uint8_t *rel, uint8_t ran);
	// The transmitter is on: the modem sends the preamble, the header, the voice from the microphone and, after
	// tx_end, the release
	bool (*tx_go)(void);
	void (*tx_end)(void);		// the operator let go
	void (*tx_abort)(void);		// off at once
	uint8_t (*tx_state)(void);	// air_tx_state_t (core/air/air_session.h)
	void (*tx_clear)(void);		// after DONE (the transmitter switched off): back to IDLE
	// Begin's set-up is done: frames come and a transmission is taken. NULL: ready once begun
	bool (*ready)(void);
} hal_nxdn_modem_t;

#endif
