// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 ChrisVDev
#ifndef RADIO_DIAG_H
#define RADIO_DIAG_H

#include "radio/radio.h"

#if CONFIG_ADAPTIVE_SQL && (CONFIG_DIAG || CONFIG_DEBUGLINK)
static inline bool radio_diag_fm_squelch(const radio_view_t *v)
{
	return v->sql_diag_valid && v->ch.mode == RADIO_MODE_FM && !v->am && !v->bcast &&
		!v->hotspot && !v->aprs_tx && !v->rx_sleeping && v->scan == 0 &&
		(v->state == RS_IDLE || v->state == RS_RX);
}
#endif

#endif
