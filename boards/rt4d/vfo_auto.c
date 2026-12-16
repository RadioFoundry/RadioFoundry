// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D VFO modulation auto-detect controller and handoff state machine (Task 16a).
#include "vfo_auto.h"

#include <string.h>

#include "mode/mode_profile.h"

static void emit(uint32_t *mask, rt4d_vfo_auto_event_t *ev, uint32_t bits, uint8_t mode,
		 uint8_t sync_errors, uint32_t hz)
{
	*mask |= bits;
	if (ev != NULL) {
		ev->events |= bits;
		ev->mode = mode;
		ev->sync_errors = sync_errors;
		ev->hz = hz;
	}
}

static void clear_event(rt4d_vfo_auto_event_t *ev, uint32_t hz)
{
	if (ev == NULL) {
		return;
	}
	memset(ev, 0, sizeof(*ev));
	ev->hz = hz;
}

static uint32_t hold_ms(const rt4d_vfo_auto_t *a)
{
	return a->cfg.hold_ms != 0u ? a->cfg.hold_ms : RT4D_VFO_HOLD_MS_DEFAULT;
}

static uint32_t dwell_ms(const rt4d_vfo_auto_t *a)
{
	return a->cfg.dwell_ms != 0u ? a->cfg.dwell_ms : RT4D_VFO_AUTO_DWELL_MS_DEFAULT;
}

static uint32_t rate_hz(const rt4d_vfo_auto_t *a)
{
	return a->cfg.rate_hz == 2400u ? 2400u : RT4D_VFO_AUTO_RATE_DEFAULT;
}

static bool start_cal(rt4d_vfo_auto_t *a)
{
	return a->ops.start_cal_rx == NULL || a->ops.start_cal_rx(a->ctx);
}

static void stop_cal(rt4d_vfo_auto_t *a)
{
	if (a->ops.stop_cal_rx != NULL) {
		a->ops.stop_cal_rx(a->ctx);
	}
}

static void fm_listen(rt4d_vfo_auto_t *a, bool on)
{
	if (a->ops.fm_listen != NULL) {
		a->ops.fm_listen(on, a->ctx);
	}
}

static void leave_lock(rt4d_vfo_auto_t *a)
{
	switch (a->state) {
	case RT4D_VFO_AUTO_LOCK_DMR:
		if (a->ops.leave_dmr != NULL) {
			a->ops.leave_dmr(a->ctx);
		}
		break;
	case RT4D_VFO_AUTO_LOCK_P25:
	case RT4D_VFO_AUTO_LOCK_NXDN:
		if (a->ops.leave_digital != NULL) {
			a->ops.leave_digital(a->ctx);
		}
		break;
	default:
		break;
	}
}

static void begin_acquire(rt4d_vfo_auto_t *a, uint32_t now_ms)
{
	a->state = RT4D_VFO_AUTO_ACQUIRE;
	a->fm_fallback = false;
	a->tune_ms = now_ms;
	a->last_activity_ms = 0u;
	rt4d_vfo_detect_init_rate(&a->detect, hold_ms(a), rate_hz(a));
}

// Return to acquisition after the hold expires (handoff_fail false) or a failed DMR handoff (true).
static uint32_t rearm(rt4d_vfo_auto_t *a, uint32_t now_ms, rt4d_vfo_auto_event_t *ev,
		      bool handoff_fail)
{
	uint8_t old_mode = a->detect.mode;
	uint8_t old_errors = a->detect.sync_errors;
	uint8_t old_state = a->state;

	leave_lock(a);
	// The calibration stream is stopped while stock DMR owns the module; always restart it for auto-detect.
	// An extended mode (YSF/M17/D-STAR) was only detected on the running stream, so leave it running.
	if (old_state != RT4D_VFO_AUTO_DETECTED) {
		(void)start_cal(a);
	}
	begin_acquire(a, now_ms);
	fm_listen(a, false);
	uint32_t mask = 0u;
	uint8_t mode = handoff_fail ? RT4D_VFO_MODE_NONE : old_mode;
	emit(&mask, ev, handoff_fail ? RT4D_VFO_AUTO_EV_HANDOFF_FAIL : RT4D_VFO_AUTO_EV_REARM,
	     mode, handoff_fail ? 0u : old_errors, a->hz);
	return mask;
}

