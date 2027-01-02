// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Dual watch (docs/ux/dual-watch.md): two channels on Home, A and B, each a channel of any zone or the VFO. One of
// them is selected: PTT transmits on it and the watch goes on after, and Home's keys (Up / Down, the knob, digits,
// quick settings) act on it as they act on the one channel of the single Home. The A/B key, Left / Right or # 1
// select the other. The panes come from the codeplug, not the radio view: the view follows the receiver, which
// alternates between the two on a radio with one
#include "config.h"
#if CONFIG_DUAL_WATCH
#include <string.h>
#include "ui_nav.h"
#include "ui_svc.h"
#include "fmt.h"
#include "font.h"
#include "gfx.h"
#include "i18n.h"
#include "codeplug/codeplug.h"
#include "codeplug/codeplug_modes.h"
#include "radio/radio_am.h"
#if CONFIG_P25
#include "p25/p25_codeplug.h"
#endif
#if CONFIG_NXDN
#include "nxdn/nxdn_codeplug.h"
#endif
#if CONFIG_YSF
#include "ysf/ysf_codeplug.h"
#endif
#include "radio/radio_bands.h"

// The modes with a squelch code of their own in a pane, where FM has the tone and DMR the slot
#define DUAL_CODE	(CONFIG_P25 || CONFIG_NXDN || CONFIG_YSF)
#define CODE_9600	0x100u	// an NXDN code: the RAN sent, and this at 9600 bit/s

#define START_GRACE_MS	500	// the radio view may still show no watch this soon after asking for one
#define BACK_AGAIN_MS	2000	// Back on Home, then Back again within this: the watch stops
#define TALK_BACK_MS	10000	// talk back: PTT stays on the other channel this long after its call or our reply
#define PICK_ZONES	0xFFFFu	// SCR_DUAL_ZONE's "zone" for its own list of zones

static ui_dual_ref_t ref[2];
static bool b_known;		// ref[1] holds the last B (picked, or the saved one found: b_last)
static bool a_known;		// ref[0] holds the last A (a watch ran since power on)
static uint32_t started_ms;
static bool was_tx;		// the radio transmitted since the last tick (today's core ends the watch then)
static uint16_t pick_zone;	// the zone SCR_DUAL_PICK lists
static char caller_buf[48];
static uint32_t back_ms;	// Back pressed once on Home (0: not lately)
static uint32_t cp_serial;	// the codeplug the panes were found in
static bool resume;		// power on: the watch comes back if it ran at power off (UI_DUAL_ON)
static ui_dual_ref_t chan[2];	// a pane's channel before it became the VFO: the VFO key goes back to it
static bool chan_ok[2];
#if CONFIG_ZONE_WRITE
static uint16_t chan_num[2];	// its channel number: found again by it when the codeplug changes
static uint32_t zones_seen;	// zone_edit_shifts() when the zone indexes here were last followed
static uint32_t serial_seen;	// codeplug_serial() then (the watch on: find_again keeps its own)
#endif
static uint8_t stops_seen, sel_seen;	// the view's dual_stops and dual_sel at the last tick (seen_ok: once read)
static bool seen_ok;
static uint32_t off_ms;		// the UI stopped the watch (the radio view may still show it this soon after)

// The radio's view of a pane, the last time the receiver was on it: the selected channel as the screens and the
// quick settings show it (its changes for now included) while the receiver is on the other one
typedef struct {
	bool valid;
	bool vfo, temporary, am, vox_on, split_ok;
	uint16_t zone_index, zone_pos, zone_size, channel_number, tot_s;
	char zone_name[CODEPLUG_NAME_LEN + 1];
	channel_t ch;
	uint8_t power, temp, squelch, split;	// split: talkaround or reverse (RADIO_SPLIT_*), the key's next step
#if DUAL_CODE
	bool have_code;		// code was read from the radio in the channel's mode (else the channel's tag has it)
	uint16_t code;		// P25: the NAC received. NXDN: the RAN sent (CODE_9600). YSF: the DG-ID heard
	uint8_t code2;		// NXDN: the RAN heard. YSF: the DG-ID sent
	bool vw;		// YSF: we send VW
#endif
#if CONFIG_DMR
	bool active, rmo, alias_tx, target_private, target_manual, hear_all_latch;
	uint8_t cc, ts;
	uint32_t target_id;
	char target_name[CODEPLUG_NAME_LEN + 1];
#endif
} snap_t;
static snap_t snap[2];
static bool refill[2];		// snap[i] changed what pane i shows
// The screens' zone record (ui_nav.h) for every function here that reads one and is done with it before it calls
// anything that reads another. The channel pick list keeps its own (pick_z), read across list passes
static zone_t *const z = &ui_tmp_zone;
// The same for a channel record (ui_tmp_ch, ui_nav.h's) and a contact
#if CONFIG_DMR
static contact_t tmp_c;
#endif

static ui_dual_t *dual(void) { return &ui_st.dual; }

void ui_dual_reset(void)
{
	memset(ref, 0, sizeof ref);
	b_known = false;
	a_known = false;
	was_tx = false;
	started_ms = 0;
	back_ms = 0;
	resume = true;
	memset(snap, 0, sizeof snap);
	memset(chan_ok, 0, sizeof chan_ok);
#if CONFIG_ZONE_WRITE
	zones_seen = zone_edit_shifts();
	serial_seen = codeplug_serial();
#endif
	seen_ok = false;
	off_ms = 0;
	dual()->back_to = UI_DUAL_NONE;
}

// A channel by its code (UI_SET_DUAL_B: a codeplug number, or the VFO), found in zone `first` first, then in any zone
static bool find_code(int32_t code, uint16_t first, ui_dual_ref_t *r)
{
	if (code == UI_DUAL_B_VFO || code == UI_DUAL_B_VFO2) {
		*r = (ui_dual_ref_t){ true, 0, (uint16_t)(code - UI_DUAL_B_VFO) };
		return true;
	}
	if (code <= 0 || code > CODEPLUG_CHANNELS_MAX)
		return false;
	uint16_t n = codeplug_zone_count();
	for (uint16_t k = 0; k < n; k++) {
		uint16_t zi = (uint16_t)((first + k) % n);
		if (!codeplug_zone(zi, z))
			continue;
		for (uint16_t p = 0; p < z->count && p < CODEPLUG_ZONE_MAX; p++) {
			if (z->channels[p] == code) {
				*r = (ui_dual_ref_t){ false, zi, p };
				return true;
			}
		}
	}
	return false;
}

// The last B: picked since power on, else the saved one (UI_SET_DUAL_B), found in A's zone first, then in any zone.
// False: none, or its channel is gone
static bool b_last(void)
{
	if (b_known)
		return true;
	int32_t code = ui_svc_setting_get(UI_SET_DUAL_B);
	if (code & UI_DUAL_B_SEL)
		return false;	// the code is A's (a watch with B selected that didn't come back)
	return b_known = find_code(code & UI_DUAL_CODE, ui_view()->zone_index, &ref[1]);
}

static int32_t pane_code(uint8_t i)
{
	return ref[i].vfo ? UI_DUAL_B_VFO + ref[i].pos : dual()->pane[i].number;
}

// Kept across power off: B, or while the watch runs, that it runs, which pane is selected (the radio powers up on
// that one), and the other one. Talk back's selection is for now: the one before it is kept
static void state_save(void)
{
	const ui_dual_t *d = dual();
	uint8_t sel = d->back_to != UI_DUAL_NONE ? d->back_to : d->sel;
	if (!d->on)
		ui_svc_setting_set(UI_SET_DUAL_B, b_known ? pane_code(1) : 0);
	else
		ui_svc_setting_set(UI_SET_DUAL_B, pane_code(!sel) | UI_DUAL_ON | (sel ? UI_DUAL_B_SEL : 0));
}

static void ref_here(const radio_view_t *v, ui_dual_ref_t *r)
{
	r->vfo = v->vfo;
	r->zone = v->zone_index;
	r->pos = v->vfo ? v->vfo_index : v->zone_pos;
}

static bool ref_same(const ui_dual_ref_t *a, const ui_dual_ref_t *b)
{
	return a->vfo == b->vfo && a->pos == b->pos && (a->vfo || a->zone == b->zone);
}

// The VFO for pane i: each channel has its own. The one the radio last used, unless the other pane is on it
static ui_dual_ref_t vfo_for(uint8_t i)
{
	uint16_t u = ui_view()->vfo_index;
	if (ref[!i].vfo && ref[!i].pos == u)
		u = !u;
	return (ui_dual_ref_t){ true, 0, u };
}

// The pane the radio is tuned to now, UI_DUAL_NONE for neither
static uint8_t tuned_pane(const radio_view_t *v)
{
	ui_dual_ref_t here;
	ref_here(v, &here);
	for (uint8_t i = 0; i < 2; i++)
		if (ref_same(&ref[i], &here))
			return i;
	return UI_DUAL_NONE;
}

// The mode a channel runs in: a stored channel of a kind keeps DMR in its record (channel-modes.md 2), its kind's mode
// is the one shown. Tier III and AES channels run on their record's DMR
static uint8_t shown_mode(const channel_t *c)
{
	if (!codeplug_kind_built(c->kind))
		return c->mode;
	switch (c->kind) {
	case CODEPLUG_KIND_P25:
	case CODEPLUG_KIND_P25_TRUNK:
		return RADIO_MODE_P25;
	case CODEPLUG_KIND_NXDN:
		return RADIO_MODE_NXDN;
	case CODEPLUG_KIND_YSF:
		return RADIO_MODE_YSF;
	default:
		return c->mode;
	}
}

