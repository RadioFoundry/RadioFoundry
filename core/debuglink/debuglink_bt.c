// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A raw AT line to the Bluetooth module and what it sent back (DL_CMD_BT, docs/spec/debuglink.md 3.32,
// hal_input_t.bt_raw_send): for finding a module's commands on the bench. The board sends the line from its key scan
// when its session allows; READ returns what came back, so a host sends, then reads until recording ends. USB only:
// the over-the-air link doesn't carry it (dl_dmrip.c).
#include "config.h"
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"
#include "debuglink/dl_frame.h"
#include "input/input.h"

size_t debuglink_cmd_bt(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	bool have;
	if (len >= 1 && req[0] == DL_BT_OP_SEND) {
		uint8_t r = input_bt_raw_send((const char *)req + 1, (uint16_t)(len - 1u), &have);
		out[0] = !have ? DL_ST_UNAVAILABLE : r == HAL_BT_RAW_OK ? DL_ST_OK : r == HAL_BT_RAW_BUSY ? DL_ST_BUSY :
			 DL_ST_BAD_ARG;
		return 1;
	}
	if (len == 1 && req[0] == DL_BT_OP_READ && cap >= 4) {
		hal_bt_raw_t st;
		uint16_t room = cap - 4u > UINT16_MAX ? UINT16_MAX : (uint16_t)(cap - 4u);
		uint16_t n = input_bt_raw_read(out + 4, room, &st, &have);
		if (!have) {
			out[0] = DL_ST_UNAVAILABLE;
			return 1;
		}
		out[0] = DL_ST_OK;
		out[1] = (uint8_t)((st.waiting ? DL_BT_READ_WAITING : 0u) | (st.recording ? DL_BT_READ_RECORDING : 0u));
		out[2] = (uint8_t)st.got;
		out[3] = (uint8_t)(st.got >> 8);
		return 4u + n;
	}
	if (len == 3 && req[0] == DL_BT_OP_BENCH && cap >= 2) {
		size_t n = input_bt_bench(req[1], req[2], (char *)out + 1, cap - 1u, &have);
		out[0] = !have ? DL_ST_UNAVAILABLE : n == 0 ? DL_ST_BAD_ARG : DL_ST_OK;
		return out[0] == DL_ST_OK ? 1u + n : 1u;
	}
	out[0] = DL_ST_BAD_ARG;
	return 1;
}
