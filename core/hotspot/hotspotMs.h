// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * Hotspot MS mode: an MS on a repeater, both timeslots (MMDVM_CONFIG_MS). Every DMR burst heard on either slot goes
 * up as DMR_DATA1/2, gaps as DMR_LOST1/2; host frames go out on their slot, in order, through the modem's MS
 * outbound path (hal_dmr_modem_t.ms_begin ...), which keeps the key-up for the whole session. A modem without that
 * path does not support the mode: SET_CONFIG NAKs it with reason 2. Without a recent BS-synced burst, BS_Dwn_Act
 * wakes the repeater first. Nothing here calls the RTOS or the board.
 */

#ifndef RFOUNDRY_HOTSPOTMS_H
#define RFOUNDRY_HOTSPOTMS_H

#include <stdbool.h>
#include <stdint.h>
#include "hal_dmr_modem.h"

#define HOTSPOT_MS_LC_BYTES	9
// Host frames held while the repeater wakes or the modem is out of sync. The pool shares the standard data list's
// buffer in hotspot.c, so it adds no RAM; 40 frames cover the wake retries and one voice superframe.
#define HOTSPOT_MS_SW_DEPTH	40

// One host frame waiting for its slot. The 8-bit seq orders the two slots' queues; the pool is far below 128.
typedef struct {
	dmr_tx_burst_t b;
	uint8_t lc[HOTSPOT_MS_LC_BYTES];
	uint8_t seq;
	bool has_lc;
} hotspotMsItem_t;

// After hotspot_init() and mmdvm_init(); storage is hotspot_ms_storage()
void hotspot_ms_init(hotspotMsItem_t *storage);
// The host queue buffer the standard hotspot data path and hotspot MS mode share (one runs at a time)
hotspotMsItem_t *hotspot_ms_storage(void);

#endif
