// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Whether a host supplies the transmit audio now (a USRP session keyed the radio, docs/spec/usrp-adpcm.md 8). While it does,
// the radio runs only that transmission: the stream, the call stack and the transmitter, their housekeeping and the
// watchdog, trunking (a grant) and an emergency in progress, and the display once a second. The keypad (PTT and knob
// too), the ancillary services (APRS, satellite passes, DMR data) and the network services other than USRP wait for
// the unkey: none has a
// use while the host's stream is on the air, and on a radio whose stock codec takes most of each 20 ms frame their
// passes added up to the idle task missing the hang check.
#ifndef RADIO_HOST_TX_H
#define RADIO_HOST_TX_H

#include <stdbool.h>
#include "config.h"
#if CONFIG_NET_USRP
#include "usbaudio/audio_mux.h"
#endif

static inline bool radio_host_tx(void)
{
#if CONFIG_NET_USRP
	return audio_mux_host_transmits();
#else
	return false;
#endif
}

#endif
