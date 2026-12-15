// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D VFO modulation auto-detect (required Task 16). This file is the
// host-testable first stage: scan the patched HF6853 hard-dibit stream for DMR
// sync words, require a second sync at a legal TDMA slot spacing to confirm a
// lock (false-lock rejection), and hold the lock for a re-arm timeout after
// the last sync before returning to auto-detect. No RTOS or board calls.
#ifndef RFOUNDRY_RT4D_VFO_DETECT_H
#define RFOUNDRY_RT4D_VFO_DETECT_H

#include <stdbool.h>
#include <stdint.h>

#define RT4D_VFO_HOLD_MS_DEFAULT	10000u
#define RT4D_VFO_DMR_SYNC_SYMS		24u	// 48 bits = 24 dibits
#define RT4D_VFO_DMR_SYNC_ERRORS	4u	// bit errors accepted on a sync word
#define RT4D_VFO_SYNC_SPACING_A		144u	// 30 ms slot
#define RT4D_VFO_SYNC_SPACING_B		288u	// 60 ms TDMA frame / same slot
#define RT4D_VFO_SYNC_SPACING_TOL	2u	// symbols

typedef enum {
	RT4D_VFO_MODE_NONE = 0,
	RT4D_VFO_MODE_DMR = 1,
} rt4d_vfo_mode_t;

#define RT4D_VFO_EV_LOCK	0x01u	// a mode lock was just confirmed
#define RT4D_VFO_EV_SYNC	0x02u	// a sync kept an existing lock alive
#define RT4D_VFO_EV_REARM	0x04u	// hold expired; returned to auto-detect

typedef struct {
	uint64_t reg;			// last 24 dibit symbols, newest in bits 1-0
	uint32_t sym_pos;		// symbols seen since init/reset
	uint32_t last_sync_ms;		// time the last DMR sync was seen
	uint32_t hold_ms;		// re-arm hold after last sync
	uint8_t symbols;		// valid symbols shifted into reg (saturates at 24)
	uint8_t mode;			// rt4d_vfo_mode_t while locked, else NONE
	uint8_t sync_errors;		// errors of the last accepted sync
	bool cand_valid;		// one sync seen, waiting for confirmation
	uint32_t cand_pos;		// symbol position of that sync's end
	uint8_t cand_errors;
} rt4d_vfo_detect_t;

typedef struct {
	uint32_t events;		// RT4D_VFO_EV_*
	uint8_t mode;			// mode locked, synced or just re-armed from
	uint8_t sync_errors;		// errors of the sync that caused the event
} rt4d_vfo_event_t;

// Init with hold timeout (0 uses RT4D_VFO_HOLD_MS_DEFAULT). No lock.
void rt4d_vfo_detect_init(rt4d_vfo_detect_t *d, uint32_t hold_ms);
// Manual retune/channel change: forget lock/candidate/history immediately.
void rt4d_vfo_detect_reset(rt4d_vfo_detect_t *d);
// Feed packed hard dibits (four symbols per byte, first symbol in bits 7-6).
// Returns the same mask written to ev (or 0); ev may be NULL.
uint32_t rt4d_vfo_detect_feed(rt4d_vfo_detect_t *d, const uint8_t *syms, uint16_t nsyms,
			      uint32_t now_ms, rt4d_vfo_event_t *ev);
// Call periodically for the re-arm timeout. Returns the event mask (0 or
// RT4D_VFO_EV_REARM); ev may be NULL.
uint32_t rt4d_vfo_detect_tick(rt4d_vfo_detect_t *d, uint32_t now_ms, rt4d_vfo_event_t *ev);
rt4d_vfo_mode_t rt4d_vfo_detect_mode(const rt4d_vfo_detect_t *d);
bool rt4d_vfo_detect_locked(const rt4d_vfo_detect_t *d);

#endif
