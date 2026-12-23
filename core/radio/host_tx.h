// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Whether the host-transmit holds are on: a host supplies the transmit audio now (a USRP session keyed the radio,
// docs/spec/usrp-adpcm.md 8) over a UART host port (USRP_ADPCM). While it does, the radio runs only that transmission:
// the stream, the call stack and the transmitter, their housekeeping and the watchdog, trunking (a grant) and an
// emergency in progress, the power key or switch (read outside the keypad scan, hal_power_t.switch_off: switching off
// ends the transmission), and the display once a second. The keypad (PTT and knob too), the ancillary services (APRS,
// satellite passes, DMR data) and the network services other than USRP wait for the unkey: none has a use while the
// host's stream is on the air, and on a radio whose stock codec takes most of each 20 ms frame their passes added up to
// the idle task missing the hang check, and on 115200 baud any other traffic delays the stream. Over USB neither holds,
// so nothing waits.
#ifndef RADIO_HOST_TX_H
#define RADIO_HOST_TX_H

#include <stdbool.h>
#include "config.h"
#if USRP_ADPCM
#include "usbaudio/audio_mux.h"
#endif

static inline bool radio_host_tx(void)
{
#if USRP_ADPCM
	return audio_mux_host_transmits();
#else
	return false;
#endif
}

#endif
