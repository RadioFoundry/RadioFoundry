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
volatile int8_t d578uv_bt01_vol = -1;	// the mic's own volume (BT01_RF_VOL), -1 none said: the knobs (radio_d578uv.c)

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
		d578uv_bt01_vol = -1;	// a new link: the knobs until it says (an older mic never does)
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
	if (rq[0] == BT01_RF_SET && *rf) {
		// A setting from the mic, or the whole copy again: the UI task does it. fn_want 0x800 | the setting's id;
		// go_arg the value (18 bits, signed), the row (7), the group (5), the op (2)
		bool busy = fn_want != 0u;
		if (!busy && rq[1] <= BT01_RF_S_STEP) {
			uint32_t v = (uint32_t)rq[5] | (uint32_t)rq[6] << 8 | (uint32_t)rq[7] << 16 | (uint32_t)rq[8] << 24;
			go_arg = (v & 0x3FFFFu) | (uint32_t)(rq[3] & 0x7Fu) << 18 | (uint32_t)(rq[2] & 0x1Fu) << 25 |
				 (uint32_t)rq[1] << 30;
			__atomic_thread_fence(__ATOMIC_SEQ_CST);
			fn_want = (uint16_t)(0x800u | rq[4]);
		}
		out[0] = 0x03u;
		out[1] = BT01_RF_SET;
		out[2] = busy ? 1u : 0u;
		out[3] = 0;
		return bt01_sum(out, 4u);
	}
	if (rq[0] == BT01_RF_PAGE && *rf) {
		// One of the radio's pages: the UI task sends it. fn_want 0x900 | the page; go_arg the op, the index, the arg
		bool busy = fn_want != 0u;
		if (!busy && rq[1] != 0u) {
			go_arg = (uint32_t)rq[2] | (uint32_t)rq[3] << 8 | (uint32_t)rq[4] << 16 | (uint32_t)rq[5] << 24;
			__atomic_thread_fence(__ATOMIC_SEQ_CST);
			fn_want = (uint16_t)(0x900u | rq[1]);
		}
		out[0] = 0x03u;
		out[1] = BT01_RF_PAGE;
		out[2] = busy ? 1u : 0u;
		out[3] = 0;
		return bt01_sum(out, 4u);
	}
	if (rq[0] == BT01_RF_VOL && *rf) {
		d578uv_bt01_vol = (int8_t)(rq[1] > BT01_RF_VOL_MAX ? BT01_RF_VOL_MAX : rq[1]);	// the radio task applies it
		out[0] = 0x03u;
		out[1] = BT01_RF_VOL;
		out[2] = 0;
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
	     info[0] != BT01_RF_SETTING &&
	     info[0] != BT01_RF_PROW))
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