bool rt4d_vfo_auto_init(rt4d_vfo_auto_t *a, const rt4d_vfo_auto_ops_t *ops, void *ctx,
			const rt4d_vfo_auto_config_t *cfg)
{
	if (a == NULL || ops == NULL) {
		return false;
	}
	memset(a, 0, sizeof(*a));
	a->ops = *ops;
	a->ctx = ctx;
	if (cfg != NULL) {
		a->cfg = *cfg;
	}
	if (a->cfg.hold_ms == 0u) {
		a->cfg.hold_ms = RT4D_VFO_HOLD_MS_DEFAULT;
	}
	if (a->cfg.dwell_ms == 0u) {
		a->cfg.dwell_ms = RT4D_VFO_AUTO_DWELL_MS_DEFAULT;
	}
	a->cfg.rate_hz = a->cfg.rate_hz == 2400u ? 2400u : RT4D_VFO_AUTO_RATE_DEFAULT;
	a->cfg.profile = mode_profile_normalize(a->cfg.profile);
	a->profile = a->cfg.profile;
	a->state = RT4D_VFO_AUTO_ACQUIRE;
	rt4d_vfo_detect_init_rate(&a->detect, a->cfg.hold_ms, a->cfg.rate_hz);
	return true;
}

uint32_t rt4d_vfo_auto_tune(rt4d_vfo_auto_t *a, uint32_t hz, uint32_t now_ms,
			    rt4d_vfo_auto_event_t *ev)
{
	clear_event(ev, hz);
	if (a == NULL) {
		return 0u;
	}
	leave_lock(a);
	begin_acquire(a, now_ms);
	a->hz = hz;
	a->started = true;
	fm_listen(a, false);
	(void)start_cal(a);
	uint32_t mask = 0u;
	emit(&mask, ev, RT4D_VFO_AUTO_EV_RETUNE, RT4D_VFO_MODE_NONE, 0u, hz);
	return mask;
}

static uint32_t lock_event(uint8_t mode)
{
	switch (mode) {
	case RT4D_VFO_MODE_DMR:
		return RT4D_VFO_AUTO_EV_LOCK_DMR;
	case RT4D_VFO_MODE_P25:
		return RT4D_VFO_AUTO_EV_LOCK_P25;
	case RT4D_VFO_MODE_NXDN:
		return RT4D_VFO_AUTO_EV_LOCK_NXDN;
	default:
		return 0u;
	}
}

static uint32_t handoff_dmr(rt4d_vfo_auto_t *a, uint32_t now_ms, uint8_t errors,
			    rt4d_vfo_auto_event_t *ev)
{
	// Leave the calibration stream first so stock HF6853 DMR gets the module to itself.
	fm_listen(a, false);
	stop_cal(a);
	bool ok = a->ops.enter_dmr != NULL && a->ops.enter_dmr(a->hz, &a->cfg.dmr, a->ctx);
	if (!ok) {
		return rearm(a, now_ms, ev, true);
	}
	a->state = RT4D_VFO_AUTO_LOCK_DMR;
	a->fm_fallback = false;
	a->last_activity_ms = now_ms;
	uint32_t mask = 0u;
	emit(&mask, ev, RT4D_VFO_AUTO_EV_LOCK_DMR, RT4D_VFO_MODE_DMR, errors, a->hz);
	return mask;
}