#if DUAL_CODE
// The codes the radio runs with now (a change for now and a VFO's own settings included). False, s as it was: not a
// mode with one, or a stored channel whose engine doesn't run (the view has the VFO's settings then)
static bool view_code(const radio_view_t *v, snap_t *s)
{
	switch (v->ch.mode) {
#if CONFIG_P25
	case RADIO_MODE_P25:
		if (!v->vfo && (v->p25.flags & RADIO_P25_ON) == 0)
			return false;
		s->code = v->p25.rx_nac;
		return true;
#endif
#if CONFIG_NXDN
	case RADIO_MODE_NXDN:
		if (!v->vfo && (v->nxdn.flags & RADIO_NXDN_ON) == 0)
			return false;
		s->code = (uint16_t)(v->nxdn.tx_ran | ((v->nxdn.flags & RADIO_NXDN_9600) != 0 ? CODE_9600 : 0u));
		s->code2 = v->nxdn.rx_ran;
		return true;
#endif
#if CONFIG_YSF
	case RADIO_MODE_YSF:
		if (!v->vfo && (v->ysf.flags & RADIO_YSF_ON) == 0)
			return false;
		s->code = v->ysf.rx_dgid;
		s->code2 = v->ysf.tx_dgid;
		s->vw = v->ysf.tx_vw;
		return true;
#endif
	default:
		return false;
	}
}

// The selected channel's codes in the view, for the quick settings and the channel editor
static void put_code(const snap_t *s, radio_view_t *v)
{
	if (!s->have_code)
		return;
	switch (shown_mode(&s->ch)) {
#if CONFIG_P25
	case RADIO_MODE_P25:
		v->p25.rx_nac = s->code;
		break;
#endif
#if CONFIG_NXDN
	case RADIO_MODE_NXDN:
		v->nxdn.tx_ran = (uint8_t)s->code;
		v->nxdn.rx_ran = s->code2;
		v->nxdn.flags &= (uint8_t)~RADIO_NXDN_9600;
		if ((s->code & CODE_9600) != 0)
			v->nxdn.flags |= RADIO_NXDN_9600;
		break;
#endif
#if CONFIG_YSF
	case RADIO_MODE_YSF:
		v->ysf.rx_dgid = (uint8_t)s->code;
		v->ysf.tx_dgid = s->code2;
		v->ysf.tx_vw = s->vw;
		break;
#endif
	default:
		break;
	}
}

// The codes in channel number's tag (ch its record). False: none for this mode
static bool stored_code(uint8_t mode, uint16_t number, const channel_t *ch, snap_t *s)
{
#if CONFIG_P25
	p25_conv_t p25;
	if (mode == RADIO_MODE_P25 && p25_conv_params(number, ch, &p25)) {
		s->code = p25.rx_nac;
		return true;
	}
#endif
#if CONFIG_NXDN
	nxdn_conv_cfg_t nxdn;
	if (mode == RADIO_MODE_NXDN && nxdn_conv_load(number, ch, &nxdn)) {
		s->code = (uint16_t)(nxdn.conv.tx_ran | (nxdn.conv.rate9600 ? CODE_9600 : 0u));
		s->code2 = nxdn.conv.rx_ran;
		return true;
	}
#endif
#if CONFIG_YSF
	ysf_chan_t ysf;
	if (mode == RADIO_MODE_YSF && ysf_chan_load(number, ch, &ysf)) {
		s->code = ysf.rx_dgid;
		s->code2 = ysf.tx_dgid;
		s->vw = ysf.tx_vw;
		return true;
	}
#endif
	return false;
}

static void sb_code(sbuf_t *b, uint8_t mode, uint16_t code)
{
	if (mode == RADIO_MODE_P25) {
		sb_nac(b, code);
	} else if (mode == RADIO_MODE_NXDN) {
		sb_ran(b, (uint8_t)code, (code & CODE_9600) != 0);
	} else {
		sb_str(b, "DG ");
		sb_u32(b, code, 2);
	}
}
#endif

static void pane_fill(uint8_t i)
{
	ui_dual_pane_t *p = &dual()->pane[i];
	snap_t *s = &snap[i];
	// Calls and signal stay: only what the pane is changes
	bool rx = p->rx, heard = p->heard;
	int16_t rssi = p->rssi_dbm;
	static char caller[sizeof p->caller];
	strcpy(caller, p->caller);
	memset(p, 0, sizeof *p);
	p->rx = rx;
	p->heard = heard;
	p->rssi_dbm = rssi;
	strcpy(p->caller, caller);
	memset(&ui_tmp_ch, 0, sizeof ui_tmp_ch);
	if (ref[i].vfo) {
		p->vfo = true;
		strcpy(p->zone, "VFO");
		if (!ui_svc_vfo_get((uint8_t)ref[i].pos, &ui_tmp_ch) && ui_view()->vfo && ui_view()->vfo_index == ref[i].pos)
			ui_tmp_ch = ui_view()->ch;
	} else {
		if (!codeplug_zone(ref[i].zone, z) || ref[i].pos >= z->count || !codeplug_channel(z->channels[ref[i].pos], &ui_tmp_ch))
			return;
		p->number = z->channels[ref[i].pos];
		strcpy(p->zone, z->name);
		strcpy(p->name, ui_tmp_ch.name);
	}
	if (s->valid)
		ui_tmp_ch = s->ch;	// as the radio has it: changes for now included
	if (radio_listen_band(ui_tmp_ch.rx_hz))
		ui_tmp_ch.mode = RADIO_MODE_FM;	// the radio core receives FM (or AM) there, whatever the record says
	p->mode = shown_mode(&ui_tmp_ch);
	p->am = p->mode == RADIO_MODE_FM && radio_am_channel(&ui_tmp_ch);	// as the receiver hears it (Home's mode word)
	p->rx_hz = ui_tmp_ch.rx_hz;
	p->simplex = ui_tmp_ch.tx_hz == ui_tmp_ch.rx_hz;
	p->tx_tone = ui_tmp_ch.tx_tone.type != TONE_NONE;
	p->cc = ui_tmp_ch.color_code & 0x0Fu;
	sbuf_t b;
	sb_init(&b, p->detail, sizeof p->detail);
	if (p->mode == RADIO_MODE_P25 || p->mode == RADIO_MODE_NXDN || p->mode == RADIO_MODE_YSF) {
#if DUAL_CODE
		// No tone or slot: the NAC, RAN or DG-ID. A VFO's is known once the radio has run the pane
		if (s->valid ? s->have_code : !p->vfo && stored_code(p->mode, p->number, &ui_tmp_ch, s))
			sb_code(&b, p->mode, s->code);
#endif
		return;
	}
	if (p->am) {
		sb_str(&b, TR(HOME_CHIP_AIR_BAND_AM, "Air Band AM"));	// no tone or width: the receiver is fixed (Home's chip)
		return;
	}
#if CONFIG_DMR
	if (ui_tmp_ch.mode == RADIO_MODE_DMR) {
		uint16_t talk = codeplug_channel_talk_contact(&ui_tmp_ch);
		if (s->valid && s->target_id) {
			ui_target_t t;
			memset(&t, 0, sizeof t);
			t.id = s->target_id;
			t.group = !s->target_private;
			strcpy(t.name, s->target_name);
			ui_sb_target(p->target, sizeof p->target, &t);
		} else if (talk && codeplug_contact(talk, &tmp_c)) {
			ui_target_t t;
			memset(&t, 0, sizeof t);
			t.id = tmp_c.id;
			t.group = tmp_c.type != CONTACT_PRIVATE;
			strcpy(t.name, tmp_c.name);
			ui_sb_target(p->target, sizeof p->target, &t);
		}
		sb_str(&b, "TS");
		sb_u32(&b, s->valid && s->ts ? s->ts : ui_tmp_ch.timeslot ? ui_tmp_ch.timeslot : 1u, 1);
		sb_str(&b, " CC");
		sb_u32(&b, ui_tmp_ch.color_code, 1);
		return;
	}
#endif
	if (ui_tmp_ch.rx_tone.type == TONE_NONE && ui_tmp_ch.tx_tone.type == TONE_NONE) {
		sb_str(&b, TR(CHIP_NO_TONE, "No tone"));
	} else {
		const subtone_t *t = ui_tmp_ch.tx_tone.type != TONE_NONE ? &ui_tmp_ch.tx_tone : &ui_tmp_ch.rx_tone;
		if (t->type == TONE_CTCSS)
			sb_chr(&b, 'T');
		sb_tone(&b, t);
	}
	sb_str(&b, ui_tmp_ch.bw == RADIO_BW_25K ? " 25k" : " 12.5k");
}

