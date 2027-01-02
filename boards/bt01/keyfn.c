// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: what the keys do on the home screen (keyfn.h)
#include <stdio.h>
#include "hw.h"
#include "keys.h"
#include "link.h"
#include "settings.h"
#include "ui.h"
#include "keyfn.h"
#include "input/keyassign.h"
#include "console.h"

const char *const fn_name[FN_N] = {
	"Radio's", "None", "Main band", "Zone up", "Zone down", "Ch up", "Ch down", "Vol up", "Vol down", "Key lock",
	"Rotate", "Mute", "Backlight", "Bands view",
	"Monitor", "Power level", "Scan", "Emergency", "Call back", "Home zone", "Dual watch", "A/B", "Talk target",
	"Talkaround",
};
// Their numbers on the radio, and whether the radio wants a long press
static const uint8_t radio_fn[FN_N - FN_R_MONITOR][2] = {
	[FN_R_MONITOR - FN_R_MONITOR] = {KEYFN_MONITOR_TOGGLE, 0},
	[FN_R_POWER - FN_R_MONITOR] = {KEYFN_POWER, 0},
	[FN_R_SCAN - FN_R_MONITOR] = {KEYFN_SCAN, 0},
	[FN_R_EMERGENCY - FN_R_MONITOR] = {KEYFN_EMERGENCY, 1},
	[FN_R_CALL_BACK - FN_R_MONITOR] = {KEYFN_CALL_BACK, 0},
	[FN_R_HOME_ZONE - FN_R_MONITOR] = {KEYFN_HOME_ZONE, 0},
	[FN_R_DUAL - FN_R_MONITOR] = {KEYFN_DUAL_WATCH, 0},
	[FN_R_AB - FN_R_MONITOR] = {KEYFN_AB, 0},
	[FN_R_TARGET - FN_R_MONITOR] = {KEYFN_TALK_TARGET, 0},
	[FN_R_SPLIT - FN_R_MONITOR] = {KEYFN_SPLIT, 0},
};
const char *const pair_name[3] = {"Channel", "Zone", "Volume"};

#define REPEAT_AFTER_MS	600u
#define REPEAT_MS	250u
#define REPEAT_ZONE_MS	1800u	// a zone step waits for the radio
#define LOCK_HOLD_MS	1000u

static uint8_t rep_k, rep_pair;	// a pair key held: it repeats
static bool rep_up;
static uint32_t rep_ms;
static uint8_t pf_k;		// a P key held: its press length is decided at release (or at 3 s)
static uint32_t pf_ms;
static bool pf_done;
static uint32_t star_ms;
static bool muted;

// The radio's numbers for its side key functions (item 09), those the mic can do
static uint8_t from_radio(uint8_t n)
{
	switch (n) {
	case 17:
		return FN_BAND;		// Main Ch Switch
	case 44:
		return FN_ZONE_UP;
	case 45:
		return FN_ZONE_DN;
	default:
		return FN_NONE;		// 0 off, or one the mic can't do yet
	}
}

uint8_t keyfn_effective(uint8_t slot)
{
	uint8_t fn = slot < 9u ? S.pf[slot] : FN_NONE;
	if (fn != FN_DEFAULT) {
		return fn < FN_N ? fn : FN_NONE;
	}
	unsigned key = slot / 3u, len = slot % 3u;
	return len == 0u ? from_radio(L.side[key]) : len == 1u ? from_radio(L.side[3u + key]) : FN_NONE;
}

static void volume_step(bool up)
{
	uint8_t v = link_volume();	// the main band's in a dual watch (each band keeps its own)
	v = up ? (uint8_t)(v < 10u ? v + 1u : 10u) : (uint8_t)(v > 0u ? v - 1u : 0u);
	link_volume_set(v);
	link_levels();
	settings_changed();
	ui_volume(v);		// the overlay with its bricks
	con_log("volume %u", v);
}

