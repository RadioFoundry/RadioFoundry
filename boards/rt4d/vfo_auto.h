// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D VFO modulation auto-detect controller (Task 16a). Wraps the host-tested sync detector with the
// handoff/re-arm state machine and hardware-callback seam: keep the patched HF6853 calibration RX stream
// running while in VFO, auto-enter stock DMR on a DMR lock, keep the stream and start P25/NXDN on their
// locks, hold the detected mode for the re-arm timeout after activity, return to auto-detect, and fall
// back to analog FM after a dwell with no digital lock. No RTOS/board calls in this file.
#ifndef RFOUNDRY_RT4D_VFO_AUTO_H
#define RFOUNDRY_RT4D_VFO_AUTO_H

#include <stdbool.h>
#include <stdint.h>

#include "vfo_detect.h"

#define RT4D_VFO_AUTO_DWELL_MS_DEFAULT	2000u	// no digital sync -> FM analog fallback
#define RT4D_VFO_AUTO_RATE_DEFAULT	4800u	// DMR / P25 / NXDN96 symbol rate

// DMR channel hint used if the lock path has not decoded CC/slot/TG from the
// air interface yet. Zero fields mean "board default".
typedef struct {
	uint8_t cc;
	uint8_t slot;		// 1 or 2 (0 = default)
	uint16_t talkgroup;
} rt4d_vfo_dmr_hint_t;

typedef struct {
	// Configure/start the HF6853 calibration RX symbol stream (B5 opt 6/BE).
	bool (*start_cal_rx)(void *ctx);
	// Leave the calibration RX stream before entering stock HF6853 DMR.
	void (*stop_cal_rx)(void *ctx);
	// Enter the stock HF6853 DMR path with the VFO frequency and channel hint.
	bool (*enter_dmr)(uint32_t rx_hz, const rt4d_vfo_dmr_hint_t *hint, void *ctx);
	void (*leave_dmr)(void *ctx);
	// Start the P25 Phase 1 / NXDN engine on the still-running symbol stream.
	bool (*enter_p25)(uint32_t rx_hz, uint32_t rate_hz, void *ctx);
	bool (*enter_nxdn)(uint32_t rx_hz, uint32_t rate_hz, void *ctx);
	// Leave P25/NXDN and return to the VFO/analog path.
	void (*leave_digital)(void *ctx);
	// Analog FM receive audio/path on/off. Off while listening for digital sync.
	void (*fm_listen)(bool on, void *ctx);
} rt4d_vfo_auto_ops_t;

typedef struct {
	uint32_t hold_ms;	// 0 = RT4D_VFO_HOLD_MS_DEFAULT (10 s)
	uint32_t dwell_ms;	// 0 = RT4D_VFO_AUTO_DWELL_MS_DEFAULT
	uint32_t rate_hz;	// 0/4800 = DMR/P25/NXDN96; 2400 = NXDN48
	uint8_t profile;	// mode_profile_t: AUTO (0), RADIO1 (baseline), RADIO2 (extended)
	rt4d_vfo_dmr_hint_t dmr;
} rt4d_vfo_auto_config_t;

#define RT4D_VFO_AUTO_EV_FM_FALLBACK	0x01u	// no digital sync for dwell; analog FM online
#define RT4D_VFO_AUTO_EV_LOCK_DMR	0x02u
#define RT4D_VFO_AUTO_EV_LOCK_P25	0x04u
#define RT4D_VFO_AUTO_EV_LOCK_NXDN	0x08u
#define RT4D_VFO_AUTO_EV_SYNC		0x10u	// kept an active P25/NXDN lock alive
#define RT4D_VFO_AUTO_EV_REARM		0x20u	// hold expired; returned to auto-detect
#define RT4D_VFO_AUTO_EV_RETUNE		0x40u	// manual retune reset lock/candidates
#define RT4D_VFO_AUTO_EV_HANDOFF_FAIL	0x80u	// board handoff failed; back to acquire
#define RT4D_VFO_AUTO_EV_DETECT	0x100u	// resident detector identified YSF/M17/D-STAR; no pack handoff
#define RT4D_VFO_AUTO_EV_PROFILE	0x200u	// Radio 1 / Radio 2 / Auto profile changed; lock released, re-acquiring