static void snap_take(uint8_t i, const radio_view_t *v)
{
	snap_t *s = &snap[i];
	bool was = s->valid;
	uint8_t power = s->power;
	ui_tmp_ch = s->ch;
#if CONFIG_DMR
	uint32_t target = s->target_id;
	uint8_t ts = s->ts;
#endif
	s->valid = true;
	s->vfo = v->vfo;
	s->temporary = v->temporary;
	s->am = v->am;
	s->vox_on = v->vox_on;
	s->zone_index = v->zone_index;
	s->zone_pos = v->zone_pos;
	s->zone_size = v->zone_size;
	s->channel_number = v->channel_number;
	s->tot_s = v->tot_s;
	memcpy(s->zone_name, v->zone_name, sizeof s->zone_name);
	s->ch = v->ch;
	s->power = v->power;
	s->temp = v->temp;
	s->squelch = v->squelch;
	s->split = v->split;
	s->split_ok = v->split_ok;
#if DUAL_CODE
	uint16_t code = s->code;
	bool had = was && s->have_code;
	uint8_t mode = shown_mode(&v->ch);
	s->have_code = view_code(v, s) || (had && mode == shown_mode(&ui_tmp_ch)) ||
		(!v->vfo && stored_code(mode, v->channel_number, &v->ch, s));
	if (had != s->have_code || code != s->code)
		refill[i] = true;	// the pane follows a change made on the radio
#endif
#if CONFIG_DMR
	s->active = v->dmr.active;
	s->rmo = v->dmr.rmo;
	s->alias_tx = v->dmr.alias_tx;
	s->target_private = v->dmr.target_private;
	s->target_manual = v->dmr.target_manual;
	s->hear_all_latch = v->dmr.hear_all_latch;
	s->cc = v->dmr.cc;
	s->ts = v->dmr.ts;
	s->target_id = v->dmr.target_id;
	memcpy(s->target_name, v->dmr.target_name, sizeof s->target_name);
	if (v->dmr.reply_active && !v->dmr.target_manual) {
		// A reply target lapses with its window, which runs out while the receiver is away: keep the channel's own
		uint16_t talk = codeplug_channel_talk_contact(&v->ch);
		s->target_id = 0;
		s->target_name[0] = '\0';
		if (talk && codeplug_contact(talk, &tmp_c)) {
			s->target_id = tmp_c.id;
			s->target_private = tmp_c.type == CONTACT_PRIVATE;
			strcpy(s->target_name, tmp_c.name);
		}
	}
	if (target != s->target_id || ts != s->ts)
		refill[i] = true;
#endif
	if (!was || power != s->power || memcmp(&ui_tmp_ch, &s->ch, sizeof ui_tmp_ch) != 0)
		refill[i] = true;
}

static void snap_put(uint8_t i, radio_view_t *v)
{
	const snap_t *s = &snap[i];
	v->vfo = s->vfo;
	v->temporary = s->temporary;
	v->am = s->am;
	v->vox_on = s->vox_on;
	v->zone_index = s->zone_index;
	v->zone_pos = s->zone_pos;
	v->zone_size = s->zone_size;
	v->channel_number = s->channel_number;
	v->tot_s = s->tot_s;
	memcpy(v->zone_name, s->zone_name, sizeof v->zone_name);
	v->ch = s->ch;
	v->power = s->power;
	v->temp = s->temp;
	v->squelch = s->squelch;
	v->split = s->split;
	v->split_ok = s->split_ok;
#if DUAL_CODE
	put_code(s, v);
#endif
#if CONFIG_DMR
	v->dmr.active = s->active;
	v->dmr.rmo = s->rmo;
	v->dmr.alias_tx = s->alias_tx;
	v->dmr.target_private = s->target_private;
	v->dmr.target_manual = s->target_manual;
	v->dmr.hear_all_latch = s->hear_all_latch;
	v->dmr.cc = s->cc;
	v->dmr.ts = s->ts;
	v->dmr.target_id = s->target_id;
	memcpy(v->dmr.target_name, s->target_name, sizeof v->dmr.target_name);
	v->dmr.reply_active = false;	// the reply window is the tuned channel's
#endif
}

// Pane i's settings before the receiver has been there (it stays on the other channel through a call there, and a new
// selection doesn't retune): the channel as stored, no changes for now. The next visit replaces it
static void snap_seed(uint8_t i, const radio_view_t *v)
{
	snap_t *s = &snap[i];
	memset(s, 0, sizeof *s);
	s->vfo = ref[i].vfo;
	if (s->vfo) {
		if (!ui_svc_vfo_get((uint8_t)ref[i].pos, &s->ch))
			return;
		strcpy(s->zone_name, "VFO");
	} else {
		if (!codeplug_zone(ref[i].zone, z) || ref[i].pos >= z->count || !codeplug_channel(z->channels[ref[i].pos], &s->ch))
			return;
		s->zone_index = ref[i].zone;
		s->zone_pos = ref[i].pos;
		s->zone_size = z->count;
		s->channel_number = z->channels[ref[i].pos];
		strcpy(s->zone_name, z->name);
	}
	s->valid = true;
	s->ch.mode = shown_mode(&s->ch);	// as the radio core's view has a tagged channel
	if (radio_listen_band(s->ch.rx_hz))
		s->ch.mode = RADIO_MODE_FM;	// as the radio core tunes it (pane_fill)
	s->am = radio_am_channel(&s->ch);	// as the radio core's view has it: Home's chips, the mode tile's refusal
	s->tot_s = v->tot_s;
	s->power = s->ch.power != CODEPLUG_POWER_DEFAULT ? s->ch.power : v->power;	// the default level, as on the other
	s->squelch = !s->vfo && s->ch.squelch != 0 ? s->ch.squelch :	// not v's, which can be the other channel's own
		     (uint8_t)ui_svc_setting_get(UI_SET_SQUELCH);
	// A stored duplex channel (radio-features.md 6.3), for the key's toast until the receiver visits it; the radio
	// core has the last word (a trunked channel). No split yet (memset)
	s->split_ok = !s->vfo && !s->ch.rx_only && s->ch.tx_hz != s->ch.rx_hz;
#if DUAL_CODE
	s->have_code = !s->vfo && stored_code(shown_mode(&s->ch), s->channel_number, &s->ch, s);
#endif
#if CONFIG_DMR
	s->active = s->ch.mode == RADIO_MODE_DMR;
	s->cc = s->ch.color_code;
	s->ts = s->ch.timeslot ? s->ch.timeslot : 1u;
	uint16_t talk = codeplug_channel_talk_contact(&s->ch);
	if (talk && codeplug_contact(talk, &tmp_c)) {
		s->target_id = tmp_c.id;
		s->target_private = tmp_c.type == CONTACT_PRIVATE;
		strcpy(s->target_name, tmp_c.name);
	}
#endif
}

// The view the UI works from: the radio's, but while the receiver is on the other channel, the selected channel's
// settings as the radio last had them. So the quick settings, the talk target, VFO entry and the menus act on the
// selected channel wherever the receiver is
const radio_view_t *ui_dual_view(const radio_view_t *v)
{
	static radio_view_t mixed;	// static: too big for the UI task's stack
	const ui_dual_t *d = dual();
	if (!d->on)
		return v;
	uint8_t t = tuned_pane(v);
	if (t != UI_DUAL_NONE)
		snap_take(t, v);
	if (t == d->sel || t == UI_DUAL_NONE)
		return v;
	if (!snap[d->sel].valid)
		snap_seed(d->sel, v);
	if (!snap[d->sel].valid)
		return v;
	mixed = *v;
	snap_put(d->sel, &mixed);
	return &mixed;
}

// Ask the radio for the watch as ref[] and sel say; false (and a toast saying what to do) when it can't
static bool apply(uint8_t sel)
{
	if (!ui_svc_dual(ref, sel)) {
		ui_toast(TR(DUAL_TOAST_CANT_WATCH_CHANNEL, TEXT_ALT_OPEN "Can't watch that channel: pick another"
			    TEXT_ALT_NEXT "Can't watch that channel" TEXT_ALT_CLOSE));
		return false;
	}
	dual()->sel = sel;
	started_ms = ui_st.now_ms;
	return true;
}

// The watch is on, with ref[] as asked
static void watch_on(ui_dual_t *d)
{
	d->on = true;
	a_known = true;
	d->both = ui_svc_receivers() > 1;
	d->rx = d->last = d->back_to = UI_DUAL_NONE;
	d->ended[0] = d->ended[1] = false;
	d->caller[0] = 0;
	d->calls = 0;
	memset(snap, 0, sizeof snap);
	memset(&d->pane, 0, sizeof d->pane);
	pane_fill(0);
	pane_fill(1);
	cp_serial = codeplug_serial();
	back_ms = 0;
	state_save();
}

// ui_svc_dual would take r: the VFO, or a channel that can be read, isn't trunked and is in the radio's bands. The last
// B or A may not be: a codeplug edit or the receive range past the bands turned off can change it, and such a channel
// picked during the watch is kept as the last one
static bool can_watch(const ui_dual_ref_t *r)
{
	if (r->vfo)
		return CONFIG_VFO;
	return codeplug_zone(r->zone, z) && r->pos < z->count && r->pos < CODEPLUG_ZONE_MAX &&
		codeplug_channel(z->channels[r->pos], &ui_tmp_ch) && radio_dual_takes(&ui_tmp_ch);
}

// B with no last B to use: the next channel of a's zone that can be watched, else the first one of a later zone, else
// the VFO. False: none
static bool b_default(const ui_dual_ref_t *a, ui_dual_ref_t *out)
{
	uint16_t n = codeplug_zone_count();
	uint16_t first = a->vfo ? ui_view()->zone_index : a->zone;
	for (uint16_t k = 0; k < n; k++) {
		uint16_t zi = (uint16_t)((first + k) % n);
		if (!codeplug_zone(zi, z) || z->count == 0)
			continue;
		uint16_t start = k == 0 && !a->vfo ? (uint16_t)(a->pos + 1u) : 0;
		for (uint16_t j = 0; j < z->count && j < CODEPLUG_ZONE_MAX; j++) {
			ui_dual_ref_t r = { false, zi, (uint16_t)((start + j) % z->count) };
			if (!ref_same(&r, a) && codeplug_channel(z->channels[r.pos], &ui_tmp_ch) &&
			    radio_dual_takes(&ui_tmp_ch)) {
				*out = r;
				return true;
			}
		}
	}
#if CONFIG_VFO
	if (!a->vfo) {
		*out = (ui_dual_ref_t){ true, 0, ui_view()->vfo_index };
		return true;
	}
#endif
	return false;
}

