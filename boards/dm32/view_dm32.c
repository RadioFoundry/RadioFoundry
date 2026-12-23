// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DM-32UV debug link view keys (the `board` section, docs/spec/debuglink.md 3.7; key list in
// docs/spec/hardware-dm32.md 9): what a HIL test needs to see of the speaker path and the receiver
#include "config.h"
#if CONFIG_DEBUGLINK	// the whole file
#include "dm32.h"
#include "view_rows.h"
#include "debuglink/dl_fmt.h"

bool dm32_view_line(uint8_t i, char *buf, uint8_t len)
{
	// A row added here moves the PTT gate's log (CONFIG_BENCH_DIAG): DM32_VIEW_OWN_ROWS (view_rows.h) counts these cases
	switch (i) {
	case 0:		// who keeps the speaker amplifier on (dm32_amp_users): 0 while nothing plays
		dl_fmt(buf, len, "amp_users=0x%02x", (unsigned)dm32_amp_users());
		return true;
	case 1: {	// the FD6818's receive gain word in force (0x13, hardware-dm32.md 8.4), read from the chip
		uint32_t v = 0;
		if (!dm32_chip_reg(0, 0, 0x13, &v, false)) {
			return false;
		}
		dl_fmt(buf, len, "rx_gain=0x%04x", (unsigned)v);
		return true;
	}
	default: {
#if CONFIG_BENCH_DIAG
		// The shared PTT gate's log (issue #1764): board.ptt_gate, board.ptt_tail, then board.ptt_log0, ptt_log1, ...
		uint8_t line;
		return dm32_view_log_row(i, &line) && dm32_input_ptt_log_line(line, buf, len);
#else
		return false;
#endif
	}
	}
}

#endif
