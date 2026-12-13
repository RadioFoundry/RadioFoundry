// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DM-1702 PCM audio: the shared I2S3 stream to the HR_C6000's built-in codec (platform/stm32f4/hrc/i2s_pcm.c). The
// wiring is the shared driver's: the HR_C6000 drives CK (PC10) and WS (PA15), SPI3 receives on PC12, I2S3ext sends on
// PC11, Philips standard, 16-bit data in 32-bit channels, 8 kHz. This radio's clock idles low, unlike the boards whose
// chip set-up leaves it high.
//
// The core plays beeps and key tones through it (CONFIG_BEEP). The chip also takes tones as PCM written into its prompt
// FIFO over the control bus, but the I2S stream is the one DMR voice will need, so the beeps share it. The speaker
// routing is the radio's (radio_dm1702.c), which combines it with the FM squelch.
#include "dm1702.h"
#include "config.h"

#if CONFIG_DMR	// the shared I2S driver is built with DMR
#include "hrc/i2s_pcm.h"
#if CONFIG_AUDIO_PROBE
#include <string.h>
#include "hal_audio_tap.h"
#if CONFIG_APRS_AFSK
#include "hrc_afsk/hrc_afsk.h"
#endif

static int16_t probe_raw[2 * AUDIO_BLOCK_SAMPLES];	// the last block as received, left / right interleaved

static void probe_copy(const int16_t *lr)
{
	memcpy(probe_raw, lr, sizeof probe_raw);
}
#endif

static const stm32_i2s_pcm_cfg_t i2s_cfg = {
	.ckpol = false,	// clock idle low
#if CONFIG_AUDIO_PROBE
	.raw_block = probe_copy,
#endif
	// While the FM copy holds the chip (NXDN receive) it is in FM mode, where I2S doesn't reach the line out: the speaker
	// blocks go through its prompt FIFO, at the volume's gain (radio_dm1702.c c6000_gain)
	.prompt_fifo = true,
	// The feeder and its ring only while the FIFO runs: DMR's soft combiner needs that heap
	.prompt_fifo_free = true,
};

// The route to the driver too: the prompt FIFO carries the speaker blocks only while it is on
static void speaker_pcm(bool on)
{
	stm32_i2s_pcm_speaker(on);
	dm1702_speaker_pcm(on);
}

static bool start(audio_block_cb_t cb, void *ctx)
{
	return stm32_i2s_pcm_start(&i2s_cfg, cb, ctx);
}

const hal_audio_t dm1702_audio = {
	.start = start,
	.stop = stm32_i2s_pcm_stop,
	.speaker_pcm = speaker_pcm,
	// The amplifier unmutes 20 ms after its power: a beep's stream leads with silence that long and a margin
	.speaker_lead_ms = 40,
	.stream_stats = stm32_i2s_pcm_stream_stats,
	.spk_pending = stm32_i2s_pcm_spk_pending,
};

#if DM1702_MIC_PCM
// VOX's level (power_dm1702.c): the shared driver's meter on the mic PCM
uint8_t dm1702_mic_level(void)
{
	return stm32_i2s_pcm_mic_level(&i2s_cfg);
}

void dm1702_mic_stats(uint8_t *level, uint16_t *peak, uint32_t *halves, bool *on)
{
	stm32_i2s_pcm_mic_stats(level, peak, halves, on);
}
#endif

#if CONFIG_AUDIO_PROBE
// The audio probe's view of the path (debuglink.md, audio probe): what the codec sends the MCU on I2S, and the
// HR_C6000's registers. No FM taps: nothing of FM receive reaches the MCU on this radio
static bool probe_last_block(int16_t *left, int16_t *right, uint32_t *count)
{
	if (!stm32_i2s_pcm_running()) {
		return false;
	}
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		left[i] = probe_raw[2 * i];
		right[i] = probe_raw[2 * i + 1];
	}
	stm32_i2s_pcm_stats_t st;
	stm32_i2s_pcm_stats(&st);
	*count = st.blocks;
	return true;
}

#define PROBE_PAGE_BUS	0x0Fu	// not a chip page: the configuration clock's half period in 10 ns (bench)
#define PROBE_PAGE_TWIST	0x0Eu	// not a chip page: the AFSK's lower tone in % of the higher (bench)

static bool probe_reg(uint8_t page, uint8_t reg, uint8_t *val, bool write)
{
#if CONFIG_APRS_AFSK && DM1702_TX
	if (page == PROBE_PAGE_TWIST) {
		*val = stm32_hrc_afsk_twist(*val, write);
		return true;
	}
#endif
	if (page == PROBE_PAGE_BUS) {
		*val = (uint8_t)(dm1702_c6000_half_ns(write ? (uint16_t)(*val * 10u) : 0u) / 10u);
		return true;
	}
	uint32_t v = *val;
	bool ok = dm1702_c6000_reg(page, reg, &v, write);
	*val = (uint8_t)v;
	return ok;
}

const hal_audio_tap_t dm1702_audio_tap = {
	.caps = AUDIO_TAP_DMR,
	.modem_reg = probe_reg,
	.modem_burst = dm1702_c6000_burst,
	.modem_ram = dm1702_c6000_ram,
	.last_block = probe_last_block,
};
#endif
#endif