bool ui_dual_start(const ui_dual_ref_t *b)
{
	ui_dual_t *d = dual();
	ui_dual_ref_t keep[2] = { ref[0], ref[1] };
	ref_here(ui_view(), &ref[0]);
	ref[1] = *b;
	// The last B is where the radio is now (moved there since): the last A takes its place, else the next channel
	if (ref_same(&ref[0], &ref[1]) && a_known && !ref_same(&keep[0], &ref[0]) && can_watch(&keep[0]))
		ref[1] = keep[0];
	else if (ref_same(&ref[0], &ref[1]) && !b_default(&ref[0], &ref[1]))
		ref[1] = ref[0];
	if (ref_same(&ref[0], &ref[1])) {
		ui_toast(TR(DUAL_TOAST_B_IS_CURRENT, "B is the channel you are on: pick another"));
		ref[0] = keep[0];
		ref[1] = keep[1];
		return false;
	}
	if (ui_st.scanning) {
		ui_svc_scan(false);
		ui_st.scanning = false;
	}
	if (!apply(0)) {
		ref[0] = keep[0];
		ref[1] = keep[1];
		return false;
	}
	b_known = true;
	watch_on(d);
	ui_toast(TR(DUAL_TOAST_ON, "Dual watch on"));
	return true;
}

// Off: the radio stays on the selected channel. `asked`: the UI asks the radio to stop; else the radio has stopped
// already (a stop asked for elsewhere, view.dual_stops): nothing to ask, and no grace before a watch started after it
// is taken on (adopt_poll), as the next one may come at once (the debug link: a stop, then a start)
static void stop(bool asked)
{
	ui_dual_t *d = dual();
	if (!d->on)
		return;
	if (asked) {
		ui_svc_dual(NULL, 0);	// the radio stops on the selected channel
		off_ms = ui_st.now_ms;
	}
	d->on = false;
	d->back_to = UI_DUAL_NONE;
	ui_toast(d->sel ? TR(DUAL_TOAST_OFF_ON_B, "Dual watch off: on B") :
		TR(DUAL_TOAST_OFF_ON_A, "Dual watch off: on A"));
	if (d->sel) {
		// The radio stays on B: the next start has it as A and the old A as B, the same pair
		ui_dual_ref_t t = ref[0];
		ref[0] = ref[1];
		ref[1] = t;
		static ui_dual_pane_t p;	// static: not on the UI task's stack
		p = d->pane[0];
		d->pane[0] = d->pane[1];
		d->pane[1] = p;
		d->sel = 0;
	}
	state_save();
}

void ui_dual_stop(void)
{
	stop(true);
}

// Back on Home with nothing else to clear: the first press says how to stop the watch, a second one soon after stops it.
// Back is pressed without much thought; one press must not end it (docs/ux/dual-watch.md)
void ui_dual_back(void)
{
	if (back_ms != 0 && ui_st.now_ms - back_ms < BACK_AGAIN_MS) {
		back_ms = 0;
		ui_dual_stop();
		return;
	}
	back_ms = ui_st.now_ms != 0 ? ui_st.now_ms : 1;
	ui_toast(TR(DUAL_TOAST_BACK_AGAIN_STOPS, TEXT_ALT_OPEN "Press Back again to stop dual watch"
		TEXT_ALT_NEXT "Back again: stop watch"
		    TEXT_ALT_CLOSE));
}

void ui_dual_select(uint8_t pane)
{
	ui_dual_t *d = dual();
	if (!d->on || pane == d->sel)
		return;
	d->back_to = UI_DUAL_NONE;	// the user's choice ends talk back
	if (apply(pane)) {
		state_save();
		ui_toast(pane ? TR(DUAL_TOAST_TALKING_ON_B, "Talking on B") :
			TR(DUAL_TOAST_TALKING_ON_A, "Talking on A"));
	}
}

// Talk back (the setting): a call ended on the other channel, so PTT talks there for TALK_BACK_MS, then goes back
static void talk_back(ui_dual_t *d, uint8_t pane, uint32_t now)
{
	uint8_t from = d->back_to != UI_DUAL_NONE ? d->back_to : d->sel;
	if (!apply(pane))
		return;
	d->back_to = from;
	d->back_ms = now + TALK_BACK_MS;
	ui_toast(pane ? TR(DUAL_TOAST_TALK_BACK_ON_B, "Talk back on B") :
		TR(DUAL_TOAST_TALK_BACK_ON_A, "Talk back on A"));
}

static void talk_back_poll(ui_dual_t *d, const radio_view_t *v, uint32_t now)
{
	if (d->back_to == UI_DUAL_NONE)
		return;
	if (v->state == RS_TX || d->pane[d->sel].rx) {
		d->back_ms = now + TALK_BACK_MS;	// a reply, or the other station again: the time starts over
		return;
	}
	if ((int32_t)(now - d->back_ms) < 0)
		return;
	uint8_t to = d->back_to;
	d->back_to = UI_DUAL_NONE;
	if (to != d->sel && apply(to))
		ui_toast(to ? TR(DUAL_TOAST_TALKING_ON_B, "Talking on B") :
			TR(DUAL_TOAST_TALKING_ON_A, "Talking on A"));
}

// Pane `pane` is another channel now (it was `old`): the last call and the calls list forget it, Home shows the new one
static void pane_changed(uint8_t pane, const ui_dual_ref_t *old)
{
	ui_dual_t *d = dual();
	if (pane == 1)
		b_known = true;
	if (!old->vfo && ref[pane].vfo) {
		chan[pane] = *old;	// the VFO key goes back to it
		chan_ok[pane] = true;
#if CONFIG_ZONE_WRITE
		chan_num[pane] = codeplug_zone(old->zone, z) && old->pos < z->count ? z->channels[old->pos] : 0;
		chan_ok[pane] = chan_num[pane] != 0;
#endif
	}
	snap[pane].valid = false;
	if (d->last == pane)
		d->last = UI_DUAL_NONE;	// the last call was on the old channel
	d->ended[pane] = false;
	uint8_t keep = 0;		// and so were its calls in the list
	for (uint8_t k = 0; k < d->calls; k++)
		if (d->hist[k].pane != pane)
			d->hist[keep++] = d->hist[k];
	d->calls = keep;
	pane_fill(pane);
	state_save();
}

// Pane `pane` becomes r (a channel of any zone, or the VFO); starts the watch when it is off. False (with a toast)
// when it can't
static bool set_pane(uint8_t pane, const ui_dual_ref_t *r)
{
	ui_dual_t *d = dual();
	if (!d->on)
		return ui_dual_start(r);
	if (ref_same(r, &ref[!pane])) {
		ui_toast(pane ? TR(DUAL_TOAST_THAT_IS_A, "That is A: pick another") :
			TR(DUAL_TOAST_THAT_IS_B, "That is B: pick another"));
		return false;
	}
	d->back_to = UI_DUAL_NONE;
	ui_dual_ref_t old = ref[pane];
	ref[pane] = *r;
	if (!apply(d->sel)) {
		ref[pane] = old;
		return false;
	}
	pane_changed(pane, &old);
	return true;
}

// Nowhere for the selected channel to go in zone zi: its channels are the other pane's, or none the radio can watch
static void toast_none_here(uint16_t zi)
{
	const ui_dual_t *d = dual();
	// z holds zone zi (the callers). The other pane has the channel only if the zone has no third one: others are
	// skipped because they can't be watched
	uint16_t rest = z->count;
	rest -= rest > 0 && !ref[d->sel].vfo && ref[d->sel].zone == zi;
	rest -= rest > 0 && !ref[!d->sel].vfo && ref[!d->sel].zone == zi;
	if (ref[!d->sel].vfo || ref[!d->sel].zone != zi || rest > 0)
		ui_toast(TR(DUAL_TOAST_CANT_WATCH_CHANNEL, TEXT_ALT_OPEN "Can't watch that channel: pick another"
			    TEXT_ALT_NEXT "Can't watch that channel" TEXT_ALT_CLOSE));
	else
		ui_toast(d->sel ? TR(DUAL_TOAST_A_HAS_OTHER_CHANNEL, TEXT_ALT_OPEN "No other channel here: A has it"
				     TEXT_ALT_NEXT "A has the other channel" TEXT_ALT_CLOSE) :
				  TR(DUAL_TOAST_B_HAS_OTHER_CHANNEL, TEXT_ALT_OPEN "No other channel here: B has it"
				     TEXT_ALT_NEXT "B has the other channel" TEXT_ALT_CLOSE));
}

// Up / Down and the knob on Home: the selected channel moves through its zone (the other channel and those that can't be
// watched are skipped), or the VFO steps its frequency
static void step_selected(int dir)
{
	ui_dual_t *d = dual();
	ui_dual_ref_t *r = &ref[d->sel];
	if (r->vfo) {
		radio_req_vfo_step((int8_t)dir);
		apply(d->sel);
		pane_fill(d->sel);
		return;
	}
	if (!codeplug_zone(r->zone, z))
		return;
	if (z->count < 2) {
		ui_toast(TR(DUAL_TOAST_ONE_CHANNEL_IN_ZONE, TEXT_ALT_OPEN "Only one channel in this zone"
			TEXT_ALT_NEXT "One channel in zone"
			    TEXT_ALT_CLOSE));
		return;
	}
	ui_dual_ref_t next = *r;
	for (uint16_t n = 0; n < z->count; n++) {
		next.pos = (uint16_t)((next.pos + z->count + dir) % z->count);
		if (ref_same(&next, r) || (!ref_same(&next, &ref[!d->sel]) && can_watch(&next)))
			break;
	}
	if (ref_same(&next, r)) {
		toast_none_here(r->zone);
		return;
	}
	ui_dual_ref_t old = *r;
	*r = next;
	if (!apply(d->sel)) {
		*r = old;
		return;
	}
	pane_changed(d->sel, &old);
}

