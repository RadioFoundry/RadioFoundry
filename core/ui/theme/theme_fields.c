// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The theme's fields and predicates (docs/spec/theme.md 5): each writes one piece of text a theme places, by its registry
// number (core/ui/theme/registry.toml). A field not built writes nothing, and an empty text takes no room
#include <string.h>
#include "theme.h"
#include "theme_cfg.h"
#include "ui/gfx.h"
#include "ui/i18n.h"
#include "config.h"

#if CONFIG_AIR
// A P25, NXDN or YSF call coming in: whether one is heard now, and its fields. YSF names its caller by callsign (call,
// "" until heard) and its target by DG-ID: dgid >= 0
typedef struct {
	bool played, enc, unit;
	uint32_t src, dst;
#if CONFIG_YSF
	bool not_dn, data;
	uint8_t sub;		// RADIO_YSF_SUB_*
	const char *call;
	int16_t dgid;
	bool range;		// the caller's distance is known
	uint32_t dist_m;
	uint16_t bearing;
#endif
} air_call_t;

// noinline: inlined, its four outcomes each got their own copy of theme_field's switch
static bool __attribute__((noinline)) air_call(const radio_view_t *v, air_call_t *c)
{
	memset(c, 0, sizeof *c);
#if CONFIG_YSF
	c->dgid = -1;
	if (v->ch.mode == RADIO_MODE_YSF && (v->ysf.flags & RADIO_YSF_RX) != 0) {
		c->played = (v->ysf.flags & RADIO_YSF_PLAYED) != 0;
		c->not_dn = (v->ysf.flags & RADIO_YSF_NOT_DN) != 0;
		c->data = (v->ysf.flags & RADIO_YSF_DATA) != 0;
		c->sub = radio_ysf_sub(&v->ysf);
		c->call = v->ysf.src;
		c->dgid = v->ysf.dgid;
		c->range = v->ysf.gps_range && c->played && c->sub == RADIO_YSF_SUB_DN;
		c->dist_m = v->ysf.gps_dist_m;
		c->bearing = v->ysf.gps_bearing;
		return true;
	}
#endif
#if CONFIG_P25
	if (v->ch.mode == RADIO_MODE_P25 && (v->p25.flags & RADIO_P25_RX) != 0) {
		const radio_p25_view_t *p = &v->p25;
		c->played = (p->flags & RADIO_P25_PLAYED) != 0;
		c->enc = (p->flags & RADIO_P25_ENC) != 0;
		c->unit = (p->flags & RADIO_P25_UNIT) != 0;
		c->src = p->src;
		c->dst = p->dst;
		return true;
	}
#endif
#if CONFIG_NXDN
	if (v->ch.mode == RADIO_MODE_NXDN && (v->nxdn.flags & RADIO_NXDN_RX) != 0) {
		const radio_nxdn_view_t *n = &v->nxdn;
		c->played = (n->flags & RADIO_NXDN_PLAYED) != 0;
		c->enc = (n->flags & RADIO_NXDN_ENC) != 0;
		c->unit = (n->flags & RADIO_NXDN_UNIT) != 0;
		c->src = n->src;
		c->dst = n->dst;
		return true;
	}
#endif
	(void)v;
	return false;
}

// Where a P25 or NXDN call goes: "TG 1", "Private to 5678"; a P25 talk group by its name
static void air_dst(sbuf_t *b, const radio_view_t *v, const air_call_t *a)
{
#if CONFIG_P25 && CONFIG_DMR
	if (v->ch.mode == RADIO_MODE_P25 && !a->unit) {
		ui_sb_p25_tg(b, v);
		return;
	}
#endif
	(void)v;
	sb_str(b, a->unit ? TR(CALL_VALUE_PRIVATE_TO, "Private to ") : "TG ");
	sb_u32(b, a->dst, 1);
}
#endif


#if CONFIG_DMR
// The length of the callsign a caller's text starts with: 3 to 8 capitals and digits, at least one of each, up to a
// space or the end. 0: the text starts with something else (a name: the database's template is the user's)
size_t ui_callsign_len(const char *t)
{
	size_t n = 0;
	bool digit = false, letter = false;
	for (; t[n] != 0 && t[n] != ' '; n++) {
		if (t[n] >= '0' && t[n] <= '9')
			digit = true;
		else if (t[n] >= 'A' && t[n] <= 'Z')
			letter = true;
		else
			return 0;
	}
	return digit && letter && n >= 3 && n <= 8 ? n : 0;
}

_Static_assert(THEME_TEXT_MAX >= 2 * RADIO_CALLER_TEXT_MAX + 5, "a caller's text and its forms fit a field's text");

