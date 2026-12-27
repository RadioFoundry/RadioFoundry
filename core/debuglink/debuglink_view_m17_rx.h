// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The m17_rx section's text (debuglink_view_m17_rx.c), apart so a host test can size it at its widest values
#ifndef RFOUNDRY_DEBUGLINK_VIEW_M17_RX_H
#define RFOUNDRY_DEBUGLINK_VIEW_M17_RX_H

#include "config.h"

#if CONFIG_M17 && CONFIG_M17_VOICE
#include "debuglink/dl_fmt.h"
#include "m17/m17Voice.h"

// The keys for the latest call (m17v.last_*) and the totals (m17v.*), after m17v.fec_limit
void debuglink_m17_fec_text(dl_text_t *t, const m17_voice_fec_t *call, const m17_voice_fec_t *total);
#endif

#endif
