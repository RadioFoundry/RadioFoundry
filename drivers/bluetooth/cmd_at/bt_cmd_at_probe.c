// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "config.h"
#if CONFIG_BT
#include "bt_at.h"
#include "bt_cmd_at_probe.h"

#define PROBE_BOOT_MS	500u
#define PROBE_REPLY_MS	750u

static const char version_prefix[] = "+VER:ET25_BFDZ_V";
static char version[BT_MODULE_VER];
static bool awaiting, fault;

static int8_t init(bt_session_t *s, bt_t *b, bool fitted, bool on, uint8_t steps, uint32_t now)
{
	(void)b;
	(void)on;
	(void)steps;
	awaiting = fault = false;
	bt_session_go(s, fitted ? BT_S_CUT : BT_S_ABSENT, 0, now);
	return 0;
}

static void byte(bt_t *b, uint8_t c)
{
	if (!awaiting || fault) {
		return;
	}
	if (c != '\n') {
		bt_line_add(b, c);
		return;
	}
	size_t n = b->n;
	bool cr = n != 0 && n < BT_LINE_KEEP && b->line[n - 1u] == '\r';
	if (!bt_line_end(b) || n == 0 || n >= BT_LINE_KEEP) {
		return;
	}
	b->lines++;
	n -= cr;
	const size_t prefix_len = sizeof(version_prefix) - 1u;
	const size_t header_len = sizeof("+VER:") - 1u;
	if (n <= prefix_len || n - header_len >= sizeof(b->module_ver) ||
	    memcmp(b->line, version_prefix, prefix_len) != 0) {
		return;
	}
	for (size_t i = prefix_len; i < n; i++) {
		if (b->line[i] < '0' || b->line[i] > '9') {
			return;
		}
	}
	bt_copy(version, sizeof(version), b->line + header_len, n - header_len);
	bt_reply(b, BT_R_VER);
}

static void error(bt_t *b)
{
	bt_error(b);
	fault = true;
}

static bt_do_t tick(bt_session_t *s, bt_t *b, bool on, bool stored, uint32_t now)
{
	(void)stored;
	const bt_do_t idle = { NULL, -1 };
	const bt_do_t off = { NULL, 0 };
	if (!on) {
		if (s->state == BT_S_BOOT || s->state == BT_S_PROBE) {
			awaiting = false;
			bt_session_go(s, BT_S_ABSENT, 0, now);
			return off;
		}
		return idle;
	}
	switch (s->state) {
	case BT_S_CUT:
		b->n = 0;
		fault = false;
		bt_session_go(s, BT_S_BOOT, 0, now);
		return (bt_do_t){ NULL, 1 };
	case BT_S_BOOT:
		if (!fault && now - s->t < PROBE_BOOT_MS) {
			return idle;
		}
		bt_session_go(s, BT_S_PROBE, 0, now);
		/* fall through */
	case BT_S_PROBE:
		if (fault || now - s->t >= PROBE_REPLY_MS) {
			awaiting = false;
			bt_session_go(s, BT_S_ABSENT, 0, now);
			return off;
		}
		if (!s->sent) {
			// A transmission may have started before the first send. Retry within the original deadline.
			b->n = 0;
			version[0] = '\0';
			awaiting = true;
			s->sent = true;
			return (bt_do_t){ BT_AT_PROBE, -1 };
		}
		if (version[0] != '\0') {
			awaiting = false;
			memcpy(b->module_ver, version, sizeof(version));
			b->present = true;
			bt_session_go(s, BT_S_OFF, 0, now);
			return off;
		}
		return idle;
	default:
		return idle;
	}
}

static uint8_t request(bt_t *b, char *out)
{
	(void)b;
	(void)out;
	return 0;
}

static bool ask(bt_t *b, uint8_t what, const hal_bt_peer_t *p, uint8_t v)
{
	(void)b;
	(void)what;
	(void)p;
	(void)v;
	return false;
}

const bt_cmdset_t bt_cmdset_at_probe = {
	.lacks = HAL_BT_CAP_LE | HAL_BT_CAP_NAME | HAL_BT_CAP_PIN | HAL_BT_CAP_LEVELS | HAL_BT_CAP_DATA |
		 HAL_BT_CAP_CONNECTIONS,
	.line_end = "\r\n",
	.init = init,
	.byte = byte,
	.error = error,
	.tick = tick,
	.request = request,
	.ask = ask,
};
#endif
