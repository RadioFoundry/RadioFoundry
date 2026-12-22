// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DMR emergency (dmr_emergency.h, docs/spec/dmr-emergency.md)
#include <string.h>
#include "config.h"
#include "dmr/dmr_emergency.h"

#if CONFIG_DMR_EMERGENCY
#include "dmr/dmrData.h"
#include "dmr/dmrDataService.h"

static void (*lock_fn)(void);
static void (*unlock_fn)(void);

static void lock(void)
{
	if (lock_fn != NULL) {
		lock_fn();
	}
}

static void unlock(void)
{
	if (unlock_fn != NULL) {
		unlock_fn();
	}
}

// Radio task state
static dmr_emergency_settings_t set;
static uint32_t set_serial;
static uint8_t state;			// dmr_emergency_state_t
static uint32_t hot_mic_until;
static bool hot_mic;
static bool mic_skip;		// mic off asked during the alarm: no hot mic after it
static uint32_t target_id;
static bool target_private;
static uint32_t cfg_serial;
static bool tone_due;
static uint32_t last_call_src, last_call_at;	// the last emergency call reported (src, its start)
#define RECENT_SOURCES 8
static struct {
	uint32_t src, at_ms;
} recent[RECENT_SOURCES];
static uint8_t recent_count;
static dmr_emergency_stats_t stats;

// Shared with the API (under the lock)
static dmr_emergency_alert_t alert;
static volatile uint32_t serial;
static volatile uint8_t shown_state;
static volatile uint8_t result;

// Requests from other tasks
static struct {
	bool start : 1, cancel : 1, dismiss : 1, settings : 1, mic_off : 1;	// one byte: all under the lock
	dmr_emergency_settings_t set;
} mbox;

static void clamp(dmr_emergency_settings_t *s)
{
	if (s->mode > DMR_EMERGENCY_MODE_CALL) {
		s->mode = DMR_EMERGENCY_MODE_ALARM_CALL;
	}
	if (s->dst > 0xFFFFFFu) {
		s->dst = 0;
	}
	if (s->alarm_tries == 0 || s->alarm_tries > DMR_EMERGENCY_TRIES_MAX) {
		s->alarm_tries = DMR_EMERGENCY_TRIES_DEFAULT;
	}
	if (s->hot_mic_s > DMR_EMERGENCY_HOT_MIC_MAX_S) {
		s->hot_mic_s = DMR_EMERGENCY_HOT_MIC_MAX_S;
	}
}

static void set_state(uint8_t st)
{
	if (st == state) {
		return;
	}
	bool was = dmr_emergency_in_progress();
	state = st;
	shown_state = st;
	if (dmr_emergency_in_progress() != was) {
		cfg_serial++;
	}
	serial++;
}

void dmr_emergency_init(const dmr_emergency_settings_t *s)
{
	if (s != NULL) {
		set = *s;
	} else {
		dmr_emergency_settings_default(&set);
	}
	clamp(&set);
	set_serial++;
	state = DMR_EMERGENCY_IDLE;
	shown_state = state;
	result = DMR_EM_RESULT_NONE;
	hot_mic = false;
	tone_due = false;
	recent_count = 0;
	cfg_serial++;
	lock();
	memset(&mbox, 0, sizeof(mbox));
	memset(&alert, 0, sizeof(alert));
	unlock();
	serial++;
}

void dmr_emergency_set_lock(void (*l)(void), void (*u)(void))
{
	lock_fn = l;
	unlock_fn = u;
}

bool dmr_emergency_in_progress(void)
{
	return state == DMR_EMERGENCY_ALARM || state == DMR_EMERGENCY_HOT_MIC || state == DMR_EMERGENCY_ACTIVE;
}

void dmr_emergency_target(uint32_t *id, bool *private_call)
{
	*id = target_id;
	*private_call = target_private;
}

uint32_t dmr_emergency_config_serial(void)
{
	return cfg_serial;
}

bool dmr_emergency_hot_mic(void)
{
	return hot_mic;
}

bool dmr_emergency_take_tone(void)
{
	bool t = tone_due;
	tone_due = false;
	return t;
}

static void stop(void)
{
	dmrDataServiceEmergencyAlarmCancel();
	result = DMR_EM_RESULT_CANCELED;
	hot_mic = false;
	set_state(DMR_EMERGENCY_IDLE);
}

