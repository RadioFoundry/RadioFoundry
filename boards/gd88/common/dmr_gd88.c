// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-88 DMR, either SoC: the HR_C7000's modem on the shared glue (platform/hrc7000/dmr_glue.c) with the main RF chip
// as the RF front end, the scheme of hardware-db25d.md 4.
//
// Transmit only with GD88_DMR_TX=1 (gd88_rf.h: A with GD88_TX, B as A's second transmitter); without it tx() refuses
// in DMR mode and the glue's RF hooks do nothing.
// With it the modem's 4FSK goes on the reference oscillator, and every burst runs the whole TX sequence of the analog
// transmitter on the shared RF-burst task (platform/hrc7000/dmr_rfburst.c), keyed from the modem's RF TX interrupt
// (3.1 ms ahead of the burst) and ended at its RF RX interrupt plus the page's TX-off delay.
#include "gd88_rf.h"
#include "config.h"
#include "platform.h"
#include "fm_rx_audio.h"

#if CONFIG_DMR
#define MIC_GAIN_DB		GD88_MIC_GAIN_DB
#define C7_PHASE_OUT		0x128u	// RO: largest / smallest 14-bit AF phase seen (modem-hrc7000.md 2.1)

// The modem's receive mode word of hardware-db25d.md 4.5 (the same modem library and RF scheme): AF receive with
// averaging, AF gain 0x4C, RX IQ inverted (high-side LO: gd88_dmr_lo_side), dynamic sync threshold, dual receive
// channels, two-point TX.
// GD88_DMR_RF_MODE=0x... replaces it on the bench. Receive works with it on the radio (voice and data decode).
// TODO(gd88): unknown, needs a radio: its transmit half on the GD-88 (DMR transmit works on the radio with it)
#ifndef GD88_DMR_RF_MODE
#define GD88_DMR_RF_MODE	0x034C9860u
#endif
// A BK4819 main chip's AF DAC gain in DMR (0x48 bits 3:0): the modem's input level, whatever the speaker volume. 9 makes
// up the 6 dB BK4819_BW_DMR leaves out after the demodulator (4 with it): 8 lost a carrier 2.5 kHz low, 12 clips the
// modem's ADC. make GD88_DMR_AF_GAIN=N replaces it. An FD6818 keeps its digital set's own gain
#ifndef GD88_DMR_AF_GAIN
#define GD88_DMR_AF_GAIN	9u
#endif

static hrc7000_t *modem;
static const superhet_main_t *rf;	// the main chip, bound by the radio init

#if GD88_DMR_TX
static const hrc_rfburst_board_t rf_board = {
	.on = gd88_burst_on, .off = gd88_burst_off, .off_ahead_us = GD88_DMR_OFF_AHEAD_US,
};
#endif

#if CONFIG_AIR
// The receive copy through this radio's RF chip: flat to about 2.7 kHz, and to 3.2 kHz with this measured inverse
static const int16_t copy_eq[8] = { -670, 2117, -7779, 29690, -8398, 2015, -404, -186 };
const hal_baseband_t gd88_copy = HRC_BASEBAND(3250u, copy_eq, 8, 3);
#endif

// air_verified_*: P25 conventional and NXDN at both rates checked both ways; YSF and P25 Phase 2 keep the verified
// state upstream's single flag gave them
static const hrc_dmr_board_t dmr_board = {
#if GD88_DMR_TX
	.burst = &rf_board, .tx_end = gd88_dmr_tx_end,
	.air_verified_rx = (1u << AIR_PROFILE_P25) | (1u << AIR_PROFILE_NXDN48) | (1u << AIR_PROFILE_NXDN96) |
			   (1u << AIR_PROFILE_YSF) | (1u << AIR_PROFILE_P25P2),
	.air_verified_tx = (1u << AIR_PROFILE_P25) | (1u << AIR_PROFILE_NXDN48) | (1u << AIR_PROFILE_NXDN96) |
			   (1u << AIR_PROFILE_YSF),
#endif
#if CONFIG_AIR
	.copy = &gd88_copy,
#endif
};

