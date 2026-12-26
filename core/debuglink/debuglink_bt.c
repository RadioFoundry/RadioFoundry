// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Bluetooth module's bring-up on the debug link (DL_CMD_BT, docs/spec/debuglink.md 3.32): one AT line sent as
// typed, and the raw log of the lines to and from the module (CONFIG_BT_HOSTLINK, the module's data link switch), and
// the tunnel to the module's UART (CONFIG_BT_TUNNEL)
#include <string.h>
#include "config.h"
#include "board.h"
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"
#include "debuglink/dl_fmt.h"
#include "hostlink/hostlink.h"
#if CONFIG_BT_TUNNEL
#include "hal_time.h"
#include "hostlink/bt_tunnel.h"
#endif

#if CONFIG_BT && CONFIG_BT_HOSTLINK
// The raw log from line number from on: bt.raw_seq, then bt.raw.<n> for each line still kept
void debuglink_bt_raw(dl_text_t *t, uint32_t from)
{
	hal_bt_status_t st;
	board.bt->status(&st);
	dl_text(t, "bt.raw_seq=%u\n", (unsigned)st.raw_seq);
	for (uint32_t n = from; n < st.raw_seq; n++) {
		char line[48], key[24];
		if (board.bt->raw(n, line, sizeof line)) {
			(void)dl_fmt(key, sizeof key, "bt.raw.%u", (unsigned)n);
			dl_text_kv_str(t, key, line);
		}
	}
}

static size_t lines_cmd(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	if (board.bt == NULL || board.bt->at == NULL || board.bt->raw == NULL) {
		out[0] = DL_ST_UNAVAILABLE;
		return 1;
	}
	if (len >= 1u && req[0] == DL_BT_OP_AT) {
		char line[DL_BT_AT_MAX + 1u];
		// Not over the Bluetooth link itself: a line could end the link that carries the request
		if (hostlink_remote() || len < 3u || len - 1u > DL_BT_AT_MAX) {
			out[0] = hostlink_remote() ? DL_ST_REFUSED : DL_ST_BAD_ARG;
			return 1;
		}
		memcpy(line, req + 1, len - 1u);
		line[len - 1u] = '\0';
		out[0] = board.bt->at(line) ? DL_ST_OK : DL_ST_BUSY;
		return 1;
	}
	if (len == 5u && req[0] == DL_BT_OP_LINES) {
		dl_text_t t;
		uint32_t from = (uint32_t)req[1] | (uint32_t)req[2] << 8 | (uint32_t)req[3] << 16 | (uint32_t)req[4] << 24;
		out[0] = DL_ST_OK;
		dl_text_init(&t, (char *)out + 1, cap - 1u);
		debuglink_bt_raw(&t, from);
		return 1u + t.len;
	}
	out[0] = DL_ST_BAD_ARG;
	return 1;
}
#endif

#if CONFIG_BT_TUNNEL
// The reply goes out first: the tunnel's first bytes to the host are the module's, on a later step of the same task
static uint8_t tunnel(uint16_t len)
{
	if (len != 1u) {
		return DL_ST_BAD_ARG;
	}
	if (board.bt_uart == NULL) {
		return DL_ST_UNAVAILABLE;
	}
	if (hostlink_remote() || hostlink_network_mode()) {
		return DL_ST_REFUSED;	// only the cable's port can carry the module's bytes
	}
	if (hostlink_mode() != HOSTLINK_IDLE || !bt_tunnel_start(board.bt_uart, hal_millis())) {
		return DL_ST_BUSY;
	}
	return DL_ST_OK;
}
#endif

#if (CONFIG_BT && CONFIG_BT_HOSTLINK) || CONFIG_BT_TUNNEL
size_t debuglink_cmd_bt(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
#if CONFIG_BT_TUNNEL
	if (len >= 1u && req[0] == DL_BT_OP_TUNNEL) {
		out[0] = tunnel(len);
		return 1;
	}
#endif
#if CONFIG_BT && CONFIG_BT_HOSTLINK
	return lines_cmd(req, len, out, cap);
#else
	(void)cap;
	out[0] = DL_ST_UNAVAILABLE;
	return 1;
#endif
}
#endif
