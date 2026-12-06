// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The frequency search's board side (docs/spec/radio-features.md 2.3): the RF chip's frequency counter and its tone
// readout. board.freq_search is NULL on a board without them; the radio core (core/radio/freq_search.c and radio_sm.c)
// does the rest. Called from the radio task only, while the receiver is in FM receive.
#ifndef HAL_FREQ_SEARCH_H
#define HAL_FREQ_SEARCH_H

#include <stdint.h>
#include <stdbool.h>

// One reading of the receiver's tone readouts. Both are read: a DCS signal can make the CTCSS readout lock on a low
// frequency (46.7 Hz from D332N), so the core weighs them
typedef struct {
	uint16_t ctcss_x10;	// the frequency the CTCSS readout has locked on, Hz x 10; 0 none
	bool dcs;		// the DCS readout has bits
	uint32_t dcs_bits;	// ... 24 of them as received: the 23-bit word in any rotation
} fs_tone_read_t;

typedef struct {
	// Whether this unit's chip has the counter and readout (a board whose parts vary by batch checks at start-up)
	bool (*available)(void);
	// Start one count of the strongest carrier at the antenna (about 0.2 s; the receiver stays tuned where it is).
	// False: the chip can't now
	bool (*count_start)(void);
	// The count: 0 still counting, 1 done (*hz the frequency, corrected for the board's reference trim as its own
	// tuning is), -1 failed. The counter answers with a frequency even with nothing on air: the core checks it
	int8_t (*count_poll)(uint32_t *hz);
	// Stop a count and put what it changed back (also when none is running)
	void (*count_stop)(void);
	// The tone readouts on the carrier the receiver is tuned to, with no tone set. False: nothing to read
	bool (*tone)(fs_tone_read_t *out);
	// Optional (NULL: none): the receiver's gain some 20 dB down while the tone is read and probed, and back. A
	// carrier right next to the radio overloads the receiver, and the high CTCSS tones are lost
	void (*attenuate)(bool on);
} hal_freq_search_t;

#endif