static uint32_t handoff_air(rt4d_vfo_auto_t *a, uint32_t now_ms, uint8_t mode, uint8_t errors,
			    rt4d_vfo_auto_event_t *ev)
{
	bool ok;
	if (mode == RT4D_VFO_MODE_P25) {
		ok = a->ops.enter_p25 != NULL && a->ops.enter_p25(a->hz, rate_hz(a), a->ctx);
	} else {
		ok = a->ops.enter_nxdn != NULL && a->ops.enter_nxdn(a->hz, rate_hz(a), a->ctx);
	}
	if (!ok) {
		// The calibration stream is still running for P25/NXDN; drop the lock, mute FM and re-acquire.
		fm_listen(a, false);
		begin_acquire(a, now_ms);
		uint32_t mask = 0u;
		emit(&mask, ev, RT4D_VFO_AUTO_EV_HANDOFF_FAIL, RT4D_VFO_MODE_NONE, 0u, a->hz);
		return mask;
	}
	// P25/NXDN keep the symbol stream; only the analog FM audio path is switched off.
	fm_listen(a, false);
	a->state = mode == RT4D_VFO_MODE_P25 ? RT4D_VFO_AUTO_LOCK_P25 : RT4D_VFO_AUTO_LOCK_NXDN;
	a->fm_fallback = false;
	a->last_activity_ms = now_ms;
	uint32_t mask = 0u;
	emit(&mask, ev, lock_event(mode), mode, errors, a->hz);
	return mask;
}

uint32_t rt4d_vfo_auto_feed(rt4d_vfo_auto_t *a, const uint8_t *syms, uint16_t nsyms,
			    uint32_t now_ms, rt4d_vfo_auto_event_t *ev)
{
	clear_event(ev, a != NULL ? a->hz : 0u);
	if (a == NULL || syms == NULL || !a->started || a->state == RT4D_VFO_AUTO_LOCK_DMR) {
		return 0u;
	}
	rt4d_vfo_event_t dev;
	uint32_t dmask = rt4d_vfo_detect_feed(&a->detect, syms, nsyms, now_ms, &dev);
	if (dmask == 0u) {
		return 0u;
	}
	if ((dmask & RT4D_VFO_EV_LOCK) != 0u && a->state == RT4D_VFO_AUTO_ACQUIRE) {
		bool extended = dev.mode == RT4D_VFO_MODE_YSF || dev.mode == RT4D_VFO_MODE_M17 ||
				dev.mode == RT4D_VFO_MODE_DSTAR;
		bool allowed = extended ? mode_profile_allows_extended(a->profile) :
					  mode_profile_allows_baseline(a->profile);
		if (!allowed) {
			// This profile ignores that mode class: drop the candidate/lock and keep
			// listening. The dwell timer is untouched, so FM fallback still starts.
			rt4d_vfo_detect_reset(&a->detect);
			return 0u;
		}
		if (dev.mode == RT4D_VFO_MODE_DMR) {
			return handoff_dmr(a, now_ms, dev.sync_errors, ev);
		}
		if (dev.mode == RT4D_VFO_MODE_P25 || dev.mode == RT4D_VFO_MODE_NXDN) {
			return handoff_air(a, now_ms, dev.mode, dev.sync_errors, ev);
		}
		if (dev.mode == RT4D_VFO_MODE_YSF || dev.mode == RT4D_VFO_MODE_M17 ||
		    dev.mode == RT4D_VFO_MODE_DSTAR) {
			// Resident signature detector saw an extended mode. Do not load/swap anything here:
			// hold the detection for the UI prompt; the selected mode pack loads only on user OK.
			// Mute the analog FM path while the prompt is pending (no digital noise on the speaker).
			a->state = RT4D_VFO_AUTO_DETECTED;
			a->fm_fallback = false;
			fm_listen(a, false);
			a->last_activity_ms = now_ms;
			uint32_t mask = 0u;
			emit(&mask, ev, RT4D_VFO_AUTO_EV_DETECT, dev.mode, dev.sync_errors, a->hz);
			return mask;
		}
		return 0u;
	}
	if ((dmask & RT4D_VFO_EV_SYNC) != 0u && a->state != RT4D_VFO_AUTO_ACQUIRE) {
		// P25/NXDN/extended detection keep the symbol stream: a later sync refreshes the hold timer.
		a->last_activity_ms = now_ms;
		uint32_t mask = 0u;
		emit(&mask, ev, RT4D_VFO_AUTO_EV_SYNC, a->detect.mode, dev.sync_errors, a->hz);
		return mask;
	}
	return 0u;
}