// The caller: a callsign their text starts with, then the rest under it; a text without one whole on the name line,
// else all of it under it (an empty first part leaves the name line to the channel). A caller without a name: the ID
static void sb_caller_parts(sbuf_t *b, const radio_dmr_call_t *call)
{
	if (call->src_name[0] == '\0') {
		ui_sb_caller(b, call);
		return;
	}
	char whole[RADIO_CALLER_TEXT_MAX + 1];
	const char *t = ui_caller_text(call->src, call->src_name, whole, sizeof whole);
	size_t n = ui_callsign_len(t);
	if (n == 0) {
		sb_str(b, TEXT_ALT_OPEN);
		sb_str(b, t);
		sb_str(b, TEXT_ALT_NEXT TEXT_BREAK);
		sb_str(b, t);
		sb_str(b, TEXT_ALT_CLOSE);
		return;
	}
	for (size_t i = 0; i < n; i++)
		sb_chr(b, t[i]);
	for (t += n; *t == ' '; t++)
		;
	sb_str(b, TEXT_BREAK);
	sb_str(b, t);
}

static const char *tx_word(const radio_dmr_view_t *d)
{
	switch (d->state) {
	case RDMR_TX_WAIT: return d->rmo && !d->repeater_up ? TR(CALL_STATE_WAKING_RPT, "WAKING RPT") :
		TR(CALL_STATE_WAITING, "WAITING");
	// the channel is ours: the talk permit sounds now
	case RDMR_TX_PERMIT: return TR(CALL_STATE_ADMITTED, "ADMITTED");
	case RDMR_TX_ENDING: return TR(CALL_STATE_ENDING, "ENDING");
	default: return TR(STATE_TALKING, "TALKING");
	}
}

// A private call to a contact with a name: the name is the target line, the number a line of its own
static bool tx_named(const radio_dmr_view_t *d)
{
	return d->target_private && d->target_id != 0xFFFFFFu && d->target_name[0] != '\0' &&
		!ui_name_is_id(d->target_name, d->target_id, true);
}

static void tx_private(sbuf_t *b, const radio_dmr_view_t *d)
{
	sb_str(b, TR(CALL_BODY_PRIVATE_ID, "Private "));
	sb_u32(b, d->target_id, 1);
}
#endif