bool ui_dual_home_key(const input_event_t *ev)
{
	ui_dual_t *d = dual();
	if (!d->on)
		return false;
	bool press = ev->gesture == GESTURE_PRESS;
	bool nav = ev->gesture == GESTURE_PRESS || ev->gesture == GESTURE_REPEAT || ev->gesture == GESTURE_LONG;
	switch (ev->action) {
	case ACT_NAV_UP:
	case ACT_NAV_DOWN:
		if (!nav || ui_st.entry)
			return false;
		if (ui_st.updown == 1)	// Settings > Keys > Up/Down: Zone
			ui_dual_zone_step(ev->action == ACT_NAV_UP ? 1 : -1);
#if CONFIG_DMR
		// Talk target, as on the single Home: the selected DMR channel's talk targets (#1116); the knob still steps
		// the channel
		else if (ui_st.updown == 2 && !ui_view()->vfo && ui_view()->ch.mode == RADIO_MODE_DMR &&
			 ui_talk_step(ev->action == ACT_NAV_UP ? 1 : -1))
			;
#endif
		else
			step_selected(ev->action == ACT_NAV_UP ? 1 : -1);
		return true;
	case ACT_ENC_STEP:
		if (ui_st.entry)
			return false;
		for (int n = ev->value < 0 ? -ev->value : ev->value; n > 0; n--)
			step_selected(ev->value > 0 ? 1 : -1);
		return true;
	case ACT_NAV_LEFT:
	case ACT_NAV_RIGHT:
		// A board with an A/B key switches there, so its arrows stay the zone keys, as on the single Home (#1434)
		if (!press || ui_svc_ab_key())
			return false;
		ui_dual_select(ev->action == ACT_NAV_RIGHT ? 1 : 0);
		return true;
	case ACT_CONTEXT:
		if (!press || ui_st.entry)
			return false;
		// Home commits typed VFO digits with #; the actions open only with no entry in progress.
		ui_push(SCR_DUAL, 0);
		return true;
	default:
		return false;
	}
}

// The A/B key (a side key function, or a board's A/B key): the other channel. It does nothing else: the Dual watch
// key (the same key held, on most radios) starts the watch
void ui_dual_ab_key(void)
{
	ui_dual_t *d = dual();
	if (d->on)
		ui_dual_select(!d->sel);
	else
		ui_toast(TR(DUAL_TOAST_TURN_ON_FIRST, TEXT_ALT_OPEN "Turn on dual watch first"
			TEXT_ALT_NEXT "Dual watch is off" TEXT_ALT_CLOSE));
}

// The selected channel to zone zi, on its first channel that isn't the other one and can be watched. False: the zone has
// no such channel
static bool zone_enter_first(uint16_t zi)
{
	ui_dual_t *d = dual();
	static char msg[CODEPLUG_NAME_LEN + 12];
	if (!codeplug_zone(zi, z))
		return false;
	ui_dual_ref_t r = { false, zi, 0 };
	while (r.pos < z->count && (ref_same(&r, &ref[!d->sel]) || !can_watch(&r)))
		r.pos++;
	if (r.pos >= z->count)
		return false;
	sbuf_t b;	// the name first: set_pane reads zones into ui_tmp_zone
	sb_init(&b, msg, sizeof msg);
	sb_str(&b, d->sel ? TR(DUAL_TOAST_B_ZONE, "B zone: ") : TR(DUAL_TOAST_A_ZONE, "A zone: "));
	sb_str(&b, z->name);
	if (ref_same(&r, &ref[d->sel]) || set_pane(d->sel, &r))
		ui_toast(msg);
	return true;
}

// The zone keys while it runs: the selected channel goes to the next or previous zone (from the VFO, the zone the
// radio was last on), on its first channel that isn't the other one. A zone with no such channel is passed over
static void zone_to(uint16_t zi, int dir)
{
	uint16_t n = codeplug_zone_count();
	for (uint16_t k = 0; k < n; k++, zi = (uint16_t)((zi + n + dir) % n))
		if (zone_enter_first(zi))
			return;
	ui_toast(TR(DUAL_TOAST_NO_OTHER_ZONE, "No other zone"));
}

// A zone picked in the Zones list or Find: as the zone keys, but a zone with no channel but the other one stays
// unpicked. A plain zone request would tune its first channel, and that being the other one selects it (#1057)
bool ui_dual_zone_pick(uint16_t zi)
{
	ui_dual_t *d = dual();
	if (!d->on)
		return false;
	ui_go_home();
	if (zone_enter_first(zi))
		return true;
	if (!codeplug_zone(zi, z) || z->count == 0)
		ui_toast(TR(ZONE_EMPTY_NO_CHANNELS, "Empty zone"));
	else
		toast_none_here(zi);
	return true;
}

bool ui_dual_zone_step(int dir)
{
	ui_dual_t *d = dual();
	if (!d->on)
		return false;
	uint16_t n = codeplug_zone_count();
	if (n < 2 && !ref[d->sel].vfo) {
		ui_toast(TR(ZONE_TOAST_ONLY_ONE, "Only one zone"));
		return true;
	}
	const ui_dual_ref_t *r = &ref[d->sel];
	uint16_t from = r->vfo ? ui_view()->zone_index : r->zone;
	zone_to(r->vfo ? from : (uint16_t)((from + n + dir) % n), dir);
	return true;
}

bool ui_dual_zone_home(void)
{
	if (!dual()->on)
		return false;
	zone_to(0, 1);
	return true;
}

// Dual watch on with the last B (the first time, or when the last B can't be watched, the next channel: B is changed
// as while it runs), or off: Quick tile 7, the Dual watch key, long SK2
void ui_dual_key(void)
{
	ui_go_home();
	if (dual()->on) {
		ui_dual_stop();
	} else if (b_last() && can_watch(&ref[1])) {
		ui_dual_start(&ref[1]);
	} else {
		ui_dual_ref_t here, b;
		ref_here(ui_view(), &here);
		if (b_default(&here, &b))
			ui_dual_start(&b);
		else
			ui_toast(TR(DUAL_TOAST_NO_OTHER_CHANNEL, TEXT_ALT_OPEN "No other channel to watch"
				TEXT_ALT_NEXT "No other channel"
				    TEXT_ALT_CLOSE));
	}
}

// What comes in on pane p without a caller to name: the pane's mode (AM in the air band)
static const char *signal_word(const ui_dual_pane_t *p, bool dmr)
{
	if (dmr || p->mode == RADIO_MODE_DMR)
		return TR(DUAL_VALUE_DMR_CALL, "DMR call");
	if (p->mode == RADIO_MODE_P25)
		return TR(DUAL_VALUE_P25_CALL, "P25 call");
	if (p->mode == RADIO_MODE_NXDN)
		return TR(DUAL_VALUE_NXDN_CALL, "NXDN call");
	if (p->mode == RADIO_MODE_YSF)
		return TR(DUAL_VALUE_YSF_CALL, "YSF call");
	return p->am ? TR(DUAL_VALUE_AM_SIGNAL, "AM signal") : TR(DUAL_VALUE_FM_SIGNAL, "FM signal");
}

// "Joe Smith TG 91", with "Joe Smith" as the shorter alternate (font.h): the caller's name gives way last. Without a
// DMR caller: what pane p hears ("FM signal")
static void caller_text(char *out, size_t len, const ui_dual_pane_t *p, bool dmr, uint32_t src, const char *name,
			uint32_t dst, bool group)
{
	sbuf_t b;
	sb_init(&b, out, len);
	if (!dmr || (!src && !dst)) {
		sb_str(&b, signal_word(p, dmr));
		return;
	}
	sb_str(&b, TEXT_ALT_OPEN);
	for (int alt = 0; alt < 2; alt++) {
		if (name[0])
			sb_str(&b, name);
		else
			sb_u32(&b, src, 1);
		if (alt == 0) {
			if (group) {
				sb_str(&b, " TG ");
				sb_u32(&b, dst, 1);
			} else {
				sb_str(&b, TR(DUAL_VALUE_TO_YOU, " to you"));
			}
			sb_str(&b, TEXT_ALT_NEXT);
		}
	}
	sb_str(&b, TEXT_ALT_CLOSE);
}

#if CONFIG_YSF
// "DN: N1ABC 12km", "DN: N1ABC", "N1ABC": the callsign gives way last (caller_buf holds all three of a
// callsign up to 9 characters)
static void caller_ysf(char *out, size_t len, const ui_dual_rx_t *x)
{
	sbuf_t b;

	sb_init(&b, out, len);
	sb_str(&b, TEXT_ALT_OPEN);
	if (x->gps_range && strlen(x->src_name) <= 9) {
		sb_ysf_caller(&b, x->ysf_sub, x->src_name);
		sb_chr(&b, ' ');
		sb_u32(&b, (x->gps_dist_m + 500u) / 1000u, 1);
		sb_str(&b, "km" TEXT_ALT_NEXT);
	}
	sb_ysf_caller(&b, x->ysf_sub, x->src_name);
	sb_str(&b, TEXT_ALT_NEXT);
	sb_str(&b, x->src_name);
	sb_str(&b, TEXT_ALT_CLOSE);
}
#endif

// A call that ended on pane i goes to the top of the list
static void call_ended(ui_dual_t *d, uint8_t i, uint32_t now)
{
	const unsigned n = sizeof d->hist / sizeof d->hist[0];
	d->last = i;
	d->last_ms = now;
	d->ended[i] = true;
	d->ended_ms[i] = now;
	strcpy(d->caller, d->pane[i].caller);
	memmove(&d->hist[1], &d->hist[0], (n - 1) * sizeof d->hist[0]);
	d->hist[0].pane = i;
	d->hist[0].ms = now;
	strcpy(d->hist[0].caller, d->pane[i].caller);
	if (d->calls < n)
		d->calls++;
}