typedef struct {
	uint32_t events;	// RT4D_VFO_AUTO_EV_*
	uint8_t mode;		// rt4d_vfo_mode_t locked (or re-armed from)
	uint8_t sync_errors;
	uint32_t hz;
} rt4d_vfo_auto_event_t;

typedef enum {
	RT4D_VFO_AUTO_ACQUIRE = 0,
	RT4D_VFO_AUTO_LOCK_DMR,
	RT4D_VFO_AUTO_LOCK_P25,
	RT4D_VFO_AUTO_LOCK_NXDN,
	RT4D_VFO_AUTO_DETECTED,		// YSF/M17/D-STAR identified; prompt for an optional mode pack, no swap
} rt4d_vfo_auto_state_t;

typedef struct {
	rt4d_vfo_auto_ops_t ops;
	void *ctx;
	rt4d_vfo_detect_t detect;
	rt4d_vfo_auto_config_t cfg;
	uint32_t hz;
	uint32_t tune_ms;
	uint32_t last_activity_ms;
	uint8_t state;		// rt4d_vfo_auto_state_t
	uint8_t profile;	// mode_profile_t (current, normalized)
	bool fm_fallback;
	bool started;
} rt4d_vfo_auto_t;

// Init the controller and detector. The caller starts it with rt4d_vfo_auto_tune().
bool rt4d_vfo_auto_init(rt4d_vfo_auto_t *a, const rt4d_vfo_auto_ops_t *ops, void *ctx,
			const rt4d_vfo_auto_config_t *cfg);
// Manual retune/VFO change: leave any digital lock, reset detector candidates and
// restart acquisition at hz immediately (FM fallback dwell restarts).
uint32_t rt4d_vfo_auto_tune(rt4d_vfo_auto_t *a, uint32_t hz, uint32_t now_ms,
			    rt4d_vfo_auto_event_t *ev);
// Feed one packed hard-dibit symbol chunk (36 bytes = 144 symbols; NXDN48 may use 18).
// Returns the RT4D_VFO_AUTO_EV_* mask and fills ev if non-NULL.
uint32_t rt4d_vfo_auto_feed(rt4d_vfo_auto_t *a, const uint8_t *syms, uint16_t nsyms,
			    uint32_t now_ms, rt4d_vfo_auto_event_t *ev);
// Tick for dwell fallback and re-arm hold. Call periodically from the radio task.
uint32_t rt4d_vfo_auto_tick(rt4d_vfo_auto_t *a, uint32_t now_ms, rt4d_vfo_auto_event_t *ev);
// Report call/carrier activity while a digital lock is active (e.g. stock DMR
// call start/end) so the hold timer restarts.
void rt4d_vfo_auto_activity(rt4d_vfo_auto_t *a, uint32_t now_ms);
// Change the Radio mode profile (mode_profile_t: AUTO, RADIO1 baseline, RADIO2 extended).
// If it changed, leaves any current lock/detection safely, restarts acquisition with the
// new allowed mode class, and emits RT4D_VFO_AUTO_EV_PROFILE. Returns 0 for an invalid
// profile value (normalized to AUTO) that equals the current one, or when unchanged.
uint32_t rt4d_vfo_auto_set_profile(rt4d_vfo_auto_t *a, uint8_t profile, uint32_t now_ms,
				   rt4d_vfo_auto_event_t *ev);
// Leave any lock and stop the calibration stream; returns analog FM to the caller.
void rt4d_vfo_auto_stop(rt4d_vfo_auto_t *a);

rt4d_vfo_auto_state_t rt4d_vfo_auto_state(const rt4d_vfo_auto_t *a);
rt4d_vfo_mode_t rt4d_vfo_auto_mode(const rt4d_vfo_auto_t *a);
bool rt4d_vfo_auto_locked(const rt4d_vfo_auto_t *a);
bool rt4d_vfo_auto_fm_fallback(const rt4d_vfo_auto_t *a);
uint32_t rt4d_vfo_auto_hz(const rt4d_vfo_auto_t *a);
uint8_t rt4d_vfo_auto_profile(const rt4d_vfo_auto_t *a);

#endif
