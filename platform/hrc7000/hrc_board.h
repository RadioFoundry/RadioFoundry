// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A board's HR_C7000 platform services in one attach: the DMR glue, the speaker PCM, the FM receive copy and APRS.
// Every board makes this one call, so none leaves a service out
#ifndef HRC_BOARD_H
#define HRC_BOARD_H

#include <stdbool.h>
#include "modem/hrc7000/hrc7000.h"
#include "dmr_glue.h"
#include "hrc_afsk.h"

typedef struct {
	const hrc_dmr_board_t *dmr;	// the DMR glue's hooks (dmr_glue.h); unused without CONFIG_DMR
	void (*speaker_pcm)(bool on);	// the speaker's source for the modem's PCM (audio_pcm.h)
	void (*on_sound)(bool on);	// optional: PCM sound starts and stops (hrc_audio_pcm_on_sound)
	// APRS (hrc_afsk.h): the transmit and listen routes and the host tap's level. A board without APRS transmit gives
	// only .listen; NULL: no APRS
	const hrc_afsk_board_t *aprs;
} hrc_board_t;

// After hrc7000_power_on_init(). Keeps pointers to the hooks, not to the hrc_board_t
void hrc_board_attach(hrc7000_t *modem, const hrc_board_t *board);

#endif