// After the alarm (or straight away for a call): the hot mic, or just the emergency mode for the user's own PTT
static void begin_call(uint32_t now_ms)
{
	if (set.mode == DMR_EMERGENCY_MODE_ALARM) {
		set_state(DMR_EMERGENCY_ACTIVE);
		return;
	}
	if (set.hot_mic_s == 0 || mic_skip) {
		set_state(DMR_EMERGENCY_ACTIVE);
		return;
	}
	hot_mic = true;
	hot_mic_until = now_ms + (uint32_t)set.hot_mic_s * 1000u;
	stats.hot_mic_keyed++;
	set_state(DMR_EMERGENCY_HOT_MIC);
}

// The emergency key: the target from the settings or the channel, then the alarm or the call
static void start(uint32_t now_ms, const dmr_emergency_channel_t *ch)
{
	stats.started++;
	mic_skip = false;
	uint32_t id = set.dst != 0 ? set.dst : ch->talk_id;
	bool priv = set.dst != 0 ? set.dst_private : ch->talk_private;
	if (!ch->can_transmit || id == 0) {
		stats.failed++;
		result = DMR_EM_RESULT_FAILED;
		set_state(DMR_EMERGENCY_FAILED);
		return;
	}
	if (id != target_id || priv != target_private) {
		target_id = id;
		target_private = priv;
		cfg_serial++;
	}
	if (set.mode != DMR_EMERGENCY_MODE_CALL) {
		if (!dmrDataServiceEmergencyAlarm(id, !priv, set.etsi_fid ? DMR_FID_ETSI : DMR_FID_MOTOROLA, set.alarm_tries)) {
			stats.failed++;
			result = DMR_EM_RESULT_FAILED;
			set_state(DMR_EMERGENCY_FAILED);
			return;
		}
		stats.alarms_started++;
		set_state(DMR_EMERGENCY_ALARM);
		return;
	}
	begin_call(now_ms);
	result = DMR_EM_RESULT_ON;
}

void dmr_emergency_tick(uint32_t now_ms, const dmr_emergency_channel_t *ch)
{
	bool do_start, do_cancel, do_dismiss, do_set, do_mic_off;
	dmr_emergency_settings_t ns;

	lock();
	do_start = mbox.start;
	do_cancel = mbox.cancel;
	do_dismiss = mbox.dismiss;
	do_set = mbox.settings;
	do_mic_off = mbox.mic_off;
	ns = mbox.set;
	mbox.start = mbox.cancel = mbox.dismiss = mbox.settings = mbox.mic_off = false;
	if (do_dismiss && alert.active) {
		alert.active = false;
		alert.pending = 0;
		serial++;
	}
	unlock();

	if (do_set) {
		clamp(&ns);
		set = ns;
		set_serial++;
	}
	if (do_cancel) {
		stop();
	}
	if (do_start && !dmr_emergency_in_progress()) {
		start(now_ms, ch);
	}
	// Mic off: the hot mic ends now (or never starts after the alarm); the radio stays in emergency
	if (do_mic_off && state == DMR_EMERGENCY_ALARM) {
		mic_skip = true;
	} else if (do_mic_off && state == DMR_EMERGENCY_HOT_MIC) {
		hot_mic = false;
		set_state(DMR_EMERGENCY_ACTIVE);
	}

	switch (state) {
	case DMR_EMERGENCY_ALARM:
		if (dmrDataServiceEmergencyAlarmSent())
			result = DMR_EM_RESULT_SENT;
		if (!dmrDataServiceEmergencyAlarmBusy()) {
			if (result != DMR_EM_RESULT_SENT)
				result = DMR_EM_RESULT_FAILED;
			begin_call(now_ms);	// all tries out (or the channel went: the call then fails like PTT would)
		}
		break;
	case DMR_EMERGENCY_HOT_MIC:
		if ((int32_t)(now_ms - hot_mic_until) >= 0 || !ch->can_transmit) {
			hot_mic = false;
			set_state(DMR_EMERGENCY_ACTIVE);
		}
		break;
	default:
		break;
	}
	// A dst of 0 follows the channel while in emergency (the user changed channel)
	if (dmr_emergency_in_progress() && set.dst == 0 &&
	    (ch->talk_id != target_id || ch->talk_private != target_private) && ch->talk_id != 0) {
		target_id = ch->talk_id;
		target_private = ch->talk_private;
		cfg_serial++;
	}
}

