// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The option board link (docs/spec/optboard.md): a framed UART link to an option board with its own APRS
// demodulator, a noise-reduction processor and a Bluetooth module. The board decodes the received packets itself and
// sends them up as whole AX.25 frames; the radio tells it when to listen. The Bluetooth module's text lines pass
// through the board both ways in frames of their own (optb_send_text, the text callback).
//
// Frames, both ways: A5 5A TYPE LEN DATA[LEN] 06. The radio's frames other than acknowledgments are sent one at a
// time and resent until the board acknowledges them (TYPE 0x01, DATA[0] = the type acknowledged).
//
// No RTOS calls: the owner of the UART feeds the received bytes in (optb_rx_byte) and calls optb_poll from one task;
// the send callback runs from those calls.
#ifndef OPTB_LINK_H
#define OPTB_LINK_H
#include <stdint.h>
#include <stdbool.h>

#define OPTB_DATA_MAX		255u
#define OPTB_STATE_BYTES	12u
#define OPTB_SETUP_BYTES	14u

typedef enum {
	OPTB_UNKNOWN,		// not started, or the hello is out
	OPTB_PRESENT,		// the board answered the hello
	OPTB_ABSENT,		// no answer to any of the hello's tries
} optb_presence_t;

typedef struct {
	void (*send)(const uint8_t *p, uint16_t n);
	void (*text)(const uint8_t *p, uint16_t n);	// the Bluetooth module's text from the board; NULL: dropped
	uint8_t hello[4];		// the radio's name in the hello
	// Receiver
	uint8_t rx_state, rx_type, rx_len;
	uint16_t rx_pos;
	uint8_t rx_data[OPTB_DATA_MAX];
	// The radio's frames: wanted (bit = TYPE), the one out awaiting its acknowledgment
	uint32_t want;
	uint8_t out;			// 0: none
	uint8_t tries;
	uint32_t sent_ms;
	optb_presence_t presence;
	bool setup_done;		// the board acknowledged the setup frame: its features (the module) are on
	uint8_t version[4];		// the board's, from its hello answer
	uint8_t state[OPTB_STATE_BYTES];
	// The last packet received, until taken: an AX.25 frame without flags or FCS
	uint8_t pkt[OPTB_DATA_MAX];
	uint16_t pkt_len;		// 0: none held
	// Counters
	uint32_t frames;		// whole frames received
	uint32_t bad;			// bytes dropped by the receiver (no frame start, a wrong end byte)
	uint32_t resends;		// frames sent again for want of an acknowledgment
	uint32_t give_ups;		// frames dropped after every try
	uint32_t packets;		// APRS packets taken in
	uint32_t fcs_errors;		// packets dropped for a bad FCS or layout
	uint32_t overruns;		// packets dropped while one was still held
	uint32_t text_in, text_out;	// Bluetooth module text frames received, sent
} optb_link_t;

// hello: the radio's 4-character name the board expects
void optb_init(optb_link_t *l, void (*send)(const uint8_t *p, uint16_t n), const char *hello);
// Send the hello and the board's setup; presence becomes known from the answer (or its absence)
void optb_start(optb_link_t *l, uint32_t now_ms);
// Ask the board to decode APRS (the receiver is on an FM channel the radio listens to) or stop
void optb_aprs_rx(optb_link_t *l, bool on, uint32_t now_ms);
// Tell the board the radio transmits (it then ignores its receiver)
void optb_tx(optb_link_t *l, bool on, uint32_t now_ms);
// One received byte
void optb_rx_byte(optb_link_t *l, uint8_t c, uint32_t now_ms);
// Resend or move on; call every few ms to 100 ms
void optb_poll(optb_link_t *l, uint32_t now_ms);
optb_presence_t optb_presence(const optb_link_t *l);
// The Bluetooth module's text frames from the board go to text (NULL: dropped)
void optb_set_text(optb_link_t *l, void (*text)(const uint8_t *p, uint16_t n));
// Send text (n <= OPTB_DATA_MAX) to the Bluetooth module through the board, at once and without an acknowledgment
// (the module answers in its own text). False while the board hasn't acknowledged the setup frame. The parts form one
// frame, each sent from where it sits
typedef struct {
	const uint8_t *p;
	uint16_t n;
} optb_part_t;
bool optb_send_text_parts(optb_link_t *l, const optb_part_t *parts, uint8_t count);
static inline bool optb_send_text(optb_link_t *l, const uint8_t *p, uint16_t n)
{
	const optb_part_t part = { p, n };
	return optb_send_text_parts(l, &part, 1);
}
// The packet held, its length (0: none); *frame valid until the next optb_rx_byte. Taking it frees the slot
uint16_t optb_packet(optb_link_t *l, const uint8_t **frame);
#endif