// The watch ends without the user only when it can't go on: then the toast says where the radio is
static void watch_lost(ui_dual_t *d, const radio_view_t *v)
{
	static char msg[CODEPLUG_NAME_LEN + 24];
	ui_svc_dual(NULL, 0);
	off_ms = ui_st.now_ms;
	d->on = false;
	d->back_to = UI_DUAL_NONE;
	state_save();
	sbuf_t b;
	sb_init(&b, msg, sizeof msg);
	sb_str(&b, TR(DUAL_TOAST_OFF_ON, "Dual watch off: on "));
	if (v->vfo)
		sb_freq(&b, v->ch.rx_hz);
	else
		sb_str(&b, v->ch.name);
	ui_toast(msg);
}

// The radio isn't watching: a change to the selected channel retuned it (a quick setting), it transmitted, hotspot
// mode ended, or a menu, the debug link or a codeplug write moved it. Only the user ends the watch, so it goes on: a
// move to the other channel selects it, a move to a third makes that the selected one. False: it couldn't go on
static bool watch_again(ui_dual_t *d, const radio_view_t *v)
{
	if (v->scan != 0) {	// a zone or band scan in its place (the debug link): asked for, so it stands
		d->on = false;
		d->back_to = UI_DUAL_NONE;
		state_save();
		ui_toast(TR(DUAL_TOAST_OFF_SCANNING, "Dual watch off: scanning"));
		return false;
	}
	uint8_t t = tuned_pane(v);
	if (!was_tx && t != d->sel) {
		if (t != UI_DUAL_NONE) {
			d->sel = t;
			d->back_to = UI_DUAL_NONE;
			ui_toast(t ? TR(DUAL_TOAST_TALKING_ON_B, "Talking on B") :
				TR(DUAL_TOAST_TALKING_ON_A, "Talking on A"));
		} else {
			ui_dual_ref_t old = ref[d->sel];
			ref_here(v, &ref[d->sel]);
			d->back_to = UI_DUAL_NONE;
			pane_changed(d->sel, &old);
		}
	}
	if (!ui_svc_dual(ref, d->sel)) {
		watch_lost(d, v);
		return false;
	}
	started_ms = ui_st.now_ms;
	state_save();
	return true;
}

#if CONFIG_ZONE_WRITE
// The zone editor moved zone indexes (zone_edit.h) or changed a zone: the references kept here follow. The panes'
// zones are mapped (find_again then finds their channels by number, starting there); the VFO key's channel is found
// again by number from its mapped zone; the last B and A, kept while the watch is off, are dropped when their zone
// was deleted or the codeplug changed, and B is then found again from the saved setting (a channel number, b_last)
static void follow_zones(const ui_dual_t *d)
{
	uint32_t to = zone_edit_shifts();
	bool changed = codeplug_serial() != serial_seen;
	if ((to == zones_seen && !changed) || zone_edit_busy())
		return;
	serial_seen = codeplug_serial();
	uint16_t out;
	for (uint8_t i = 0; i < 2; i++) {
		if (!ref[i].vfo && zone_edit_map(zones_seen, to, ref[i].zone, &out) != ZONE_MAP_LOST)
			ref[i].zone = out;
		if (chan_ok[i]) {
			if (zone_edit_map(zones_seen, to, chan[i].zone, &out) != ZONE_MAP_LOST)
				chan[i].zone = out;
			chan_ok[i] = find_code(chan_num[i], chan[i].zone, &chan[i]);
		}
	}
	if (zone_edit_map(zones_seen, to, pick_zone, &out) != ZONE_MAP_LOST)
		pick_zone = out;
	zones_seen = to;
	if (!d->on) {
		b_known = false;	// b_last finds it again by its number
		a_known = false;
	}
}
#endif

// The codeplug changed (the CPS, a channel edit): the panes' channels are found again by number. False: one is gone
// and the watch ended
static bool find_again(ui_dual_t *d)
{
	cp_serial = codeplug_serial();
	for (uint8_t i = 0; i < 2; i++) {
		if (ref[i].vfo)
			continue;
		ui_dual_ref_t r;
		if (!find_code(d->pane[i].number, ref[i].zone, &r) || ref_same(&r, &ref[!i])) {
			watch_lost(d, ui_view());
			return false;
		}
		ref[i] = r;
		if (snap[i].channel_number == d->pane[i].number) {	// a save compares the snapshot's place with the radio's
			snap[i].zone_index = r.zone;
			snap[i].zone_pos = r.pos;
		}
		pane_fill(i);
	}
	if (!ui_svc_dual(ref, d->sel)) {
		watch_lost(d, ui_view());
		return false;
	}
	started_ms = ui_st.now_ms;
	return true;
}

// Power on: the watch comes back as it was at power off, once the radio is on its channel (the selected one)
static bool resume_poll(ui_dual_t *d, const radio_view_t *v)
{
	if (!resume)
		return false;
	if (v->hotspot || (!v->vfo && v->zone_size == 0))
		return false;	// not on a channel yet
	resume = false;
	int32_t code = ui_svc_setting_get(UI_SET_DUAL_B);
	if (!(code & UI_DUAL_ON))
		return false;
	uint8_t sel = (code & UI_DUAL_B_SEL) ? 1 : 0;
	ui_dual_ref_t other;
	if (!find_code(code & UI_DUAL_CODE, v->zone_index, &other))
		return false;
	ref_here(v, &ref[sel]);
	ref[!sel] = other;
	if (ref_same(&ref[0], &ref[1]) || !ui_svc_dual(ref, sel))
		return false;
	d->sel = sel;
	started_ms = ui_st.now_ms;
	b_known = true;
	watch_on(d);
	ui_toast(TR(DUAL_TOAST_ON, "Dual watch on"));
	return true;
}

// The radio watches without the UI: another task (the debug link's scan dual) started it. It is the same watch as one
// started here, so Home shows it and the rules apply (only a stop asked for ends it)
static bool adopt_poll(ui_dual_t *d, const radio_view_t *v)
{
	ui_dual_ref_t r[2];
	uint8_t sel;
	if (v->scan != 3 /* SCAN_DUAL */ || ui_st.now_ms - off_ms < START_GRACE_MS || !ui_svc_dual_get(r, &sel))
		return false;
	ref[0] = r[0];
	ref[1] = r[1];
	d->sel = sel ? 1 : 0;
	b_known = true;
	started_ms = ui_st.now_ms;
	watch_on(d);
	ui_toast(TR(DUAL_TOAST_ON, "Dual watch on"));
	return true;
}

// The VFO key while it runs: the selected channel becomes its own VFO and back (to the channel it was), the watch goes
// on. False: the watch is off
bool ui_dual_vfo_key(void)
{
	ui_dual_t *d = dual();
	if (!d->on)
		return false;
	uint8_t sel = d->sel;
	if (!ref[sel].vfo) {
		ui_dual_ref_t vfo = vfo_for(sel);
		if (set_pane(sel, &vfo))
			ui_toast(sel ? TR(DUAL_TOAST_B_VFO, "B: VFO") : TR(DUAL_TOAST_A_VFO, "A: VFO"));
		return true;
	}
	if (chan_ok[sel] && !ref_same(&chan[sel], &ref[!sel])) {
		ui_dual_ref_t r = chan[sel];
		if (set_pane(sel, &r))
			ui_toast(TR(VFO_TOAST_BACK_TO_CHANNELS, "Back to channels"));
		return true;
	}
	zone_to(ui_view()->zone_index, 1);	// the first channel of the last zone that isn't the other one
	return true;
}