uint32_t rt4d_vfo_auto_tick(rt4d_vfo_auto_t *a, uint32_t now_ms, rt4d_vfo_auto_event_t *ev)
{
	clear_event(ev, a != NULL ? a->hz : 0u);
	if (a == NULL || !a->started) {
		return 0u;
	}
	uint32_t mask = 0u;

	if (a->state == RT4D_VFO_AUTO_ACQUIRE) {
		if (!a->fm_fallback && (uint32_t)(now_ms - a->tune_ms) >= dwell_ms(a)) {
			a->fm_fallback = true;
			fm_listen(a, true);
			emit(&mask, ev, RT4D_VFO_AUTO_EV_FM_FALLBACK, RT4D_VFO_MODE_NONE, 0u, a->hz);
		}
		return mask;
	}
	if ((uint32_t)(now_ms - a->last_activity_ms) < hold_ms(a)) {
		return 0u;
	}
	return rearm(a, now_ms, ev, false);
}

uint32_t rt4d_vfo_auto_set_profile(rt4d_vfo_auto_t *a, uint8_t profile, uint32_t now_ms,
				   rt4d_vfo_auto_event_t *ev)
{
	clear_event(ev, a != NULL ? a->hz : 0u);
	if (a == NULL) {
		return 0u;
	}
	uint8_t next = mode_profile_normalize(profile);
	if (next == a->profile) {
		return 0u;
	}
	uint8_t old_state = a->state;
	uint8_t old_mode = a->detect.mode;
	uint8_t old_errors = a->detect.sync_errors;

	leave_lock(a);
	a->profile = next;
	a->cfg.profile = next;
	// Keep the calibration stream state consistent: only stock DMR stops it; P25/NXDN
	// and extended detection keep it running. A profile change mid-acquisition leaves
	// the already-running stream alone and just resets candidates/dwell.
	if (old_state == RT4D_VFO_AUTO_LOCK_DMR) {
		(void)start_cal(a);
	}
	begin_acquire(a, now_ms);
	if (a->started) {
		fm_listen(a, false);
	}
	uint32_t mask = 0u;
	emit(&mask, ev, RT4D_VFO_AUTO_EV_PROFILE, old_mode, old_errors, a->hz);
	return mask;
}

void rt4d_vfo_auto_activity(rt4d_vfo_auto_t *a, uint32_t now_ms)
{
	if (a != NULL && a->started && a->state != RT4D_VFO_AUTO_ACQUIRE) {
		a->last_activity_ms = now_ms;
	}
}

void rt4d_vfo_auto_stop(rt4d_vfo_auto_t *a)
{
	if (a == NULL || !a->started) {
		return;
	}
	leave_lock(a);
	stop_cal(a);
	begin_acquire(a, a->tune_ms);
	a->started = false;
}

rt4d_vfo_auto_state_t rt4d_vfo_auto_state(const rt4d_vfo_auto_t *a)
{
	return a == NULL ? RT4D_VFO_AUTO_ACQUIRE : (rt4d_vfo_auto_state_t)a->state;
}

rt4d_vfo_mode_t rt4d_vfo_auto_mode(const rt4d_vfo_auto_t *a)
{
	return a == NULL ? RT4D_VFO_MODE_NONE : rt4d_vfo_detect_mode(&a->detect);
}

bool rt4d_vfo_auto_locked(const rt4d_vfo_auto_t *a)
{
	return a != NULL && a->started && a->state != RT4D_VFO_AUTO_ACQUIRE;
}

bool rt4d_vfo_auto_fm_fallback(const rt4d_vfo_auto_t *a)
{
	return a != NULL && a->fm_fallback;
}

uint32_t rt4d_vfo_auto_hz(const rt4d_vfo_auto_t *a)
{
	return a == NULL ? 0u : a->hz;
}

uint8_t rt4d_vfo_auto_profile(const rt4d_vfo_auto_t *a)
{
	return a == NULL ? MODE_PROFILE_AUTO : a->profile;
}
