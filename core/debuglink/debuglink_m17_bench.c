// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "debuglink_m17_bench.h"
#if CONFIG_DEBUGLINK && CONFIG_M17_VOICE
#include "FreeRTOS.h"
#include "task.h"
#include "debuglink/dl_frame.h"
#include "dsp/miclimit.h"
#include "hal_time.h"
#include "m17/m17_bench.h"
#include "m17/m17Voice.h"
#include "radio/radio.h"
#include "radio/mic_gain.h"

// The bench sleeps a tick between its codec calls (m17_bench.c): about 120 ms more than its codec time
#define BENCH_WAIT_MS 6000u

_Static_assert(AUDIO_BLOCK_SAMPLES == C2FX_FRAME_LEN, "one PCM block must hold one decoded frame");

static enum { IDLE, ARMED, RUNNING, DONE, NO_MEMORY, CANCELED } phase;
static m17_bench_result_t last;

static __attribute__((noinline)) uint8_t ready(void)
{
	radio_view_t view;

	radio_get_view(&view);
	if (!(view.m17.flags & RADIO_M17_ON))
		return DL_ST_REFUSED;
	return (view.m17.flags & RADIO_M17_VOICE_MEM) ? DL_ST_OK : DL_ST_UNAVAILABLE;
}

uint8_t debuglink_m17_bench_run(void)
{
	uint8_t status = ready();

	if (status != DL_ST_OK)
		return status;
	taskENTER_CRITICAL();
	if (phase != IDLE) {
		taskEXIT_CRITICAL();
		return DL_ST_BUSY;
	}
	phase = ARMED;
	taskEXIT_CRITICAL();

	uint32_t start = hal_millis();
	for (;;) {
		bool expired = hal_millis() - start >= BENCH_WAIT_MS;

		taskENTER_CRITICAL();
		if (phase == DONE || phase == NO_MEMORY) {
			status = phase == DONE ? DL_ST_OK : DL_ST_UNAVAILABLE;
			phase = IDLE;
			taskEXIT_CRITICAL();
			return status;
		}
		if (expired) {
			phase = phase == RUNNING ? CANCELED : IDLE;
			taskEXIT_CRITICAL();
			return DL_ST_REFUSED;
		}
		taskEXIT_CRITICAL();
		hal_delay_ms(10);
	}
}

bool debuglink_m17_bench_armed(void)
{
	taskENTER_CRITICAL();
	bool armed = phase == ARMED;
	taskEXIT_CRITICAL();
	return armed;
}

bool debuglink_m17_bench_audio(void *dec, void *enc, void *scratch, int16_t pcm[AUDIO_BLOCK_SAMPLES])
{
	taskENTER_CRITICAL();
	if (phase != ARMED) {
		taskEXIT_CRITICAL();
		return false;
	}
	phase = RUNNING;
	taskEXIT_CRITICAL();

	m17_bench_result_t result;
	bool ran = m17_bench_run(dec, enc, scratch, pcm, &result);

	taskENTER_CRITICAL();
	if (phase == CANCELED) {
		phase = IDLE;
	} else if (!ran) {
		phase = NO_MEMORY;
	} else {
		last = result;
		phase = DONE;
	}
	taskEXIT_CRITICAL();
	return ran;
}