// Every UI tick: which panes hear a call (both at once on a radio with two receivers), the last calls and their
// panes, the watch going on after a transmission. True: redraw
// Not inlined: its frame would add to ui_task's, which is on the UI's deepest drawing path (stack-check.md)
__attribute__((noinline)) bool ui_dual_tick(const radio_view_t *v, uint32_t now)
{
	ui_dual_t *d = dual();
	// Another task (the debug link) stopped the watch or selected the other channel: asked for, as a key would be
	bool stop_asked = seen_ok && v->dual_stops != stops_seen;
	bool sel_asked = seen_ok && v->dual_sel != sel_seen;
	stops_seen = v->dual_stops;
	sel_seen = v->dual_sel;
	seen_ok = true;
#if CONFIG_ZONE_WRITE
	if (zone_edit_busy())
		return false;	// a zone write under way: the codeplug and the zone indexes are read once it is done
	follow_zones(d);
#endif
	if (!d->on)
		return resume_poll(d, v) || adopt_poll(d, v);
	if (v->hotspot)
		return false;	// the host has the radio; the watch comes back after
	if (stop_asked && v->scan != 3 /* SCAN_DUAL */) {
		stop(false);
		return true;
	}
	bool dirty = false;
	// Followed even when the watch has ended since: a channel request right after the select ends it before this tick
	if (sel_asked && v->dual_sel != d->sel) {
		d->sel = v->dual_sel ? 1 : 0;
		d->back_to = UI_DUAL_NONE;
		state_save();
		ui_toast(d->sel ? TR(DUAL_TOAST_TALKING_ON_B, "Talking on B") :
			TR(DUAL_TOAST_TALKING_ON_A, "Talking on A"));
		dirty = true;
	}
	if (v->state == RS_TX)
		was_tx = true;
	if (codeplug_serial() != cp_serial && !find_again(d))
		return true;
	if (v->scan != 3 /* SCAN_DUAL */ && now - started_ms >= START_GRACE_MS && v->state != RS_TX) {
		if (!watch_again(d, v))
			return true;
		dirty = true;
	}
	if (v->state != RS_TX)
		was_tx = false;
	for (uint8_t i = 0; i < 2; i++) {
		if (refill[i]) {
			refill[i] = false;
			pane_fill(i);
			dirty = true;
		}
	}

	// What each pane hears now: its own receiver's report, or the one receiver's on the pane it is tuned to
	static ui_dual_rx_t r[2];	// static: not on the UI task's stack
	memset(r, 0, sizeof r);
	bool own = d->both && ui_svc_dual_rx(v, 0, &r[0]) && ui_svc_dual_rx(v, 1, &r[1]);
	if (!own) {
		memset(r, 0, sizeof r);
		uint8_t t = v->state == RS_RX ? tuned_pane(v) : UI_DUAL_NONE;
		if (t != UI_DUAL_NONE) {
			ui_dual_rx_t *x = &r[t];
			x->active = x->heard = true;
			x->rssi_dbm = v->rssi_dbm;
			x->dmr = shown_mode(&v->ch) == RADIO_MODE_DMR;	// a P25, NXDN or YSF record keeps DMR
#if CONFIG_YSF
			if (shown_mode(&v->ch) == RADIO_MODE_YSF && v->ysf.src[0]) {
				x->ysf = true;
				x->ysf_sub = radio_ysf_sub(&v->ysf);
				str_copy(x->src_name, sizeof x->src_name, v->ysf.src);
				x->gps_range = v->ysf.gps_range;
				x->gps_dist_m = v->ysf.gps_dist_m;
				x->gps_bearing = v->ysf.gps_bearing;
			}
#endif
#if CONFIG_DMR
			x->src = v->dmr.call.src;
			x->dst = v->dmr.call.dst;
			x->group = v->dmr.call.group;
			if (!x->ysf)
				strncpy(x->src_name, v->dmr.call.src_name, sizeof x->src_name - 1);
#endif
		}
	}
	uint8_t sel0 = d->sel, back0 = d->back_to;
	uint8_t heard = UI_DUAL_NONE;
	for (uint8_t i = 0; i < 2; i++) {
		ui_dual_pane_t *p = &d->pane[i];
		ui_dual_rx_t *x = &r[i];
		if (p->rx && !x->active) {
			call_ended(d, i, now);
			if (d->talk_back && i != d->sel && v->state != RS_TX)
				talk_back(d, i, now);
		}
		if (x->active) {
#if CONFIG_YSF
			if (x->ysf)
				caller_ysf(caller_buf, sizeof caller_buf, x);
			else
#endif
				caller_text(caller_buf, sizeof caller_buf, p, x->dmr, x->src, x->src_name, x->dst, x->group);
			if (strcmp(caller_buf, p->caller) != 0) {
				strcpy(p->caller, caller_buf);
				dirty = true;
			}
			if (x->heard || heard == UI_DUAL_NONE)
				heard = i;
		}
#if CONFIG_YSF
		bool range = x->active && x->ysf && x->gps_range;
		if (p->range != range || p->dist_m != x->gps_dist_m || p->bearing != x->gps_bearing)
			dirty = true;
		p->range = range;
		p->dist_m = x->gps_dist_m;
		p->bearing = x->gps_bearing;
#endif
		bool busy = !own && !x->active && (v->dual_busy & (1u << i)) != 0;
		if (p->rx != x->active || p->heard != x->heard || p->rssi_dbm != x->rssi_dbm || p->busy != busy)
			dirty = true;
		p->busy = busy;
		p->rx = x->active;
		p->heard = x->heard;
		p->rssi_dbm = x->rssi_dbm;
	}
	if (heard != d->rx) {
		d->rx = heard;
		if (heard != UI_DUAL_NONE)
			strcpy(d->caller, d->pane[heard].caller);
		dirty = true;
	}
	talk_back_poll(d, v, now);
	return dirty || d->sel != sel0 || d->back_to != back0;
}

// ======================= Dual watch actions (# on Home while it runs) =======================

enum { DA_SELECT, DA_CHANGE_A, DA_CHANGE_B, DA_CALLER, DA_STOP, DA_XBAND, DA_XBAND_ID, DA_COUNT };

// Crossband repeat and its callsign ID are the last rows, on a radio that can
static uint16_t actions_count(void) { return CONFIG_CROSSBAND && ui_svc_xband_can() ? DA_COUNT : DA_XBAND; }

#if CONFIG_CROSSBAND
static const char *xband_word(uint8_t mode)
{
	return mode == RADIO_XBAND_TONES ? TR(DUAL_VALUE_XBAND_TONES, "Tones only") : mode ? TR(VALUE_ON, "On") :
		TR(VALUE_OFF, "Off");
}

// Off, on, tones only, off. It needs a channel on each side of 300 MHz, both FM, or two DMR ones in direct mode with one color
// code, on any two frequencies, or one of each (radio_sm.c xband_kind, xband_dmr_pair, xband_mixed_pair). DMR has no tones
static void xband_next(void)
{
	const ui_dual_pane_t *p = dual()->pane;
	uint8_t mode = (uint8_t)((ui_view()->xband_on + 1u) % RADIO_XBAND_MODES);
	bool bands = (p[0].rx_hz < 300000000u) != (p[1].rx_hz < 300000000u);
	bool apart = p[0].rx_hz >= p[1].rx_hz + 12500u || p[1].rx_hz >= p[0].rx_hz + 12500u;
	bool dmr = ui_svc_xband_dmr() && p[0].mode == RADIO_MODE_DMR && p[1].mode == RADIO_MODE_DMR;

	bool one_dmr = ui_svc_xband_mixed() && ((p[0].mode == RADIO_MODE_DMR && p[1].mode == RADIO_MODE_FM) ||
						(p[0].mode == RADIO_MODE_FM && p[1].mode == RADIO_MODE_DMR));
	const ui_dual_pane_t *d = &p[p[1].mode == RADIO_MODE_DMR], *f = &p[p[1].mode != RADIO_MODE_DMR];	// one_dmr: which is which

	if (dmr && mode == RADIO_XBAND_TONES) {
		mode = RADIO_XBAND_OFF;
	}
	if (mode != RADIO_XBAND_OFF && dmr && !(apart && p[0].simplex && p[1].simplex && p[0].cc == p[1].cc)) {
		ui_toast(TR(DUAL_TOAST_XBAND_DMR_NEEDS, "DMR: needs two frequencies, no offset, one color code"));
		return;
	}
	if (mode != RADIO_XBAND_OFF && one_dmr && !(bands && d->simplex && !f->tx_tone)) {
		ui_toast(TR(DUAL_TOAST_XBAND_MIXED_NEEDS, "FM and DMR: two bands, no DMR offset, no FM TX tone"));
		return;
	}
	if (mode != RADIO_XBAND_OFF && !dmr && !one_dmr && (p[0].mode != RADIO_MODE_FM || p[1].mode != RADIO_MODE_FM || !bands)) {
		ui_toast(TR(DUAL_TOAST_XBAND_NEEDS, "Needs A and B in FM on two bands"));
		return;
	}
	ui_svc_xband(mode);
}

// The callsign ID's interval: off, 5, 10, 15, 30 min, off (radio_cwid_interval_ms)
static const uint8_t xband_id_min[] = { 0, 5, 10, 15, 30 };

static uint8_t xband_id_code(void)
{
	int32_t v = ui_svc_setting_get(UI_SET_SFR_CWID);
	return v > 0 && v < (int32_t)sizeof xband_id_min ? (uint8_t)v : 0;
}

static void xband_id_next(void)
{
	if (xband_id_code() == 0 && !ui_svc_xband_id_ok()) {
		ui_toast(TR(DUAL_TOAST_ID_NEEDS_CALL, "Set the radio name to your callsign"));
		return;
	}
	int32_t code = (xband_id_code() + 1) % (int32_t)sizeof xband_id_min;
	if (ui_svc_setting_set(UI_SET_SFR_CWID, code))
		ui_svc_apply(UI_SET_SFR_CWID, code);	// the radio core takes and stores it
}
#endif

// The last caller and how long ago: "Joe Smith TG 91 10s ago", "Joe Smith 10s ago", then the caller alone
static void caller_age(sbuf_t *b, const char *caller, uint32_t ms)
{
	char alt[48];
	bool more = true;
	sb_str(b, TEXT_ALT_OPEN);
	for (int level = 0; more; level++) {
		gfx_text_alt(caller, level, alt, sizeof alt, &more);
		sb_str(b, alt);
		sb_chr(b, ' ');
		sb_age_long(b, ms);
		sb_str(b, TEXT_ALT_NEXT);
		if (!more)
			sb_str(b, alt);
	}
	sb_str(b, TEXT_ALT_CLOSE);
}

static void pane_value(sbuf_t *b, uint8_t i)
{
	const ui_dual_pane_t *p = &dual()->pane[i];
	if (p->vfo) {
		sb_str(b, "VFO ");
		sb_freq(b, p->rx_hz);
	} else {
		sb_str(b, TEXT_ALT_OPEN);
		sb_u32(b, p->number, 1);
		sb_chr(b, ' ');
		sb_str(b, p->name);
		sb_str(b, TEXT_ALT_NEXT);
		sb_str(b, p->name);
		sb_str(b, TEXT_ALT_CLOSE);
	}
}

