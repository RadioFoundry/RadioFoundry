// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// An air interface provider for an SCT3288 board (hal_air.h; docs/spec/modem-sct.md 8.2): receive from the chip's own
// demodulator through its symbol ring (sct_ring.h) where the profile fits it, everything else from a base provider on
// the board's sample taps (air_tap.h): transmit always, and receive for a profile the ring can't take or when the ring
// doesn't start. The ring costs the host link about an eighth of the receive tap's reads, and the MCU no soft modem.
//
// The ring fits a 4-level continuous profile at 4800 or 2400 symbols/s with a raised-cosine family pulse (the chip's
// matched filter is root raised cosine, 0.2). It gives hard symbols only (no AIR_FIT_SOFT).
//
// The board calls sct_air_poll from the task that runs air_tap_poll, after it: the ring's chunks reach the session's
// callback on that task, like the base's events. No RTOS call here: the optional lock hooks are the base's.
#ifndef SCT_AIR_H
#define SCT_AIR_H

#include <stdbool.h>
#include <stdint.h>
#include "hal_air.h"

typedef struct {
	const hal_air_t *base;
	// The chip's receiver and the ring reader on, for sym_rate with the demodulator gain given, and the profile's
	// opening pattern (sct_ring_align; NULL: none); false: not now
	bool (*ring_start)(uint16_t sym_rate, uint16_t gain, const air_sync_t *lead);
	void (*ring_stop)(void);
	// Up to max dibits (one a byte) and the time of the first (the center of its symbol)
	uint16_t (*ring_read)(uint8_t *dibits, uint16_t max, uint32_t *t_us);
	void (*ring_flush)(void);
	// The base's receive tap: false while the ring receives (the base's rx_start then starts nothing)
	void (*base_rx)(bool on);
	bool (*base_transmitting)(void);
	// The demodulator gain for an 1800 Hz outer deviation: the board's receiver sets the level into the chip. 0: the
	// chip's reference level, 0x5A00
	uint16_t gain_1800;
	void (*lock)(void);		// optional, both or neither: the base's
	void (*unlock)(void);
} sct_air_cfg_t;

// Filled by sct_air_setup from the base's figures
extern hal_air_t sct_air;

void sct_air_setup(const sct_air_cfg_t *cfg);
// Whether the ring may be used (on by default): off, every session runs on the base
void sct_air_ring_enable(bool on);
// The board's air task, after air_tap_poll: the ring's symbols to the session. Returns whether a ring session is open
bool sct_air_poll(void);
// The demodulator gain the ring needs for a profile's outer deviation, from the gain for 1800 Hz (0: the reference)
// (exposed for the host test)
uint16_t sct_air_gain(uint16_t gain_1800, uint16_t dev_outer_hz, air_shape_t shape);
#endif
