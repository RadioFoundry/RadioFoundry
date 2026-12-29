// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A PCM stream (hal_audio.h) of FM receive audio from a board's 16 kHz receive tap (drivers/audio/sample_tap), for a
// host audio session (USRP, usb-audio.md 5.1) on a radio whose own voice path has no MCU audio: board.host_audio.
// Input only: the stream's input is the receive audio, its output is dropped. A task of its own reads the tap every
// TAP_STREAM_POLL_MS (the tap's ring holds about 32 ms) and hands one block to the callback every 20 ms on its own
// clock: silence while the tap is held by another user or the radio doesn't receive FM, so the host's stream never
// stops. The board adds drivers/audio/tap_stream to BOARD_DIRS
#ifndef TAP_STREAM_H
#define TAP_STREAM_H

#include <stdbool.h>
#include <stdint.h>
#include "hal_audio.h"
#include "tap_stream_dsp.h"

#define TAP_STREAM_POLL_MS	5u

typedef struct {
	bool (*rx_start)(void);				// the receive tap at TAP_STREAM_IN_HZ; false while another user has it
	uint16_t (*rx_read)(int16_t *buf, uint16_t max);	// samples since the last read; 0 unless the radio receives FM
	void (*rx_stop)(void);
	bool deemph;		// the tap carries the discriminator: de-emphasize
	bool invert;		// the tap reads a deviation above the carrier low
	int32_t gain_q8;	// PCM units per tap unit, Q8
	uint8_t priority;	// the task's
} tap_stream_cfg_t;

typedef struct {
	uint32_t blocks;	// blocks handed to the callback
	uint32_t silent;	// ... of them with no receive audio at all
	uint32_t short_blocks;	// ... padded with silence
	uint32_t dropped;	// samples dropped: more than a block ahead of the clock
	uint32_t start_fails;	// tap starts refused (another user)
} tap_stream_stats_t;

// The stream, for board.host_audio; its start fails until tap_stream_setup
extern const hal_audio_t tap_stream_audio;
void tap_stream_setup(const tap_stream_cfg_t *c);
void tap_stream_stats(tap_stream_stats_t *out);

#endif
