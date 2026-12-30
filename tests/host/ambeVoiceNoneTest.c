// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DMR voice glue on a board whose modem plays the voice (RFOUNDRY_MCU_VOICE 0): the same interface, nothing queued.
// Built twice: with the packet modem, the frames the modem's vocoder plays are still counted (ambeVoiceRxCount)
#include <stdio.h>
#include <string.h>
#include "dmr/ambe/ambeVoice.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static bool gate(bool tx_start)
{
	(void)tx_start;
	return true;
}

int main(void)
{
	static const uint8_t in[DMR_AMBE_FRAME_BYTES] = { 1, 2, 3 };
	uint8_t out[DMR_AMBE_FRAME_BYTES];
	ambe_voice_stats_t st, zero;
	const dmr_voice_sink_t *k = ambeVoiceSink();
	const dmr_voice_source_t *s = ambeVoiceSource();

	memset(&zero, 0, sizeof zero);
	ambeVoiceInit(NULL, NULL);
	ambeVoiceStart();
	CHECK(!ambeVoiceStreaming());
	// More frames than the queue would hold: none is kept or counted
	k->begin(NULL, k->ctx);
	for (int i = 0; i < 3 * AMBE_VOICE_QUEUE; i++) {
		k->frame(in, k->ctx);
		k->lost(k->ctx);
	}
	k->end(k->ctx);
	s->begin(s->ctx);
	CHECK(!s->next(out, s->ctx));
	CHECK(s->busy == NULL);
	s->end(s->ctx);
	memset(&st, 0xFF, sizeof st);
	ambeVoiceGetStats(&st);
	CHECK(memcmp(&st, &zero, sizeof st) == 0);
	ambeVoiceSetEncodeOptions(~0u);
	CHECK(ambeVoiceEncodeOptions() == 0 && ambeVoiceEncodeOptionsSupported() == 0);
	ambeVoiceSetTestSignal(true);
	CHECK(!ambeVoiceTestSignal());
	ambeVoiceSetMicGate(gate);
	CHECK(ambeVoiceMicGate() == NULL);
	// A tone for the next transmission, and a host's audio: still no frame to send
	static const beep_seg_t tone[1] = { { 1000, 100 } };
	ambeVoiceTxTone(tone, 1, true);
	ambeVoiceHostAudio(true);
	s->begin(s->ctx);
	CHECK(!s->next(out, s->ctx));
	s->end(s->ctx);
	ambeVoiceHostAudio(false);
	ambeVoiceTxToneCancel();
	// A capture armed holds nothing and asks for nothing, whatever arrives
	const ambe_cap_entry_t *cap = (const ambe_cap_entry_t *)in;
	uint8_t want = 9;
	ambeVoiceCaptureArm(AMBE_VOICE_CAP);
	k->frame(in, k->ctx);
	CHECK(ambeVoiceCapture(&cap, &want) == 0 && cap == NULL && want == 0);
	ambeVoiceResetStats();
	ambeVoiceGetStats(&st);
	CHECK(memcmp(&st, &zero, sizeof st) == 0);
#if RFOUNDRY_PACKET_MODEM
	// Two clean frames, the same: both counted, the second as a repeat; a reset clears them
	static const uint8_t clean[DMR_AMBE_FRAME_BYTES];
	ambeVoiceRxCount(clean);
	ambeVoiceRxCount(clean);
	ambeVoiceGetStats(&st);
	CHECK(st.rx_in == 2 && st.rx_bad == 0 && st.rx_repeats == 1);
	ambeVoiceResetStats();
	ambeVoiceGetStats(&st);
	CHECK(memcmp(&st, &zero, sizeof st) == 0);
#endif
	ambeVoiceStop();
	printf(fails ? "ambeVoiceNoneTest: %d FAILED\n" : "ambeVoiceNoneTest: ok\n", fails);
	return fails != 0;
}