// The call screens' fields, one set for every mode: each writes its mode's text, nothing where the mode has none
uint8_t theme_field(uint8_t id, sbuf_t *b, const theme_ctx_t *c)
{
	if (id >= THEME_F_ZONE_LEFT)	// Home's (registry.toml numbers them after the call screens')
		return ui_home_field(id, b, c);
	const radio_view_t *v = c->v;
	bool dmr = false;
#if CONFIG_DMR
	const radio_dmr_view_t *d = &v->dmr;
	dmr = v->ch.mode == RADIO_MODE_DMR;
#endif
#if CONFIG_AIR
	air_call_t a;
	bool air = air_call(v, &a);
#endif
	switch (id) {
	case THEME_F_CALLER:
#if CONFIG_DMR
		if (dmr) {
			sb_caller_parts(b, &d->call);
			return d->call.emergency ? THEME_C_WARN : d->state == RDMR_RX ? 0 : THEME_C_DIM;
		}
#endif
#if CONFIG_AIR
		if (air) {
#if CONFIG_YSF
			if (a.call != NULL)
				sb_str(b, a.call[0] ? a.call : "?");
			else
#endif
			if (a.src != 0) {
				sb_str(b, "ID ");
				sb_u32(b, a.src, 1);
			} else {
				air_dst(b, v, &a);	// the talker not read yet: where the call goes in its place
			}
			return a.played ? 0 : THEME_C_DIM;
		}
#endif
		break;	// analog: no caller, the name line keeps the channel
	case THEME_F_CALL_DST:
#if CONFIG_DMR
		if (dmr && d->call.group && d->call.dst_name[0] != '\0' &&
				!ui_name_is_id(d->call.dst_name, d->call.dst, false)) {
			// "TG 31266 Michigan", else the number and the name under it
			ui_sb_dmr_target(b, d->call.dst, false, "");
			sb_str(b, TEXT_ALT_OPEN " ");
			sb_str(b, d->call.dst_name);
			sb_str(b, TEXT_ALT_NEXT TEXT_BREAK);
			sb_str(b, d->call.dst_name);
			sb_str(b, TEXT_ALT_CLOSE);
			break;
		}
		if (dmr) {
			ui_sb_call_dst(b, &d->call);
			break;
		}
#endif
#if CONFIG_AIR
		if (air) {
#if CONFIG_YSF
			if (a.dgid >= 0) {
				sb_str(b, "DG-ID ");
				sb_u32(b, (uint32_t)a.dgid, 2);
			} else
#endif
			if (a.src != 0)
				air_dst(b, v, &a);
			break;
		}
#endif
		sb_str(b, v->monitor ? TR(ACTIVITY_STATE_SQUELCH_OPEN, "Squelch open") : TR(STATE_RECEIVING, "Receiving"));
		break;
	case THEME_F_CALL_INFO: {
		const char *at = b->p;
#if CONFIG_DMR
		if (dmr) {
			if (d->call.src_name[0] != '\0') {	// the name is the big line: its ID here
				sb_u32(b, d->call.src, 1);
				sb_chr(b, ' ');
			}
			sb_str(b, "TS");
			sb_u32(b, d->rx_ts ? d->rx_ts : d->ts, 1);
			if (d->hear_all && d->rx_cc != d->cc) {	// found by digital monitor: the code to set to talk to them
				sb_str(b, " CC");
				sb_u32(b, d->rx_cc, 1);
			}
			if (d->late_entry)
				sb_str(b, TR(CALL_CHIP_LATE, " late"));
			if (d->call.encrypted)
				sb_str(b, " ENC");	// privacy marker (played only with the key, never after a PI header)
			if (d->call.emergency) {
				sb_str(b, TR(CALL_CHIP_EMERGENCY, " EMERGENCY"));
				return THEME_C_WARN;
			}
			break;
		}
#endif
#if CONFIG_AIR
		if (air) {
#if CONFIG_YSF
			if (a.call != NULL) {	// what it is: DN, VW or data
				static const char *const sub[] = { "", "DN", "VW", "DATA" };
				sb_str(b, sub[a.sub & 3u]);
				break;
			}
#endif
#if CONFIG_P25
			if (v->ch.mode == RADIO_MODE_P25) {	// the call's own NAC and RAN, not the channel's (any)
#if CONFIG_DMR
				if (ui_p25_tg_unsure(v)) {
					// "TG 2315 NAC 293": the number of a talk group named above. Too wide: "NAC" goes
					ui_sb_p25_tg_num(b, v);
					sb_str(b, TEXT_ALT_OPEN " NAC " TEXT_ALT_NEXT " " TEXT_ALT_CLOSE);
					sb_hex(b, v->p25.nac, 3);
				} else
#endif
				sb_nac(b, v->p25.nac);
			}
#endif
#if CONFIG_NXDN
			if (v->ch.mode == RADIO_MODE_NXDN)
				sb_ran(b, v->nxdn.ran, (v->nxdn.flags & RADIO_NXDN_9600) != 0);
#endif
			if (a.enc)
				sb_str(b, " ENC");
			break;
		}
#endif
		// The frequency heard (the VFO has it as the big line) and a repeater's offset, then the tone that opens the
		// squelch
		if (!v->vfo) {
			sb_freq(b, v->ch.rx_hz);
			sb_str(b, " MHz");
		}
		if (v->ch.tx_hz != v->ch.rx_hz) {
			if (!v->vfo)
				sb_chr(b, ' ');
			sb_split(b, v->ch.rx_hz, v->ch.tx_hz);
		}
		if (v->ch.rx_tone.type != TONE_NONE) {
			sb_str(b, b->p != at ? " R" : "R");
			sb_tone(b, &v->ch.rx_tone);
		}
		break;
	}
#if CONFIG_DMR
	case THEME_F_CALL_ALIAS:	// the talker alias in quotes
		if (dmr && d->alias[0] != '\0' && c->s->alias_show) {
			sb_chr(b, '"');
			sb_str(b, d->alias);
			sb_chr(b, '"');
		}
		break;
#endif
	case THEME_F_CALL_POS:	// the caller's position: how far and which way, else where
#if CONFIG_DMR
		if (dmr && d->call.gps_valid) {
			if (d->call.gps_range) {
				sb_range(b, d->call.gps_dist_m, d->call.gps_bearing);
			} else {
				sb_degrees(b, d->call.gps_lat);
				sb_chr(b, ' ');
				sb_degrees(b, d->call.gps_lon);
			}
		}
#endif
#if CONFIG_YSF
		if (air && a.range)
			sb_range(b, a.dist_m, a.bearing);
#endif
		break;
	case THEME_F_CALL_WHY:	// why the call isn't heard
#if CONFIG_DMR
		if (dmr && d->state == RDMR_RX_OTHER)
			sb_str(b, d->call.encrypted ? TR(CALL_WHY_ENCRYPTED, "Encrypted: not played") :
				TR(CALL_WHY_OTHER_TG, "Other TG: not played"));
		else if (dmr && !d->codec)
			sb_str(b, TR(WHY_NO_CODEC, "No codec: voice off"));
#endif
#if CONFIG_AIR
#if CONFIG_YSF
		if (air && !a.played && !a.data)
			sb_str(b, a.enc ? TR(CALL_WHY_ENCRYPTED, "Encrypted: not played") :
				a.not_dn ? TR(CALL_WHY_NOT_DN, "Not DN voice: not played") :
				a.dgid >= 0 ? TR(CALL_WHY_OTHER_DGID, "Other DG-ID: not played") :
				TR(CALL_WHY_OTHER_TG, "Other TG: not played"));
#else
		if (air && !a.played)
			sb_str(b, a.enc ? TR(CALL_WHY_ENCRYPTED, "Encrypted: not played") :
				TR(CALL_WHY_OTHER_TG, "Other TG: not played"));
#endif
#endif
		break;
	case THEME_F_RSSI_DBM:
		sb_i32(b, (int32_t)theme_value(THEME_F_RSSI, c));
		sb_str(b, " dBm");
		break;
	case THEME_F_TX_TARGET:
		// Where the call goes: a talkgroup with its name ("TG 3100 USA"), a private contact's name, else
		// "Private 9991234"; another digital mode's target; an analog channel's name
#if CONFIG_DMR
		if (dmr) {
			if (tx_named(d))
				sb_str(b, d->target_name);
			else if (!d->target_private || d->target_id == 0xFFFFFFu) {	// the number alone where both don't fit
				sb_str(b, TEXT_ALT_OPEN);
				ui_sb_dmr_target(b, d->target_id, false, d->target_name);
				sb_str(b, TEXT_ALT_NEXT);
				ui_sb_dmr_target(b, d->target_id, false, "");
				sb_str(b, TEXT_ALT_CLOSE);
			}
			else
				tx_private(b, d);
			break;
		}
#endif
		{
			uint8_t tone = 0;
			(void)ui_talk_word(v, b, &tone);	// analog: no target, the name line keeps the channel
		}
		break;
	case THEME_F_TX_STATE:
#if CONFIG_DMR
		if (dmr) {
			sb_str(b, tx_word(d));
			break;
		}
#endif
		sb_str(b, TR(STATE_TALKING, "TALKING"));
		break;
	case THEME_F_TX_INFO:
#if CONFIG_DMR
		if (dmr) {
			if (tx_named(d)) {	// a named private call: its number, the name line has the name
				sb_u32(b, d->target_id, 1);
			} else {
				sb_str(b, "TS");
				sb_u32(b, d->ts, 1);
				sb_str(b, " CC");
				sb_u32(b, d->cc, 1);
			}
			if (d->privacy)
				sb_str(b, " ENC");
			break;
		}
#endif
		if (v->ch.mode == RADIO_MODE_FM) {	// the tone sent and the channel's width; the power is beside TALKING
			if (v->ch.tx_tone.type == TONE_CTCSS)
				sb_chr(b, 'T');
			if (v->ch.tx_tone.type != TONE_NONE) {
				sb_tone(b, &v->ch.tx_tone);
				sb_chr(b, ' ');
			}
			sb_str(b, v->ch.bw == RADIO_BW_25K ? "25k" : "12.5k");
		}
		break;
	case THEME_F_TX_POWER:	// while transmitting, in every mode
		sb_str(b, ui_power_name(v->power, v->ch.tx_hz));
		break;
	case THEME_F_TX_FREQ:	// the frequency sent on, where nothing else names it: a channel (the VFO's name line has it)
		if (!v->vfo) {
			sb_str(b, "TX ");
			sb_freq(b, v->ch.tx_hz);
			sb_str(b, TEXT_ALT_OPEN " MHz" TEXT_ALT_NEXT TEXT_ALT_CLOSE);	// the unit goes where the line is tight
		}
		break;
	case THEME_F_TX_DTMF:	// DTMF sent in this transmission (radio-features.md 3.7): what the other end got, newest last
		if (v->dtmf_digits[0] != 0) {
			sb_str(b, "DTMF ");
			sb_str(b, v->dtmf_digits);
		}
		break;
	case THEME_F_TX_TIME:	// the time in this transmission and its time-out, "0:12 of 3:00"
		if (v->aprs_tx)
			break;	// a position report: no time to count
		sb_mmss(b, v->tx_elapsed_ms / 1000u);
		if (v->tot_s) {
			sb_str(b, TR(PART_OF, " of "));
			sb_mmss(b, v->tot_s);
		}
		break;
	default:
		break;
	}
	return 0;
}

int32_t theme_value(uint8_t id, const theme_ctx_t *c)
{
	const radio_view_t *v = c->v;
	switch (id) {
	case THEME_F_RSSI:	// a DMR call's own reading, else the receiver's
#if CONFIG_DMR
		if (v->ch.mode == RADIO_MODE_DMR && v->dmr.rssi_dbm != 0)
			return v->dmr.rssi_dbm;
#endif
		return v->rssi_dbm;
	case THEME_F_TX_USED: {	// the time-out used, in thousandths; -1 without a time-out
		uint32_t el = v->tx_elapsed_ms / 1000u;
		return v->tot_s ? (int32_t)((el < v->tot_s ? el : v->tot_s) * 1000u / v->tot_s) : -1;
	}
	default:
		return 0;
	}
}
