// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The speakers a radio plays through besides the one in its body (Settings > Sound > Hand mic speaker;
// docs/spec/radio-features.md 4.2a): a set of SPK_OUT_* bits (hal_radio.h) the board switches through
// hal_radio_t.speaker_select. The body speaker always plays, so an output here is one the user turns on beside it.
//
// Threading: any task. The call stores the set and hands it to the board, which drives its own pins from its speaker
// path. RAM only: the UI stores the setting (settings_t.sound_flags) and applies it at start-up.
#ifndef RADIO_SPEAKER_OUT_H
#define RADIO_SPEAKER_OUT_H

#include <stdint.h>
#include <stdbool.h>
#include "board.h"
#include "config.h"

// The outputs this radio has besides its body speaker; 0 = none, and the setting has no row
static inline uint8_t speaker_out_available(void)
{
	return CONFIG_SPEAKER_SELECT && board.radio != NULL && board.radio->speaker_select != NULL ?
		       board.radio->speaker_outputs : 0u;
}

// The outputs that play from now on. Bits the radio doesn't have are dropped, so a setting stored on another radio
// does nothing here
void radio_set_speaker_out(uint8_t outputs);
// The set in force (0 until the first call)
uint8_t radio_speaker_out(void);

#endif
