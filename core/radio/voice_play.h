// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Receive voice of an air mode whose frames are the DMR vocoder's (72-bit AMBE+2 frames: NXDN, YSF, P25 Phase 2) on the
// DMR side's voice path: the MCU's vocoder (ambeVoice.h), or a modem that plays the voice itself (CAP_MODEM_VOICE)
// when its DMR side gives its vocoder to the MCU (hal_dmr_modem_t.play_begin). One call at a time.
//
// Threads: open and close in the radio task, around the provider's session (the DMR stack is stopped); begin, frame
// and end in the provider's task, where the mode's hooks run.
#ifndef RADIO_VOICE_PLAY_H
#define RADIO_VOICE_PLAY_H

#include <stdbool.h>
#include <stdint.h>

// The modem plays the voice (its speaker path is the board's, opened by the radio core for a call played)
bool voice_play_modem(void);
// Something can play the frames: the modem, or the MCU's vocoder with its codec present
bool voice_play_can(void);
// Radio task: the audio stream starts before the mode's session (its first call may come at once); close after the
// session is closed, which also ends a call the session cut
void voice_play_open(void);
void voice_play_close(void);
// Provider's task. begin: false when the modem refused its vocoder (the call is not played); frame: true when it went
// to the modem
bool voice_play_begin(void);
bool voice_play_frame(const uint8_t frame[9]);
void voice_play_end(void);

#endif
