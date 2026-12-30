// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The AT+ command set behind the device layer (bt_cmdset.h): its parser (bt_at.h), session (bt_at_session.h) and
// requests (bt_at_ctl.h), and its tunnels for a peer's payloads. One module per radio: the state is this file's
#include "config.h"
#if CONFIG_BT
#include "bt_cmd_at.h"
#include "bt_at_session.h"
#include "bt_at_ctl.h"

static bt_at_t at;
static bt_at_ctl_t ctl;

static int8_t at_init(bt_session_t *s, bt_t *b, bool fitted, bool on, uint8_t steps, uint32_t now)
{
	(void)b;
	bt_at_init(&at);
	bt_at_ctl_init(&ctl);
	bt_at_session_init(s, on, now);
	if (steps != 0u) {
		bt_at_session_steps(s, steps);
	}
	if (!fitted) {
		s->state = BT_S_ABSENT;
	}
	return 1;	// the supply is on from power-on
}

static void at_byte(bt_t *b, uint8_t c)
{
	bt_at_byte(&at, b, c);
}

static void at_error(bt_t *b)
{
	bt_at_error(&at, b);
}

static void at_stall(bt_t *b, uint32_t now)
{
	bool skip = b->in == BT_IN_SKIP;
	bool lost = bt_at_stall(&at, b, now) || at.line_lost;
	at.line_lost = false;
	if (lost || (skip && b->in == BT_IN_LINE)) {
		bt_at_ctl_ask(&ctl, BT_AT_DO_CONN_Q);	// the bytes dropped may have held a link's start or end: asked again
	}
}

static bt_do_t at_tick(bt_session_t *s, bt_t *b, bool on, bool stored, uint32_t now)
{
	(void)stored;	// the module reconnects by itself (AT+AUTOCONN=1)
	bt_at_session_enable(s, &at, on, now);
	return bt_at_session_tick(s, &at, b, now);
}

static uint8_t at_request(bt_t *b, char *out)
{
	return bt_at_ctl_line(&ctl, b, out);
}

static bool at_ask(bt_t *b, uint8_t what, const hal_bt_peer_t *p, uint8_t v)
{
	(void)b;
	switch (what) {
	case BT_ASK_SEARCH:
		bt_at_ctl_ask(&ctl, BT_AT_DO_DISC);	// the module scans with no classic link up
		bt_at_ctl_ask(&ctl, BT_AT_DO_SCAN);
		break;
	case BT_ASK_PTT_SEARCH: bt_at_ctl_ask(&ctl, BT_AT_DO_LESCAN); break;
	case BT_ASK_CONNECT:
		if (p->kind == HAL_BT_KIND_PTT) {
			bt_at_ctl_ask(&ctl, BT_AT_DO_LESCAN);	// the module links the button it finds
		} else {
			memcpy(ctl.addr, p->addr, 6);
			bt_at_ctl_ask(&ctl, BT_AT_DO_CONN);
		}
		break;
	case BT_ASK_DISCONNECT:
		if (p == NULL || p->kind == HAL_BT_KIND_PTT) {
			bt_at_ctl_ask(&ctl, BT_AT_DO_LEDISC);
		}
		if (p == NULL || p->kind != HAL_BT_KIND_PTT) {
			bt_at_ctl_ask(&ctl, BT_AT_DO_DISC);
		}
		break;
	case BT_ASK_NAME:
		bt_at_ctl_ask(&ctl, BT_AT_DO_LENAME);
		bt_at_ctl_ask(&ctl, BT_AT_DO_DNAME);
		bt_at_ctl_ask(&ctl, BT_AT_DO_NAME_Q);
		break;
	case BT_ASK_PIN:
		bt_at_ctl_ask(&ctl, BT_AT_DO_PIN);
		bt_at_ctl_ask(&ctl, BT_AT_DO_PIN_Q);
		break;
	case BT_ASK_MIC_LEVEL:
		ctl.mic = v;
		bt_at_ctl_ask(&ctl, BT_AT_DO_MICGAIN);
		break;
	case BT_ASK_SPK_LEVEL:
		ctl.spk = v;
		bt_at_ctl_ask(&ctl, BT_AT_DO_SPKGAIN);
		break;
	case BT_ASK_AUDIO: ctl.audio = v; break;
	case BT_ASK_SET_UP:
		bt_at_ctl_reset(&ctl);	// set up (again): the levels and the audio path go out once more
		bt_at_ctl_ask(&ctl, BT_AT_DO_CONN_Q);	// the links the module kept or made while the list was held empty
		break;
	default: return false;
	}
	return true;
}

// The speaker mic's answers go in tunnel 01, the host stream's in the tunnel the last payload came in (and end in
// CR LF, reply_end)
static uint8_t at_data_head(bt_t *b, uint8_t to, uint16_t len, char *head)
{
	_Static_assert(BT_AT_SEND_HEADER <= BT_DATA_HEAD, "the tunnel's header fits");
#if CONFIG_BT_HOSTLINK
	if (to == BT_TO_REPLY) {
		return bt_at_reply_header(&at, b, head, len);	// the host stream's only
	}
#else
	(void)to;
#endif
	bt_at_send_header(b, head, len);
	return BT_AT_SEND_HEADER;
}

static void at_diag(bt_diag_t *d)
{
	d->board = at.board_ver;
	d->aprs = at.aprs_frames;
	d->aprs_bad = at.aprs_bad;
}

const bt_cmdset_t bt_cmdset_at = {
	.name_default = { BT_AT_NAME_DEFAULT, BT_AT_NAME_DEFAULT_2 },
	.line_end = "\r\n",
	.reply_end = "\r\n",	// the host stream's chunk ends a tunnel line
	.mic_end = "\r\n",	// the module passes a payload to the mic on only once its CR LF comes
	.init = at_init,
	.byte = at_byte,
	.error = at_error,
	.stall = at_stall,
	.tick = at_tick,
	.request = at_request,
	.ask = at_ask,
	.data_head = at_data_head,
	.diag = at_diag,
};
#endif