void debuglink_m17_bench_view(dl_text_t *t)
{
	taskENTER_CRITICAL();
	m17_bench_result_t result = last;
	taskEXIT_CRITICAL();
	dl_text(t, "c2.dec_cycles=%u\nc2.dec_crc=0x%08x\nc2.audio_free=%u\nc2.scratch=%u\nc2.dec_bytes=%u\nc2.enc=%u\n"
		   "c2.dec_mean=%u\nc2.prof_total=%u\nc2.probe_cycles=%u\nc2.cos_cycles=%u\nc2.cos_calls=%u\n"
		   "c2.exp2_cycles=%u\nc2.exp2_calls=%u\nc2.log2_cycles=%u\nc2.log2_calls=%u\n"
		   "c2.rfft_cycles=%u\nc2.rfft_calls=%u\nc2.irfft_cycles=%u\nc2.irfft_calls=%u\n",
		(unsigned)result.dec_cycles, (unsigned)result.dec_crc, (unsigned)result.audio_free,
		(unsigned)C2FX_SCRATCH_BYTES, (unsigned)C2FX_DEC_BYTES,
#ifdef C2FX_NO_ENCODER
		0u,
#else
		1u,
#endif
		(unsigned)result.dec_mean,
		(unsigned)result.prof_total, (unsigned)result.probe_cycles, (unsigned)result.cos_cycles,
		(unsigned)result.cos_calls, (unsigned)result.exp2_cycles, (unsigned)result.exp2_calls,
		(unsigned)result.log2_cycles, (unsigned)result.log2_calls, (unsigned)result.rfft_cycles,
		(unsigned)result.rfft_calls, (unsigned)result.irfft_cycles, (unsigned)result.irfft_calls);
}

void debuglink_m17_cal_view(dl_text_t *t)
{
	m17_voice_counts_t counts;
	taskENTER_CRITICAL();
	unsigned loop_cycles = last.loop_cycles;
	unsigned dec_nosched = last.dec_nosched;
	unsigned dec_masked = last.dec_masked;
	unsigned enc_cycles = last.enc_cycles, enc_mean = last.enc_mean;
	unsigned enc_hi = last.enc_frame_hi, enc_lo = last.enc_frame_lo;
	taskEXIT_CRITICAL();
	m17VoiceGetCounts(&counts);
	dl_text(t, "c2.loop_cycles=%u\nc2.dec_nosched=%u\nc2.dec_masked=%u\n"
		"c2.enc_cycles=%u\nc2.enc_mean=%u\nc2.enc_frame=%08x%08x\n",
		loop_cycles, dec_nosched, dec_masked, enc_cycles, enc_mean, enc_hi, enc_lo);
	dl_text(t, "m17v.tx_encoded=%u\nm17v.tx_dropped=%u\nm17v.tx_underruns=%u\n",
		(unsigned)counts.tx_encoded, (unsigned)counts.tx_dropped, (unsigned)counts.tx_underruns);
	// The latest transmission's mic, as DMR's voice.tx_mic_*: raw peak (before the high-pass), the encoder's peak
	// after the gain, and the limiter's lowest gain (- before a transmission)
	dl_text(t, "m17v.tx_mic_peak=%u\nm17v.tx_enc_peak=%u\n", (unsigned)counts.tx_mic_peak,
		(unsigned)counts.tx_enc_peak);
	// The gain on the mic PCM now (as DMR's voice.mic_pcm_db): the limiter's lowest gain reads against it
	dl_text(t, "m17v.mic_pcm_db=%d\n", radio_mic_pcm_db());
	if (counts.tx_mic_low_q8 != 0)
		dl_text(t, "m17v.tx_mic_low_db=%d\n", miclimit_q8_db(counts.tx_mic_low_q8));
	else
		dl_text(t, "m17v.tx_mic_low_db=-\n");
	// The speech level (raw, AC only: the loudest 30 % of 100 ms windows, dBFS), the offset under it, and the
	// key-up blocks held silent with their largest sample (m17Voice.h)
	if (counts.tx_mic_windows != 0)
		dl_text(t, "m17v.tx_mic_rms_db=%d\n", (int)counts.tx_mic_rms_db);
	else
		dl_text(t, "m17v.tx_mic_rms_db=-\n");
	dl_text(t, "m17v.tx_mic_windows=%u\nm17v.tx_mic_dc=%d\nm17v.tx_mic_held=%u\nm17v.tx_mic_hold_peak=%u\n"
		"m17v.tx_mic_muted=%u\n", (unsigned)counts.tx_mic_windows, (int)counts.tx_mic_dc, (unsigned)counts.tx_mic_held,
		(unsigned)counts.tx_mic_hold_peak, (unsigned)counts.tx_mic_muted);
}
#endif
