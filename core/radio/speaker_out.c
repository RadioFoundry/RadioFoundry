// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Speaker outputs besides the body speaker (speaker_out.h; docs/spec/radio-features.md 4.2a)
#include "radio/speaker_out.h"
#if CONFIG_SPEAKER_SELECT

static volatile uint8_t spk_out;

void radio_set_speaker_out(uint8_t outputs)
{
	uint8_t have = speaker_out_available();
	outputs &= have;
	spk_out = outputs;
	if (have != 0) {
		board.radio->speaker_select(outputs);
	}
}

uint8_t radio_speaker_out(void)
{
	return spk_out;
}

#endif
