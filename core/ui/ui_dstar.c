// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// D-STAR (docs/spec/ui.md 2.6): what the next transmission sends as UR, and the shortcuts that change it. CONTEXT on
// Home (or the talk target key) opens it on a D-STAR channel; Find ("dstar", "echo", "reflector") reaches it too. The
// rows only set UR, as the radio's owner would by hand: Call CQ and the last caller's callsign for now (until the
// channel changes or BACK on Home), the gateway commands (link, unlink, echo, information) for one transmission. Each
// sends the user Home, where the talk line says what PTT does now. The station (MY, its suffix, the message) is in
// Settings > My radio (ui_menus.c)
#include "config.h"
#if CONFIG_DSTAR	// the whole file
#include "ui_nav.h"
#include "fmt.h"
#include "i18n.h"
#include "radio/radio.h"

enum { DS_SEND_TO, DS_CQ, DS_REPLY, DS_ECHO, DS_LINK, DS_UNLINK, DS_INFO, DS_COUNT };

static bool on_dstar(void)
{
	return ui_view()->ch.mode == RADIO_MODE_DSTAR;
}

// A caller to call back: a header was heard, with a callsign in it. h: the transmission heard (ui_svc_dstar_heard)
static bool caller_heard(const radio_dstar_heard_t *h)
{
	return (ui_view()->dstar.flags & RADIO_DSTAR_HEARD) != 0 && h->my[0] != '\0';
}

static uint16_t ds_count(void) { return DS_COUNT; }

static void ds_item(uint16_t i, ui_item_t *it)
{
	static const tr_id_t names[DS_COUNT] = { TRN(DSTAR_ROW_SEND_TO, "Send to"), TRN(DSTAR_ROW_CALL_CQ, "Call CQ"),
		TRN(DSTAR_ROW_CALL_CALLER, "Call last caller"), TRN(DSTAR_ROW_ECHO, "Echo test"),
		TRN(DSTAR_ROW_LINK, "Link reflector"), TRN(DSTAR_ROW_UNLINK, "Unlink"),
		TRN(DSTAR_ROW_INFO, "Gateway info") };
	const radio_dstar_view_t *d = &ui_view()->dstar;
	sbuf_t b;

	if (i >= DS_COUNT)
		return;
	item_num_set(it, (uint16_t)(i + 1u));
	str_copy(it->label, sizeof it->label, tr(names[i]));
	sb_init(&b, it->value, sizeof it->value);
	if (!on_dstar()) {
		it->flags |= UI_ITEM_DIM;	// a D-STAR channel's: OK says so
		return;
	}
	if (i == DS_SEND_TO) {
		radio_dstar_sends_t tx;

		ui_svc_dstar_sends(&tx);
		ui_dstar_ur_text(d, tx.ur, &b, false);
		if (d->ur_mode != RDSTAR_UR_CHANNEL)
			it->flags |= UI_ITEM_TEMP;
	} else if (i == DS_REPLY) {
		radio_dstar_heard_t h;

		ui_svc_dstar_heard(&h);
		if (caller_heard(&h))
			sb_str(&b, h.my);
		else
			it->flags |= UI_ITEM_DIM;
	}
}

static void ur_done(uint8_t mode, const char *ref, const char *toast)
{
	radio_req_dstar_ur(mode, ref);
	ui_go_home();
	ui_toast(toast);
}

#if CONFIG_CHANNEL_EDIT
// The reflector and its module as typed ("REF030C"; with a space before the module or the closing L of the command
// as it is written down, eight), in the text entry's own buffer. All of it goes to the request, which drops the
// spaces and carries the first seven characters left: cut here to seven, "REF030 C" lost its module. Text the radio
// would refuse (no module letter: "REF030") is asked for again here, not announced as a command that waits for PTT.
// The radio core's rule is the only test: it refuses text too short for a name and a module, and the copy holds no
// more than a field
static void link_kept(void)
{
	char link_text[RADIO_DSTAR_CALL + 1];

	str_copy(link_text, sizeof link_text, ui_menus_text_kept());
	if (!radio_dstar_link_ok(link_text)) {
		ui_toast(TR(DSTAR_TOAST_LINK_FORMAT, "Type the reflector and module: REF030C"));
		return;
	}
	ur_done(RDSTAR_UR_LINK, link_text, TR(DSTAR_TOAST_LINK, "Link: press PTT once"));
}
#endif