void dmr_emergency_heard(uint8_t kind, uint32_t src, uint32_t dst, bool group, uint32_t now_ms)
{
	if (kind != DMR_EMERGENCY_ALERT_ALARM && kind != DMR_EMERGENCY_ALERT_CALL) {
		return;
	}
	// The same call reported again (the radio core publishes every change of a call)
	if (kind == DMR_EMERGENCY_ALERT_CALL && src == last_call_src && now_ms == last_call_at) {
		return;
	}
	if (kind == DMR_EMERGENCY_ALERT_CALL) {
		last_call_src = src;
		last_call_at = now_ms;
	}
	unsigned i, oldest = 0;
	for (i = 0; i < recent_count; i++) {
		if (recent[i].src == src) {
			break;
		}
		if (now_ms - recent[i].at_ms > now_ms - recent[oldest].at_ms) {
			oldest = i;
		}
	}
	bool same = i < recent_count && now_ms - recent[i].at_ms < DMR_EMERGENCY_REALERT_MS;
	// shortcut: more than eight active sources can evict a live entry, grow if that overlap is common
	if (i == RECENT_SOURCES) {
		i = oldest;
	} else if (i == recent_count) {
		recent_count++;
	}
	recent[i].src = src;
	recent[i].at_ms = now_ms;

	lock();
	if (same) {
		if (alert.src == src) {
			alert.at_ms = now_ms;
			if (kind == DMR_EMERGENCY_ALERT_CALL) {
				alert.kind = kind;	// the voice is what the user hears now
			}
		}
		unlock();
		return;
	}
	alert.serial++;
	alert.kind = kind;
	alert.src = src;
	alert.dst = dst;
	alert.group = group;
	alert.at_ms = now_ms;
	alert.active = true;
	if (alert.pending < 255) {
		alert.pending++;
	}
	unlock();
	serial++;
	stats.alerts++;
	if (kind == DMR_EMERGENCY_ALERT_ALARM) {
		stats.alerts_alarm++;
	} else {
		stats.alerts_call++;
	}
	if (set.rx_tone) {
		tone_due = true;
		stats.tones++;
	}
}

void dmr_emergency_get_settings_now(dmr_emergency_settings_t *out)
{
	*out = set;
}

uint32_t dmr_emergency_settings_serial(void)
{
	return set_serial;
}

// --- Any task ---

bool dmr_emergency_start(void)
{
	bool ok;
	lock();
	ok = !mbox.start && !dmr_emergency_in_progress();
	if (ok) {
		result = DMR_EM_RESULT_WAITING;
		mbox.start = true;
		mbox.cancel = false;
	}
	unlock();
	return ok;
}

void dmr_emergency_cancel(void)
{
	lock();
	mbox.cancel = true;
	mbox.start = false;
	unlock();
}

void dmr_emergency_mic_off(void)
{
	lock();
	mbox.mic_off = true;
	unlock();
}

void dmr_emergency_dismiss(void)
{
	lock();
	mbox.dismiss = true;
	unlock();
}

dmr_emergency_state_t dmr_emergency_state(void)
{
	return (dmr_emergency_state_t)shown_state;
}

dmr_emergency_result_t dmr_emergency_result(void)
{
	return (dmr_emergency_result_t)result;
}

bool dmr_emergency_alert(dmr_emergency_alert_t *out)
{
	lock();
	*out = alert;
	unlock();
	return out->active;
}

uint32_t dmr_emergency_serial(void)
{
	return serial;
}

void dmr_emergency_get_settings(dmr_emergency_settings_t *out)
{
	lock();
	*out = mbox.settings ? mbox.set : set;
	unlock();
}

void dmr_emergency_set_settings(const dmr_emergency_settings_t *in)
{
	lock();
	mbox.set = *in;
	mbox.settings = true;
	unlock();
}

void dmr_emergency_get_stats(dmr_emergency_stats_t *out)
{
	*out = stats;
}

void dmr_emergency_reset_stats(void)
{
	memset(&stats, 0, sizeof(stats));
}

#endif