static void actions_item(uint16_t i, ui_item_t *it)
{
	const ui_dual_t *d = dual();
	uint8_t other = !d->sel;
	sbuf_t b, vb;
	sb_init(&b, it->label, sizeof it->label);
	sb_init(&vb, it->value, sizeof it->value);
	item_num_set(it, (uint16_t)(i + 1u));
	switch (i) {
	case DA_SELECT:
		sb_str(&b, other ? TR(DUAL_ROW_TALK_ON_B, "Talk on B") : TR(DUAL_ROW_TALK_ON_A, "Talk on A"));
		pane_value(&vb, other);
		break;
	case DA_CHANGE_A:
		sb_str(&b, TR(DUAL_ROW_CHANGE_A, "Change A"));
		pane_value(&vb, 0);
		break;
	case DA_CHANGE_B:
		sb_str(&b, TR(DUAL_ROW_CHANGE_B, "Change B"));
		pane_value(&vb, 1);
		break;
	case DA_CALLER:
		sb_str(&b, TR(DUAL_ROW_CALLER, "Caller"));
		if (!d->caller[0])
			it->flags |= UI_ITEM_DIM;
		else if (d->rx != UI_DUAL_NONE)
			sb_str(&vb, d->caller);		// on the air now
		else
			caller_age(&vb, d->caller, ui_st.now_ms - d->last_ms);
		break;
	case DA_STOP:
		sb_str(&b, d->sel ? TR(DUAL_ROW_STOP_ON_B, "Stop, stay on B") :
			TR(DUAL_ROW_STOP_ON_A, "Stop, stay on A"));
		break;
#if CONFIG_CROSSBAND
	case DA_XBAND:
		sb_str(&b, TR(DUAL_ROW_XBAND, "Crossband"));
		sb_str(&vb, xband_word(ui_view()->xband_on));
		break;
	case DA_XBAND_ID:
		sb_str(&b, TR(DUAL_ROW_XBAND_ID, "Callsign ID"));
		if (xband_id_code() == 0) {
			sb_str(&vb, TR(VALUE_OFF, "Off"));
		} else {
			sb_u32(&vb, xband_id_min[xband_id_code()], 1);
			sb_str(&vb, " min");
		}
		break;
#endif
	}
}

static void actions_select(uint16_t i, bool hold)
{
	(void)hold;
	switch (i) {
	case DA_SELECT:
		ui_go_home();
		ui_dual_select(!dual()->sel);
		break;
	case DA_CHANGE_A:
	case DA_CHANGE_B:
		ui_push(SCR_DUAL_PICK, i == DA_CHANGE_B);
		break;
	case DA_CALLER:
		ui_open_caller_actions();
		break;
	case DA_STOP:
		ui_go_home();
		ui_dual_stop();
		break;
#if CONFIG_CROSSBAND
	case DA_XBAND:
		xband_next();
		break;
	case DA_XBAND_ID:
		xband_id_next();
		break;
#endif
	}
}

const ui_scr_def_t ui_dual_screen = {
	.name = "dual", .flags = SF_LIST | SF_NUMBERED | SF_FIELD, .prefix = TRN(DUAL_TITLE, "Dual Watch"),
#if CONFIG_CROSSBAND
	.hint = TRN(HINT_1_7_PICK_BACK, "1-7 pick  Back"),
#else
	.hint = TRN(HINT_1_5_PICK_BACK, "1-5 pick  Back"),
#endif
	.count = actions_count, .item = actions_item, .select = actions_select,
};

// ======================= The channel picker for A or B (arg: the pane) =======================
// Raw row 0 is the zone (OK: another zone or the VFO), then the zone's channels. Digits filter by number and name

// The zone as pick_raw_count read it. The list asks for the count before every pass of labels, so a pass reads the
// zone once, not once a row
static zone_t pick_z;
static bool pick_z_ok;

static uint16_t pick_raw_count(void)
{
	pick_z_ok = codeplug_zone(pick_zone, &pick_z);
	return (uint16_t)(1u + (pick_z_ok ? pick_z.count : 0u));
}

static bool pick_raw_label(uint16_t raw, char *buf, uint8_t len)
{
	const zone_t *pz = &pick_z;
	char name[CODEPLUG_NAME_LEN + 1];
	sbuf_t b;
	sb_init(&b, buf, len);
	if (raw == 0) {
		sb_str(&b, TR(WORD_ZONE, "Zone"));
		return true;
	}
	if (!pick_z_ok || raw - 1u >= pz->count || !codeplug_channel_name(pz->channels[raw - 1u], name))
		return false;
	sb_u32(&b, pz->channels[raw - 1u], 1);
	sb_chr(&b, ' ');
	sb_str(&b, name);
	return true;
}

static void pick_enter(void)
{
	uint8_t pane = (uint8_t)ui_frame()->arg;
	const ui_dual_ref_t *r = &ref[pane];
	bool have = dual()->on || (pane == 1 && b_last());
	pick_zone = have && !r->vfo ? r->zone : ui_view()->zone_index;
	ui_filter_reset();
	// Focus the pane's channel, else the first channel after the zone row
	ui_frame()->focus = ui_filter_count() > 1 ? 1 : 0;
	for (uint16_t i = 0; have && !r->vfo && i < ui_filter_count(); i++)
		if (ui_filter_raw(i) == r->pos + 1u)
			ui_frame()->focus = i;
}

static void pick_item(uint16_t i, ui_item_t *it)
{
	uint16_t raw = ui_filter_raw(i);
	uint8_t pane = (uint8_t)ui_frame()->arg;
	const ui_dual_t *d = dual();
	sbuf_t b;
	// Read again: a zone edit elsewhere may have moved pick_zone since the list's last pass (and pick_raw_label below
	// then reads this copy)
	pick_z_ok = codeplug_zone(pick_zone, &pick_z);
	if (raw == 0) {
		pick_raw_label(0, it->label, sizeof it->label);
		if (pick_z_ok) {
			sb_init(&b, it->value, sizeof it->value);
			sb_str(&b, pick_z.name);
		}
		return;
	}
	if (!pick_z_ok || raw - 1u >= pick_z.count || !codeplug_channel(pick_z.channels[raw - 1u], &ui_tmp_ch))
		return;
	pick_raw_label(raw, it->label, sizeof it->label);
	sb_init(&b, it->value, sizeof it->value);
	ui_dual_ref_t r = { false, pick_zone, (uint16_t)(raw - 1u) };
	// The other channel can't be picked for this pane: named so (when the watch starts, A is the channel on view)
	ui_dual_ref_t other;
	if (d->on)
		other = ref[!pane];
	else
		ref_here(ui_view(), &other);
	bool on_a = ref_same(&r, &other);
	if (on_a) {
		sb_str(&b, pane ? "A" : "B");
		it->flags |= UI_ITEM_DIM;
		return;
	}
	// "146.940 FM", else "146.940": the channel's name gives way last
	sb_str(&b, TEXT_ALT_OPEN);
	sb_freq(&b, ui_tmp_ch.rx_hz);
	sb_chr(&b, ' ');
	uint8_t mode = shown_mode(&ui_tmp_ch);
	sb_str(&b, mode == RADIO_MODE_FM && radio_am_channel(&ui_tmp_ch) ? "AM" : ui_mode_name(mode));
	sb_str(&b, TEXT_ALT_NEXT);
	sb_freq(&b, ui_tmp_ch.rx_hz);
	sb_str(&b, TEXT_ALT_CLOSE);
	if (d->on && ref_same(&r, &ref[pane]))
		it->flags |= UI_ITEM_TEMP;	// the pane's channel now
}

static void pick_select(uint16_t i, bool hold)
{
	(void)hold;
	uint16_t raw = ui_filter_raw(i);
	uint8_t pane = (uint8_t)ui_frame()->arg;
	if (raw == 0) {
		ui_push(SCR_DUAL_ZONE, pane);
		return;
	}
	ui_dual_ref_t r = { false, pick_zone, (uint16_t)(raw - 1u) };
	ui_go_home();
	set_pane(pane, &r);
}

static const char *pick_title(void)
{
	return ui_frame()->arg ? "B" : "A";
}

const ui_scr_def_t ui_dual_pick_screen = {
	.name = "dual_pick", .flags = SF_LIST | SF_FILTER | SF_FIELD, .prefix = TRN(DUAL_TITLE_WATCH_ON, "Watch on"),
	.hint = TRN(DUAL_HINT_PICK, TEXT_ALT_OPEN "OK watch  0-9 find  Back"
		TEXT_ALT_NEXT "OK watch  Back" TEXT_ALT_CLOSE),
	.count = ui_filter_count, .item = pick_item, .select = pick_select, .title = pick_title,
	.enter = pick_enter,
	.filter = &(const ui_filter_def_t){ .raw_count = pick_raw_count, .raw_label = pick_raw_label },
};

// ======================= The zone for the picker, or the VFO =======================

static uint16_t zone_count(void) { return (uint16_t)(1u + codeplug_zone_count()); }

static void zone_item(uint16_t i, ui_item_t *it)
{
	if (i == 0) {
		strcpy(it->label, "VFO");
		if (ui_svc_vfo_get((uint8_t)vfo_for((uint8_t)ui_frame()->arg).pos, &ui_tmp_ch)) {
			sbuf_t b;
			sb_init(&b, it->value, sizeof it->value);
			sb_freq(&b, ui_tmp_ch.rx_hz);
		}
		return;
	}
	if (!codeplug_zone((uint16_t)(i - 1u), z))
		return;
	strcpy(it->label, z->name);
	if (i - 1u == pick_zone)
		it->flags |= UI_ITEM_TEMP;
}

static void zone_enter(void)
{
	ui_frame()->focus = (uint16_t)(pick_zone + 1u);
}

static void zone_select(uint16_t i, bool hold)
{
	(void)hold;
	uint8_t pane = (uint8_t)ui_frame()->arg;
	if (i == 0) {
		ui_dual_ref_t r = vfo_for(pane);
		ui_go_home();
		set_pane(pane, &r);
		return;
	}
	pick_zone = (uint16_t)(i - 1u);
	ui_pop();	// back to the picker, now on that zone
	ui_filter_reset();
	ui_frame()->focus = ui_filter_count() > 1 ? 1 : 0;
	ui_frame()->top = 0;
}

static const char *zone_title(void)
{
	return ui_frame()->arg ? "B" : "A";
}

const ui_scr_def_t ui_dual_zone_screen = {
	.name = "dual_zone", .flags = SF_LIST | SF_FIELD, .prefix = TRN(DUAL_TITLE_ZONE_FOR, "Zone for"),
	.hint = TRN(HINT_OK_PICK_BACK, "OK pick  Back"), .count = zone_count, .item = zone_item, .select = zone_select,
	.enter = zone_enter,
	.title = zone_title,
};
#endif