// The speaker source for the modem's PCM (audio_pcm.c): the ring (prompt FIFO) on, or off. The modem's FM playback (the
// speaker while APRS listens) stops for the ring and radio_gd88.c's gd88_speaker_pcm() restarts it after. The modem's
// line out reaches the speaker amplifier with PTC18 low (radio_gd88.c speaker_pins())
static void speaker_pcm(bool on)
{
	// beep.c repeats the call every block: rewriting AUDIO_CONTROL 50 times a second made its tones scratchy
	static int8_t last = -1;
	if (last == (int8_t)on) {
		return;
	}
	last = (int8_t)on;
	uint32_t s = hrc_irq_save();	// the AUDIO_CONTROL shadow is shared with the audio task
	if (on) {
		hrc7000_audio_bits(modem, 0, C7_AUDIO_FM_PLAY);
	}
	// Held off while the DMR engine transmits (audio_pcm.c). Set here directly, the gate's reopening applied its own
	// (never set) state: ring play off with the amplifier on, a hum after a DMR over
	hrc_audio_pcm_ring(modem, on);
	hrc_irq_restore(s);
	gd88_speaker_pcm(on);	// the amplifier and its source: the squelch path never opens for DMR voice
}

void gd88_dmr_init(const superhet_main_t *main_chip, hrc7000_t *m)
{
	rf = main_chip;
	modem = m;	// attached and powered on by the radio init (modem-hrc7000.md 4 steps 4-32)
	hrc_dmr_board_init(modem, &dmr_board);
	hrc_audio_pcm_attach(modem, speaker_pcm);
	hrc_audio_pcm_on_sound(gd88_path_sound);
	hrc_fm_rx_attach(modem);
}

void gd88_dmr_enter(uint32_t rx_hz)
{
	rf->ops->idle(rf->chip);
	rf->ops->dmr_enter(rf->chip, GD88_DMR_AF_GAIN);
	hrc7000_dmr_enter(modem, hrc7000_mod_bias_dc(gd88_cal_tx_center(), gd88_cal_mod(rx_hz)), MIC_GAIN_DB);
	hrc7000_wr(modem, C7_RF_MODE, GD88_DMR_RF_MODE);	// it only acts in DMR
	hrc_dmr_enter();
}

#define RF_MODE_RX_INVERT	(1u << 15)

// The word's bit 15 is for a high-side LO. An AT1141 LO runs low-side from 400 to 440 MHz, which turns the spectrum
// the other way round: the side is set per channel
void gd88_dmr_lo_side(bool high)
{
	uint32_t m = hrc7000_rd(modem, C7_RF_MODE);
	hrc7000_wr(modem, C7_RF_MODE, high ? (m | RF_MODE_RX_INVERT) : (m & ~RF_MODE_RX_INVERT));
}

void gd88_dmr_leave(void)
{
	hrc_dmr_leave();
	hrc7000_fm_idle(modem);
	rf->ops->idle(rf->chip);
	rf->ops->dmr_leave(rf->chip);
}

uint32_t gd88_dmr_phase(void)
{
	return hrc7000_rd(modem, C7_PHASE_OUT);
}

bool gd88_dmr_ring_play(void)
{
	return modem != NULL && (modem->audio_ctl & C7_AUDIO_RING_PLAY) != 0;
}

#if GD88_DMR_TX
#define RF_MODE_TX_INVERT	(1u << 7)	// RF_MODE rf_transiq_mode: the symbol-to-deviation mapping inverted
// RF_MODE bit 7 clear, as in hardware-db25d.md (hardware-dm32.md's value has it set). GD88_DMR_TX_INVERT=1 sets it,
// to try the other 4FSK polarity on the bench
#ifndef GD88_DMR_TX_INVERT
#define GD88_DMR_TX_INVERT	0
#endif

void gd88_dmr_tx_arm(void)
{
	uint32_t m = hrc7000_rd(modem, C7_RF_MODE);
	hrc7000_wr(modem, C7_RF_MODE, GD88_DMR_TX_INVERT ? (m | RF_MODE_TX_INVERT) : (m & ~RF_MODE_TX_INVERT));
	hrc_rfburst_arm();
}
#endif	// GD88_DMR_TX

#endif	// CONFIG_DMR
