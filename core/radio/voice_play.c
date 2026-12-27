// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DMR vocoder frames of another air mode to the speaker (voice_play.h)
#include "config.h"
#if CONFIG_NXDN || CONFIG_YSF || CONFIG_P25_PHASE2	// the modes that use it
#include <stddef.h>
#include "board.h"
#include "radio/voice_play.h"
#include "dmr/ambe/ambeVoice.h"

static bool modem_playing;	// the provider's task, and close once the session is closed

bool voice_play_modem(void)
{
	return board_modem_voice() && board.dmr != NULL && board.dmr->play_begin != NULL;
}

bool voice_play_can(void)
{
	return voice_play_modem() ||
	       (board.vocoder != NULL && board.vocoder->present != NULL && board.vocoder->present());
}

void voice_play_open(void)
{
	ambeVoiceStart();
}

void voice_play_close(void)
{
	// A call cut by the session's close never reached end: the modem's play stops here, or it holds the chip's
	// receiver
	if (modem_playing)
		board.dmr->play_end();
	modem_playing = false;
	ambeVoiceStop();
}

bool voice_play_begin(void)
{
	const dmr_voice_sink_t *s = ambeVoiceSink();

	if (voice_play_modem()) {
		modem_playing = board.dmr->play_begin();
		return modem_playing;
	}
	s->begin(NULL, s->ctx);
	return true;
}

bool voice_play_frame(const uint8_t frame[9])
{
	const dmr_voice_sink_t *s = ambeVoiceSink();

	if (voice_play_modem()) {
		if (!modem_playing)
			return false;
		board.dmr->play_frame(frame);
		return true;
	}
	s->frame(frame, s->ctx);
	return false;
}

void voice_play_end(void)
{
	const dmr_voice_sink_t *s = ambeVoiceSink();

	if (voice_play_modem()) {
		if (modem_playing)
			board.dmr->play_end();
		modem_playing = false;
		return;
	}
	s->end(s->ctx);
}

#endif
