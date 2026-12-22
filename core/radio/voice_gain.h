// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Decoded digital voice's gain on the speaker (hal_radio_t.spk_voice_db). The radio code hands it to DMR's, NXDN's and
// YSF DN's voice (ambeVoiceSetSpkGainQ8) and the full-rate path's (P25, YSF VW: imbeVoiceSetSpkGainQ8) at their init;
// they apply it through the shared peak limiter (miclimit_play_block) before beeps are mixed in.
#ifndef RADIO_VOICE_GAIN_H
#define RADIO_VOICE_GAIN_H

#include <stdint.h>
#include "board.h"
#include "dsp/miclimit.h"

// The board's gain, Q8 (MICLIMIT_UNITY without one)
static inline uint16_t radio_voice_gain_q8(void)
{
	int db = board.radio != NULL ? board.radio->spk_voice_db : 0;
	return db > 0 ? miclimit_db_q8(db) : MICLIMIT_UNITY;
}

#endif
