// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry's own frames to a BT01 mic running RadioFoundry's mic firmware (CONFIG_BT01_RF,
// drivers/input/bt_at/bt01_rf.h), for bt_d578uv.c's link. The UI task hands the state frame in (core/ui/ui_bt01_rf.c);
// the input task sends it to a mic that said its hello, and takes the mic's radio key functions
#include "config.h"
#include "d578uv.h"
#if CONFIG_BT_PTT && D578UV_BT01 && CONFIG_BT01_RF
#include <string.h>
#include "input/bt_at/bt01_link.h"
#include "input/bt_at/bt01_rf.h"

static uint8_t info[BT01_RF_INFO_LEN];
static volatile uint8_t info_gen;	// odd while the UI task writes info (a sequence count)
static volatile uint16_t fn_want;	// KEYFN_* | long << 8, or 0x200 | kind with go_arg; 0 none
static volatile uint32_t go_arg;

void d578uv_bt_rf_info(const uint8_t *f, uint16_t n)
{
	if (n != BT01_RF_INFO_LEN)
		return;
	info_gen++;
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	memcpy(info, f, n);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	info_gen++;
}

uint16_t d578uv_bt_rf_take(uint32_t *arg)
{
	*arg = go_arg;	// written before fn_want, on the same (input) task
	return __atomic_exchange_n(&fn_want, 0u, __ATOMIC_SEQ_CST);
}

uint16_t d578uv_bt_rf_req(const uint8_t *rq, uint16_t n, bool *rf, uint8_t *out)
{
	if (n != 23u)
		return 0;
	if (rq[0] == BT01_RF_HELLO && rq[1] == 'R' && rq[2] == 'F') {
		*rf = true;
		out[0] = 0x03u;
		out[1] = BT01_RF_HELLO;
		out[2] = 'R';
		out[3] = BT01_RF_VERSION;
		return bt01_sum(out, 4u);
	}
	if (rq[0] == BT01_RF_FN && *rf) {
		bool busy = fn_want != 0u;
		if (!busy && rq[1] != 0u)
			fn_want = (uint16_t)(rq[1] | (rq[2] != 0u ? 0x100u : 0u));
		out[0] = 0x03u;
		out[1] = BT01_RF_FN;
		out[2] = busy ? 1u : 0u;
		out[3] = 0;
		return bt01_sum(out, 4u);
	}
	if (rq[0] == BT01_RF_GO && *rf) {
		bool busy = fn_want != 0u;
		if (!busy && rq[1] <= BT01_RF_GO_HZ) {
			go_arg = (uint32_t)rq[2] | (uint32_t)rq[3] << 8 | (uint32_t)rq[4] << 16 | (uint32_t)rq[5] << 24;
			__atomic_thread_fence(__ATOMIC_SEQ_CST);
			fn_want = (uint16_t)(0x200u | rq[1]);
		}
		out[0] = 0x03u;
		out[1] = BT01_RF_GO;
		out[2] = busy ? 1u : 0u;
		out[3] = 0;
		return bt01_sum(out, 4u);
	}
	if (rq[0] == BT01_RF_MENU && *rf) {
		// The radio's menu from the mic: the UI task does the step and sends the screen
		bool busy = fn_want != 0u;
		if (!busy && rq[1] != 0u)
			fn_want = (uint16_t)(0x500u | rq[1]);
		out[0] = 0x03u;
		out[1] = BT01_RF_MENU;
		out[2] = busy ? 1u : 0u;
		out[3] = 0;
		return bt01_sum(out, 4u);
	}
	if (rq[0] == BT01_RF_ZONES && *rf) {
		// Zone names: the UI task reads them (the codeplug) and sends them as a state frame does
		bool busy = fn_want != 0u;
		if (!busy) {
			go_arg = (uint32_t)rq[1] | (uint32_t)rq[2] << 8;
			__atomic_thread_fence(__ATOMIC_SEQ_CST);
			fn_want = 0x400u;
		}
		out[0] = 0x03u;
		out[1] = BT01_RF_ZONES;
		out[2] = busy ? 1u : 0u;
		out[3] = 0;
		return bt01_sum(out, 4u);
	}
	return 0;
}

uint16_t d578uv_bt_rf_due(bool rf, uint8_t *sent, uint8_t *out)
{
	uint8_t g = info_gen;
	if (!rf || (g & 1u) != 0u || g == *sent ||
	    (info[0] != BT01_RF_INFO && info[0] != BT01_RF_ZONES && info[0] != BT01_RF_NOTE &&
	     info[0] != BT01_RF_ROW))
		return 0;
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	memcpy(out, info, BT01_RF_INFO_LEN);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	if (info_gen != g)
		return 0;	// written meanwhile: the next pass
	*sent = g;
	return BT01_RF_INFO_LEN;
}
#endif
