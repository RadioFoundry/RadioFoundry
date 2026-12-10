// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 DMR modem glue between radio_gd77.c (RF side, mode changes) and dmr_gd77.c (HR_C6000 interrupts, the shared
// slot engine, the deferred event task), plus its counters for the diagnostics page (docs/spec/hardware-gd77.md 5.3).
#ifndef DMR_GD77_H
#define DMR_GD77_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"
#include "modem/hrc_common/hrc.h"

// A timeslot interrupt closer than this to the one before is the same slot boundary (both edges of the line)
#define GD77_SLOT_MIN_US	5000u

// Pure: whether a timeslot interrupt at now_us starts a new slot, given the last accepted one (0 = none yet)
static inline bool gd77_slot_edge_new(uint32_t now_us, uint32_t last_us, bool have_last)
{
	return !have_last || (uint32_t)(now_us - last_us) >= GD77_SLOT_MIN_US;
}

typedef struct {
	bool active;		// the HR_C6000 is in DMR and its interrupts are on
	bool stack_attached;	// gd77_dmr.start() has given a callback
	uint32_t slot_ints, slot_dups, sys_ints, rftx_ints, rfrx_ints;
	uint32_t ticks, rx_voice, rx_data, rx_crc_err, tx_bursts;
	uint32_t rf_skipped, rf_unarmed;
	uint32_t voice_errors;	// voice port transfers that timed out
} gd77_dmr_stats_t;

void gd77_dmr_stats(gd77_dmr_stats_t *out);

#if CONFIG_DMR
#include "modem/hrc_common/hrc6000_dmr.h"
void gd77_dmr_engine_stats(hrc6000_dmr_stats_t *out);	// the shared engine's own counters, for the diagnostics page
#endif

#if CONFIG_DMR
void gd77_dmr_board_init(hrc_t *modem);	// once, from the radio init: pins, voice port, interrupts, task
void gd77_dmr_enter(void);	// the HR_C6000 has just been put in DMR: engine on, interrupts on
void gd77_dmr_leave(void);	// leaving DMR: transmission dropped, interrupts off, engine off
void gd77_dmr_rx_restart(void);	// new channel in DMR
// True after our transmission when the last burst switch put the RF back to receive. rx() for the same DMR channel
// then skips its retune: the other side's reply (a confirmed data response) comes in the next frame, 30 ms after our
// last burst, and a retune then misses it. It stays true for a second rx() and is cleared by the next burst, a new
// channel (gd77_dmr_rx_restart) and entering or leaving DMR, as in the shared glues
bool gd77_dmr_rf_on_rx(void);
// The chip while a receive through its FM copy holds it (a session without the correlator, the sample tap): it is in FM
// mode then, where the I2S stream doesn't reach its line out (audio_gd77.c). NULL otherwise
hrc_t *gd77_copy_chip(void);
bool gd77_dmr_tx_active(void);	// the engine's slot state says a transmission is in progress
void gd77_dmr_tx_drop(void);	// abort a transmission now
// The voice port (V_SPI) as the HR_C6000 driver's hrc_bus_t.voice
bool gd77_vspi_xfer(void *ctx, bool write, uint8_t *buf, uint8_t len);
#if CONFIG_FM_FLAT
// The discriminator's samples (hal_audio_tap_t fm_rx_flat_*), the board in DMR: radio_gd77.c gd77_flat_rx starts and
// stops them, the radio task reads
bool gd77_tap_start(void);
uint16_t gd77_tap_read(int16_t *buf, uint16_t max);
void gd77_tap_stop(void);
// Sample halves (32 ms) taken since the start, dropped for a late reader, and restarts of a copy that stopped
void gd77_tap_stats(uint32_t *halves, uint32_t *overruns, uint32_t *restarts);
#endif
#else
static inline void gd77_dmr_board_init(hrc_t *modem) { (void)modem; }
static inline void gd77_dmr_enter(void) {}
static inline void gd77_dmr_leave(void) {}
static inline void gd77_dmr_rx_restart(void) {}
static inline bool gd77_dmr_rf_on_rx(void) { return false; }
static inline hrc_t *gd77_copy_chip(void) { return NULL; }
static inline bool gd77_dmr_tx_active(void) { return false; }
static inline void gd77_dmr_tx_drop(void) {}
#endif

// --- dmr_gd77.c -> radio_gd77.c (from the modem interrupts: never blocks, never uses the task-level AT1846S driver) ---

// Per-burst RF switch: tx = the AT1846S to transmit on the armed frequency, the TX path and the drive up; else the
// drive down, the TX path off and the receiver back. False when it couldn't be done now (bus busy, not armed)
bool gd77_rf_dmr_switch(bool tx);
// From the timeslot interrupt: retry a back-to-receive switch that was skipped
void gd77_rf_dmr_service(void);
// Whether the PA drive is up for a DMR burst now
bool gd77_rf_dmr_keyed(void);
void gd77_rf_dmr_counters(uint32_t *skipped, uint32_t *unarmed);

#endif
