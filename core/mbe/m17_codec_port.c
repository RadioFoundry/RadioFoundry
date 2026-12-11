// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// External DSP hooks declared in c2fx_dsp.h. Keep the MBE build independent of c2fx headers.
#include "mbe_dsp.h"
#include "config.h"
#if CONFIG_M17_VOICE && CONFIG_DEBUGLINK
#include "m17_codec_port.h"
#include "hal_time.h"
#endif

_Static_assert(2 * MBE_FFT_N == 512, "c2fx requires a 512-point real FFT");

#if CONFIG_M17_VOICE && CONFIG_DEBUGLINK
volatile bool m17_codec_port_profile;
uint32_t m17_codec_port_cycles[M17_CODEC_HOOK_COUNT];
uint32_t m17_codec_port_calls[M17_CODEC_HOOK_COUNT];

void m17_codec_port_profile_reset(void)
{
	for (unsigned i = 0; i < M17_CODEC_HOOK_COUNT; i++) {
		m17_codec_port_cycles[i] = 0;
		m17_codec_port_calls[i] = 0;
	}
}
#endif

int32_t c2fx_cos(uint32_t phase)
{
#if CONFIG_M17_VOICE && CONFIG_DEBUGLINK
	if (m17_codec_port_profile) {
		uint32_t start = hal_cycles();
		int32_t ret = mbe_cos_i(phase);

		m17_codec_port_cycles[M17_CODEC_HOOK_COS] += hal_cycles() - start;
		m17_codec_port_calls[M17_CODEC_HOOK_COS]++;
		return ret;
	}
#endif
	return mbe_cos_i(phase);
}

int32_t c2fx_exp2_q11(int32_t x)
{
#if CONFIG_M17_VOICE && CONFIG_DEBUGLINK
	if (m17_codec_port_profile) {
		uint32_t start = hal_cycles();
		int32_t ret = mbe_exp2_q11(x);

		m17_codec_port_cycles[M17_CODEC_HOOK_EXP2] += hal_cycles() - start;
		m17_codec_port_calls[M17_CODEC_HOOK_EXP2]++;
		return ret;
	}
#endif
	return mbe_exp2_q11(x);
}

int32_t c2fx_log2_q11(uint32_t x)
{
#if CONFIG_M17_VOICE && CONFIG_DEBUGLINK
	if (m17_codec_port_profile) {
		uint32_t start = hal_cycles();
		int32_t ret = mbe_log2_q11(x);

		m17_codec_port_cycles[M17_CODEC_HOOK_LOG2] += hal_cycles() - start;
		m17_codec_port_calls[M17_CODEC_HOOK_LOG2]++;
		return ret;
	}
#endif
	return mbe_log2_q11(x);
}

void c2fx_rfft512(int32_t *buf)
{
#if CONFIG_M17_VOICE && CONFIG_DEBUGLINK
	if (m17_codec_port_profile) {
		uint32_t start = hal_cycles();

		mbe_rfft(buf);
		m17_codec_port_cycles[M17_CODEC_HOOK_RFFT] += hal_cycles() - start;
		m17_codec_port_calls[M17_CODEC_HOOK_RFFT]++;
		return;
	}
#endif
	mbe_rfft(buf);
}

void c2fx_irfft512(int32_t *buf)
{
#if CONFIG_M17_VOICE && CONFIG_DEBUGLINK
	if (m17_codec_port_profile) {
		uint32_t start = hal_cycles();

		mbe_irfft(buf);
		m17_codec_port_cycles[M17_CODEC_HOOK_IRFFT] += hal_cycles() - start;
		m17_codec_port_calls[M17_CODEC_HOOK_IRFFT]++;
		return;
	}
#endif
	mbe_irfft(buf);
}