static void ds_select(uint16_t i, bool hold)
{
	(void)hold;
	if (!on_dstar()) {
		ui_toast(TR(DSTAR_WHY_CHANNELS_ONLY, "D-STAR channels only"));
		return;
	}
	switch (i) {
	case DS_SEND_TO: ur_done(RDSTAR_UR_CHANNEL, NULL, TR(DSTAR_TOAST_CHANNEL_UR, "Sending to the channel's UR")); break;
	case DS_CQ: ur_done(RDSTAR_UR_CQ, NULL, TR(DSTAR_TOAST_CQ, "Calling CQ")); break;
	case DS_REPLY: {
		radio_dstar_heard_t h;

		ui_svc_dstar_heard(&h);
		if (!caller_heard(&h)) {
			ui_toast(TR(EMPTY_NO_CALLS_HEARD, "No calls heard yet"));
			return;
		}
		ur_done(RDSTAR_UR_REPLY, NULL, TR(DSTAR_TOAST_CALLER, "Calling the last caller"));
		break;
	}
	case DS_ECHO: ur_done(RDSTAR_UR_ECHO, NULL, TR(DSTAR_TOAST_ECHO, "Echo: talk, then listen")); break;
	case DS_UNLINK: ur_done(RDSTAR_UR_UNLINK, NULL, TR(DSTAR_TOAST_UNLINK, "Unlink: press PTT once")); break;
	case DS_INFO: ur_done(RDSTAR_UR_INFO, NULL, TR(DSTAR_TOAST_INFO, "Info: press PTT once")); break;
	case DS_LINK:
#if CONFIG_CHANNEL_EDIT
		ui_menus_text_from("", RADIO_DSTAR_CALL, link_kept);
#else
		ui_toast(TR(WHY_TYPING_NOT_IN_BUILD, "Typing: not in this build"));
#endif
		break;
	default:
		break;
	}
}

// Above the rows: the last transmission heard, its caller and their message
static const char *ds_body(void)
{
	radio_dstar_heard_t h;
	sbuf_t b;
	const char *t = ui_page_text(&b);

	if (!on_dstar()) {
		sb_str(&b, TR(DSTAR_BODY_NOT_HERE, "Not a D-STAR channel"));
		return t;
	}
	ui_svc_dstar_heard(&h);
	if (!caller_heard(&h)) {
		sb_str(&b, TR(EMPTY_NO_CALLS_HEARD, "No calls heard yet"));
		return t;
	}
	sb_str(&b, TR(DSTAR_BODY_HEARD, "Heard "));
	sb_str(&b, h.my);
	if (h.suffix[0] != '\0') {
		sb_chr(&b, '/');
		sb_str(&b, h.suffix);
	}
	if (ui_view()->dstar.repeater) {
		// How the transmission came: the repeater heard and where it sent it on. Before the message, which Home
		// shows too: a short panel cuts the body's end
		sb_chr(&b, ' ');
		sb_str(&b, TR(DSTAR_CHIP_VIA, "via "));
		sb_str(&b, h.rpt1);
		sb_str(&b, " > ");
		sb_str(&b, h.rpt2);
	}
	if (h.msg[0] != '\0') {
		sb_str(&b, " \"");
		sb_str(&b, h.msg);
		sb_chr(&b, '"');
	}
	return t;
}

const ui_scr_def_t ui_dstar_screen = {
	.name = "dstar", .flags = SF_LIST | SF_NUMBERED | SF_FIELD, .prefix = TRX(WORD_DSTAR, "D-STAR"),
	.hint = TRN(HINT_0_9_PICK_BACK, "0-9 pick  Back"),
	.count = ds_count, .item = ds_item, .select = ds_select, .body = ds_body,
};
#endif
