// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT10 DMR: the HR_C7000's modem on the shared glue (platform/hrc7000/dmr_glue.c) with the FD6818 as the RF front end
// (docs/spec/hardware-rt10.md 7.1). The modem's 4FSK goes on the reference oscillator (its MOD1 output is the TCXO's
// control voltage, 4.1), and every burst runs the whole RF key-up and key-down of the analog transmitter, keyed from
// the modem's RF TX interrupt by the shared RF-burst task (platform/hrc7000/dmr_rfburst.c); the sequences are
// rt10_burst_on / rt10_burst_off in radio_rt10.c.
//
// Compiled only with CONFIG_DMR.
#include "rt10.h"
#include "dmr_rt10.h"
#include "config.h"
#include "platform.h"

#if CONFIG_DMR
#include "dmr_glue.h"
#include "dmr_rfburst.h"
#include "audio_pcm.h"

#define C7_PHASE_OUT		0x128u		// RO: largest / smallest 14-bit AF phase seen (modem-hrc7000.md 2.1)

// The modem's receive mode word on this radio (hardware-rt10.md 7.1), with the TX
// symbol mapping not inverted (bit 7 clear). make RT10_DMR_RF_MODE=0x... replaces it on the bench
#ifndef RT10_DMR_RF_MODE
#define RT10_DMR_RF_MODE	0x034C9860u
#endif

static hrc7000_t *modem;

// DMR transmit keys the whole RF per burst on the shared RF-burst task (dmr_rfburst.c), which keys the PA too
static const hrc_rfburst_board_t rf_board = { .on = rt10_burst_on, .off = rt10_burst_off };

#if CONFIG_AIR
// The receive copy through this radio's RF chip: flat to about 2.2 kHz, and to 3.2 kHz with this measured inverse
// (hardware-rt10.md 7.3)
static const int16_t copy_eq[8] = { -971, 2339, -6191, 25629, -8920, 3921, -842, -156 };
const hal_baseband_t rt10_copy = HRC_BASEBAND(3200u, copy_eq, 8, 3);
#endif

// air_verified_*: P25 and NXDN at both rates, YSF, and P25 Phase 2 receive checked on air (hardware-rt10.md 7.3)
static const hrc_dmr_board_t dmr_board = {
	.burst = &rf_board, .tx_end = rt10_dmr_tx_end,
	.air_verified_rx = (1u << AIR_PROFILE_P25) | (1u << AIR_PROFILE_NXDN48) | (1u << AIR_PROFILE_NXDN96) |
			   (1u << AIR_PROFILE_YSF) | (1u << AIR_PROFILE_P25P2),
	.air_verified_tx = (1u << AIR_PROFILE_P25) | (1u << AIR_PROFILE_NXDN48) | (1u << AIR_PROFILE_NXDN96) |
			   (1u << AIR_PROFILE_YSF),
#if CONFIG_AIR
	.copy = &rt10_copy,
#endif
};

// The speaker source for the modem's PCM (audio_pcm.c): the ring (prompt FIFO) on, or off. The modem's FM audio path
// isn't used on this radio (the FD6818 demodulates FM), so it stays off
static void speaker_pcm(bool on)
{
	// beep.c repeats the call every block: write only the changes
	static int8_t last = -1;
	if (last == (int8_t)on) {
		return;
	}
	last = (int8_t)on;
	uint32_t s = hrc_irq_save();	// the AUDIO_CONTROL shadow is shared with the audio task
	hrc7000_audio_bits(modem, 0, C7_AUDIO_FM_PLAY);
	hrc_audio_pcm_ring(modem, on);	// held off while the DMR engine transmits (audio_pcm.c)
	hrc_irq_restore(s);
	rt10_speaker_pcm(on);
}

void rt10_dmr_init(hrc7000_t *m, hrc_board_t *hb)
{
	modem = m;	// attached and powered on by the radio init
	hb->dmr = &dmr_board;
	hb->speaker_pcm = speaker_pcm;
}

void rt10_dmr_enter(uint32_t mod_bias)
{
	hrc7000_dmr_enter(modem, mod_bias, RT10_DMR_MIC_DB);
	hrc7000_wr(modem, C7_RF_MODE, RT10_DMR_RF_MODE);
	hrc_dmr_enter();
}

void rt10_dmr_leave(void)
{
	hrc_dmr_leave();
	hrc7000_fm_idle(modem);
}

uint32_t rt10_dmr_phase(void)
{
	return hrc7000_rd(modem, C7_PHASE_OUT);
}
#endif	// CONFIG_DMR
