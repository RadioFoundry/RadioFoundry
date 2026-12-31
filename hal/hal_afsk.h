// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Audio frequency shift keying for APRS (docs/spec/aprs.md 5): the board sends a prepared tone sequence through its
// FM transmitter, and, where it can sample received FM audio, hands that audio to the core's demodulator.
//
// Transmit: the core keys the transmitter itself (board.radio->tx() in FM on the APRS frequency, no subtone), then
// calls tx_start with the tones: one bit per symbol, LSB first in each byte, 1 = mark. The board switches the tone
// at each symbol boundary (a timer at the baud rate) with phase continuity where the hardware allows, and keeps its
// own bus traffic for that alone until tx_busy() goes false; the radio core does not touch the transmitter
// meanwhile. tx_stop puts the microphone path back (call it after the end, or to cut a transmission short).
//
// Receive (optional, rx_start NULL when the board has no way to sample received audio): the FM audio after the
// discriminator (de-emphasized as the speaker gets it is fine), as signed 16-bit PCM at rx_rate_hz; the core reads it
// from the radio task with rx_read every poll, so the board buffers at least 100 ms. A board with a receiver that
// decodes the packets itself (a TNC on an option board) gives rx_frame too: the core takes its frames as well as any
// audio, from rx_start to rx_stop. Its rx_rate_hz and rx_read may then be 0 and NULL.
#ifndef HAL_AFSK_H
#define HAL_AFSK_H

#include <stdint.h>
#include <stdbool.h>

// A board's receive rate, checked against the build's AFSK_RATE_MAX (Makefile; a board.mk may raise it), which sizes
// the demodulator: a faster rate fails the build here, not the receiver's start on the radio
#ifdef AFSK_RATE_MAX
#define HAL_AFSK_RX_RATE(hz)                                                                                           \
	((hz) + 0u * sizeof(struct {                                                                                   \
		_Static_assert((hz) <= AFSK_RATE_MAX, "receive rate over AFSK_RATE_MAX: set AFSK_RATE_MAX in board.mk"); \
		char c;                                                                                                \
	}))
#else
#define HAL_AFSK_RX_RATE(hz) (hz)
#endif

typedef struct {
	// Transmit (NULL tx_start, tx_busy and tx_stop when the board can only receive)
	// Start sending nbits symbols of tones at baud, mark_hz for a 1 and space_hz for a 0. level 0-100 sets the
	// deviation (50 = the board's nominal, about 3 kHz peak at 25 kHz bandwidth). tones stays valid until tx_busy()
	// is false. False when it can't (the transmitter not keyed in FM, already sending)
	bool (*tx_start)(const uint8_t *tones, uint16_t nbits, uint16_t baud, uint16_t mark_hz, uint16_t space_hz,
			 uint8_t level);
	// Still sending
	bool (*tx_busy)(void);
	// Stop (early or after the end) and give the transmitter its microphone back; the core unkeys after this
	void (*tx_stop)(void);
	// Optional: false when the radio can't send AFSK now (a part fitted without the tone path), checked before the
	// core keys up, so a refusal never leaves a bare carrier. NULL: always ready
	bool (*tx_ready)(void);

	// Optional receive path (NULL / 0 when there is none). Set the rate with HAL_AFSK_RX_RATE()
	uint32_t rx_rate_hz;
	bool (*rx_start)(void);
	// Up to max samples received since the last call; 0 when none
	uint16_t (*rx_read)(int16_t *buf, uint16_t max);
	// Optional: the next AX.25 frame the board decoded (addresses to information field, no flags, FCS checked and
	// removed), its length and *frame pointing at it until the next call; 0 when none
	uint16_t (*rx_frame)(const uint8_t **frame);
	void (*rx_stop)(void);
	// Optional: blocks of audio taken since start-up, and blocks lost because the core read too late (NULL: not counted)
	void (*rx_stats)(uint32_t *blocks, uint32_t *lost);
	// The receive audio doesn't follow the squelch (the board holds it open while the path runs): the squelch needs no
	// APRS hold (RADIO_SQL_CLOSE_POLLS_APRS) and closes as on any channel
	bool rx_ungated;
} hal_afsk_t;

#endif
