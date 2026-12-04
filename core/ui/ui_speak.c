// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// What the UI has the radio say (ui_speak.h)
#include "config.h"
#include "ui_speak.h"
#include "ui_svc.h"
#include "i18n.h"

const char *ui_speak_why_not(bool on)
{
	if (!CONFIG_VOICE_PROMPTS) {
		return TR(WHY_VOICE_PROMPTS_NOT_IN_BUILD, "Voice prompts: not in this build");
	}
	if (!ui_svc_voice_ready()) {
		return TR(WHY_VOICE_PROMPTS_NO_PACK, "Voice prompts: no phrase pack loaded");
	}
	if (on && ui_svc_setting_get(UI_SET_VOICE_PROMPTS) == 0) {
		return TR(WHY_VOICE_PROMPTS_OFF, "Voice prompts are off");
	}
	return NULL;
}

#if CONFIG_VOICE_PROMPTS
#include <string.h>
#include "board.h"
#include "radio/vprompt.h"

#define MAX	VPROMPT_SENTENCE_MAX

// "channel 12", or in the VFO its frequency
static uint8_t put_channel(uint8_t *s, uint8_t n, const radio_view_t *v)
{
	if (v->vfo) {
		n = vprompt_put_mhz(s, n, MAX, v->ch.rx_hz);
		return vprompt_put(s, n, MAX, VP_MEGAHERTZ);
	}
	n = vprompt_put(s, n, MAX, VP_CHANNEL);
	return vprompt_put_digits(s, n, MAX, (uint32_t)v->zone_pos + 1u);
}

// A power label as the board names it: "5W", "2.5W", "500mW", "Low", "High"; nothing for any other
static uint8_t put_power(uint8_t *s, uint8_t n, const char *label)
{
	const char *p = label;
	uint32_t whole = 0, frac = 0;
	bool digits = false, point = false;
	for (; (*p >= '0' && *p <= '9') || *p == '.'; p++) {
		if (*p == '.') {
			point = true;
		} else if (point) {
			frac = frac * 10u + (uint32_t)(*p - '0');
		} else {
			whole = whole * 10u + (uint32_t)(*p - '0');
			digits = true;
		}
	}
	if (!digits) {
		if ((label[0] == 'L' || label[0] == 'l') && (label[1] == 'o' || label[1] == 'O')) {
			return vprompt_put(s, n, MAX, VP_LOW);
		}
		if ((label[0] == 'H' || label[0] == 'h') && (label[1] == 'i' || label[1] == 'I')) {
			return vprompt_put(s, n, MAX, VP_HIGH);
		}
		return n;
	}
	bool milli = p[0] == 'm' && p[1] == 'W';
	if (!milli && p[0] != 'W') {
		return n;
	}
	n = vprompt_put_digits(s, n, MAX, whole);
	if (point && frac != 0) {
		n = vprompt_put(s, n, MAX, VP_POINT);
		n = vprompt_put_digits(s, n, MAX, frac);
	}
	return vprompt_put(s, n, MAX, milli ? VP_MILLIWATTS : whole == 1 && !point ? VP_WATT : VP_WATTS);
}

uint8_t ui_speak_status_ids(const radio_view_t *v, uint8_t *s, uint8_t max)
{
	uint8_t n = put_channel(s, 0, v);
	switch (v->ch.mode) {
	case RADIO_MODE_DMR:
		n = vprompt_put(s, n, MAX, VP_DMR);
#if CONFIG_DMR
		if (v->dmr.target_id != 0) {
			n = vprompt_put(s, n, MAX, v->dmr.target_private ? VP_PRIVATE : VP_TALKGROUP);
			n = vprompt_put_digits(s, n, MAX, v->dmr.target_id);
		}
#endif
		break;
	case RADIO_MODE_P25:
		n = vprompt_put(s, n, MAX, VP_P25);
		break;
	case RADIO_MODE_NXDN:
		n = vprompt_put(s, n, MAX, VP_NXDN);
		break;
	default:
		n = vprompt_put(s, n, MAX, VP_FM);
		break;
	}
	if (board.power_count > 1) {
		uint8_t at = n;
		n = put_power(s, vprompt_put(s, n, MAX, VP_POWER), board_power_name(v->power, v->ch.tx_hz));
		if (n == at + 1u) {
			n = at;		// a label with nothing to say: no "power" alone
		}
	}
	if (v->battery_pct != 0) {
		n = vprompt_put(s, n, MAX, VP_BATTERY);
		n = vprompt_put_digits(s, n, MAX, v->battery_pct);
		n = vprompt_put(s, n, MAX, VP_PERCENT);
	}
	return n < max ? n : max;
}

void ui_speak_status(const radio_view_t *v)
{
	uint8_t s[MAX];
	uint8_t n = ui_speak_status_ids(v, s, MAX);
	ui_svc_say(s, n);
}

void ui_speak_follow(const radio_view_t *v, bool user)
{
	static bool seen;
	static bool vfo;
	static uint16_t zone, pos;
	static uint32_t hz;
	bool zone_moved = seen && !v->vfo && !vfo && v->zone_index != zone;
	bool ch_moved = seen && (v->vfo != vfo || (!v->vfo && v->zone_pos != pos));
	bool hz_moved = seen && v->vfo && vfo && v->ch.rx_hz != hz;
	seen = true;
	vfo = v->vfo;
	zone = v->zone_index;
	pos = v->zone_pos;
	hz = v->ch.rx_hz;
	if (!user || v->scan != 0 || v->state == RS_TX || !(zone_moved || ch_moved || hz_moved)) {
		return;
	}
	uint8_t s[MAX];
	uint8_t n = 0;
	if (zone_moved) {
		n = vprompt_put(s, n, MAX, VP_ZONE);
		n = vprompt_put_digits(s, n, MAX, (uint32_t)v->zone_index + 1u);
	}
	n = put_channel(s, n, v);
	ui_svc_say(s, n);
}

#else
void ui_speak_follow(const radio_view_t *v, bool user) { (void)v; (void)user; }
void ui_speak_status(const radio_view_t *v) { (void)v; }
uint8_t ui_speak_status_ids(const radio_view_t *v, uint8_t *ids, uint8_t max) { (void)v; (void)ids; (void)max; return 0; }
#endif
