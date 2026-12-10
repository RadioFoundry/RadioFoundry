// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 audio taps (hal_audio_tap.h): the discriminator's samples for a data modem of the core (D-STAR), from the
// HR_C6000's FM receive RAM (dmr_gd77.c, docs/spec/modem-hrc6000.md 10.6). Receive only: no path from the MCU's samples
// to the modulator is known on this radio
#include "gd77.h"
#include "config.h"

#if CONFIG_FM_FLAT
#include "dmr_gd77.h"
#include "modem/hrc_common/hrc6000_air.h"

static bool flat_start(void)
{
	return gd77_flat_rx(true);
}

static void flat_stop(void)
{
	(void)gd77_flat_rx(false);
}

const hal_audio_tap_t gd77_audio_tap = {
	.caps = AUDIO_TAP_FM_RX_RAW,
	.fm_rx_flat_rate_hz = HRC6000_AIR_COPY_HZ,
	.fm_rx_flat_start = flat_start,
	.fm_rx_flat_read = gd77_tap_read,
	.fm_rx_flat_stop = flat_stop,
};
#endif