void keyfn_run(uint8_t fn)
{
	con_trace(TR_KEYS, "function %s", fn < FN_N ? fn_name[fn] : "?");
	switch (fn) {
	case FN_BAND:
		link_band_set((uint8_t)(link_main_band() ^ 1u));
		break;
	case FN_ZONE_UP:
	case FN_ZONE_DN:
		link_zone_step(fn == FN_ZONE_UP);
		break;
	case FN_CH_UP:
	case FN_CH_DN:
		link_channel_step(fn == FN_CH_UP);
		break;
	case FN_VOL_UP:
	case FN_VOL_DN:
		volume_step(fn == FN_VOL_UP);
		break;
	case FN_LOCK:
		S.lock = !S.lock;
		settings_changed();
		ui_banner(S.lock ? "Keys locked" : "Keys unlocked", S.lock ? "Hold * for 1 s to unlock" : "", 2000u);
		break;
	case FN_ROTATE:
		ui_orient_next();
		break;
	case FN_MUTE:
		muted = !muted;
		link_mute(muted);
		ui_note(muted ? "Speaker muted" : "Speaker on");
		break;
	case FN_BACKLIGHT:
		ui_backlight_toggle();
		break;
	case FN_BANDS:
		S.bands = (uint8_t)((S.bands + 1u) % BANDS_N);
		settings_changed();
		ui_refresh();
		break;
	default:
		if (fn >= FN_R_MONITOR && fn < FN_N) {
			if (link_rf()) {
				link_radio_fn(radio_fn[fn - FN_R_MONITOR][0], radio_fn[fn - FN_R_MONITOR][1] != 0u);
				ui_note(fn_name[fn]);
			} else {
				ui_note("Radio can't");
			}
		}
		break;
	}
}

static void pair_step(uint8_t pair, bool up)
{
	if (pair == PAIR_VOLUME) {
		volume_step(up);
	} else if (pair == PAIR_ZONE) {
		link_zone_step(up);
	} else {
		link_channel_step(up);
	}
}

static int pf_index(uint8_t k)
{
	return k == K_P1 ? 0 : k == K_P2 ? 1 : k == K_P3 ? 2 : -1;
}

void keyfn_press(uint8_t k, bool held)
{
	uint8_t pair = 0xFFu;
	bool up = false;
	if (k == K_CHUP || k == K_CHDN) {
		pair = S.updn_vol ? PAIR_VOLUME : S.top_pair;	// a short power key press: the top pair sets the volume
		up = k == K_CHUP;
	} else if (k == K_UP || k == K_DOWN) {
		pair = S.front_pair;
		up = k == K_UP;
	}
	if (pair != 0xFFu) {
		pair_step(pair, up);
		if (held) {
			rep_k = k;
			rep_pair = pair;
			rep_up = up;
			rep_ms = ms_now + REPEAT_AFTER_MS;
		}
		return;
	}
	int p = pf_index(k);
	if (p >= 0) {
		if (held) {
			pf_k = k;		// decided at release, or at 3 s
			pf_ms = ms_now;
			pf_done = false;
		} else {
			keyfn_run(keyfn_effective((uint8_t)(3 * p)));	// a link key: a short press
		}
	}
}

void keyfn_poll(void)
{
	uint8_t h = keys_held();
	// a pair key held: the step again, after 600 ms, then every 250 ms (a zone every 1.8 s)
	if (rep_k != 0u) {
		if (h != rep_k) {
			rep_k = 0;
		} else if ((int32_t)(ms_now - rep_ms) >= 0) {
			pair_step(rep_pair, rep_up);
			rep_ms = ms_now + (rep_pair == PAIR_ZONE ? REPEAT_ZONE_MS : REPEAT_MS);
		}
	}
	// a P key: short at release before 1.5 s, long at release before 3 s, extra long at 3 s. With nothing on the
	// extra long press, a hold past 3 s is still the long press (at 3 s: no waiting for the release)
	if (pf_k != 0u) {
		int p = pf_index(pf_k);
		uint32_t t = ms_now - pf_ms;
		if (h != pf_k) {
			if (!pf_done) {
				keyfn_run(keyfn_effective((uint8_t)(3 * p + (t < LONG_MS ? 0 : 1))));
			}
			pf_k = 0;
		} else if (!pf_done && t >= EXTRA_MS) {
			uint8_t fn = keyfn_effective((uint8_t)(3 * p + 2));
			keyfn_run(fn != FN_NONE ? fn : keyfn_effective((uint8_t)(3 * p + 1)));
			pf_done = true;
		}
	}
	// * held 1 s: the keys locked or unlocked (the only key that works while they are locked, with PTT)
	// (timed from the press itself, keyfn_star_down: a tap can never count as a hold)
	if (h != K_STAR) {
		star_ms = 0;
	} else if (star_ms > 1u && ms_now - star_ms >= LOCK_HOLD_MS) {
		con_trace(TR_KEYS, "* held %lu ms", (unsigned long)(ms_now - star_ms));
		keyfn_run(FN_LOCK);
		star_ms = 1u;	// once per hold
	}
}

void keyfn_star_down(void)
{
	star_ms = MS_STAMP();
}
